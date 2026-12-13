# Kindle Downloader — Architecture

## Overview

Kindle Downloader is a plain Win32 C++ desktop application that automates bulk downloading of a
Kindle library. It has no main window: it launches directly as a modal dialog, runs its automation
on a dedicated worker thread, and uses Win32 events for thread synchronisation.

It ships **two automation engines**, selected by the radio buttons at the top of the dialog:

| Engine                                | Target                                               | How it works                                                                                                                        |
| ------------------------------------- | ---------------------------------------------------- | ----------------------------------------------------------------------------------------------------------------------------------- |
| **New Kindle app (Microsoft Store)**  | `AMZNKindle.AmazonKindleReadingApp` (`Kindle.exe`)   | Reads the library through UI Automation and presses each book's own **Download** button. Knows every title, so it can stop at one.   |
| **Classic Kindle for PC**             | The old desktop app                                  | The original behaviour — send `Enter` to download the selected book, `Up` to move to the one above, relying on a Recent-sorted list. |

The new engine is the default and is the reason for most of what follows. The classic engine is
unchanged from earlier versions and is kept for people still running the old desktop app.

---

## Why the new app needs a different approach

The Store Kindle app is **React Native for Windows hosted in WinUI 3**, not a classic Win32 list.
Blind `Enter`/`Up` keystrokes are unreliable against it, and they can never satisfy "stop when you
reach book X" because the program never learns what it is looking at.

UI Automation solves both problems, because the app publishes its whole library:

| UIA node                       | What it gives us                                                                 |
| ------------------------------ | -------------------------------------------------------------------------------- |
| `library-items-flatlist`       | The scroll viewport. Supports `ScrollPattern`.                                    |
| `library-item-container`       | One per book. `Name` is `"<Title> by <Author>"` (plus `", New"` once downloaded). |
| two `Text` children            | The clean title, then the author.                                                 |
| `download-button-<ASIN>`       | **Present only while the book still needs downloading.**                          |
| `library-more-menu-<ASIN>`     | Always present; used to identify the row.                                         |

So "does this book need downloading?" is simply "does a `download-button-…` exist?", and the button
disappears when the download **completes** — a free progress signal.

### Ten quirks that shape the code

These were all measured against app version 1.0.23620.0 and are the reason several pieces of
`KindleUia.cpp` look more defensive than they otherwise would. Numbers 5–9 were each found only by
reading a run log after the app looked like it was working.

1. **There is no programmatic press.** The Download buttons expose no `InvokePattern`, and
   `LegacyIAccessible::DoDefaultAction()` returns `S_OK` while doing nothing at all — React Native
   publishes the accessibility shell but never wires it to its touch handler. A synthesized mouse
   click is the only thing that works.
2. **The click needs a hover first.** Move the pointer, let React Native process pointer-enter, and
   only then press. Pressing 30–40 ms after the move is silently ignored. How long is enough depends
   on how busy the app is — see 8.
3. **`VerticalScrollPercent` is always 0.** List movement therefore has to be detected from the
   content, by matching a named row between two snapshots and comparing where it sits.
4. **Only on-screen rows can be clicked.** The list keeps ~90–170 rows realised in the UIA tree but
   only ~8 are visible; off-screen rows have real-looking coordinates that would click the wrong
   thing.
5. **`ElementFromPoint` must be retried, not believed first time.** While the list is re-rendering —
   right after a download completes, or after a scroll — it returns *nothing at all* for a point
   that is perfectly clickable half a second later. Taking that first answer at face value silently
   failed 16 of 41 clicks. It is polled 12 × 100 ms, and only a *different, non-empty* AutomationId
   counts as genuine occlusion.
6. **Row pitch is the smallest gap between neighbours, not `items[1] - items[0]`.** The list parks a
   few recycled rows far above the rest, so the first gap can read 1683 px when the true pitch is
   153 px. Getting this wrong turned a deliberately-short scroll into 1.5 screens that stepped over
   books entirely.
7. **`ScrollAmount_LargeIncrement` moves exactly one viewport** (measured: 1198 px against a 1202 px
   viewport). Zero overlap means a half-visible bottom row lands half-visible at the top and is
   never pressed. The wheel moves a much smaller, measurable step and is used instead.
8. **A press can be dropped without any sign.** Right after a scroll the app spends seconds
   rendering newly realised rows, and presses that arrive meanwhile are ignored even though the
   hit-test passed and `SendInput` succeeded. Run of 2026-12-13: 278 presses, 98 dropped; 82% of
   first presses after a scroll, 62% of second, 39% of third, ~2% from the sixth on. Hence: wait
   for the list to settle (two readings 400 ms apart agree) before the first press on a screen,
   give the first three presses a 700 ms hover, and keep the pointer on the button for 250 ms
   after the release.
9. **A vanished Download button proves nothing.** The list unloads rows a couple of screens away,
   so every button "disappears" soon after we scroll past it, downloaded or not. The same run
   reported 240 downloads when 180 had happened. The only reliable signal is Kindle's content
   folder (`KindleContent.h`): `...\LocalState\Classic\Content\<ASIN>_EBOK` appears once the
   book is fetched — a median of 82 s after the press (worst seen 317 s), because Kindle queues.
10. **A download in progress looks like a Download button.** It keeps the id `download-button-<ASIN>`
    but its Name becomes **"Cancel download"** (and an `overlay-progress-bar` appears in the row).
    Pressing it cancels the download, so `ClickDownload` reads the Name first and returns
    `ClickResult::Downloading` instead of pressing. Kindle fetches one book at a time; an accepted
    press can take from ~2 s to ~2 min to start even when little is queued.

---

## Source Files

| File                    | Purpose                                                                        |
| ----------------------- | ------------------------------------------------------------------------------ |
| `Kindle Downloader.cpp` | Entry point, dialog proc, both worker threads, UI helpers                       |
| `KindleUia.h/.cpp`      | UI Automation driver for the new Store app (`kuia::Session`, title matching)    |
| `KindleContent.h/.cpp`  | Finds Kindle's content folder; "is this ASIN on disk?" (`kcontent`)             |
| `Kindle Downloader.rc`  | Dialog layout, icons, string table (UTF-16LE, no BOM)                          |
| `resource.h`            | Numeric IDs for dialog and controls                                            |
| `framework.h`           | Include stub; `windows.h` and standard C headers                                |
| `Kindle Downloader.h`   | Includes `resource.h`; included by the main `.cpp`                              |
| `targetver.h`           | Sets the Windows SDK version via `SDKDDKVer.h`                                  |
| `build.bat`             | Command-line build; links `ole32`, `oleaut32`, `uiautomationcore`               |

---

## State Machine

Unchanged in shape from the previous version; `WaitingForKindle` is now also re-entered mid-run
whenever the Kindle window loses focus.

```
Idle ──[Start clicked]──► WaitingForKindle
                                │
                    [Kindle window is foreground]
                                │
                                ▼
                 ┌──────────── Running ◄────────────────┐
                 │              │                        │
          [Pause clicked]  [Stop / F9]            [Resume clicked]
                 │              │                        │
                 ▼              ▼                        │
               Paused ──────► Stopped              (from Paused)
                 └───────────────────────────────────────┘

From Stopped or Idle:  Start can be clicked to begin a new run.
```

| State              | Description                                                                  |
| ------------------ | ---------------------------------------------------------------------------- |
| `Idle`             | Initial state; no run has been started yet                                    |
| `WaitingForKindle` | Waiting for the Kindle window to become the foreground window                 |
| `Running`          | Worker thread is actively downloading                                         |
| `Paused`           | Worker thread is blocked; nothing is sent                                     |
| `Stopped`          | Run has ended (naturally, by Stop/F9, or on reaching the stop title)          |

---

## Thread Model

```
Main thread (UI)                Worker thread                    Hook thread
────────────────                ─────────────                    ───────────
DialogBox()                     WorkerProcNewApp()  or           SetWindowsHookEx(WH_KEYBOARD_LL)
  MainDlgProc                   WorkerProcClassic()              GetMessage loop
    Start  -> StartRun            own COM apartment                F9 -> RequestStop()
    Pause  -> SetPaused           kuia::Session
    Stop   -> RequestStop         PostMessage -> UI
    Exit   -> RequestStop
              JoinWorker
```

Synchronisation is by two manual-reset events. They are created once in `wWinMain` and live until
the app exits — the F9 hook thread may signal them at any moment, so they are reset between runs
rather than closed and recreated:

| Handle          | Meaning                                                              |
| --------------- | -------------------------------------------------------------------- |
| `g_hStopEvent`  | Signalled = stop as soon as possible                                  |
| `g_hPauseEvent` | Signalled = running; reset = paused (worker blocks, timer frozen)     |

`WaitInterruptible(ms)` is the single chokepoint: it honours pause by blocking, honours stop by
returning `true`, and is used for every delay in both engines so no wait is ever uninterruptible.

The worker never touches controls directly. It posts messages instead:

| Message            | Payload                             | Handled by                    |
| ------------------ | ----------------------------------- | ----------------------------- |
| `WM_APP_SET_STATE` | `WPARAM` = new `AppState`           | `UpdateUiState`               |
| `WM_APP_LOG`       | `LPARAM` = `new std::wstring*`      | `AddLogLine` (then `delete`)  |
| `WM_APP_PROGRESS`  | none; counters live behind a mutex  | `RefreshProgress`             |

`DrainPendingLogs` frees any log strings still queued when the dialog closes.

## Run log

A run against a 30,000 book library takes hours, so the list box on the dialog is only the headline.
Every run also opens a file:

```
%LOCALAPPDATA%\KindleDownloader\logs\run-<date>-<time>.log
```

`LogUi` writes to both; `LogDetail` writes only to the file. The file carries the things needed to
diagnose a run after it has finished: per-book button rectangles, the click point, **what UIA
actually reported was under the cursor**, and for every scroll the distance moved, the target, the
notch count and the calibrated pixels-per-notch; how long each screen took to settle; every retry
trip; and at the end every title not on disk. It is UTF-8 with a BOM. Each line is handed to the OS
with `WriteFile` as it is written, so a killed run still leaves a complete tail (it is not forced to
disk line by line — that only slowed a 36,000-book run down).

Both real bugs in the traversal logic — the row-pitch outlier and the premature hit-test — were
invisible on screen and obvious in this file, which is the argument for keeping it verbose.

---

## New-app worker loop (`NewAppRun`)

Built for a 36,000-book library, where a run lasts more than a day and every UI Automation call is
a cross-process call into an app that is already busy — and a busier app drops more presses. So the
list is read **once per screen** (about 0.5 s for ~94 realised rows), each press re-resolves and
hit-tests its own button, and nothing polls Kindle while waiting: verification goes to the disk.

```
Initialize COM + UI Automation (8 s cap on any one UIA call, so Stop/Exit never hang)
Attach       -> find a Microsoft.UI.Windowing.Window owned by Kindle.exe and its library list,
                waiting up to 5 min for a big library to load
Locate       -> Kindle's content folder (without it: run unverified, no retries)

main pass, one screen at a time:
    honour pause / stop; wait until Kindle is foreground   (never click otherwise)
    read the realised rows + viewport; anchor our position (below)
    plan the screen, top to bottom:
        matches the stop title           -> stop after the rows above it
        no Download button               -> count once as already downloaded
        pressed before / given up        -> pass over (a second press cancels a transfer)
        button not wholly on screen      -> defer to the next screen, which overlaps
        already in the content folder    -> already downloaded (pressing would cancel it)
        otherwise                        -> press it
    if the screen has anything to press and was just scrolled to: wait for it to settle first
    press each planned book (first 3 on a screen with the patient timing), then the Delay
    every 40 presses: go back for dropped presses (below), then return
    scroll down by viewport - 2 rows; 5 unmoved scrolls in a row = end of library

end of run, up to five rounds, stopping once a round recovers nothing:
    wait for Kindle's download queue to drain (no new book on disk for 90 s)
    go back for every pressed book still not on disk
finally: wait for the queue again; report what is on disk, still queued, and missed (by title)
```

**Positions.** Every visible row is given a position in list pixels (0 = where the run started) and
remembered by title + author. After any scroll — however long — the rows on screen that were seen
before give our exact position (the median of their estimates). That makes it possible to jump
straight back to a book thousands of rows up instead of walking there screen by screen: a long
mouse-wheel jump (`ScrollBy`, in 20-notch bursts), re-anchor, correct, and centre the button.
Positions assume a stable sort — sort the library by Title or Author, not Recent.

**When a book is pressed again.** A press that Kindle has accepted but not yet fetched must not be
repeated: a second press cancels it. Kindle fetches its queue **strictly in press order** (run of
2026-12-13: every arrival in press order), so a book still missing once books pressed *after* it are
on disk was dropped, not queued. Mid-run, a book is pressed again when it is at least a minute old
and two later-pressed books are on disk. At the end, the queue is drained first, so anything still
missing qualifies. A book is pressed at most six times.

Kindle's `book_asset.db` (next to the content folders) is no faster a signal: a book gets a row
only when its download *starts*, not when the press is accepted.

**How often presses are dropped.** On 2026-12-13, with the settle wait and slow first presses, 44
of the first 83 presses were still dropped — in runs of 7–15 consecutive presses that line up with
the bursts in which Kindle writes finished books to disk, not with scrolls. Retrying is therefore
the real fix; the settle wait only removes the post-scroll share. If its row turns up with no Download button, it is
left alone (Kindle may be fetching it) and only reported as missed if it never reaches disk.

**Counters.** *Downloaded* = in the content folder. *Queued* = pressed, not on disk yet. *Already
had* = no Download button, or already on disk. *Missed* = given up after repeated click failures,
or still not on disk after the retries and the final drain. A run stopped early reports its queued
books as still queued, not missed — Kindle keeps fetching them.

Two safety properties are worth calling out, because they are what stop this from clicking wildly
around the desktop:

- **Re-resolve, then hit-test.** `ClickDownload` looks the button up again by ASIN, checks it is
  inside the viewport, moves the pointer, and calls `ElementFromPoint` to confirm that the button is
  genuinely the topmost thing under the cursor. Anything else — a moved row, another window on top,
  a dialog that stole focus — is reported as a typed `ClickResult` instead of being clicked. A
  transient failure is retried (with a growing pause) up to three times before the book is skipped.
- **Never press a book Kindle may be fetching.** See above.

The pointer is returned to where the user left it after every press and every scroll.

---

## Stopping at a title

`kuia::MatchesStopTitle` compares case-insensitively and with runs of whitespace collapsed.

The app lists authors surname-first ("Hunt, Samantha") while people naturally type them
forename-first, so a whole-string comparison of *"The Unwritten Book: An Investigation by Samantha
Hunt"* would never match. The matcher therefore tries, in order:

1. the text as a substring of the clean title,
2. the text as a substring of `"<title> by <author>"`,
3. if the text contains `" by "`, just the part before it against the title.

When a row matches, the run stops **without downloading that book** — it is a boundary, not the last
item to fetch.

---

## Function Reference

### `Kindle Downloader.cpp`

| Function                          | Role                                                                       |
| --------------------------------- | -------------------------------------------------------------------------- |
| `wWinMain`                        | Sets per-monitor DPI awareness, starts the hook thread, shows the dialog    |
| `MainDlgProc`                     | Dialog messages, button commands, worker-posted updates                     |
| `UpdateUiState(hDlg, state)`      | Status text and which controls are enabled for a state                      |
| `SyncStopTitleAvailability(hDlg)` | Stop-at-title only applies to the new engine; greys it out otherwise        |
| `StartRun(hDlg, cfg)`             | Resets counters and the events, launches the right worker                   |
| `RequestStop` / `SetPaused`       | Signal the events                                                           |
| `JoinWorker`                      | Joins the worker thread                                                     |
| `ExitApp(hDlg)`                   | Hides the dialog, stops and joins the worker, closes                        |
| `WaitInterruptible(ms)`           | The one pausable, stoppable delay used everywhere                           |
| `WaitUntilKindleActive(...)`      | Blocks until Kindle is foreground, narrating the wait once                  |
| `WorkerProcNewApp(hDlg, cfg)`     | Runs a `NewAppRun` — the UI Automation loop described above                 |
| `NewAppRun::MainPass`             | The screen-by-screen pass                                                   |
| `NewAppRun::RetryMissed`          | Jumps back to dropped presses, presses them again, returns                  |
| `NewAppRun::NavigateTo`           | Jump to a list position or a book's button, re-anchoring as it goes         |
| `NewAppRun::DrainQueue`           | Waits for Kindle's download queue to empty or go idle                       |
| `WorkerProcClassic(hDlg, cfg)`    | The original `Enter` / `Up` keystroke loop                                  |
| `SendKey(vk)`                     | One synthetic key press (classic engine)                                    |
| `KeyboardProc` / `HookThreadProc` | Global F9 hotkey, routed to the same `RequestStop` as the button            |

### `KindleUia.h/.cpp` — `kuia::Session`

| Member                    | Role                                                                          |
| ------------------------- | ----------------------------------------------------------------------------- |
| `Initialize(err)`         | COM apartment, `IUIAutomation`, and the cached-property request                |
| `Attach(err, &missing)`   | Finds the Kindle window (class **and** owning process) and its library list    |
| `EnsureForeground()`      | Un-minimises and activates Kindle, then verifies it really is foreground       |
| `SnapshotItems(out, err)` | One cached bulk read of every realised row — title, author, ASIN, rectangles   |
| `GetViewport(out)`        | The scroll viewport, clipped to the window                                     |
| `GetDownloadButtonRect`   | Where a book's button is now; false if absent *or* its row is not realised      |
| `ClickDownload(asin,t,&i)`| Re-resolve, bounds-check, hover (`ClickTiming`), hit-test, press; `ClickResult` |
| `Scroll(down, &info)`     | ± viewport − 2 rows via the wheel, self-calibrating; reports what moved         |
| `ScrollBy(px)`            | Long unmeasured wheel jump in bursts; the caller re-anchors from what it sees   |

A `Session` owns per-thread COM state and must be created, used and destroyed on the worker thread.
It caches the library-list element (re-found only when it goes stale) and searches for buttons
inside the list rather than the whole window.

`SnapshotItems` uses `FindAllBuildCache` with a subtree cache request, so a whole page of rows costs
one cross-process call rather than several hundred property fetches — this matters a great deal on
a 35,000-book library.

---

## Resource Layout (`IDD_MAINDLG`)

300 × 215 dialog units.

| Row    | Controls                                                                     |
| ------ | ---------------------------------------------------------------------------- |
| y=4    | "Kindle app" group box: `IDC_MODE_NEW`, `IDC_MODE_CLASSIC`                    |
| y=44   | "Delay (seconds)": `IDC_DELAY_EDIT` + `IDC_DELAY_SPIN` (range 1–60, default 3)|
| y=62   | `IDC_STOP_TITLE_CHECK` and `IDC_STOP_TITLE_EDIT`                              |
| y=95   | `IDC_STATUS_LABEL`, `IDC_COUNTS_LABEL`, `IDC_CURRENT_LABEL`                   |
| y=130  | `IDC_LOG` list box (activity log, capped at 500 lines)                        |
| y=194  | `IDC_SELECT` (Start), `IDC_PAUSE`, `IDC_STOP`, `IDC_EXIT_BTN`                 |

The `.rc` is UTF-16LE with **no BOM**; keep it that way when editing.

---

## Building

```
build.bat            :: release
build.bat debug      :: debug
```

Output lands in `build\release\KindleDownloader.exe`. The UI Automation engine adds `ole32.lib`,
`oleaut32.lib` and `uiautomationcore.lib` to the link line. `build.bat` no longer kills running
copies by image name (it would kill a deployed copy mid-run); if the build's own exe is running it
stops and says so. The Visual Studio project builds the same sources (C++17).

Per-monitor-v2 DPI awareness is set at startup and is **not optional** — UI Automation reports
physical pixels, so without it every rectangle is scaled and every click misses.
