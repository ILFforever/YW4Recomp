# 0095 — A virtual Ark for Ark Scan

<!-- decision
state: accepted
date: 2027-01-01
replaces: none
code: runtime/src/nfc.c, runtime/src/arks.c, runtime/src/gamemenu.c, runtime/src/window.c
-->

Status: built 2027-01-01. Tested outside the game: the page's own code (translated), the reader and the real table, every
Ark sent once, twice and the day after, and each Ark's prizes drawn 20,000 times against what the overlay says it gives.
In the game on Windows, 2027-01-01: nine Arks sent from the page, drawn and saved, one that works once and eight daily
ones, one of those with an item of its own the first time.

## Context

Ark Scan (Yo-kai Pad) reads the Ark toys over NFC. Since issue #52 it said it isn't supported. The README's goals had
"a virtual Ark instead (or a USB NFC reader for real ones)". Other recomps let the player pick a tag in their menu ([TOTK
PC Recomp](https://github.com/valentderah/totk-pc-recomp)) or read one from a file or a Switch 2 Pro Controller
([Longshot](https://git.magicbean.dev/MagicBeanDev/Longshot), which continues NotRexed's Hookshot). The idea is theirs; no
code was copied. Both hold copies of tags (amiibo). Here nothing of the kind is needed.

What the page does with a toy (`nfc.c` has the calls): its reader thread waits for a tag as long as the page is open,
reads the tag's pages, unlocks the rest with the tag's password, and the page decrypts them. Of all that, **two things
are used afterwards: a number (three base-36 digits) and a flag.** The number is looked up in the game's own Ark table,
which says what the Ark may give. The tag's ID goes into the save's list of used Arks.

## Decision

**The virtual Ark is the number.** A reader of our own (`nn::nfc`, native) waits for the overlay; when it sends a number,
the page's "decrypt the tag" step writes it where the tag's would be, and the page carries on.

- **No tag data, no password, no key** in the repo, and none worked out by our code. The commands to the tag succeed
  and write nothing.
- **The list is read from the game's memory**, on the game's thread, when the page is about to wait: the Ark table, the
  save's used lists, and the names through the game's own functions. So nothing of the game's is in the repo, nothing is
  made at build time, and the names are in the language (or translation mod) being played. Before Ark Scan is opened
  the overlay's page has no list: the game loads the table with the page.
- **The game's limits stay.** The tag's ID is made from the number, always the same one, so an Ark that works once works
  once, and a daily one once a day. Of 506 Arks, 466 work once and 40 daily. The page marks the used ones and won't
  send them.
- **What an Ark gives** is worked out as the game's draw does it (`describe` in `arks.c`): how many prizes of each kind its
  group draws, from which table. So the page tells what always comes from what may: a special item is often only a chance.
  Eleven Arks also give an item of their own once in a save, the first time.
- Arks the page would show alike (the same Yo-kai, limit and prizes) are one line: 506 Arks, 174 lines. Sending one
  takes the first not used.

**In the overlay**: a page of its own, Virtual Ark. It isn't in the side panel (owner, 2027-01-01): who doesn't use Ark Scan
never sees it, and there is nothing to switch on or off. While Ark Scan waits, a corner card names the key, and F4 (R on a pad)
opens the page alone in the middle of the screen; back is back to the game. Search (Yo-kai, tribe, prize), tribe, rank, once
or daily, used ones shown or hidden, order by name, tribe or rank. Sending closes the overlay, and the game does the rest.

**What it costs**: nothing until Ark Scan opens (a few flags read at each input). While it is open:

- The game's reader thread looked for a tag every 0.1 ms, up to 3% of a core in a log from Windows. It now
  waits up to 10 ms, under 1%; an Ark still ends the wait at once.
- Closing the page stopped the picture for 100 ms: the main thread looks every 100 ms whether the reader has stopped. Now
  every 1 ms, so it takes up to 10 ms.
- The list is read once for each Ark, in 1 to 2 ms, and takes about 0.5 MB.
- The overlay covers the whole window, and Ark Scan doesn't pause: the frame rate is held at 30 meanwhile
  (`framerate.c`), as in the pause, also for the other screens that don't pause.

## The Ark Book's drawing (begun 2027-01-02)

The page becomes a book (the owner's design): a cover that opens, a spread for each tribe, and search as its index, which the
pages in between flick past to reach. The overlay (decision 0053) is drawn by the CPU and the whole window is copied again on
every change, 44 MB at 5120x2160: fine for a key press, not for something that moves. So the book is a 3D object of its own
(`runtime/src/book3d.c`, `runtime/shaders/book.vert`, `book.frag`): the pages are pictures on the graphics card, made once, and each
frame only the sheets in the air are bent again, 48 steps each, lit smoothly by the way the paper faces. Edges are smoothed in the
shader by how far a pixel is from them; 4x multisampling would need about 180 MB more at that size.

Measured outside the game with `tools/dev/book_bench.c` (the design's own pages; the card's clock, mean and worst per frame). Ten
sheets in the air is the most there can be; pages not open are kept at half size, 173 MB of pictures at 5120x2160:

| Card | Size | Open, still | Opening | Ten pages |
|---|---|---|---|---|
| RTX 4070 Laptop | 5120x2160 | 0.27 ms | 0.29 ms | 0.76 (0.86) ms |
| Radeon 780M | 5120x2160 | | | 5.8 (6.5) ms |
| Radeon 780M | 1280x800 | | | 0.63 (0.72) ms |

The CPU's part is 0.04 ms. While something moves, the overlay's 30 frames/s (framerate.c) is lifted (`book3d_moving`).

The pages are made when the game is built (the owner's wish: opening the book must not wait): the build's last step runs the game's
own program, `yw4 --make-ark-book <romfs> <file>` (`arkbook.c`), which reads the tables, names and pictures from the player's files with
their mods laid over them (`arkfiles.c`), fills the same list the game's memory fills (`arks.c`), and writes the nine spreads, the
cover and the empty page to `<work_dir>/arkbook/pages.bin` (82 MB, 1.6 pixels a unit; game data, never in the repo). 1.3 to 2.4 s.
Each prize's chance is that of getting at least one from one Ark: for each number of draws the Ark may make, weighted by how
likely that number is, one less the chance that every draw misses. That the game's draws don't depend on each other is
assumed: not yet checked in f_724e30, nor measured.
Still to do: using the book in place of the list, making the pages again when the mods changed since the build, and drawing
the open pages sharper on screens above 2560 x 1080.

## Not done

- A real reader. It would pass the same commands on to the toy instead (`yw4_nfc_SendCommandByPassThrough`) and leave
  the page's own decryption in place.
- The flag (one more draw from a prize list) stays 0: what makes a toy have it isn't known.
- The page doesn't tell one thing: every few different Arks of some groups give one more item.

## Also worth knowing

- Ark Scan autosaves, as with a toy (the notice it opens with says so).
- Prizes here are free where a toy was bought, and Ark Swap trades Yo-kai online. The limits keep it to what a
  collector of every toy would have.
