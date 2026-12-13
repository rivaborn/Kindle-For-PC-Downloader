# Handoff — books silently missed by the new-app (UI Automation) engine

Written 2026-12-13 on Predator_Helios, to continue on **Alien-3070-TI** (192.168.1.40), where
the failing run happened and where the Kindle app can actually be driven (UI Automation cannot
see the Kindle window from an SSH session, so testing has to happen at that desktop).

Section 5 has the current status; the code changes described there are on branch
`fix/uia-verify-on-disk`.

---

## 1. The problem

On the run of 2026-12-13 08:57–09:40 (log
`%LOCALAPPDATA%\KindleDownloader\logs\run-20261213-085744.log`, delay 3 s, stop-at-title
"Annihilation") the app reported:

```
Finished. 240 downloaded, 38 still finishing, 0 skipped.
```

That was wrong. Ground truth, from the Kindle app's own content folder
`%LOCALAPPDATA%\Packages\AMZNKindle.AmazonKindleReadingApp_m1sc522ngdk36\LocalState\Classic\Content\<ASIN>_EBOK`:

| Measure                                    | Count |
|--------------------------------------------|-------|
| Download buttons clicked (all `-> ok`)     | 278   |
| Clicked books that exist on disk           | 180   |
| Clicked books **not** on disk              | 98    |
| Books on disk that were not clicked        | 0     |

The folder count stayed at 180 from 09:41:59 onwards (checked again at 09:48), so the 98 are
not just queued — those clicks were dropped by Kindle.

## 2. The pattern: clicks soon after a scroll are dropped

Every click passed the hit-test (`hit="download-button-<ASIN>"`) and the mouse down/up was sent,
yet the miss rate depends almost entirely on how soon after a scroll the click came:

| Click # after a scroll | Missed / clicked |
|------------------------|------------------|
| 1                      | 41 / 50 (82%)    |
| 2                      | 30 / 48 (62%)    |
| 3                      | 18 / 46 (39%)    |
| 4                      | 5 / 40           |
| 5                      | 3 / 39           |
| 6+                     | 1 / 55           |

The 3rd click of the whole run (shortly after attaching, no scroll yet) was also missed.

**Most likely cause:** after a scroll, React Native spends several seconds rendering the newly
realised rows (the realised-row count grows from ~94 to ~180 over the run). While its UI/JS
thread is busy, our 150 ms hover (`kHoverSettleMs`, `KindleUia.cpp:37`) is not enough for it to
process pointer-enter before the press arrives, so the press is ignored — the same
hover-before-press quirk recorded in project memory (`kindle_store_app_uia`). Supporting
evidence: Kindle.exe used ~6,445 s of CPU in ~1 h (≈1.8 cores the whole time).

This is a hypothesis, not yet proven. Test it first (section 5).

## 3. Why the app said "0 skipped"

`WaitForDownloadToClear` and `SweepPending` (`Kindle Downloader.cpp:378`, `:396`) count a book as
downloaded when `HasDownloadButton(asin)` returns false. But the list unloads (recycles) rows
that are off screen, and `HasDownloadButton` only finds buttons on rows that are still realised. So
once the list has scrolled a couple of screens away, every pending book's button "disappears",
and it gets counted as downloaded whether or not anything happened.

Arithmetic check: 240 "confirmed" + 38 pending = 278, yet only 180 are on disk, so at least 60
of the dropped clicks were counted as successes.

## 4. Other facts learned

- **Kindle queues downloads.** A book's `Content\<ASIN>_EBOK` folder appears a median of
  **82 s** after the click (p90 152 s, max 317 s, min 2 s). So the folder appearing is a
  reliable *finished/accepted* signal, but not a quick "the click registered" signal.
- Scrolling was healthy all run: 48 wheel scrolls of exactly 1008 px (target ~995), one
  scroll-pattern fallback at the end. Scrolling is not the cause of the misses.
- Two clicks returned `the row is not fully on screen yet`, which is benign; they were retried.
- The earlier run `run-20261104-081418.log` (165 clicks, stop at "The Wizards and the Warriors")
  can't be checked against disk: every content folder was created on 2026-12-13, so the
  library had been reset or reinstalled since.
- Copies of both logs plus the analysis files (`clicked.txt`, `ondisk.txt`, `missing.txt`,
  `marked.txt`, `kcontent.csv`) are on Predator_Helios in `build\alien-logs\` (untracked).
  On the Alien the originals are still in `%LOCALAPPDATA%\KindleDownloader\logs\`.

## 5. Status (2026-12-13, Alien-3070-TI, branch `fix/uia-verify-on-disk`, not yet committed)

Implemented (all of 5b; builds clean at /W4, release + debug, and via the .vcxproj):

1. **Disk verification** — `KindleContent.h/.cpp` finds the content folder; a book counts as
   Downloaded only when `<ASIN>_*` exists there. `HasDownloadButton` is gone; nothing polls Kindle
   while waiting. Counters are now Downloaded / Queued / Already had / Missed.
2. **Settle + patient presses** — before the first press on a newly scrolled screen, wait until two
   list readings 400 ms apart agree (max 6 s; only on screens that have something to press). First
   3 presses per screen: 700 ms hover + 250 ms after release; others 250 / 80 ms.
3. **Retries without re-walking a 36,000-book library** — every visible row gets a list position
   (anchored from previously seen rows, so long jumps are exact). Every 150 presses the run jumps
   back to books pressed >= 6 min ago with >= 15 later presses already on disk, presses them again
   (max 3 presses per book), and jumps back. At the end: drain the queue (90 s with nothing new on
   disk), retry everything missing, twice; then list missed titles.

Also fixed in the review: list read once per screen instead of before every press; cached list
element and list-scoped button searches; 8 s UIA transaction timeout; up to 5 min wait for a big
library to load; one failed list read no longer ends a run; stop/pause events no longer closed under
the F9 hook thread; Paused no longer overwritten by worker state posts; stop-title checkbox no longer
re-enabled in classic mode; Exit hides the window before joining; log no longer FlushFileBuffers per
line; `build.bat` no longer `taskkill`s every KindleDownloader.exe (it would kill the deployed copy
in `C:\KindleDownloader`); `.vcxproj` now builds KindleUia/KindleContent with C++17; empty
`KWindow.cpp` removed.

Learned: Kindle's `Content\book_asset.db` (SQLite; tables Book, Asset, DownloadState: Not started /
In progress / Error / Complete) held exactly the 180 on-disk books, none of the 98 dropped ones.
If a Book row appears *at press time*, it would be a fast "press accepted" signal — untested.

### Next
- **Live test at the Alien desktop** (moves the mouse; needs the user's OK): run a few hundred books
  sorted by Title, then measure with 5c. Check the log for `list settled after`, `retry click`,
  `resumed at`, and that the miss rate after scrolls has dropped.
- Test 5a.1 cheaply: press one book by hand and copy `book_asset.db` immediately — is there a Book
  row before the folder appears?
- Deploying means replacing `C:\KindleDownloader\KindleDownloader.exe` (the old build is still
  running there, idle) — ask first.

## 6. How to measure a run (5c) (PowerShell, on the Alien)
```powershell
$log = Get-ChildItem "$env:LOCALAPPDATA\KindleDownloader\logs" | Sort-Object LastWriteTime | Select-Object -Last 1
$c   = Get-ChildItem "$env:LOCALAPPDATA\Packages\AMZNKindle.AmazonKindleReadingApp_*\LocalState\Classic\Content" -Directory
$disk    = $c.Name -replace '_EBOK$',''
$clicked = Select-String -Path $log.FullName -Pattern ' click (\w+) .*-> ok' |
           ForEach-Object { $_.Matches[0].Groups[1].Value } | Sort-Object -Unique
"clicked: $($clicked.Count)  on disk: $(@($clicked | Where-Object { $_ -in $disk }).Count)"
$clicked | Where-Object { $_ -notin $disk }   # the dropped ones
```

## 7. Workaround (old build only)
The missed books still show their Download button, so another run picks them up. First wait for
the Kindle download queue to finish (no new `Content` folders), then scroll the library to the
top and Start again. Each pass will miss ~⅓ again, so expect 2–3 passes.
