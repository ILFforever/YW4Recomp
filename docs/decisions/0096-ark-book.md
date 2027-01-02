# 0096 — The Ark Book: a 3D book drawn by the graphics card, its pages made by the build

<!-- decision
state: accepted
date: 2027-01-02
replaces: none
code: runtime/src/book3d.c, runtime/src/arkshow.c, runtime/src/arkbook.c, runtime/src/arkfiles.c, runtime/src/arks.c, runtime/src/arksearch.c, runtime/src/arkfavs.c, runtime/src/bc7.c, runtime/shaders/book.vert, runtime/shaders/book.frag, recomp/build.py, tools/dev/book_bench.c
-->

Status: begun 2027-01-02. F4 in Ark Scan opens it: turning, the tabs, picking and using an Ark; its search is still the list of
decision 0095 (F). Run outside the game with its own threads (opening, turns, a flick through every page, using an Ark, closing),
with and without made pages; not played yet.

**Credit:** the virtual Ark, its reader and the reading of the game's Ark table are [TwHProx](https://github.com/TwHProx)'s work
(PR #59, issue #52, decision 0095). The book is a new front on it: without them there would be nothing to open.

## Context

The virtual Ark (decision 0095, by TwHProx) is picked from a list in the overlay. The owner wanted it as a book in the manner of
the series' own books of medals: a red cover that opens on a purple lining, a spread for each tribe with the Arks on the left
and the picked one's prizes and odds on the right, favourites, and search as the index at the back, which the pages in between
flick past to reach. Two wishes decide how it is built: it must not lag, and opening it must not wait.

The overlay (decision 0053) is drawn by the CPU, and every change copies the whole window to the graphics card again: 44 MB at
5120x2160. Fine for a key press, not for something that moves.

## Decision

**The book is a 3D object of its own** (`book3d.c`). The pages are pictures on the graphics card, made once. Each frame only the
sheets in the air are bent again, 48 steps each, lit smoothly by the way the paper faces; the cover is a stiff board with a
thickness. Edges are smoothed in the shader by how far a pixel is from them. While something moves, the overlay's limit of 30
frames/s (`framerate.c`) is lifted (`book3d_moving`).

**The pages are made by the build.** Its last step runs the game's own program, `yw4 --make-ark-book <romfs> <file>`
(`arkbook.c`): it reads the tables, names and pictures from the player's files with their mods laid over them (`arkfiles.c`), fills
the same list the game's memory fills (`arks.c`), and writes the spreads, the cover and the empty page to
`<work_dir>/arkbook/pages.bin`. They are game pictures and text: never in the repo.

**In the game** (`arkshow.c`) the made pages are loaded as the book opens, 10 ms on a thread of its own. That thread then draws the
open spread again at the window's own size and with what was used, about 80 ms a page at 5120x2160; the sharper page is taken
when nothing moves. Made pages that don't fit the Arks the game has (other mods since the build: `arkbook_print`) are left
aside: the cover and the open spread are drawn first, then all of them into the file, 1.4 s while the book is already open, so
the next time they fit. The overlay draws only the key
hints; the book lies over it in 3D. A screenshot (F12) is then read from the window.

**Memory** (owner, 2027-01-02: for the weakest hardware, say a graphics chip with 256 MB). The pages are packed to BC7 (`bc7.c`, mode
6 only, about 18 ms a page), a quarter of the size, and the graphics card reads them as they are. A window where the book is
at most 0.92 pixels a unit (1472 wide) loads them at half size. 20 s after the book closed the pages and the pictures' files are
given back (`arkshow_rest`).

**Every prize is listed** (a run in the game gave a Fruit Milk the page didn't name: only about 8 of an Ark's prizes had room).
An Ark has 8 to 16 besides the one on gold. Up to 11 are a list, its rows as tall as the page allows; with more, prizes of the
same chance share a line, two next to each other, and the chance is said once (owner, 2027-01-02, over two columns or
pictures without names).

**Favourites.** The heart next to an Ark's name (R, X on a controller, a click) keeps it on the Favourites page in front; the book opens
there when there are any. They are in `ark_favourites.txt` next to `settings.ini`, by the lowest number of the Ark's place, for
all saves. Pages in front of the others would give every page another number, so a spread's pictures have their own (`slot`), and
the made pages stay as they are.

**The index.** F (Y) turns to the last page past all in between, and back again; its field is chosen then but not typed in, so the keys move
at once. Enter (cross) types in it, Escape leaves the field and, once more, the index (owner, 2027-01-03). Typing finds at once: names first, then the tribe, then
prizes with the likeliest Ark first, its chance on a tag. The filters are tags in front of the text: the
cursor goes in between them with the arrows, Backspace and Delete take out the one beside it, or the one the mouse is on (which shows
nothing, owner, 2027-01-03); a letter typed there goes to the end of the text. Words are matched at their start, so "koma" doesn't find Nekomata; in Japanese
anywhere. Tab (RB) lays a note with the filters on the page. What can be chosen there is one list of boxes (`arkbook_spots`) that the
drawing, the mouse and the moving from one to the next all use. It replaced the first version's list of Arks (decision 0095); its
button is at the top right, the side the pages turn towards to reach the index (owner, 2027-01-02, over a tab at the left, the left
page's header and a ribbon).

**Odds.** A prize's chance is that of getting at least one from one Ark: for each number of draws the Ark may make, weighted by
how likely that number is, one less the chance that every draw misses. That the draws don't depend on each other is assumed: not
yet checked in f_724e30, nor measured.

## Measured

Drawing, outside the game (`tools/dev/book_bench.c`, the made pages; the card's clock, mean and worst per frame). Eight sheets in
the air is the most there can be with nine spreads.

| Card | Size | Open, still | Opening | Every page |
|---|---|---|---|---|
| RTX 4070 Laptop | 1920x1080 | 0.03 ms | 0.03 ms | 0.11 (0.12) ms |
| Radeon 780M | 1920x1080 | 0.27 ms | 0.35 ms | 0.88 (1.00) ms |
| Radeon 780M | 1280x720 | 0.10 ms | 0.13 ms | 0.36 (0.42) ms |

The CPU's part is 0.03 ms. Pictures on the card, in the game: 26 MB at 1920x1080, 7.7 MB at 1280x720, none once the book was put away.
Before they were packed: over 100 MB at any window size, kept until the game closed. Making the pages takes 1.9 s: 506 Arks in
128 places on 9 spreads, a 27 MB file at 1.6 pixels a unit (the book at 2560 x 1080).

**Mods with larger Ark pictures** (the game's `icon_ark_*.g4tx` are 256x256, stretched almost 5 times at 5120x2160): each Ark is read at
the size it is drawn at, from the file's smaller levels if it has them, so the places on the left never load the large one; of those
over 512 only the last is kept (`ARKPIC_KEPT`). The made pages also carry a number for the mods' picture files
(`arkfiles_pictures_print`: paths, sizes, dates), so changed pictures alone make them again. Tried with 1024x1024 ones made
by Real-ESRGAN (`realesr-animevideov3`, as decision 0093) as a mod of their own; nothing of it is in the repo.

**The tabs are the book's too** (`BOOK_TABS`, one picture, two of each tab: as it is and chosen). Drawn by the overlay they could only
appear and disappear: a slide would be a whole window drawn by the CPU each frame. They come out from behind the book one after the
other in the last quarter of its opening, go back in as it closes, and the chosen one glides 8 units further out. A page turns in
0.65 s, several in at most 1.18 s (owner, 2027-01-03: 0.85 was slow, 0.43 too fast).

**A controller:** L1 / R1 go by tabs, L2 / R2 by pages (in the index R2 is the filters), triangle opens the index and closes it, circle goes back, cross uses
the Ark, square is the favourite (owner, 2027-01-03). On a keyboard 1 / 3 go
by pages and E uses the Ark and Space goes back, as those keys do in the game's menus (Enter and Escape too); for 0.8 s after the book came back by
itself nothing does, so that a press meant for the prizes uses no other Ark.

**Using one after another** (owner, 2027-01-03): using an Ark fades the book out (0.2 s), and once its prizes are past and
Ark Scan waits again it fades in by itself, lying open where it was. Only the player's own closing shuts it. Closing it without using one leaves it closed.

## Instead of

- **The overlay's CPU drawing, redrawn every frame:** a whole window drawn and copied 60 times a second.
- **Flat strips of a page turned one by one**, as the mock-up did: bands of shade and hairlines between them.
- **Multisampling for the edges:** about 180 MB more at 5120x2160.
- **Drawing the pages when the book opens:** the wait the owner didn't want.
- **Making them in Python, as the wheel's icons are (decision 0075):** players' builds have no image library, and the fonts and
  drawing code are in the program already.

## Not done

- The index's own words (kinds, filters) are English only, as the overlay's.
- The taller layout for 16:9 and 16:10: there the book is as wide as the window, with space above and below.
- Our own words in the book are English only.
