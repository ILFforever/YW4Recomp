/* What a bug report must not say, because reports get posted in public: the PC's account name in paths and the
 * private room codes (private_text.c). */
#pragma once
#include <stddef.h>

/* A log or settings.ini without them, to free(); NULL: out of memory. `account`: this PC's account name, or "". */
char *private_text(const char *text, size_t n, const char *account, size_t *out_n);
