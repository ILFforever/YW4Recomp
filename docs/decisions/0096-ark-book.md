# 0096 — The Ark Book: a 3D book drawn by the graphics card, its pages made by the build

<!-- decision
state: accepted
date: 2027-01-02
replaces: none
code: runtime/src/book3d.c, runtime/src/arkshow.c, runtime/src/arkbook.c, runtime/src/arkfiles.c, runtime/src/arks.c, runtime/shaders/book.vert, runtime/shaders/book.frag, recomp/build.py, tools/dev/book_bench.c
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

**In the game** (`arkshow.c`) the made pages are loaded as the book opens, 30 ms on a thread of its own. That thread then draws the
open spread again at the window's own size and with what was used, about 80 ms a page at 5120x2160; the sharper page is taken
when nothing moves. Made pages that don't fit the Arks the game has (other mods since the build: `arkbook_print`) are left
aside and all are drawn, which takes about a third of a second before the cover opens. The overlay draws only the tabs and the key
hints; the book lies over it in 3D. A screenshot (F12) is then read from the window.

**Every prize is listed** (a run in the game gave a Fruit Milk the page didn't name: only about 8 of an Ark's prizes had room).
An Ark has 8 to 16 besides the one on gold. Up to 12 are a list, its rows as tall as the page allows; with more, prizes of the
same chance share a line, two next to each other, and the chance is said once (owner, 2027-01-02, over two columns or
pictures without names).

**Odds.** A prize's chance is that of getting at least one from one Ark: for each number of draws the Ark may make, weighted by
how likely that number is, one less the chance that every draw misses. That the draws don't depend on each other is assumed: not
yet checked in f_724e30, nor measured.

## Measured

Drawing, outside the game (`tools/dev/book_bench.c`, the design's own pages; the card's clock, mean and worst per frame). Ten sheets
in the air is the most there can be. Pages not open at half size: 173 MB of pictures at 5120x2160, 513 MB with all at full size.

| Card | Size | Open, still | Opening | Ten pages |
|---|---|---|---|---|
| RTX 4070 Laptop | 5120x2160 | 0.27 ms | 0.29 ms | 0.76 (0.86) ms |
| Radeon 780M | 5120x2160 | | | 5.8 (6.5) ms |
| Radeon 780M | 1280x800 | | | 0.63 (0.72) ms |

The CPU's part is 0.04 ms. Making the pages takes 1.3 to 2.4 s: 506 Arks in 128 places on 9 spreads, an 82 MB file at 1.6 pixels a
unit (the book at 2560 x 1080).

## Instead of

- **The overlay's CPU drawing, redrawn every frame:** a whole window drawn and copied 60 times a second.
- **Flat strips of a page turned one by one**, as the mock-up did: bands of shade and hairlines between them.
- **Multisampling for the edges:** about 180 MB more at 5120x2160.
- **Drawing the pages when the book opens:** the wait the owner didn't want.
- **Making them in Python, as the wheel's icons are (decision 0075):** players' builds have no image library, and the fonts and
  drawing code are in the program already.

## Not done

- Favourites, and the search as the book's index.
- The taller layout for 16:9 and 16:10: there the book is as wide as the window, with space above and below.
- Our own words in the book are English only.
