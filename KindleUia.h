// KindleUia.h
// UI Automation driver for the new Kindle app from the Microsoft Store
// (AMZNKindle.AmazonKindleReadingApp - React Native for Windows on WinUI 3).
//
// The app publishes its whole library to UI Automation, so we can read exact
// book titles and press a specific book's Download button instead of firing
// blind keystrokes at the window the way the classic Kindle for PC driver does.

#pragma once

#include <windows.h>
#include <string>
#include <vector>

struct IUIAutomation;
struct IUIAutomationElement;
struct IUIAutomationCondition;
struct IUIAutomationCacheRequest;

namespace kuia {

// One row of the library list.
struct BookItem
{
    std::wstring title;         // clean title, e.g. "Storm Prey (The Prey Series Book 20)"
    std::wstring author;        // as shown, e.g. "Sandford, John"
    std::wstring fullName;      // "<title> by <author>" (+ ", New" once downloaded)
    std::wstring asin;          // taken from download-button-<ASIN>; empty when downloaded
    bool         needsDownload = false;
    bool         downloading   = false;   // its button reads "Cancel download": Kindle is fetching it
    RECT         downloadRect{};  // screen coords of the Download button
    RECT         itemRect{};      // screen coords of the whole row
};

// Why a click could not be attempted. Distinguishing these lets the caller
// decide between "retry", "skip this book" and "abort the run".
enum class ClickResult
{
    Ok,             // the press was delivered
    NotForeground,  // the Kindle window is not the active window
    Occluded,       // something else is on top of the button
    OffScreen,      // the row is outside the scroll viewport (retry after scrolling)
    Gone,           // the button vanished before we could press it
    Downloading,    // the button reads "Cancel download" - pressing would cancel it
    Failed          // SendInput or UIA failed
};

const wchar_t* ClickResultText(ClickResult r);

// Outcome of asking the list to move down a page.
enum class ScrollResult
{
    Moved,      // the list advanced
    NotMoved,   // the list did not budge (may just be busy - retry before believing it)
    Failed      // the scroll could not be attempted at all
};

// What one scroll actually did, for the run log.
struct ScrollInfo
{
    LONG   movedPx    = 0;
    LONG   targetPx   = 0;
    int    notchesSent = 0;
    double pxPerNotch = 0.0;
    bool   usedPattern = false;   // true if we fell back to the scroll pattern
    LONG   rowHeight  = 0;
    LONG   viewHeight = 0;
};

// How patiently to press a button. React Native ignores a press that arrives
// before it has processed pointer-enter, and right after a scroll its UI thread
// is busy rendering the newly realised rows for several seconds - so the first
// clicks on a new screen get a much longer hover than the rest.
struct ClickTiming
{
    DWORD hoverMs        = 250;   // pointer resting on the button before the press
    DWORD afterReleaseMs = 80;    // pointer kept there after the release
};

// Everything we learned while trying to press one Download button. Written to
// the run log so a failure can be diagnosed after the fact.
struct ClickInfo
{
    RECT         buttonRect{};
    POINT        point{};
    std::wstring hitTestId;     // what UIA says was actually under the cursor
    bool         wasForeground = false;
    bool         insideViewport = false;
};

// Owns the COM apartment work for one thread. Create, use and destroy this on
// a single thread (the automation worker) - COM interface pointers here are
// not marshalled between threads.
class Session
{
public:
    Session();
    ~Session();

    Session(const Session&)            = delete;
    Session& operator=(const Session&) = delete;

    // Initialise COM + UI Automation. Returns false and fills `err` on failure.
    bool Initialize(std::wstring* err);

    // Locate the running Kindle window and its library list. `listMissing` is
    // set when the window was found but its library list was not (yet) - a
    // large library can take minutes to appear, so the caller may retry.
    bool Attach(std::wstring* err, bool* listMissing = nullptr);

    // True while the attached window still exists.
    bool IsAlive() const;

    HWND Window() const { return m_hwnd; }

    // Un-minimise and activate the Kindle window. Clicking only works when the
    // target is the foreground window, so the worker calls this before a press.
    bool EnsureForeground();

    // True when the Kindle window is currently the foreground window.
    bool IsForeground() const;

    // Read every library row currently realised in the UIA tree, in visual
    // order. The list is virtualised, so this is a window of ~90 rows around
    // the current scroll position, not the whole library.
    bool SnapshotItems(std::vector<BookItem>* out, std::wstring* err);

    // The scroll viewport in screen coords. Only rows inside it can be clicked.
    bool GetViewport(RECT* out) const;

    // Where this book's Download button is right now, in screen coords. False
    // when the book shows no Download button *or* its row is not realised (the
    // list unloads rows a few screens away) - so on its own this proves
    // nothing about whether the book downloaded.
    bool GetDownloadButtonRect(const std::wstring& asin, RECT* out) const;

    // Press one book's Download button. Re-resolves the button by ASIN and
    // hit-tests the point immediately beforehand, so a moved, scrolled-away or
    // covered button is reported rather than clicked blindly.
    ClickResult ClickDownload(const std::wstring& asin, const ClickTiming& timing,
                              ClickInfo* info);

    // Move the library by a bit less than one screenful, so consecutive passes
    // overlap by a couple of rows and no row is ever stepped over while it is
    // only half on screen. `down` = towards the end of the library.
    //
    // Uses the mouse wheel, which moves a small measured amount per notch, and
    // re-calibrates itself from what actually happened. The scroll pattern is
    // only a fallback: it moves exactly one viewport, leaving no overlap.
    //
    // `before`, if given, must be a fresh SnapshotItems() result; it saves one
    // read of the list, which matters on a huge library.
    ScrollResult Scroll(bool down, ScrollInfo* info,
                        const std::vector<BookItem>* before = nullptr);
    ScrollResult ScrollDown(ScrollInfo* info) { return Scroll(true,  info); }

    // Move the list by roughly `px` pixels (positive = down) with the mouse
    // wheel, in bursts, without measuring. For long jumps; the caller finds out
    // where it landed from the rows it can see. Returns the notches sent.
    int ScrollBy(LONG px);

    // Measured pixels per wheel notch (refined by every measured scroll).
    double PxPerNotch() const { return m_pxPerNotch; }

private:
    IUIAutomationElement* FindByAutomationId(IUIAutomationElement* root,
                                             const wchar_t* id,
                                             int scope) const;

    // The library list element (AddRef'd; caller releases). Cached, because
    // finding it means searching the whole window, and it is needed several
    // times per click; re-found only when the cached element has gone stale.
    IUIAutomationElement* FlatList() const;

    // A book's Download button, searched for inside the list only.
    IUIAutomationElement* FindDownloadButton(const std::wstring& asin) const;

    // Spin the mouse wheel over the middle of the list. Positive = down.
    bool WheelScroll(int notches);

    // Row pitch and viewport height, both in pixels, from a snapshot.
    bool ListMetrics(const std::vector<BookItem>& items, LONG* rowHeight, LONG* viewHeight) const;

    // How far the list moved between two snapshots, matching rows by name.
    // Returns false when no common row could be found (we moved a long way).
    bool MeasureShift(const std::vector<BookItem>& before,
                      const std::vector<BookItem>& after,
                      LONG* movedPx) const;

    bool                       m_comInit  = false;
    IUIAutomation*             m_ua       = nullptr;
    IUIAutomationElement*      m_root     = nullptr;   // the Kindle window element
    IUIAutomationCondition*    m_itemCond = nullptr;   // AutomationId == library-item-container
    IUIAutomationCacheRequest* m_cache    = nullptr;
    mutable IUIAutomationElement* m_flat  = nullptr;   // cached library list, see FlatList()
    HWND                       m_hwnd     = nullptr;

    // Measured mouse-wheel step. Seeded with what this app does at 100% DPI and
    // corrected from observation, so a different wheel setting self-corrects.
    double                     m_pxPerNotch = 48.0;
};

// True when `inner` lies wholly inside `outer`, at least `margin` px from every
// edge. A Download button that is only partly inside the viewport is clipped and
// cannot be pressed, so this is the one test used everywhere for "clickable".
bool FullyInside(const RECT& outer, const RECT& inner, LONG margin = 4);

// Normalise a string for tolerant title comparison: lowercase, collapse runs of
// whitespace, drop surrounding space.
std::wstring NormalizeTitle(const std::wstring& s);

// True when `item` is the book the user asked us to stop at.
//
// The user types something like "The Unwritten Book: An Investigation by
// Samantha Hunt", but the app renders the author surname-first ("Hunt,
// Samantha"), so a whole-string compare would never match. We therefore match
// on the title, splitting the user's text at " by " when it looks like a
// "<title> by <author>" phrase.
bool MatchesStopTitle(const BookItem& item, const std::wstring& stopText);

} // namespace kuia
