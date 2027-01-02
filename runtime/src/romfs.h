/* A RomFS image of a folder, built in memory at start-up (decision 0014).
 *
 * The game reads its data as one raw RomFS image (fsp-srv OpenDataStorageByCurrentProcess)
 * and the sdk parses the RomFS tables itself. The owner has an extracted romfs/ folder, so
 * the runtime builds the tables from it and serves reads from the file-data area straight
 * from the files on disk: no 8.5 GB second copy. Mods (YW4_MODS, default work/mods) are laid
 * over it in the same build, as LayeredFS does on a Switch (decision 0043). */
#ifndef ROMFS_H
#define ROMFS_H

#include <stddef.h>
#include <stdint.h>

/* Builds the image of `dir`; returns 0, or prints why not and returns -1. */
int romfs_open(const char *dir);
uint64_t romfs_size(void);
/* Reads [offset, offset + size) of the image; returns 0, or -1 on a host read error. */
int romfs_read(uint64_t offset, void *out, uint64_t size);
/* The file on disk that serves `path` in the game's image (e.g. "data/common/text/ja/chara_text.cfg.bin"), mods
 * laid over; NULL if the image has no such loose file (a file inside a .cpk isn't one). */
const char *romfs_host_path(const char *path);
/* A number for what mods laid over the game below a directory ("data/nx/menu"): another one when a file there is changed,
 * added or gone. 0: nothing. Reads the files' dates, so not for the game's own thread. */
uint32_t romfs_mods_print(const char *dir);

/* yw4 --mod-clashes <romfs>, for the launcher: every pair of mods in YW4_MODS (on or off) that can't both have their
 * way with one file, as "clash\t<file>\t<mod>\t<mod>" lines on `out` (decision 0068). Returns 0, or 1. */
#include <stdio.h>
int romfs_mod_clashes(const char *dir, FILE *out);

/* Another image built the same way, without mods: an add-on's RomFS (fsp-srv OpenDataStorageByDataId, decision
 * 0056). NULL if `dir` can't be read. */
typedef struct RomfsImage RomfsImage;
RomfsImage *romfs_image_open(const char *dir);
uint64_t romfs_image_size(const RomfsImage *m);
int romfs_image_read(RomfsImage *m, uint64_t offset, void *out, uint64_t size);

#endif
