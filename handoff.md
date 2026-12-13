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

## 5. Status (2026-12-13 11:25, Alien-3070-TI) — implemented, live-tested, deployed

Code on `master` (commits c965976 and the follow-up). Deployed to `C:\KindleDownloader\KindleDownloader.exe`
(old exe kept as `KindleDownloader.exe.20261104.bak`). Not pushed.

What the engine does now: disk verification (`KindleContent`), settle before the first press on a
screen, patient first presses, list read once per screen, row positions for jumping back,
mid-run retries using Kindle's FIFO order (a missing book with later presses on disk was dropped),
end-of-run rounds (up to 5, stop when a round gains nothing), never press a "Cancel download"
button. See architecture.md quirks 8–10.

### Live runs (library sorted by **Recent**, stop title "Truth in Advertising: A Novel")
| Run                    | Pressed | On disk                   | Missed |
| ---------------------- | ------- | ------------------------- | ------ |
| 10:37 (build c965976)  | 99      | 71                        | 28     |
| 11:02 (final build)    | 19      | 14                        | 5      |
| Total for the 99 books |         | 94 (incl. 3 test presses) | 5      |

The 5 left (After Nature; Confrontation (Starship Lost 4); Dark Places (Red River 5); Exodus (Mark
of the Beast 1); Heir to the Darkmage) were pressed 7–8 times and never got even a row in
`book_asset.db`: Kindle will not start them from a Download press. Check by hand.

### Facts learned live
- Kindle's queue is strictly FIFO (every arrival in press order) and it downloads one book at a time.
- Drops come in stretches of 7–15 presses, roughly screen-by-screen, not only after scrolls; the
  settle wait did not stop them. Retrying (safe thanks to FIFO) is what recovers them.
- A downloading book's button Name is "Cancel download" (+ `overlay-progress-bar`); pressing it
  cancels. `book_asset.db` only gets a row when a download starts — no faster than the folder.
- An accepted press reaches disk 2 s – 2 min later even when nearly idle.

### Next
- Possible cause of the stretches of drops still unknown (scroll-offset desync between React
  Native's hit-testing and the drawn list is the leading guess). A tiny wheel nudge before the
  first press on a screen would test it.
- Push `master` when the user agrees.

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
