// Kindle Downloader.cpp
// Win32 app that automates bulk downloads of a Kindle library.
//
// Two engines, chosen by the radio buttons on the dialog:
//
//   New Kindle app (Microsoft Store)
//       Drives the app through UI Automation. It reads the real title of every
//       row, presses that row's own Download button, confirms each download by
//       finding the book in Kindle's content folder, goes back for presses the
//       app dropped, and can stop when it reaches a title you name.
//       See KindleUia.h/.cpp and KindleContent.h/.cpp.
//
//   Classic Kindle for PC
//       The original behaviour: send Enter to download the selected book and
//       Up to move to the one above, relying on the list being sorted by
//       Recent. Kept for people still on the old desktop app.
//
// Automation always runs on a worker thread; the dialog stays responsive.
// Every run also writes a detailed log file - see FileLog below.

#include "framework.h"
#include "Kindle Downloader.h"
#include "KindleUia.h"
#include "KindleContent.h"

#include <commctrl.h>
#include <algorithm>
#include <thread>
#include <atomic>
#include <mutex>
#include <string>
#include <vector>
#include <unordered_set>
#include <unordered_map>

#pragma comment(lib, "comctl32.lib")

// ---------------------------------------------------------------------------
// Constants
// ---------------------------------------------------------------------------
#define WM_APP_SET_STATE    (WM_APP + 1)   // worker -> UI: WPARAM = new AppState
#define WM_APP_LOG          (WM_APP + 2)   // worker -> UI: LPARAM = new std::wstring*
#define WM_APP_PROGRESS     (WM_APP + 3)   // worker -> UI: re-read the shared counters

#define MAX_BOOKS           800            // classic mode: max keystroke iterations
#define KINDLE_STABLE_POLLS 3              // classic mode: polls before starting
#define MAX_LOG_LINES       500

// A single scroll that does not move the list means very little - the React
// Native list is often just busy. Only believe the library has ended after this
// many consecutive failures, each with a pause in between.
#define END_OF_LIBRARY_TRIES 5
#define SCROLL_RETRY_WAIT_MS 1500

// How many times a transient click failure (row moved, button covered) may be
// retried before the book is reported as skipped.
#define CLICK_RETRY_LIMIT    3

// ---------------------------------------------------------------------------
// State machine
// ---------------------------------------------------------------------------
enum AppState { Idle, WaitingForKindle, Running, Paused, Stopped };

struct RunConfig
{
    bool         useNewApp   = true;
    int          delaySec    = 3;
    bool         stopAtTitle = false;
    std::wstring stopTitle;
};

// ---------------------------------------------------------------------------
// Run log file
//
// Long runs are the norm here - a 30,000 book library is many hours - so the
// on-screen list is only the headline. Everything, including per-click
// coordinates, hit-test results and scroll measurements, goes to a file.
// ---------------------------------------------------------------------------
class FileLog
{
public:
    // Creates %LOCALAPPDATA%\KindleDownloader\logs\run-<date>-<time>.log
    bool Open(std::wstring* pathOut)
    {
        Close();

        wchar_t base[MAX_PATH] = {};
        if (!GetEnvironmentVariableW(L"LOCALAPPDATA", base, MAX_PATH)) return false;

        std::wstring dir = base;
        dir += L"\\KindleDownloader";
        CreateDirectoryW(dir.c_str(), nullptr);
        dir += L"\\logs";
        CreateDirectoryW(dir.c_str(), nullptr);

        SYSTEMTIME st{};
        GetLocalTime(&st);
        wchar_t leaf[64];
        swprintf_s(leaf, L"\\run-%04u%02u%02u-%02u%02u%02u.log",
                   st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);

        m_path = dir + leaf;
        m_handle = CreateFileW(m_path.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr,
                               CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (m_handle == INVALID_HANDLE_VALUE) return false;

        // UTF-8 BOM so Notepad and friends read it correctly.
        const unsigned char bom[3] = { 0xEF, 0xBB, 0xBF };
        DWORD written = 0;
        WriteFile(m_handle, bom, 3, &written, nullptr);

        if (pathOut) *pathOut = m_path;
        return true;
    }

    void Line(const std::wstring& text)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_handle == INVALID_HANDLE_VALUE) return;

        SYSTEMTIME st{};
        GetLocalTime(&st);
        wchar_t stamp[32];
        swprintf_s(stamp, L"%02u:%02u:%02u.%03u  ",
                   st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);

        std::wstring line = stamp + text + L"\r\n";

        const int bytes = WideCharToMultiByte(CP_UTF8, 0, line.c_str(), (int)line.size(),
                                              nullptr, 0, nullptr, nullptr);
        if (bytes <= 0) return;

        std::string utf8((size_t)bytes, '\0');
        WideCharToMultiByte(CP_UTF8, 0, line.c_str(), (int)line.size(),
                            &utf8[0], bytes, nullptr, nullptr);

        // No FlushFileBuffers: WriteFile already hands the bytes to the OS, so
        // they survive the process being killed. Forcing them to the platter on
        // every one of a 36,000-book run's lines only slowed the worker down.
        DWORD written = 0;
        WriteFile(m_handle, utf8.data(), (DWORD)utf8.size(), &written, nullptr);
    }

    void Close()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_handle != INVALID_HANDLE_VALUE)
        {
            CloseHandle(m_handle);
            m_handle = INVALID_HANDLE_VALUE;
        }
    }

    const std::wstring& Path() const { return m_path; }

private:
    HANDLE       m_handle = INVALID_HANDLE_VALUE;
    std::wstring m_path;
    std::mutex   m_mutex;
};

// ---------------------------------------------------------------------------
// Globals
// ---------------------------------------------------------------------------
static HINSTANCE            g_hInst  = NULL;
static HWND                 g_hDlg   = NULL;
static AppState             g_state  = Idle;
static FileLog              g_log;

// Worker thread + sync primitives. The events live as long as the app: the F9
// hook thread signals them at any moment, so they must never be closed under it.
static std::thread          g_workerThread;
static HANDLE               g_hStopEvent  = NULL;  // manual-reset; SET = stop
static HANDLE               g_hPauseEvent = NULL;  // manual-reset; SET = running, RESET = paused

// Progress shared with the UI thread.
static std::mutex           g_progressMutex;
static bool                 g_classicRun = false;  // counters mean "keys sent"
static int                  g_confirmed  = 0;   // new app: book found on disk
static int                  g_started    = 0;   // books pressed (classic: keys sent)
static int                  g_pending    = 0;   // new app: pressed, not on disk yet
static int                  g_alreadyHad = 0;
static int                  g_skipped    = 0;   // given up on, or dropped and not recovered
static std::wstring         g_currentBook;

// F9 keyboard hook thread
static std::atomic<DWORD>   g_hookThreadId{ 0 };
static HANDLE               g_hookReadyEvent = NULL;

// ---------------------------------------------------------------------------
// Forward declarations
// ---------------------------------------------------------------------------
static void         RequestStop();
static void         JoinWorker();
static void         UpdateUiState(HWND hDlg, AppState state);
INT_PTR CALLBACK    MainDlgProc(HWND, UINT, WPARAM, LPARAM);
LRESULT CALLBACK    KeyboardProc(int, WPARAM, LPARAM);
static void         HookThreadProc();

// ---------------------------------------------------------------------------
// Worker -> UI helpers
// ---------------------------------------------------------------------------

// Shown on screen *and* written to the log file.
static void LogUi(HWND hDlg, const std::wstring& text)
{
    g_log.Line(text);
    std::wstring* copy = new std::wstring(text);
    if (!PostMessage(hDlg, WM_APP_LOG, 0, (LPARAM)copy)) delete copy;
}

// Detail that would drown the on-screen list; log file only.
static void LogDetail(const std::wstring& text)
{
    g_log.Line(L"    " + text);
}

static void SetCurrentBook(HWND hDlg, const std::wstring& title)
{
    {
        std::lock_guard<std::mutex> lock(g_progressMutex);
        g_currentBook = title;
    }
    PostMessage(hDlg, WM_APP_PROGRESS, 0, 0);
}

static void ResetProgress()
{
    std::lock_guard<std::mutex> lock(g_progressMutex);
    g_confirmed  = 0;
    g_started    = 0;
    g_pending    = 0;
    g_alreadyHad = 0;
    g_skipped    = 0;
    g_currentBook.clear();
}

static std::wstring RectText(const RECT& r)
{
    return L"(" + std::to_wstring(r.left)  + L"," + std::to_wstring(r.top) + L")-("
                + std::to_wstring(r.right) + L"," + std::to_wstring(r.bottom) + L")";
}

// ---------------------------------------------------------------------------
// Entry point - just show the dialog; no main window needed
// ---------------------------------------------------------------------------
int APIENTRY wWinMain(_In_     HINSTANCE hInstance,
                      _In_opt_ HINSTANCE /*hPrevInstance*/,
                      _In_     LPWSTR    /*lpCmdLine*/,
                      _In_     int       /*nCmdShow*/)
{
    // UI Automation reports physical pixels. Without this the rectangles we
    // click would be scaled and every press would land in the wrong place.
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    g_hInst = hInstance;

    INITCOMMONCONTROLSEX icc = { sizeof(icc), ICC_UPDOWN_CLASS | ICC_STANDARD_CLASSES };
    InitCommonControlsEx(&icc);

    g_hStopEvent  = CreateEvent(NULL, TRUE, FALSE, NULL);
    g_hPauseEvent = CreateEvent(NULL, TRUE, TRUE,  NULL);
    if (!g_hStopEvent || !g_hPauseEvent) return 1;

    // Start the F9 keyboard hook on its own thread (needs a message pump).
    g_hookReadyEvent = CreateEvent(NULL, TRUE, FALSE, NULL);
    std::thread hookThread(HookThreadProc);
    WaitForSingleObject(g_hookReadyEvent, 2000);
    CloseHandle(g_hookReadyEvent);
    g_hookReadyEvent = NULL;

    // Run the app as a modal dialog.
    DialogBox(hInstance, MAKEINTRESOURCE(IDD_MAINDLG), NULL, MainDlgProc);

    // Shut down the hook thread cleanly.
    DWORD tid = g_hookThreadId.load();
    if (tid) PostThreadMessage(tid, WM_QUIT, 0, 0);
    hookThread.join();

    g_log.Close();
    CloseHandle(g_hStopEvent);
    CloseHandle(g_hPauseEvent);
    return 0;
}

// ---------------------------------------------------------------------------
// Key sending helper (classic mode)
// ---------------------------------------------------------------------------
static void SendKey(WORD vk)
{
    INPUT inp[2] = {};
    inp[0].type       = INPUT_KEYBOARD;
    inp[0].ki.wVk     = vk;
    inp[1].type       = INPUT_KEYBOARD;
    inp[1].ki.wVk     = vk;
    inp[1].ki.dwFlags = KEYEVENTF_KEYUP;
    SendInput(2, inp, sizeof(INPUT));
}

// ---------------------------------------------------------------------------
// WaitInterruptible
// Waits up to `ms` milliseconds.  Blocks while paused (timer frozen).
// Returns true  if the stop event fired (caller should exit).
// Returns false if the time elapsed normally.
// ---------------------------------------------------------------------------
static bool WaitInterruptible(DWORD ms)
{
    HANDLE h[2] = { g_hStopEvent, g_hPauseEvent };
    DWORD remaining = ms;

    while (true)
    {
        // Check stop first.
        if (WaitForSingleObject(g_hStopEvent, 0) == WAIT_OBJECT_0)
            return true;

        // PauseEvent RESET means paused - block until resume or stop.
        if (WaitForSingleObject(g_hPauseEvent, 0) == WAIT_TIMEOUT)
        {
            DWORD r = WaitForMultipleObjects(2, h, FALSE, INFINITE);
            if (r == WAIT_OBJECT_0) return true;  // stop
            continue;                              // resumed; re-check
        }

        if (remaining == 0) return false;

        DWORD slice = (remaining < 50u) ? remaining : 50u;
        ULONGLONG t0 = GetTickCount64();
        Sleep(slice);
        ULONGLONG elapsed = GetTickCount64() - t0;
        remaining = (elapsed >= remaining) ? 0u : remaining - (DWORD)elapsed;
    }
}

static bool StopRequested()
{
    return WaitForSingleObject(g_hStopEvent, 0) == WAIT_OBJECT_0;
}

// ===========================================================================
// Engine 1 - the new Kindle app, driven through UI Automation
//
// How a press is verified. Pressing a Download button proves nothing: the app
// silently drops presses while it is busy (worst right after a scroll), and a
// Download button vanishes whenever its row scrolls out of the virtualised list,
// downloaded or not. The run of 2026-12-13 believed 240 books downloaded when
// only 180 were. So a book counts as downloaded only once Kindle's content
// folder holds it (see KindleContent.h); until then it is "queued".
//
// How a dropped press is retried. Kindle takes a minute or more to fetch a
// queued book, so a drop is only visible long after we have scrolled on - on a
// 36,000-book library, thousands of screens later if we waited for the end. So
// every row we see is given a position in the list (pixels from where the run
// started), and the run periodically jumps straight back to the presses that
// Kindle has had ample time to act on but has not, presses them again, and
// jumps back to carry on. Whatever is still missing at the end gets the same
// treatment once Kindle's download queue has drained, and is then reported
// by title.
//
// Load on Kindle. Every UI Automation call is a cross-process call into an app
// that is already busy, and a busier Kindle drops more presses. The list is
// read once per screen (each press still re-resolves its own button), and
// nothing polls Kindle while waiting - the checks go to the disk instead.
// ===========================================================================

// A list that is still rendering after a scroll ignores presses. Before the
// first press on a screen, wait until two readings this far apart agree.
#define SETTLE_POLL_MS          400
#define SETTLE_MAX_MS           6000

// The first presses on a freshly scrolled screen get a patient hover, the rest
// a short one. (Run of 2026-12-13: 82% of first presses after a scroll were
// dropped, 62% of second, 39% of third, ~2% from the sixth on.)
#define SLOW_CLICKS_PER_SCREEN  3
#define HOVER_MS                250
#define HOVER_SLOW_MS           700
#define AFTER_RELEASE_MS        80
#define AFTER_RELEASE_SLOW_MS   250

// Pressing a book that Kindle is already fetching cancels it, so a book is only
// pressed again once Kindle has provably passed it by. Kindle fetches its queue
// strictly in the order the books were pressed (run of 2026-12-13: 39 of 39
// arrivals in press order), so a book still missing when books pressed after it
// are on disk was dropped, not queued. Two later arrivals, not one, as margin.
#define RETRY_EVERY_PRESSES     40
#define MISS_MIN_AGE_MS         (60u * 1000u)
#define MISS_LATER_ON_DISK      2
// Kindle drops presses in stretches while it is busy writing finished books
// (44 of the first 83 presses on 2026-12-13), retries included, so allow a few.
#define MAX_PRESSES_PER_BOOK    6
// End of run: rounds of "go back for what is missing", stopping early once a
// round recovers nothing. Each round on 2026-12-13 recovered 25-35% of the rest.
#define END_RETRY_ROUNDS        5

// End of run: the download queue is drained once this long passes with no new
// book appearing on disk.
#define QUEUE_IDLE_MS           (90u * 1000u)
#define QUEUE_POLL_MS           2000

// A big library can take minutes to show its list after Kindle starts.
#define ATTACH_WAIT_MS          (5u * 60u * 1000u)
// Jumps allowed to reach one position before giving up on it.
#define NAV_MAX_STEPS           25

// Bring Kindle forward, waiting (interruptibly) if the user is busy elsewhere.
// Returns false if stop was requested while waiting.
static bool WaitUntilKindleActive(HWND hDlg, kuia::Session& session, bool& announced)
{
    while (!StopRequested())
    {
        if (session.EnsureForeground())
        {
            if (announced)
            {
                LogUi(hDlg, L"Kindle is active again - continuing.");
                announced = false;
                PostMessage(hDlg, WM_APP_SET_STATE, (WPARAM)Running, 0);
            }
            return true;
        }

        if (!announced)
        {
            LogUi(hDlg, L"Waiting for the Kindle window to become active...");
            announced = true;
            PostMessage(hDlg, WM_APP_SET_STATE, (WPARAM)WaitingForKindle, 0);
        }
        if (WaitInterruptible(500)) return false;
    }
    return false;
}

static std::wstring ScrollText(const kuia::ScrollInfo& si, kuia::ScrollResult sr)
{
    return L"scroll: moved=" + std::to_wstring(si.movedPx) + L"px target="
         + std::to_wstring(si.targetPx) + L"px notches=" + std::to_wstring(si.notchesSent)
         + L" px/notch=" + std::to_wstring((int)(si.pxPerNotch + 0.5))
         + L" row=" + std::to_wstring(si.rowHeight)
         + L" view=" + std::to_wstring(si.viewHeight)
         + (si.usedPattern ? L" (scroll pattern)" : L" (wheel)")
         + L" -> " + (sr == kuia::ScrollResult::Moved    ? L"moved"
                    : sr == kuia::ScrollResult::NotMoved ? L"did not move"
                                                         : L"failed");
}

class NewAppRun
{
public:
    NewAppRun(HWND hDlg, const RunConfig& cfg) : m_hDlg(hDlg), m_cfg(cfg) {}
    void Run();

private:
    // One book we have pressed.
    struct Press
    {
        std::wstring title;
        LONGLONG     pos       = 0;     // row top, in list pixels (see m_scrollPos)
        ULONGLONG    lastTick  = 0;     // when it was last pressed
        int          presses   = 0;
        int          notFound  = 0;     // retry trips that found no Download button
        bool         onDisk    = false;
    };

    enum class Outcome { Pressed, Next, Reread, Abort };
    enum class Nav     { Found, NotFound, Abort };

    bool Start();
    bool MainPass();
    Outcome PressFromScreen(const kuia::BookItem& item, const RECT& vp, bool slow);
    bool ReadScreen(std::vector<kuia::BookItem>* items, RECT* vp, bool settle);
    bool WaitForStableList(std::vector<kuia::BookItem>* items);
    void Anchor(const std::vector<kuia::BookItem>& items, const RECT& vp);
    Nav  NavigateTo(LONGLONG pos, const std::wstring* asin);
    bool RetryMissed(std::vector<std::wstring> asins, bool resumeAfter);
    std::vector<std::wstring> RetryCandidates(bool endOfRun);
    bool DrainQueue();
    void SweepPending();
    void CountAlreadyHad(const kuia::BookItem& item);
    void GiveUp(const std::wstring& asin, const std::wstring& title, const std::wstring& why);
    bool KeepGoing();
    void Summary();

    static std::wstring Key(const kuia::BookItem& it) { return it.title + L'\x1f' + it.author; }
    static bool Visible(const kuia::BookItem& it, const RECT& vp)
    {
        const LONG c = (it.itemRect.top + it.itemRect.bottom) / 2;
        return c >= vp.top && c <= vp.bottom;
    }
    static kuia::ClickTiming Timing(bool slow)
    {
        kuia::ClickTiming t;
        t.hoverMs        = slow ? HOVER_SLOW_MS         : HOVER_MS;
        t.afterReleaseMs = slow ? AFTER_RELEASE_SLOW_MS : AFTER_RELEASE_MS;
        return t;
    }

    HWND                    m_hDlg;
    RunConfig               m_cfg;
    kuia::Session           m_session;
    kcontent::ContentFolder m_content;
    bool                    m_verify    = false;   // content folder found
    bool                    m_announced = false;   // "waiting for Kindle" shown
    bool                    m_closed    = false;   // Kindle window went away

    std::unordered_map<std::wstring, Press>    m_presses;   // by ASIN
    std::unordered_set<std::wstring>           m_pending;   // pressed, not on disk, still in play
    std::unordered_set<std::wstring>           m_gaveUp;    // never press again
    std::unordered_map<std::wstring, int>      m_failures;  // transient press failures
    std::unordered_set<std::wstring>           m_counted;   // rows tallied as "already had"
    std::vector<std::wstring>                  m_missed;    // titles reported missing

    // Where the list is. m_scrollPos is the list-pixel offset of the viewport's
    // top edge, 0 where the run began. m_rowPos remembers each row seen, which
    // lets a later reading work out exactly where we are after a long jump.
    LONGLONG                                    m_scrollPos = 0;
    std::unordered_map<std::wstring, LONGLONG>  m_rowPos;

    bool       m_drained           = false;   // ran to the end and the queue emptied
    size_t     m_lastRoundSize     = 0;       // books the previous end-of-run round went back for
    int        m_pressesSinceRetry = 0;
    ULONGLONG  m_lastDiskTick      = 0;    // last time a pending book reached disk
};

void NewAppRun::Run()
{
    g_log.Line(L"=== Run started: new Kindle app (UI Automation) ===");
    g_log.Line(L"delay=" + std::to_wstring(m_cfg.delaySec) + L"s  stop-at-title="
               + (m_cfg.stopAtTitle ? (L"\"" + m_cfg.stopTitle + L"\"") : std::wstring(L"(off)")));

    if (Start())
    {
        PostMessage(m_hDlg, WM_APP_SET_STATE, (WPARAM)Running, 0);

        bool ok = MainPass();

        // Whatever Kindle has not fetched once its queue drains was dropped:
        // go back for it, let the queue drain again, and so on.
        for (int round = 1; ok && m_verify && round <= END_RETRY_ROUNDS; round++)
        {
            if (!DrainQueue()) { ok = false; break; }
            std::vector<std::wstring> missed = RetryCandidates(true);
            if (missed.empty()) break;
            if (round > 1 && missed.size() >= m_lastRoundSize)
            {
                LogUi(m_hDlg, L"The last retry round recovered nothing - not trying again.");
                break;
            }
            m_lastRoundSize = missed.size();
            ok = RetryMissed(std::move(missed), false);
        }
        if (ok && m_verify) m_drained = DrainQueue();
        Summary();
    }

    SetCurrentBook(m_hDlg, L"");
    g_log.Line(L"=== Run ended ===");
    PostMessage(m_hDlg, WM_APP_SET_STATE, (WPARAM)Stopped, 0);
}

bool NewAppRun::Start()
{
    std::wstring err;
    if (!m_session.Initialize(&err))
    {
        LogUi(m_hDlg, L"Cannot start: " + err);
        return false;
    }

    // A large library can take minutes to appear after Kindle starts.
    const ULONGLONG t0 = GetTickCount64();
    bool announced = false;
    for (;;)
    {
        bool listMissing = false;
        if (m_session.Attach(&err, &listMissing)) break;

        if (!listMissing || GetTickCount64() - t0 >= ATTACH_WAIT_MS)
        {
            LogUi(m_hDlg, L"Cannot start: " + err);
            return false;
        }
        if (!announced)
        {
            LogUi(m_hDlg, L"Waiting for the Kindle library to finish loading...");
            announced = true;
        }
        if (WaitInterruptible(2000)) return false;
    }
    LogUi(m_hDlg, L"Attached to the Kindle app.");

    m_verify = m_content.Locate(&err);
    if (m_verify)
        LogDetail(L"content folder: " + m_content.Path());
    else
        LogUi(m_hDlg, L"Warning: downloads cannot be verified (" + err + L"). Missed books "
                      L"will not be retried.");

    if (m_cfg.stopAtTitle)
        LogUi(m_hDlg, L"Will stop when it reaches: " + m_cfg.stopTitle);
    return true;
}

// Pause, stop, window gone, window not in front.
bool NewAppRun::KeepGoing()
{
    if (WaitInterruptible(0)) return false;
    if (!m_session.IsAlive())
    {
        if (!m_closed) LogUi(m_hDlg, L"The Kindle window closed - stopping.");
        m_closed = true;
        return false;
    }
    return WaitUntilKindleActive(m_hDlg, m_session, m_announced);
}

// ---- Reading the list -----------------------------------------------------

static bool SameLayout(const std::vector<kuia::BookItem>& a, const std::vector<kuia::BookItem>& b)
{
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); i++)
    {
        if (a[i].title != b[i].title || a[i].needsDownload != b[i].needsDownload
            || !EqualRect(&a[i].itemRect, &b[i].itemRect))
            return false;
    }
    return true;
}

// Read until two readings agree. Right after a scroll the app spends seconds
// realising new rows; presses sent during that time are dropped.
bool NewAppRun::WaitForStableList(std::vector<kuia::BookItem>* items)
{
    std::wstring err;
    std::vector<kuia::BookItem> a, b;
    if (!m_session.SnapshotItems(&a, &err)) return false;

    const ULONGLONG t0 = GetTickCount64();
    while (GetTickCount64() - t0 < SETTLE_MAX_MS)
    {
        if (WaitInterruptible(SETTLE_POLL_MS)) return false;
        if (!m_session.SnapshotItems(&b, &err)) return false;
        if (SameLayout(a, b))
        {
            LogDetail(L"list settled after " + std::to_wstring(GetTickCount64() - t0) + L"ms ("
                      + std::to_wstring(b.size()) + L" rows realised)");
            *items = std::move(b);
            return true;
        }
        a.swap(b);
    }
    LogDetail(L"list still changing after " + std::to_wstring(SETTLE_MAX_MS) + L"ms - carrying on");
    *items = std::move(a);
    return true;
}

bool NewAppRun::ReadScreen(std::vector<kuia::BookItem>* items, RECT* vp, bool settle)
{
    // A busy Kindle can fail a single read (a UIA call timing out); one bad
    // read must not end a run that has been going for a day.
    const int kAttempts = 4;
    std::wstring err;
    for (int attempt = 1; attempt <= kAttempts; attempt++)
    {
        const bool ok = settle ? WaitForStableList(items) : m_session.SnapshotItems(items, &err);
        if (StopRequested()) return false;
        if (ok && m_session.GetViewport(vp))
        {
            Anchor(*items, *vp);
            return true;
        }
        if (!m_session.IsAlive()) break;
        LogDetail(L"could not read the library list (attempt " + std::to_wstring(attempt)
                  + L" of " + std::to_wstring(kAttempts) + L") " + err);
        if (WaitInterruptible(1500u * (DWORD)attempt)) return false;
    }
    LogUi(m_hDlg, L"Could not read the library list - is Kindle still showing your Library? " + err);
    return false;
}

// Work out m_scrollPos from rows seen before (exact, however far we jumped),
// then remember every visible row's position.
void NewAppRun::Anchor(const std::vector<kuia::BookItem>& items, const RECT& vp)
{
    std::vector<LONGLONG> est;
    for (const kuia::BookItem& it : items)
    {
        if (!Visible(it, vp)) continue;
        auto f = m_rowPos.find(Key(it));
        if (f != m_rowPos.end()) est.push_back(f->second - (it.itemRect.top - vp.top));
    }

    const bool anchored = !est.empty();
    if (anchored)
    {
        // The median shrugs off a duplicate title or a recycled row.
        std::nth_element(est.begin(), est.begin() + est.size() / 2, est.end());
        m_scrollPos = est[est.size() / 2];
    }

    for (const kuia::BookItem& it : items)
    {
        if (!Visible(it, vp)) continue;
        const LONGLONG p = m_scrollPos + (it.itemRect.top - vp.top);
        if (anchored) m_rowPos[Key(it)] = p;
        else          m_rowPos.emplace(Key(it), p);
    }
}

// ---- Counters --------------------------------------------------------------

void NewAppRun::CountAlreadyHad(const kuia::BookItem& item)
{
    if (!m_counted.insert(Key(item)).second) return;
    std::lock_guard<std::mutex> lock(g_progressMutex);
    g_alreadyHad++;
}

void NewAppRun::GiveUp(const std::wstring& asin, const std::wstring& title, const std::wstring& why)
{
    m_gaveUp.insert(asin);
    if (m_pending.erase(asin))
    {
        std::lock_guard<std::mutex> lock(g_progressMutex);
        g_pending--;
    }
    {
        std::lock_guard<std::mutex> lock(g_progressMutex);
        g_skipped++;
    }
    m_missed.push_back(title);
    LogUi(m_hDlg, L"Skipped '" + title + L"' - " + why);
}

// Move books that have reached the disk from "queued" to "downloaded". Only
// touches the disk, never Kindle, so it is cheap to call often.
void NewAppRun::SweepPending()
{
    if (!m_verify || m_pending.empty()) return;

    size_t done = 0;
    for (auto it = m_pending.begin(); it != m_pending.end(); )
    {
        if (m_content.Has(*it))
        {
            m_presses[*it].onDisk = true;
            it = m_pending.erase(it);
            done++;
        }
        else ++it;
    }

    if (done)
    {
        m_lastDiskTick = GetTickCount64();
        {
            std::lock_guard<std::mutex> lock(g_progressMutex);
            g_confirmed += (int)done;
            g_pending   -= (int)done;
        }
        LogDetail(std::to_wstring(done) + L" book(s) reached disk; "
                  + std::to_wstring(m_pending.size()) + L" still queued");
        PostMessage(m_hDlg, WM_APP_PROGRESS, 0, 0);
    }
}

// ---- The main pass ---------------------------------------------------------

bool NewAppRun::MainPass()
{
    int  noScrollStreak  = 0;
    int  pressesOnScreen = 0;
    bool settle   = true;   // this screen must settle before its first press
    bool settleNow = false; // ...so this reading waits for it
    int  screen   = 0;

    for (;;)
    {
        if (!KeepGoing()) return false;

        std::vector<kuia::BookItem> items;
        RECT vp{};
        if (!ReadScreen(&items, &vp, settleNow)) return false;

        // Plan the whole screen from this one reading. Each press re-resolves
        // its own button by ASIN and hit-tests it, so a stale rectangle is
        // never clicked; re-reading ~150 rows before every press was the most
        // expensive thing the old loop did to an already overloaded Kindle.
        std::vector<const kuia::BookItem*> work;
        bool reachedStop = false;
        std::wstring stopTitle;
        int  deferred    = 0;

        for (const kuia::BookItem& item : items)
        {
            if (!Visible(item, vp)) continue;

            if (m_cfg.stopAtTitle && kuia::MatchesStopTitle(item, m_cfg.stopTitle))
            {
                reachedStop = true;
                stopTitle   = item.title;
                break;
            }

            if (!item.needsDownload) { CountAlreadyHad(item); continue; }
            if (item.asin.empty() || m_presses.count(item.asin) || m_gaveUp.count(item.asin))
                continue;

            // Half-visible rows wait for the next screen, which overlaps this
            // one by a couple of rows. Not a failure.
            if (!kuia::FullyInside(vp, item.downloadRect)) { deferred++; continue; }

            // Being fetched right now ("Cancel download"), or already fetched
            // but the row has not caught up. Pressing would cancel it.
            if (item.downloading) continue;
            if (m_verify && m_content.Has(item.asin)) { CountAlreadyHad(item); continue; }

            work.push_back(&item);
        }

        // Most screens of a big, part-downloaded library have nothing to press.
        // Only a screen that does is worth waiting on to settle.
        if (settle && !settleNow && !work.empty()) { settleNow = true; continue; }
        settle = settleNow = false;

        bool reread = false;
        for (const kuia::BookItem* item : work)
        {
            if (!KeepGoing()) return false;

            const Outcome o = PressFromScreen(*item, vp, pressesOnScreen < SLOW_CLICKS_PER_SCREEN);
            if (o == Outcome::Abort) return false;
            if (o == Outcome::Reread) { reread = true; break; }
            if (o != Outcome::Pressed) continue;

            pressesOnScreen++;
            if (++m_pressesSinceRetry >= RETRY_EVERY_PRESSES)
            {
                m_pressesSinceRetry = 0;
                std::vector<std::wstring> missed = RetryCandidates(false);
                if (!missed.empty())
                {
                    if (!RetryMissed(std::move(missed), true)) return false;
                    // We have been elsewhere: read the screen afresh.
                    settle = true;
                    pressesOnScreen = 0;
                    reread = true;
                    break;
                }
            }
        }

        SweepPending();
        if (reread) continue;
        if (reachedStop)
        {
            LogUi(m_hDlg, L"Reached the stop title: " + stopTitle);
            LogUi(m_hDlg, L"Stopping without downloading it.");
            return true;
        }

        // Nothing left to press on this screen - move down.
        screen++;
        LogDetail(L"screen " + std::to_wstring(screen) + L" done at " + std::to_wstring(m_scrollPos)
                  + L"px: " + std::to_wstring(items.size()) + L" rows realised, viewport "
                  + RectText(vp)
                  + (deferred ? (L", " + std::to_wstring(deferred) + L" row(s) wait for the next screen")
                              : std::wstring()));

        // Reuse this screen's reading as the scroll's "before" only if no
        // press happened since; otherwise let it take a fresh one.
        kuia::ScrollInfo si;
        const kuia::ScrollResult sr = m_session.Scroll(true, &si, work.empty() ? &items : nullptr);
        LogDetail(ScrollText(si, sr));

        if (sr == kuia::ScrollResult::Moved)
        {
            // Provisional; the next reading anchors it exactly.
            m_scrollPos += si.movedPx > 0 ? si.movedPx : si.targetPx;
            noScrollStreak  = 0;
            pressesOnScreen = 0;
            settle          = true;
            continue;
        }

        // A single unmoved scroll means nothing - the list is often just busy.
        noScrollStreak++;
        LogDetail(L"list did not advance (" + std::to_wstring(noScrollStreak) + L" of "
                  + std::to_wstring(END_OF_LIBRARY_TRIES) + L" before assuming end of library)");
        if (noScrollStreak >= END_OF_LIBRARY_TRIES)
        {
            LogUi(m_hDlg, L"Reached the end of the library.");
            return true;
        }
        if (WaitInterruptible(SCROLL_RETRY_WAIT_MS)) return false;
    }
}

NewAppRun::Outcome NewAppRun::PressFromScreen(const kuia::BookItem& item, const RECT& vp, bool slow)
{
    const std::wstring& asin  = item.asin;
    const std::wstring& title = item.title;

    SetCurrentBook(m_hDlg, title);

    kuia::ClickInfo ci;
    const kuia::ClickResult r = m_session.ClickDownload(asin, Timing(slow), &ci);

    LogDetail(L"click " + asin + L" \"" + title + L"\" button=" + RectText(ci.buttonRect)
              + L" point=(" + std::to_wstring(ci.point.x) + L"," + std::to_wstring(ci.point.y)
              + L") hit=\"" + ci.hitTestId + L"\"" + (slow ? L" slow" : L"")
              + L" -> " + kuia::ClickResultText(r));

    switch (r)
    {
    case kuia::ClickResult::Ok:
    {
        Press& p   = m_presses[asin];
        p.title    = title;
        p.pos      = m_scrollPos + (item.itemRect.top - vp.top);
        p.lastTick = GetTickCount64();
        p.presses  = 1;
        m_pending.insert(asin);
        m_failures.erase(asin);
        {
            std::lock_guard<std::mutex> lock(g_progressMutex);
            g_started++;
            g_pending++;
        }
        LogUi(m_hDlg, L"Requested: " + title);
        PostMessage(m_hDlg, WM_APP_PROGRESS, 0, 0);

        // The configured delay between a press and the next one.
        if (WaitInterruptible((DWORD)m_cfg.delaySec * 1000u)) return Outcome::Abort;
        return Outcome::Pressed;
    }

    case kuia::ClickResult::NotForeground:
        return Outcome::Reread;                 // KeepGoing() waits for Kindle

    case kuia::ClickResult::Downloading:
        return Outcome::Next;                   // Kindle has it; never press it again

    case kuia::ClickResult::Gone:
        if (m_verify && m_content.Has(asin)) { CountAlreadyHad(item); return Outcome::Next; }
        [[fallthrough]];   // the row moved under us
    default:
    {
        // Transient: the row moved, or something covered it. Back off a little
        // each time, and cap the retries so a stuck book cannot spin forever.
        const int n = ++m_failures[asin];
        if (n > CLICK_RETRY_LIMIT)
        {
            GiveUp(asin, title, kuia::ClickResultText(r));
            return Outcome::Next;
        }
        LogDetail(L"will retry \"" + title + L"\" (attempt " + std::to_wstring(n)
                  + L" of " + std::to_wstring(CLICK_RETRY_LIMIT) + L")");
        if (WaitInterruptible(300u * (DWORD)n)) return Outcome::Abort;
        return Outcome::Reread;
    }
    }
}

// ---- Going back for dropped presses ---------------------------------------

// Books pressed but not on disk that Kindle has passed by. Mid-run that needs
// proof - books pressed after it already on disk (Kindle's queue is FIFO) -
// because a second press on a book still in the queue would cancel it. At the
// end of the run the queue has drained, so everything still missing qualifies.
std::vector<std::wstring> NewAppRun::RetryCandidates(bool endOfRun)
{
    SweepPending();

    std::vector<ULONGLONG> onDiskTicks;   // press times of books now on disk
    if (!endOfRun)
    {
        onDiskTicks.reserve(m_presses.size());
        for (const auto& kv : m_presses)
            if (kv.second.onDisk) onDiskTicks.push_back(kv.second.lastTick);
        std::sort(onDiskTicks.begin(), onDiskTicks.end());
    }

    const ULONGLONG now = GetTickCount64();
    std::vector<std::wstring> out;
    for (const std::wstring& asin : m_pending)
    {
        const Press& p = m_presses[asin];
        if (p.presses >= MAX_PRESSES_PER_BOOK) continue;
        if (!endOfRun)
        {
            if (p.notFound > 0) continue;   // already looked for once and not found
            if (now - p.lastTick < MISS_MIN_AGE_MS) continue;
            const size_t later = onDiskTicks.end()
                               - std::upper_bound(onDiskTicks.begin(), onDiskTicks.end(), p.lastTick);
            if (later < MISS_LATER_ON_DISK) continue;
        }
        out.push_back(asin);
    }
    return out;
}

// Scroll until the list shows `pos` (viewport top) or, given an ASIN, until
// that book's Download button is wholly on screen. Long distances go in one
// jump; where we landed is read off rows seen before (Anchor), so the error
// does not accumulate however far we go.
NewAppRun::Nav NewAppRun::NavigateTo(LONGLONG pos, const std::wstring* asin)
{
    for (int step = 0; step < NAV_MAX_STEPS; step++)
    {
        if (!KeepGoing()) return Nav::Abort;

        std::vector<kuia::BookItem> items;
        RECT vp{};
        if (!ReadScreen(&items, &vp, step > 0)) return StopRequested() ? Nav::Abort : Nav::NotFound;
        const LONG vpH = vp.bottom - vp.top;

        LONGLONG delta;
        RECT btn{};
        if (asin && m_session.GetDownloadButtonRect(*asin, &btn))
        {
            if (kuia::FullyInside(vp, btn)) return Nav::Found;
            delta = (btn.top + btn.bottom) / 2 - (vp.top + vp.bottom) / 2;
        }
        else if (asin)
        {
            delta = pos - (m_scrollPos + vpH / 2);
            // Its row should be on screen right now, and it shows no Download
            // button: downloaded, downloading, or not where we left it.
            if (delta > -vpH / 2 && delta < vpH / 2) return Nav::NotFound;
        }
        else
        {
            delta = pos - m_scrollPos;
            if (delta > -vpH / 4 && delta < vpH / 4) return Nav::Found;
        }

        // Never ask for less than one notch, or a button sitting a few pixels
        // off the edge would never move.
        const LONGLONG notch = (LONGLONG)(m_session.PxPerNotch() + 0.5);
        if (delta > -notch && delta < notch) delta = delta < 0 ? -notch : notch;
        if (delta >  2000000000LL) delta =  2000000000LL;
        if (delta < -2000000000LL) delta = -2000000000LL;

        const int sent = m_session.ScrollBy((LONG)delta);
        if (sent == 0) return Nav::NotFound;
        m_scrollPos += (LONGLONG)(sent * m_session.PxPerNotch());   // provisional; Anchor corrects
    }
    return Nav::NotFound;
}

bool NewAppRun::RetryMissed(std::vector<std::wstring> asins, bool resumeAfter)
{
    LogUi(m_hDlg, L"Going back for " + std::to_wstring(asins.size())
                  + L" book(s) Kindle has not downloaded...");

    const LONGLONG resumePos = m_scrollPos;

    // Nearest first: we are normally below them, so work upwards.
    std::sort(asins.begin(), asins.end(),
              [this](const std::wstring& a, const std::wstring& b)
              { return m_presses[a].pos > m_presses[b].pos; });

    for (const std::wstring& asin : asins)
    {
        if (StopRequested()) return false;

        SweepPending();
        if (!m_pending.count(asin)) continue;          // reached disk meanwhile

        Press& p = m_presses[asin];
        SetCurrentBook(m_hDlg, p.title + L" (retry)");

        const Nav nav = NavigateTo(p.pos, &asin);
        if (nav == Nav::Abort) return false;
        if (nav == Nav::NotFound)
        {
            // No Download button where its row should be. That may simply mean
            // Kindle is fetching it now, so it stays queued: it is only called
            // missed if it never reaches disk. No more trips for it mid-run.
            LogDetail(L"retry: could not find \"" + p.title + L"\" with a Download button near "
                      + std::to_wstring(p.pos) + L"px");
            p.notFound++;
            continue;
        }

        kuia::ClickInfo ci;
        const kuia::ClickResult r = m_session.ClickDownload(asin, Timing(true), &ci);
        LogDetail(L"retry click " + asin + L" \"" + p.title + L"\" button=" + RectText(ci.buttonRect)
                  + L" hit=\"" + ci.hitTestId + L"\" -> " + kuia::ClickResultText(r));

        if (r == kuia::ClickResult::Ok)
        {
            p.presses++;
            p.lastTick = GetTickCount64();
            LogUi(m_hDlg, L"Requested again: " + p.title);
            if (WaitInterruptible((DWORD)m_cfg.delaySec * 1000u)) return false;
        }
    }

    if (resumeAfter)
    {
        SetCurrentBook(m_hDlg, L"(returning to where it left off)");
        if (NavigateTo(resumePos, nullptr) == Nav::Abort) return false;
        LogDetail(L"resumed at " + std::to_wstring(m_scrollPos) + L"px (left at "
                  + std::to_wstring(resumePos) + L"px)");
    }
    return true;
}

// Wait until every pressed book is on disk, or Kindle has gone QUEUE_IDLE_MS
// without finishing one. Returns false on stop.
bool NewAppRun::DrainQueue()
{
    SweepPending();
    if (m_pending.empty()) return true;

    LogUi(m_hDlg, L"Waiting for Kindle to finish downloading " + std::to_wstring(m_pending.size())
                  + L" book(s)...");
    SetCurrentBook(m_hDlg, L"(waiting for Kindle's download queue)");

    const ULONGLONG start = GetTickCount64();
    for (;;)
    {
        if (WaitInterruptible(QUEUE_POLL_MS)) return false;
        if (!m_session.IsAlive())
        {
            LogUi(m_hDlg, L"The Kindle window closed - stopping.");
            m_closed = true;
            return false;
        }
        SweepPending();
        if (m_pending.empty()) return true;

        const ULONGLONG now  = GetTickCount64();
        const ULONGLONG last = (std::max)(start, m_lastDiskTick);
        if (now - last >= QUEUE_IDLE_MS)
        {
            LogDetail(L"queue idle for " + std::to_wstring(QUEUE_IDLE_MS / 1000) + L"s with "
                      + std::to_wstring(m_pending.size()) + L" book(s) not on disk");
            return true;
        }
    }
}

void NewAppRun::Summary()
{
    SweepPending();

    int confirmed, started, alreadyHad;
    {
        std::lock_guard<std::mutex> lock(g_progressMutex);
        confirmed  = g_confirmed;
        started    = g_started;
        alreadyHad = g_alreadyHad;
    }

    if (!m_verify)
    {
        LogUi(m_hDlg, L"Finished. " + std::to_wstring(started) + L" book(s) requested "
                      L"(not verified on disk).");
        return;
    }

    // Stopped early: books still pending may yet arrive - Kindle keeps going.
    // Ran to the end: the queue has drained, so what is pending was dropped.
    const bool early = !m_drained;
    std::vector<std::wstring> notOnDisk;
    for (const std::wstring& asin : m_pending) notOnDisk.push_back(m_presses[asin].title);
    std::sort(notOnDisk.begin(), notOnDisk.end());

    if (!early && !notOnDisk.empty())
    {
        {
            std::lock_guard<std::mutex> lock(g_progressMutex);
            g_skipped += (int)notOnDisk.size();
            g_pending -= (int)notOnDisk.size();
        }
        m_missed.insert(m_missed.end(), notOnDisk.begin(), notOnDisk.end());
        m_pending.clear();
        notOnDisk.clear();
    }

    LogUi(m_hDlg, L"Finished. " + std::to_wstring(confirmed) + L" downloaded (on disk), "
                  + std::to_wstring(notOnDisk.size()) + L" still queued in Kindle, "
                  + std::to_wstring(m_missed.size()) + L" missed, "
                  + std::to_wstring(alreadyHad) + L" already downloaded.");

    if (!notOnDisk.empty())
    {
        LogUi(m_hDlg, L"Kindle may still be fetching " + std::to_wstring(notOnDisk.size())
                      + L" book(s); any it drops keep their Download button for the next run.");
        for (const std::wstring& t : notOnDisk) g_log.Line(L"    not on disk yet: " + t);
    }

    if (!m_missed.empty())
    {
        LogUi(m_hDlg, L"Missed (still show a Download button - run again to pick them up):");
        const size_t shown = (std::min)(m_missed.size(), (size_t)50);
        for (size_t i = 0; i < shown; i++) LogUi(m_hDlg, L"    " + m_missed[i]);
        if (shown < m_missed.size())
            LogUi(m_hDlg, L"    ... and " + std::to_wstring(m_missed.size() - shown)
                          + L" more - see the log file.");
        for (size_t i = shown; i < m_missed.size(); i++) g_log.Line(L"    missed: " + m_missed[i]);
    }
}

static void WorkerProcNewApp(HWND hDlg, RunConfig cfg)
{
    NewAppRun run(hDlg, cfg);
    run.Run();
}

// ===========================================================================
// Engine 2 - classic Kindle for PC, driven by keystrokes
// ===========================================================================

// Polls until a window other than hDlg becomes the foreground for
// KINDLE_STABLE_POLLS consecutive checks.
// Returns true if stop was requested, false once a non-dialog foreground is up.
static bool WaitForKindle(HWND hDlg)
{
    int stable = 0;
    while (!StopRequested())
    {
        HWND fg = GetForegroundWindow();
        if (fg && fg != hDlg)
        {
            if (++stable >= KINDLE_STABLE_POLLS) return false;  // detected
        }
        else
        {
            stable = 0;
        }
        Sleep(200);
    }
    return true;  // stopped
}

static void WorkerProcClassic(HWND hDlg, RunConfig cfg)
{
    g_log.Line(L"=== Run started: classic Kindle for PC (keystrokes) ===");
    g_log.Line(L"delay=" + std::to_wstring(cfg.delaySec) + L"s");

    LogUi(hDlg, L"Click the Kindle for PC window and select a book in the list.");

    if (WaitForKindle(hDlg))
    {
        g_log.Line(L"=== Run ended (stopped before starting) ===");
        PostMessage(hDlg, WM_APP_SET_STATE, (WPARAM)Stopped, 0);
        return;
    }

    LogUi(hDlg, L"Kindle window active - starting.");
    PostMessage(hDlg, WM_APP_SET_STATE, (WPARAM)Running, 0);

    for (int i = 0; i < MAX_BOOKS; i++)
    {
        // Honour pause / stop before each iteration.
        if (WaitInterruptible(0)) break;

        SendKey(VK_RETURN);                                     // trigger download

        if (WaitInterruptible((DWORD)cfg.delaySec * 1000u)) break;

        SendKey(VK_UP);                                         // move to next book

        {
            std::lock_guard<std::mutex> lock(g_progressMutex);
            g_started++;
        }
        PostMessage(hDlg, WM_APP_PROGRESS, 0, 0);

        if (WaitInterruptible(100u)) break;                      // brief debounce
    }

    g_log.Line(L"=== Run ended ===");
    PostMessage(hDlg, WM_APP_SET_STATE, (WPARAM)Stopped, 0);
}

// ---------------------------------------------------------------------------
// Run control helpers
// ---------------------------------------------------------------------------
static void StartRun(HWND hDlg, const RunConfig& cfg)
{
    ResetProgress();
    g_classicRun = !cfg.useNewApp;
    ResetEvent(g_hStopEvent);   // not signalled
    SetEvent(g_hPauseEvent);    // signalled = running
    g_workerThread = std::thread(cfg.useNewApp ? WorkerProcNewApp : WorkerProcClassic,
                                 hDlg, cfg);
}

static void RequestStop()
{
    SetEvent(g_hStopEvent);
    SetEvent(g_hPauseEvent);  // unblock any pause wait
}

static bool IsPaused()
{
    return WaitForSingleObject(g_hPauseEvent, 0) == WAIT_TIMEOUT;
}

static void SetPaused(bool paused)
{
    if (paused) ResetEvent(g_hPauseEvent);
    else        SetEvent(g_hPauseEvent);
}

static void JoinWorker()
{
    if (g_workerThread.joinable()) g_workerThread.join();
}

// Free any log messages the worker posted but the dialog never processed.
static void DrainPendingLogs(HWND hDlg)
{
    MSG msg;
    while (PeekMessage(&msg, hDlg, WM_APP_LOG, WM_APP_LOG, PM_REMOVE))
        delete reinterpret_cast<std::wstring*>(msg.lParam);
}

// ---------------------------------------------------------------------------
// UI helpers  (always called on the UI thread)
// ---------------------------------------------------------------------------
static void AddLogLine(HWND hDlg, const std::wstring& text)
{
    HWND hList = GetDlgItem(hDlg, IDC_LOG);
    if (!hList) return;

    int count = (int)SendMessage(hList, LB_GETCOUNT, 0, 0);
    while (count >= MAX_LOG_LINES)
    {
        SendMessage(hList, LB_DELETESTRING, 0, 0);
        count--;
    }
    int index = (int)SendMessage(hList, LB_ADDSTRING, 0, (LPARAM)text.c_str());
    if (index >= 0) SendMessage(hList, LB_SETTOPINDEX, index, 0);
}

static void RefreshProgress(HWND hDlg)
{
    int confirmed, started, pending, alreadyHad, skipped;
    bool classic;
    std::wstring current;
    {
        std::lock_guard<std::mutex> lock(g_progressMutex);
        confirmed  = g_confirmed;
        started    = g_started;
        pending    = g_pending;
        alreadyHad = g_alreadyHad;
        skipped    = g_skipped;
        current    = g_currentBook;
        classic    = g_classicRun;
    }

    // Classic mode cannot see what happened, so it only counts keystrokes.
    std::wstring counts = classic
        ? L"Books sent to Kindle: " + std::to_wstring(started)
        : L"Downloaded: " + std::to_wstring(confirmed)
          + L"    Queued: " + std::to_wstring(pending)
          + L"    Already had: " + std::to_wstring(alreadyHad)
          + L"    Missed: " + std::to_wstring(skipped);
    SetDlgItemText(hDlg, IDC_COUNTS_LABEL, counts.c_str());

    std::wstring cur = current.empty() ? std::wstring(L"") : (L"Current: " + current);
    SetDlgItemText(hDlg, IDC_CURRENT_LABEL, cur.c_str());
}

static void UpdateUiState(HWND hDlg, AppState state)
{
    g_state = state;

    const wchar_t* status;
    switch (state)
    {
    case WaitingForKindle: status = L"Status: Waiting for Kindle…"; break;
    case Running:          status = L"Status: Running";                  break;
    case Paused:           status = L"Status: Paused";                   break;
    case Stopped:          status = L"Status: Stopped";                  break;
    default:               status = L"Status: Idle";                     break;
    }
    SetDlgItemText(hDlg, IDC_STATUS_LABEL, status);

    const bool canSelect = (state == Idle || state == Stopped);
    const bool isActive  = (state == Running || state == Paused);
    const bool canStop   = (isActive || state == WaitingForKindle);

    EnableWindow(GetDlgItem(hDlg, IDC_SELECT),           canSelect ? TRUE : FALSE);
    EnableWindow(GetDlgItem(hDlg, IDC_PAUSE),            canStop   ? TRUE : FALSE);
    EnableWindow(GetDlgItem(hDlg, IDC_STOP),             canStop   ? TRUE : FALSE);
    EnableWindow(GetDlgItem(hDlg, IDC_DELAY_EDIT),       canSelect ? TRUE : FALSE);
    EnableWindow(GetDlgItem(hDlg, IDC_DELAY_SPIN),       canSelect ? TRUE : FALSE);
    EnableWindow(GetDlgItem(hDlg, IDC_MODE_NEW),         canSelect ? TRUE : FALSE);
    EnableWindow(GetDlgItem(hDlg, IDC_MODE_CLASSIC),     canSelect ? TRUE : FALSE);

    // Stopping at a title is a new-app feature; keep it off in classic mode
    // even when a run ends and the rest of the controls come back.
    const bool stopTitleOn = IsDlgButtonChecked(hDlg, IDC_STOP_TITLE_CHECK) == BST_CHECKED;
    const bool newMode     = IsDlgButtonChecked(hDlg, IDC_MODE_NEW) == BST_CHECKED;
    EnableWindow(GetDlgItem(hDlg, IDC_STOP_TITLE_CHECK), (canSelect && newMode) ? TRUE : FALSE);
    EnableWindow(GetDlgItem(hDlg, IDC_STOP_TITLE_EDIT),
                 (canSelect && stopTitleOn && newMode) ? TRUE : FALSE);

    SetDlgItemText(hDlg, IDC_PAUSE, state == Paused ? L"Resume" : L"&Pause");
}

// Stopping at a title needs the real titles, which only the new engine reads.
static void SyncStopTitleAvailability(HWND hDlg)
{
    const bool newMode = IsDlgButtonChecked(hDlg, IDC_MODE_NEW) == BST_CHECKED;
    EnableWindow(GetDlgItem(hDlg, IDC_STOP_TITLE_CHECK), newMode ? TRUE : FALSE);

    const bool stopTitleOn = IsDlgButtonChecked(hDlg, IDC_STOP_TITLE_CHECK) == BST_CHECKED;
    EnableWindow(GetDlgItem(hDlg, IDC_STOP_TITLE_EDIT),
                 (newMode && stopTitleOn) ? TRUE : FALSE);
}

static std::wstring GetDlgText(HWND hDlg, int id)
{
    HWND h = GetDlgItem(hDlg, id);
    if (!h) return std::wstring();
    int len = GetWindowTextLength(h);
    if (len <= 0) return std::wstring();

    std::wstring s((size_t)len, L'\0');
    GetWindowText(h, &s[0], len + 1);
    return s;
}

// Stop any run and close. The worker may be inside a UI Automation call to a
// busy Kindle for a few seconds; hide first so the app does not look hung.
static void ExitApp(HWND hDlg)
{
    ShowWindow(hDlg, SW_HIDE);
    RequestStop();
    JoinWorker();
    DrainPendingLogs(hDlg);
    g_log.Close();
    EndDialog(hDlg, 0);
}

// ---------------------------------------------------------------------------
// Dialog procedure
// ---------------------------------------------------------------------------
INT_PTR CALLBACK MainDlgProc(HWND hDlg, UINT message, WPARAM wParam, LPARAM lParam)
{
    switch (message)
    {
    case WM_INITDIALOG:
        g_hDlg = hDlg;
        {
            HWND hSpin = GetDlgItem(hDlg, IDC_DELAY_SPIN);
            HWND hEdit = GetDlgItem(hDlg, IDC_DELAY_EDIT);
            SendMessage(hSpin, UDM_SETBUDDY,   (WPARAM)hEdit, 0);
            SendMessage(hSpin, UDM_SETRANGE32, (WPARAM)1,     (LPARAM)60);
            SendMessage(hSpin, UDM_SETPOS32,   0,             (LPARAM)3);
        }
        CheckRadioButton(hDlg, IDC_MODE_NEW, IDC_MODE_CLASSIC, IDC_MODE_NEW);
        SyncStopTitleAvailability(hDlg);
        UpdateUiState(hDlg, Idle);
        RefreshProgress(hDlg);
        AddLogLine(hDlg, L"Ready. Open the Kindle app at your Library, then press Start.");
        return TRUE;

    case WM_APP_SET_STATE:
    {
        AppState newState = (AppState)wParam;
        if (newState == Stopped) JoinWorker();
        // The worker reports Running/Waiting without knowing the user has
        // paused in the meantime; keep showing Paused until they resume.
        else if (IsPaused()) newState = Paused;
        UpdateUiState(hDlg, newState);
        RefreshProgress(hDlg);
        return TRUE;
    }

    case WM_APP_LOG:
    {
        std::wstring* text = reinterpret_cast<std::wstring*>(lParam);
        if (text)
        {
            AddLogLine(hDlg, *text);
            delete text;
        }
        return TRUE;
    }

    case WM_APP_PROGRESS:
        RefreshProgress(hDlg);
        return TRUE;

    case WM_COMMAND:
        switch (LOWORD(wParam))
        {
        case IDC_MODE_NEW:
        case IDC_MODE_CLASSIC:
        case IDC_STOP_TITLE_CHECK:
            SyncStopTitleAvailability(hDlg);
            return TRUE;

        case IDC_SELECT:
        {
            RunConfig cfg;
            cfg.useNewApp = IsDlgButtonChecked(hDlg, IDC_MODE_NEW) == BST_CHECKED;

            BOOL ok = FALSE;
            int delay = (int)GetDlgItemInt(hDlg, IDC_DELAY_EDIT, &ok, FALSE);
            if (!ok || delay < 1) delay = 3;
            if (delay > 60)       delay = 60;
            cfg.delaySec = delay;

            cfg.stopAtTitle = cfg.useNewApp
                           && IsDlgButtonChecked(hDlg, IDC_STOP_TITLE_CHECK) == BST_CHECKED;
            if (cfg.stopAtTitle)
            {
                cfg.stopTitle = GetDlgText(hDlg, IDC_STOP_TITLE_EDIT);
                if (cfg.stopTitle.empty())
                {
                    AddLogLine(hDlg, L"Enter the title to stop at, or clear the check box.");
                    SetFocus(GetDlgItem(hDlg, IDC_STOP_TITLE_EDIT));
                    return TRUE;
                }
            }

            SendMessage(GetDlgItem(hDlg, IDC_LOG), LB_RESETCONTENT, 0, 0);

            std::wstring logPath;
            if (g_log.Open(&logPath)) AddLogLine(hDlg, L"Log file: " + logPath);
            else                      AddLogLine(hDlg, L"(Could not create a log file.)");

            UpdateUiState(hDlg, WaitingForKindle);
            RefreshProgress(hDlg);
            StartRun(hDlg, cfg);
            return TRUE;
        }

        case IDC_PAUSE:
            if (g_state != Running && g_state != Paused && g_state != WaitingForKindle)
                return TRUE;
            if (g_state == Paused)
            {
                SetPaused(false);
                g_log.Line(L"-- resumed --");
                UpdateUiState(hDlg, Running);
            }
            else
            {
                SetPaused(true);
                g_log.Line(L"-- paused --");
                UpdateUiState(hDlg, Paused);
            }
            return TRUE;

        case IDC_STOP:
            g_log.Line(L"-- stop requested --");
            RequestStop();
            // Worker will PostMessage(WM_APP_SET_STATE, Stopped) when done.
            return TRUE;

        case IDC_EXIT_BTN:
        case IDCANCEL:
            ExitApp(hDlg);
            return TRUE;
        }
        return FALSE;

    case WM_CLOSE:
        ExitApp(hDlg);
        return TRUE;
    }
    return FALSE;
}

// ---------------------------------------------------------------------------
// F9 keyboard hook (low-level, runs on its own thread)
// ---------------------------------------------------------------------------
LRESULT CALLBACK KeyboardProc(int nCode, WPARAM wParam, LPARAM lParam)
{
    if (nCode == HC_ACTION && wParam == WM_KEYDOWN)
    {
        if (reinterpret_cast<KBDLLHOOKSTRUCT*>(lParam)->vkCode == VK_F9
            && WaitForSingleObject(g_hStopEvent, 0) == WAIT_TIMEOUT)
        {
            g_log.Line(L"-- stop requested (F9) --");
            RequestStop();
        }
    }
    return CallNextHookEx(NULL, nCode, wParam, lParam);
}

static void HookThreadProc()
{
    g_hookThreadId.store(GetCurrentThreadId());

    // Prime the message queue before signalling ready.
    MSG dummy;
    PeekMessage(&dummy, NULL, 0, 0, PM_NOREMOVE);
    SetEvent(g_hookReadyEvent);

    HHOOK hook = SetWindowsHookEx(WH_KEYBOARD_LL, KeyboardProc, NULL, 0);

    MSG msg;
    while (GetMessage(&msg, NULL, 0, 0))
    {
        TranslateMessage(&msg);
        DispatchMessage(&msg);
    }

    if (hook) UnhookWindowsHookEx(hook);
}
