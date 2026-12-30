#include "private_text.h"

#include <stdlib.h>
#include <string.h>

static int low(char c) { return c >= 'A' && c <= 'Z' ? c + 32 : (unsigned char)c; }
static int same(const char *p, const char *end, const char *what, size_t n) {
    if ((size_t)(end - p) < n) return 0;
    for (size_t i = 0; i < n; i++)
        if (low(p[i]) != low(what[i])) return 0;
    return 1;
}
static int slash(char c) { return c == '/' || c == '\\'; }
static int name_ends(const char *p, const char *end) { return p >= end || (*p && strchr("/\\:\"<>|*?", *p)); }

/* The length of an account's name at p, which comes right after a slash; 0: none there. It is the folder in Users or
 * home, or this account's name as any folder (/media/<name>). */
static size_t account_at(const char *line, const char *p, const char *end, const char *account) {
    size_t known = strlen(account), n = 0;
    if (known && same(p, end, account, known) && (name_ends(p + known, end) || p[known] == ' ')) return known;
    const char *up = p;
    while (up > line && slash(up[-1])) up--;
    int in = (up - line > 5 && same(up - 5, up, "Users", 5) && slash(up[-6])) ||
             (up - line > 4 && same(up - 4, up, "home", 4) && slash(up[-5]));
    while (in && !name_ends(p + n, end)) n++;
    return n;
}

/* one line; at most 8 bytes out per byte in, and 8 more */
static char *put(char *out, const char *s, size_t n) { return (char *)memcpy(out, s, n) + n; }
static char *line_out(char *out, const char *p, const char *end, const char *account) {
    static const char *const codes[] = {"YW4_ROOM=", "YW4_SWAP_CODE=", "YW4_BLASTERS_CODE="};  /* settings.ini */
    const char *line = p;
    for (size_t i = 0; i < sizeof codes / sizeof *codes; i++) {
        size_t n = strlen(codes[i]);
        if (same(p, end, codes[i], n) && p + n < end) return put(put(out, p, n), "(hidden)", 8);
    }
    while (p < end) {
        const char *from = p;
        while (p < end && !slash(*p)) p++;
        while (p < end && slash(*p)) p++;
        out = put(out, from, (size_t)(p - from));
        size_t n = p < end ? account_at(line, p, end, account) : 0;
        if (n) out = put(out, "<user>", 6), p += n;
    }
    return out;
}

char *private_text(const char *text, size_t n, const char *account, size_t *out_n) {
    char *all = malloc(n * 8 + 16), *out = all;
    if (!all) return NULL;
    for (const char *p = text, *stop = text + n; p < stop;) {
        const char *next = memchr(p, '\n', (size_t)(stop - p)), *end = next ? next : stop;
        while (end > p && end[-1] == '\r') end--;
        out = line_out(out, p, end, account);
        p = next ? next + 1 : stop;
        out = put(out, end, (size_t)(p - end));
    }
    *out_n = (size_t)(out - all);
    return all;
}
