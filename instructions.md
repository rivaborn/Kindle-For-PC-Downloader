# Kindle Downloader — Instructions

Automates bulk downloading of your Kindle library.

The app supports both Kindle desktop apps, chosen with the radio buttons at the top:

| Mode                                 | Use it for                                                      |
| ------------------------------------ | ---------------------------------------------------------------- |
| **New Kindle app (Microsoft Store)** | The current Kindle app from the Microsoft Store *(default)*      |
| **Classic Kindle for PC**            | The older desktop app (Kindle for PC 1.x)                        |

---

## New Kindle app (Microsoft Store)

This mode reads your library directly, so it knows the real title of every book and presses each
book's own **Download** button. There is no guessing and no blind keystrokes.

### Prerequisites

- The Kindle app is running and showing your **Library** (not a book, not the store).
- **List view** is recommended.
- Sort by **Title** or **Author**, not Recent. Under the Recent sort the library re-orders itself
  as books finish downloading, which shuffles rows between passes and stops the app from finding
  its way back to books Kindle dropped (see *Dropped presses* below).

### Quick start

1. Launch **Kindle Downloader**. It opens on the control dialog.
2. Leave the mode on **New Kindle app (Microsoft Store)**.
3. Set the **Delay** (1–60 seconds, default 3) — the pause after pressing one book's Download
   button before pressing the next. Kindle queues downloads, so this does not need to cover the
   download itself.
4. Optionally tick **Stop when this title is reached** and type a title (see below).
5. Click **Start**.

The app brings the Kindle window to the front and begins. For each book on screen it presses
Download, waits the delay, and moves on; when it runs out of visible rows it scrolls down a page
and continues until the library ends, you press Stop, or it reaches your stop title.

The on-screen log shows each title as it goes, and the counters mean:

| Counter         | Meaning                                                                              |
| --------------- | ------------------------------------------------------------------------------------ |
| **Downloaded**  | Verified: the book is in Kindle's content folder on disk.                             |
| **Queued**      | Pressed, not on disk yet. Kindle fetches queued books a minute or two later.          |
| **Already had** | Rows that were already downloaded before this run.                                    |
| **Missed**      | Still not on disk after being pressed up to six times, or could not be pressed.       |

"Queued" is normal: Kindle takes a median of ~80 seconds to fetch a book after it is pressed.

### Dropped presses

The Kindle app sometimes ignores a press — especially just after the list scrolls, while it is
still drawing the new rows — and gives no sign of it. The downloader therefore:

- waits for each new screen to stop changing before its first press, and presses the first few
  books on a screen more slowly;
- checks Kindle's content folder (`%LOCALAPPDATA%\Packages\AMZNKindle.AmazonKindleReadingApp_*\LocalState\Classic\Content`)
  rather than believing a press worked;
- every 40 presses, goes back to books Kindle has provably skipped — Kindle downloads strictly in
  the order books were pressed, so a book still missing after later ones arrived was dropped —
  presses them again, and returns to where it was;
- at the end, waits for Kindle's queue to empty, goes back for anything still missing (up to five rounds, until a round gains nothing),
  and lists any book it could not get by title, on screen and in the log.

A book whose button reads **Cancel download** is being fetched and is never pressed (that would
cancel it). A book that stays missing through every round — on 2026-12-13, 5 of 99 never started
however often they were pressed — usually needs a look in Kindle by hand.

If you stop a run early, books still queued are reported as such; Kindle keeps fetching them. Any
it drops keep their Download button, so the next run picks them up.

### The log file

Every run writes a detailed log to:

```
%LOCALAPPDATA%\KindleDownloader\logs\run-<date>-<time>.log
```

The full path is shown as the first line of the on-screen log when a run starts. It records every
title, the exact button coordinates, what was actually under the cursor when each press was made,
every scroll with the distance moved, and the reason for anything skipped. It is flushed after every
line, so it survives even if the app is killed mid-run. This is the thing to look at if a run does
not do what you expect — and the right thing to attach to a bug report.

### Stopping at a particular book

Tick the check box and enter a title, for example:

```
The Unwritten Book: An Investigation by Samantha Hunt
```

Matching ignores case and extra spaces. You can type just the title, or the whole
"title by author" phrase — the app lists authors surname-first ("Hunt, Samantha"), so it compares
the title part separately rather than demanding an exact match. A distinctive fragment
(`The Unwritten Book`) works just as well.

When the run reaches that book it **stops without downloading it** — the title marks where to stop,
not the last book to fetch.

### While it runs

The Kindle window has to stay in front, because the only way to press a button in the new app is a
real mouse click. If you switch to another application the run does not click blindly — it pauses
itself, logs *"Waiting for the Kindle window to become active…"*, and picks up again when Kindle is
back in front. Every press is also hit-tested first, so a covered or moved button is skipped and
reported rather than clicked.

Your mouse pointer is put back where you left it after each press.

---

## Classic Kindle for PC

The original behaviour, unchanged.

### Prerequisites

- **Kindle for PC** open in **List View**
- Sorted by **Recent**, so downloading a book moves it to the top and shifts the list down
- Scrolled to the **bottom** of the library

### Quick start

1. Select **Classic Kindle for PC (keystrokes)**.
2. Set the **Delay**.
3. Click **Start** — the status becomes "Waiting for Kindle…".
4. Click the Kindle for PC window and select a book (single-click to highlight; do not open it).
5. Automation begins: **Enter → wait Delay → Up Arrow → repeat**, up to 800 books per run.

Stopping at a title is not available in this mode — the classic app does not expose its titles, so
the check box is greyed out.

---

## Controls

| Control                            | What it does                                                                       |
| ---------------------------------- | ----------------------------------------------------------------------------------- |
| **Kindle app**                     | Chooses the automation engine. Locked while a run is active.                        |
| **Delay (seconds)**                | Pause between starting one download and moving on. 1–60, default 3.                 |
| **Stop when this title is reached**| New-app mode only. Stops the run when it reaches the named book.                    |
| **Start**                          | Begins a run (enabled when Idle or Stopped).                                        |
| **Pause / Resume**                 | Freezes the run without losing your place; press again to continue.                 |
| **Stop**                           | Ends the run at the next safe point. You can then start a fresh run.                |
| **Exit**                           | Stops any run and closes the app.                                                   |
| **F9** (global hotkey)             | Same as Stop — works even when the Kindle window has focus.                         |

## Status labels

| Status                | Meaning                                                            |
| --------------------- | ------------------------------------------------------------------ |
| **Idle**              | Just launched; no run started.                                      |
| **Waiting for Kindle…**| Waiting for the Kindle window to come to the front.                |
| **Running**           | Actively downloading.                                               |
| **Paused**            | Frozen; nothing is being sent.                                      |
| **Stopped**           | Run ended (Stop, F9, stop title reached, or end of library).        |

---

## Troubleshooting

**"Cannot start: The Kindle app is not running."**
Start the Kindle app first. The downloader looks for a window belonging to `Kindle.exe`.

**"Cannot start: The library list was not found."**
The Kindle app is showing something other than your Library — a book, or the store. Go back to the
Library and press Start again.

**Rows skipped as "the Download button is covered by another window"**
Something really is overlapping the Kindle window (a notification, another app). Each book is
retried a few times first, so a brief popup will not cost you a book. Move the obstruction and let
the run continue.

**It says "Reached the end of the library" far too early**
It should not — the run only concludes this after five consecutive scrolls that move nothing, with a
pause between each. If you still see it on a large library, check the `scroll:` lines in the log
file: they record how far each scroll moved and whether the wheel or the scroll pattern was used.

**The run keeps saying it is waiting for Kindle**
Another application keeps taking focus. This is the safety guard working as intended — nothing is
clicked while Kindle is not in front. Leave Kindle in the foreground for the duration of the run.

**A book takes longer to download than the delay allows**
Downloads continue in the background, so this is usually harmless — the app starts the next one
without waiting for the previous to finish. If your connection is struggling, raise the Delay.

**Some books never download**
A small number of titles cannot be downloaded through the desktop app at all. Download those from
the Amazon website directly.

**Classic mode: race conditions (list jumps, or a book opens)**
Kindle for PC sometimes re-sorts at the same moment a keystroke arrives. Press Stop (or F9), scroll
back to the bottom, select a book, and start again. This class of problem is why the new-app mode
presses named buttons instead of sending keystrokes.
