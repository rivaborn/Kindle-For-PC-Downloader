# Kindle Downloader

Bulk-downloads your Kindle library so you are not clicking one book at a time.

# 13 December, 2026 Update — verified downloads, dropped presses retried

A run against a real library showed the new Kindle app silently ignoring about a third of the
Download presses — mostly the first few after each scroll, while it is still drawing the new rows —
and the downloader believing they had worked. Now:

- **A book only counts as Downloaded once it is in Kindle's content folder on disk.** A vanished
  Download button proved nothing: the list unloads rows a few screens away.
- **Fewer presses are dropped.** Each new screen is given time to settle before its first press,
  and the first presses on a screen hover longer.
- **Dropped presses are retried.** Kindle downloads strictly in the order books are pressed, so a
  book still missing after later ones have arrived was dropped. Every 40 presses the app goes back
  for those (it remembers where every book sits in the list), presses them again, and returns; at
  the end it waits for Kindle's queue to empty and does the same for anything still missing. Books
  it still could not get are listed by title.
- **Much less load on Kindle**, which matters on a 36,000-book library: the list is read once per
  screen instead of before every press, and nothing polls Kindle while waiting.

The counters are now **Downloaded** (on disk), **Queued**, **Already had** and **Missed**. Sort the
library by **Title** or **Author** — under Recent it re-orders itself and books cannot be found
again.

# 10 September, 2026 Update — support for the new Kindle app

Amazon's current Kindle app (the one from the Microsoft Store) is a completely different program
from the old Kindle for PC, and the keystroke trick this tool was built on does not work against
it. The app now supports **both**, chosen with the radio buttons at the top of the dialog:

| Mode                                 | How it drives Kindle                                                            |
| ------------------------------------ | -------------------------------------------------------------------------------- |
| **New Kindle app (Microsoft Store)** | Reads the library through UI Automation and presses each book's Download button. |
| **Classic Kindle for PC**            | The original `Enter` / `Up Arrow` keystrokes.                                    |

The new mode is a real improvement rather than a port, because the app publishes its library to the
accessibility layer. That means the downloader can:

1. **Read the actual title of every book** instead of guessing at whatever is selected.
2. **Know which books still need downloading** — a book that needs fetching has a Download button
   and a book you already have does not, so nothing is downloaded twice.
3. **Stop when it reaches a book you name.** Tick *Stop when this title is reached* and enter
   something like `The Unwritten Book: An Investigation by Samantha Hunt`. Matching ignores case
   and spacing, and understands that the app lists authors surname-first, so a fragment of the
   title is enough. The run stops **without** downloading that book.
4. **Confirm the download actually happened** — see the 13 December update above: by finding the
   book in Kindle's content folder.
5. **Never click blindly.** Every press is aimed at a button located by ASIN and then hit-tested,
   so if Kindle is not in front, or a row has moved, or something is covering the window, the app
   waits or retries and says so instead of clicking into whatever is underneath.

There is an on-screen activity log, the current book, and live counters — **Downloaded** (on disk),
**Queued**, **Already had**, and **Missed**.

### Log file

Every run also writes a detailed log to `%LOCALAPPDATA%\KindleDownloader\logs\`, with the path shown
on screen when the run starts. It records every title, the exact button coordinates, what was really
under the cursor at each press, and every scroll with the distance it moved — flushed line by line,
so a run that is interrupted still leaves a complete record. Attach it to any bug report.

Sorting by **Title** or **Author** is recommended for long runs — under the Recent sort the library
re-orders itself as books finish downloading.

See **instructions.md** for the full walkthrough and **architecture.md** for how it works, including
the quirks of automating a React Native app — several of which quietly cost books before they were
found in the run log.

# 2 February, 2026 Update

I updated the app with Claude incorporating the changes by Taylor753 (https://github.com/Taylor753) to make it easier to use. The Kindle Downloader automates bulk downloading of your Kindle for PC library by repeatedly sending **Enter** (trigger download) and **Up Arrow** (move up) to the Kindle window. To use it **Kindle for PC** must be open and in **List View**. Sort the list by **Recent** (so that downloading a book moves it to the top and shifts the remaining list down — this is the behavior the automation relies on). Scroll to the bottom of your library list before starting

# Options
1. Kindle app - Choose **New Kindle app (Microsoft Store)** or **Classic Kindle for PC**
2. Delay - Set the **Delay** (seconds) after starting a download before moving on. Default is 3 seconds; range is 1–60. Increase this if your connection is slow.
3. Stop when this title is reached - New-app mode only. Stops the run when it reaches the book you name.
4. Start - Begins the run. In classic mode the app then waits for you to click on the Kindle book list.
5. Pause - Pause and restart the program
6. Stop - Stop the program. F9 also stops the program
7. Exit - Exit the program

**architecture.md** contains an overview of the program logic.

# 20 February, 2025 Update
from Taylor (editor) - Kindle library approx 2000 books.
The original code does not function with my updated Kindle App, so a few minor changes were made to function <INT_PTR CALLBACK About(HWND hDlg, UINT message, WPARAM wParam, LPARAM lParam)> on line 171. 



# How to Use
1. Kindle for PC should be in List View and Sorterd by Recent, scroll to the bottom of the list *may not be necessary but untested*
2. Launch KindleDownloader
3. Click File Menu and select KindleDownloader
4. On the new screen, Click "Select Kindle Book List" - you now have 3 seconds to move your cursor to the Kindle App Window, and SELECT a book entry -- do NOT open the drop down menu
5. KindleDownloader will click download about once every 1 seconds using "Enter", and then "Up Arrow" to select next entry
6. Press F9 to stop the program - or click "EXIT" in the Kindle Downloader Window
7. KindleDownloader will attempt to download 800 books each run


# Troubleshooting:
See below to original "Troubleshooting"




# ORIGINAL:
I wrote this App to simplify downloading my Kindle library. A bit of background is appropriate - I have more than 30,000 books I have purchased on Amazon Kindle and I have more than 8 kindle devices lying around, excluding multiple IPads with Kindle installed. I keep a list of books I am reading and I may pick up a book after more than a year. I read on different devices and I started to run into a problem of Authors limiting the number of devices you can have a book downloaded on. It got bad enough I took to downloading any books I am reading on the Kindle App for PC and uploading the book to Google Play books.


This has worked well for years, and I have used Kindle for PC Version 1.17.44170. However, Amazon is tightening its DRM and starting this year newly released books use KFX and will no longer download on the older Kindle for PC versions. I can see this being extended to the whole library in time and not just new books and I have decided to download all my kindle books while I still can.


I found some programs that purported to automate downloading your kindle library but none worked. I tried to manually download my library, but you have to click one book at a time..... and I have a life. This App automates that process, all it does is click on the Kindle for PC app repeatedly and downloads your books. It is based on one specific Kindle for PC behavior - when your list of books is sorted by RECENT, downloading a book takes it to the top of the list and the list moves down - so you can keep clicking on the same spot to download all your books.


Out of more than 30,000 books, 44 books did not download on the PC app and I downloaded these books from the Amazon website directly. I was able to import all books into Calibre and 32 could not be converted into the Epub format.


I wrote this in Visual C++ Community Edition and my installation is a tad borked. It won't let me create new dialog boxes and I ended up modifying the About dialog box for my needs. The whole thing took about an hour to write, it works, and I am not inclined to put in any more effort. This is a very simple program that does one thing reasonably well. I can think of many simple changes that would improve utility, but life calls.


# How To Use
1. Kindle for PC must be in List View and Sorterd by Recent, scroll to the bottom of the list
2. Launch KindleDownloader 
3. Click File Menu and select KindleDownloader
4. On the new screen, Click Target button - you now have 3 seconds to move your cursor to the Kindle App, over any title
5. KindleDownloader will click download about once every 4 seconds
6. Press F9 to stop the program
7. KindleDownloader will attempt to download 1000 books each run


# Troubleshooting
1. Some books take longer than 4 seconds to download. These books will go into a cycle of starting and stopping the download. Press F9 and download these books manually
2. Race conditions - Race conditions occur when Kindle for PC is updating its list by moving the downloaded book up while KindleDownloader is clicking. This leads to the book being opened or the list moving to the top. Press F9, go back to the bottom of the list and restart. Note, most Race conditions do nothing and the program continues as expected with no interventions.
3. Kindle for PC tends to close after downloading about 1000 books. I presume this is caused by problems with accumulating Race condition erros.
