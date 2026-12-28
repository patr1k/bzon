/*
 * ibzon: a full-screen browser for BZON files (docs/API.md, "Tools").
 *
 *   ibzon ALMANAC [FILE | DIRECTORY] [--max-size SIZE]
 *
 * With a FILE, it opens that container. Without one, it lists the folders of the
 * current directory (or of DIRECTORY) and the BZON files written with ALMANAC, and
 * opens the one you pick. Inside a container it shows one object, array or map at a time,
 * with the offset, size and storage of every value, and writes strings and blobs out to
 * files.
 *
 * ALMANAC is a JSON almanac or a .bzal file. Files are memory-mapped and read lazily, so
 * a large stored container opens at once; validation is run on request (and by itself
 * for small files).
 *
 * --play KEYS [--size COLSxROWS] runs KEYS as if typed, prints the last screen as plain
 * text and exits: for scripts and for the tests. Keys are characters, or names such as
 * <enter>, <down> and <esc>.
 *
 * Exit codes: 0 success, 1 invalid input or failure, 2 usage error.
 */
#if defined(__APPLE__)
#define _DARWIN_C_SOURCE 1   /* SIGWINCH, TIOCGWINSZ */
#else
#define _DEFAULT_SOURCE 1
#endif
#define _POSIX_C_SOURCE 200809L

#include "common.h"
#include "reader.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <termios.h>
#include <unistd.h>

enum { EXIT_INVALID = 1, EXIT_USAGE = 2 };

/* Files up to this size are validated when they are opened. */
#define AUTO_VALIDATE_MAX ((size_t)16 << 20)
/* Compressed strings up to this size are inflated for their one-line preview. */
#define PREVIEW_INFLATE_MAX ((uint64_t)64 << 10)

/* ---- terminal ------------------------------------------------------------------------ */

enum {
    K_NONE = 0x1000, K_UP, K_DOWN, K_LEFT, K_RIGHT, K_PGUP, K_PGDN, K_HOME, K_END,
    K_ENTER, K_ESC, K_BS, K_REDRAW, K_QUIT, K_EOF
};

static struct termios        g_saved;
static volatile sig_atomic_t g_raw;

static void out_all(const char *p, size_t n) {
    while (n) {
        ssize_t k = write(STDOUT_FILENO, p, n);
        if (k < 0) {
            if (errno == EINTR) continue;
            return;
        }
        p += k;
        n -= (size_t)k;
    }
}

/* Back to the normal screen and the terminal settings we found. Safe in a signal handler. */
static void term_leave(void) {
    if (!g_raw) return;
    g_raw = 0;
    static const char s[] = "\x1b[0m\x1b[?25h\x1b[?1049l";
    out_all(s, sizeof s - 1);
    tcsetattr(STDIN_FILENO, TCSAFLUSH, &g_saved);
}

static void on_fatal_signal(int sig) {
    term_leave();
    _exit(128 + sig);
}

static void on_resize(int sig) { (void)sig; }   /* only has to interrupt poll() */

static void term_enter(void) {
    if (tcgetattr(STDIN_FILENO, &g_saved) != 0) die(EXIT_FAILURE, "cannot read the terminal settings");
    struct termios raw = g_saved;
    raw.c_iflag &= (tcflag_t) ~(IXON | ICRNL | BRKINT | INPCK | ISTRIP);
    raw.c_oflag &= (tcflag_t) ~OPOST;
    raw.c_lflag &= (tcflag_t) ~(ECHO | ICANON | ISIG | IEXTEN);
    raw.c_cc[VMIN] = 1;
    raw.c_cc[VTIME] = 0;
    if (tcsetattr(STDIN_FILENO, TCSAFLUSH, &raw) != 0) die(EXIT_FAILURE, "cannot set up the terminal");
    g_raw = 1;
    atexit(term_leave);

    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sigemptyset(&sa.sa_mask);
    sa.sa_handler = on_fatal_signal;
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGHUP, &sa, NULL);
#ifdef SIGWINCH
    sa.sa_handler = on_resize;   /* no SA_RESTART: the key loop redraws */
    sigaction(SIGWINCH, &sa, NULL);
#else
    (void)on_resize;
#endif
    static const char s[] = "\x1b[?1049h\x1b[?25l";
    out_all(s, sizeof s - 1);
}

static void term_size(int *rows, int *cols) {
    *rows = 24;
    *cols = 80;
#ifdef TIOCGWINSZ
    struct winsize ws;
    if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0 && ws.ws_row > 0 && ws.ws_col > 0) {
        *rows = ws.ws_row;
        *cols = ws.ws_col;
    }
#endif
}

/* One input byte; -1 on a timeout, -2 at the end of input, -3 when a signal arrived. */
static int byte_in(int timeout_ms) {
    struct pollfd pf = { STDIN_FILENO, POLLIN, 0 };
    int n = poll(&pf, 1, timeout_ms);
    if (n == 0) return -1;
    if (n < 0) return errno == EINTR ? -3 : -2;
    unsigned char ch;
    ssize_t k = read(STDIN_FILENO, &ch, 1);
    if (k == 1) return ch;
    return k < 0 && errno == EINTR ? -3 : -2;
}

static int term_key(void) {
    int c = byte_in(-1);
    if (c == -3) return K_REDRAW;
    if (c < 0) return K_EOF;
    if (c == '\r' || c == '\n') return K_ENTER;
    if (c == 0x7f || c == 0x08) return K_BS;
    if (c == 0x03) return K_QUIT;      /* Ctrl-C */
    if (c == 0x0c) return K_REDRAW;    /* Ctrl-L */
    if (c != 0x1b) return c < 0x20 ? K_NONE : c;
    c = byte_in(50);
    if (c < 0) return K_ESC;
    if (c != '[' && c != 'O') return K_NONE;
    int num = 0, fin;
    bool first = true;
    for (;;) {
        fin = byte_in(50);
        if (fin < 0) return K_NONE;
        if (fin >= '0' && fin <= '9') {
            if (first && num < 1000) num = num * 10 + (fin - '0');
        } else if (fin == ';') {
            first = false;
        } else {
            break;
        }
    }
    switch (fin) {
    case 'A': return K_UP;
    case 'B': return K_DOWN;
    case 'C': return K_RIGHT;
    case 'D': return K_LEFT;
    case 'H': return K_HOME;
    case 'F': return K_END;
    case '~':
        if (num == 1 || num == 7) return K_HOME;
        if (num == 4 || num == 8) return K_END;
        if (num == 5) return K_PGUP;
        if (num == 6) return K_PGDN;
        return K_NONE;
    default: return K_NONE;
    }
}

/* ---- the screen: rows of text, built whole and then written ------------------- */

enum { S_BOLD = 1, S_DIM = 2, S_REV = 4 };

typedef struct frame {
    int  rows, cols;
    int  cap;       /* rows allocated */
    str *line;
    int *used;      /* columns filled in each row */
    bool styled;    /* false for --play: no escape sequences */
} frame;

static frame g_fr;

static void fr_begin(int rows, int cols, bool styled) {
    frame *f = &g_fr;
    if (rows > f->cap) {
        f->line = (str *)xrealloc(f->line, (size_t)rows * sizeof *f->line);
        f->used = (int *)xrealloc(f->used, (size_t)rows * sizeof *f->used);
        memset(f->line + f->cap, 0, (size_t)(rows - f->cap) * sizeof *f->line);
        f->cap = rows;
    }
    for (int i = 0; i < rows; i++) {
        f->line[i].n = 0;
        if (f->line[i].p) f->line[i].p[0] = '\0';
        f->used[i] = 0;
    }
    f->rows = rows;
    f->cols = cols;
    f->styled = styled;
}

/* Length of the UTF-8 sequence at p, or 0 if it is not one we will send to a terminal
 * (malformed, or a C1 control character). */
static size_t u8_len(const uint8_t *p, size_t n) {
    uint8_t c = p[0];
    if (c < 0x80) return 1;
    size_t need = c >= 0xC2 && c <= 0xDF ? 2 : c >= 0xE0 && c <= 0xEF ? 3 : c >= 0xF0 && c <= 0xF4 ? 4 : 0;
    if (!need || n < need) return 0;
    for (size_t i = 1; i < need; i++)
        if ((p[i] & 0xC0) != 0x80) return 0;
    if (c == 0xC2 && p[1] < 0xA0) return 0;
    return need;
}

/* Columns that fr_put uses for the text: one per character. */
static int u8_cols(const char *s, size_t n) {
    int w = 0;
    for (size_t i = 0; i < n; w++) {
        size_t k = u8_len((const uint8_t *)s + i, n - i);
        i += k ? k : 1;
    }
    return w;
}

/* Append text to a row, in at most maxw columns; text that does not fit ends in "…".
 * Control characters and bytes that are not UTF-8 never reach the terminal. Returns the
 * columns used. */
static int fr_put(int row, int style, const char *s, size_t n, int maxw) {
    frame *f = &g_fr;
    if (row < 0 || row >= f->rows) return 0;
    int avail = f->cols - f->used[row];
    if (maxw < avail) avail = maxw;
    if (avail <= 0 || !n) return 0;
    str *l = &f->line[row];
    bool st = f->styled && style;
    if (st) s_printf(l, "\x1b[0%s%s%sm", style & S_BOLD ? ";1" : "", style & S_DIM ? ";2" : "", style & S_REV ? ";7" : "");
    const uint8_t *p = (const uint8_t *)s;
    size_t i = 0, last = l->n;
    int w = 0;
    while (i < n && w < avail) {
        size_t k = u8_len(p + i, n - i);
        last = l->n;
        if (k == 1 && (p[i] < 0x20 || p[i] == 0x7f)) s_putn(l, p[i] == '\t' ? " " : "?", 1);
        else if (k) s_putn(l, (const char *)p + i, k);
        else s_putn(l, "?", 1);
        i += k ? k : 1;
        w++;
    }
    if (i < n) {
        l->n = last;
        l->p[last] = '\0';
        s_puts(l, "\xe2\x80\xa6");
    }
    if (st) s_puts(l, "\x1b[0m");
    f->used[row] += w;
    return w;
}

static int fr_puts(int row, int style, const char *s) { return fr_put(row, style, s, strlen(s), INT_MAX); }

TOOL_PRINTF(3, 4) static void fr_printf(int row, int style, const char *fmt, ...) {
    str s = { 0 };
    char tmp[1024];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(tmp, sizeof tmp, fmt, ap);
    va_end(ap);
    if (n < 0) return;
    s_putn(&s, tmp, (size_t)n < sizeof tmp ? (size_t)n : sizeof tmp - 1);
    fr_put(row, style, s.p, s.n, INT_MAX);
    free(s.p);
}

/* Fill a row with spaces up to a column (the whole row for a column past its end). */
static void fr_fill(int row, int style, int to_col) {
    frame *f = &g_fr;
    if (row < 0 || row >= f->rows) return;
    if (to_col > f->cols) to_col = f->cols;
    while (f->used[row] < to_col) {
        int k = to_col - f->used[row];
        fr_put(row, style, "                                ", (size_t)(k < 32 ? k : 32), k);
    }
}

static void fr_rule(int row) {
    str s = { 0 };
    for (int i = 0; i < g_fr.cols; i++) s_putn(&s, "\xe2\x94\x80", 3);
    fr_put(row, S_DIM, s.p, s.n, INT_MAX);
    free(s.p);
}

/* Write the frame: to the terminal (with the cursor at cur_row, cur_col if cur_row >= 0),
 * or as plain text. */
static void fr_flush(bool tty, int cur_row, int cur_col) {
    frame *f = &g_fr;
    str out = { 0 };
    if (tty) s_puts(&out, "\x1b[?25l");
    for (int i = 0; i < f->rows; i++) {
        str *l = &f->line[i];
        if (tty) {
            s_printf(&out, "\x1b[%d;1H", i + 1);
            s_putn(&out, l->p ? l->p : "", l->n);
            s_puts(&out, "\x1b[K");
        } else {
            size_t n = l->n;
            while (n && l->p[n - 1] == ' ') n--;
            s_putn(&out, l->p ? l->p : "", n);
            s_putn(&out, "\n", 1);
        }
    }
    if (tty && cur_row >= 0) s_printf(&out, "\x1b[%d;%dH\x1b[?25h", cur_row + 1, cur_col + 1);
    out_all(out.p, out.n);
    free(out.p);
}

/* ---- state --------------------------------------------------------------------------- */

/* An entry of the file list. */
typedef struct fent {
    char    *name;
    bool     dir;
    uint64_t size;
    uint8_t  flags;   /* a container's flags byte */
} fent;

/* A present property of the object being listed. */
typedef struct kid {
    const char *key;
    uint16_t    id;
    bzon_cursor c;
} kid;

enum { L_OBJECT, L_ARRAY, L_MAP, L_SINGLE };

/* One object, array or map of the open container, listed row by row. L_SINGLE is a root
 * that is none of them (or is null): a list of that one value. */
typedef struct level {
    bzon_cursor c;
    int         kind;
    uint64_t    n;          /* rows */
    uint64_t    sel, top;
    kid        *kids;       /* L_OBJECT */
    size_t      path_len;   /* length of archive.path_to at this level */
    bzon_status err;        /* the object's key blocks could not all be read */
} level;

typedef struct row {
    bzon_cursor c;
    const char *key;        /* object member or map entry, else NULL; key_len bytes */
    size_t      key_len;
    char        num[24];    /* the text of an integer map key, when `key` points here */
    bool        has_id;     /* an object member: */
    uint16_t    id;         /* its key identifier */
    uint64_t    index;
    bool        ok;         /* false: the element could not be read */
} row;

typedef struct archive {
    char        *path;
    uint8_t     *data;      /* the mapped file */
    size_t       len;
    bzon_reader *r;
    uint8_t      flags;
    int          checked;   /* 0 not validated, 1 valid, 2 invalid */
    char         problem[512];
    level       *lv;
    size_t       depth;     /* lv[depth - 1] is on screen */
    str          path_to;   /* JSON pointer to lv[depth - 1] */
} archive;

/* A string shown as text, or a blob shown as a hex dump. */
typedef struct viewer {
    bzon_cursor    c;
    bool           blob;
    const uint8_t *p;
    size_t         n;
    void          *owned;   /* inflated copy, if the value is compressed */
    char          *path;
    uint64_t       top;
    size_t        *starts;  /* text: where each wrapped line starts, plus the end */
    size_t         nlines;
    int            wrap;    /* the width `starts` was computed for */
} viewer;

enum { V_FILES, V_ARCHIVE, V_VALUE };
enum { P_NONE, P_EXTRACT, P_OVERWRITE };

typedef struct app {
    const char   *alm_path;
    bzon_almanac *alm;
    uint64_t      max_size;
    int           rows, cols;
    bool          tty;
    const char   *play;     /* scripted keys still to run, or NULL */
    int           view;

    char    *cwd;
    fent    *ents;
    size_t   nents;
    uint64_t fsel, ftop;
    size_t   matching, others;   /* BZON files for this almanac, and for other ones */
    bool     dotfiles;

    archive ar;
    viewer  vw;

    char        msg[600];
    bool        msg_err;
    int         prompt;
    str         input;
    bzon_cursor xc;         /* the value being extracted */
} app;

TOOL_PRINTF(3, 4) static void set_msg(app *a, bool err, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(a->msg, sizeof a->msg, fmt, ap);
    va_end(ap);
    a->msg_err = err;
}

/* ---- the file list -------------------------------------------------------------------- */

/* Is the file a container? 0 no, 1 yes and written with this almanac, 2 yes but with
 * another almanac (or in a format version this tool does not read). */
static int probe(const app *a, const char *path, uint8_t *flags) {
    uint8_t h[BZON_HEADER_SIZE];
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    size_t n = fread(h, 1, sizeof h, f);
    fclose(f);
    if (n != sizeof h || h[0] != 0x2C || h[1] != 0xB0) return 0;
    *flags = h[5];
    return h[2] == BZON_FORMAT_VERSION && bzon_get_le(h + 3, 2) == bzon_almanac_id(a->alm) &&
           bzon_get_le(h + BZON_HEADER_FINGERPRINT, 4) == bzon_almanac_fingerprint(a->alm) ? 1 : 2;
}

static int fent_cmp(const void *x, const void *y) {
    const fent *a = (const fent *)x, *b = (const fent *)y;
    if (a->dir != b->dir) return a->dir ? -1 : 1;
    return strcmp(a->name, b->name);
}

static char *get_cwd(void) {
    for (size_t n = 256;; n *= 2) {
        char *b = (char *)xrealloc(NULL, n);
        if (getcwd(b, n)) return b;
        free(b);
        if (errno != ERANGE) return s_dup(".");
    }
}

/* List the current directory, and select the entry called `select` if there is one. */
static void files_scan(app *a, const char *select) {
    for (size_t i = 0; i < a->nents; i++) free(a->ents[i].name);
    a->nents = a->matching = a->others = 0;
    a->fsel = a->ftop = 0;
    free(a->cwd);
    a->cwd = get_cwd();
    size_t cap = 0;
    DIR *d = opendir(".");
    if (!d) {
        set_msg(a, true, "cannot list %s: %s", a->cwd, strerror(errno));
    } else {
        struct dirent *de;
        while ((de = readdir(d)) != NULL) {
            const char *name = de->d_name;
            if (!strcmp(name, ".") || !strcmp(name, "..") || (name[0] == '.' && !a->dotfiles)) continue;
            struct stat sb;
            if (stat(name, &sb) != 0) continue;
            fent e = { NULL, S_ISDIR(sb.st_mode), (uint64_t)sb.st_size, 0 };
            if (!e.dir) {
                if (!S_ISREG(sb.st_mode)) continue;
                int kind = probe(a, name, &e.flags);
                if (kind == 2) a->others++;
                if (kind != 1) continue;
                a->matching++;
            }
            e.name = s_dup(name);
            if (a->nents == cap) {
                cap = cap ? cap * 2 : 64;
                a->ents = (fent *)xrealloc(a->ents, cap * sizeof *a->ents);
            }
            a->ents[a->nents++] = e;
        }
        closedir(d);
    }
    if (a->nents) qsort(a->ents, a->nents, sizeof *a->ents, fent_cmp);
    if (strcmp(a->cwd, "/") != 0) {   /* ".." comes first */
        a->ents = (fent *)xrealloc(a->ents, (a->nents + 1) * sizeof *a->ents);
        memmove(a->ents + 1, a->ents, a->nents * sizeof *a->ents);
        fent up = { s_dup(".."), true, 0, 0 };
        a->ents[0] = up;
        a->nents++;
    }
    for (size_t i = 0; select && i < a->nents; i++)
        if (!strcmp(a->ents[i].name, select)) a->fsel = i;
}

/* ---- an open container --------------------------------------------------------------- */

static uint64_t offset_of(const archive *ar, bzon_cursor c) { return (uint64_t)(c.payload - ar->r->base); }

static bool is_container(bzon_cursor c) {
    bzon_type t = bzon_cursor_type(c);
    return (t == BZON_ARRAY || t == BZON_OBJECT || t == BZON_MAP) && !bzon_cursor_is_null(c);
}

static bool is_bytes(bzon_cursor c) {
    bzon_type t = bzon_cursor_type(c);
    return (t == BZON_STRING || t == BZON_BLOB) && !bzon_cursor_is_null(c);
}

static void level_push(archive *ar, bzon_cursor c) {
    ar->lv = (level *)xrealloc(ar->lv, (ar->depth + 1) * sizeof *ar->lv);
    level *lv = &ar->lv[ar->depth++];
    memset(lv, 0, sizeof *lv);
    lv->c = c;
    lv->path_len = ar->path_to.n;
    if (!is_container(c)) {
        lv->kind = L_SINGLE;
        lv->n = 1;
    } else if (bzon_cursor_type(c) == BZON_ARRAY) {
        lv->kind = L_ARRAY;
        lv->n = bzon_cursor_count(c);
    } else if (bzon_cursor_type(c) == BZON_MAP) {   /* entries are read as they are shown */
        lv->kind = L_MAP;
        lv->n = bzon_cursor_count(c);
    } else {
        lv->kind = L_OBJECT;
        bzon_iter it = bzon_iter_begin(c);
        size_t cap = 0;
        kid k;
        while (bzon_iter_next(&it, &k.key, &k.c)) {
            k.id = (uint16_t)it.index;
            if (lv->n == cap) {
                cap = cap ? cap * 2 : 16;
                lv->kids = (kid *)xrealloc(lv->kids, cap * sizeof *lv->kids);
            }
            lv->kids[lv->n++] = k;
        }
        lv->err = bzon_iter_status(&it);
    }
}

static void level_pop(archive *ar) {
    free(ar->lv[--ar->depth].kids);
    ar->path_to.n = ar->depth ? ar->lv[ar->depth - 1].path_len : 0;
    if (ar->path_to.p) ar->path_to.p[ar->path_to.n] = '\0';
}

static bool level_row(const level *lv, uint64_t i, row *out) {
    memset(out, 0, sizeof *out);
    if (i >= lv->n) return false;
    out->index = i;
    out->ok = true;
    if (lv->kind == L_SINGLE) {
        out->c = lv->c;
    } else if (lv->kind == L_OBJECT) {
        out->c = lv->kids[i].c;
        out->key = lv->kids[i].key;
        out->key_len = strlen(out->key);
        out->has_id = true;
        out->id = lv->kids[i].id;
    } else if (lv->kind == L_MAP) {
        bzon_cursor kc;
        out->ok = bzon_cursor_map_entry_at(lv->c, i, &kc, &out->c) == BZON_OK;
        if ((!out->ok && bzon_cursor_map_entry_at(lv->c, i, &kc, NULL) != BZON_OK) ||
            !tool_map_key_text(kc, out->num, &out->key, &out->key_len))
            out->key = NULL;
    } else {
        out->ok = bzon_cursor_index(lv->c, i, &out->c) == BZON_OK;
    }
    return true;
}

/* Append the row's reference token to a JSON pointer. */
static void path_add(str *path, const level *lv, const row *r) {
    if (lv->kind == L_SINGLE) return;
    if (!r->key) {
        s_printf(path, "/%llu", (unsigned long long)r->index);
        return;
    }
    s_putn(path, "/", 1);
    for (const char *p = r->key, *end = p + r->key_len; p < end; p++) {
        if (*p == '~') s_puts(path, "~0");
        else if (*p == '/') s_puts(path, "~1");
        else s_putn(path, p, 1);
    }
}

static void archive_validate(app *a) {
    archive *ar = &a->ar;
    bzon_decode_opts o;
    memset(&o, 0, sizeof o);
    o.max_uncompressed_size = a->max_size;
    o.validate = true;
    bzon_reader *r;
    bzon_error e;
    if (bzon_reader_open(a->alm, ar->data, ar->len, &o, NULL, &r, &e) == BZON_OK) {
        bzon_reader_close(r);
        ar->checked = 1;
        return;
    }
    ar->checked = 2;
    const char *what = e.message, *generic = "malformed container: ";
    if (!strncmp(what, generic, strlen(generic))) what += strlen(generic);
    snprintf(ar->problem, sizeof ar->problem, "%s (%s%s%sbyte %llu)", what, e.path[0] ? "at " : "", e.path,
             e.path[0] ? ", " : "", (unsigned long long)e.offset);
}

static void archive_close(app *a) {
    archive *ar = &a->ar;
    while (ar->depth) level_pop(ar);
    free(ar->lv);
    free(ar->path_to.p);
    bzon_reader_close(ar->r);
    if (ar->data) munmap(ar->data, ar->len);
    free(ar->path);
    memset(ar, 0, sizeof *ar);
}

/* Map and open a container. On failure, `why` says what is wrong with it. */
static bool archive_open(app *a, const char *path, char *why, size_t why_size) {
    archive *ar = &a->ar;
    memset(ar, 0, sizeof *ar);
    int fd = open(path, O_RDONLY);
    struct stat sb;
    if (fd < 0 || fstat(fd, &sb) != 0) {
        snprintf(why, why_size, "cannot open %s: %s", path, strerror(errno));
        if (fd >= 0) close(fd);
        return false;
    }
    if (!S_ISREG(sb.st_mode) || sb.st_size < (off_t)BZON_HEADER_SIZE) {
        snprintf(why, why_size, "%s: not a BZON container", path);
        close(fd);
        return false;
    }
    size_t len = (size_t)sb.st_size;
    void *map = mmap(NULL, len, PROT_READ, MAP_PRIVATE, fd, 0);
    int map_errno = errno;
    close(fd);
    if (map == MAP_FAILED) {
        snprintf(why, why_size, "cannot map %s: %s", path, strerror(map_errno));
        return false;
    }
    bzon_decode_opts o;
    memset(&o, 0, sizeof o);
    o.max_uncompressed_size = a->max_size;
    bzon_error e;
    bzon_reader *r;
    if (bzon_reader_open(a->alm, map, len, &o, NULL, &r, &e) != BZON_OK) {
        snprintf(why, why_size, "%s: %s", path, e.message);
        munmap(map, len);
        return false;
    }
    ar->path = s_dup(path);
    ar->data = (uint8_t *)map;
    ar->len = len;
    ar->r = r;
    ar->flags = ar->data[5];
    level_push(ar, bzon_root(r));
    if (len <= AUTO_VALIDATE_MAX) archive_validate(a);
    return true;
}

/* ---- describing values ---------------------------------------------------------------- */

static uint64_t object_keys(bzon_cursor c) {
    bzon_iter it = bzon_iter_begin(c);
    uint64_t n = 0;
    while (bzon_iter_next(&it, NULL, NULL)) n++;
    return n;
}

/* Bytes of a compressed string or blob as they are stored: the zlib stream. */
static uint64_t stored_size(const archive *ar, bzon_cursor c) {
    uint64_t head = 1 + (uint64_t)ar->r->w;   /* codec tag, uncompressed size */
    return c.size > head ? c.size - head : 0;
}

/* The row's value in one line. */
static void value_text(const archive *ar, bzon_cursor c, str *d) {
    bzon_type type = bzon_cursor_type(c);
    if (bzon_cursor_is_null(c)) {
        s_puts(d, "null");
        return;
    }
    switch (type) {
    case BZON_BOOL: {
        bool b;
        if (bzon_cursor_bool(c, &b) == BZON_OK) s_puts(d, b ? "true" : "false");
        else s_puts(d, "(invalid byte)");
        break;
    }
    case BZON_U8: case BZON_U16: case BZON_U32: case BZON_U64: {
        uint64_t u = 0;
        bzon_cursor_uint(c, &u);
        s_printf(d, "%llu", (unsigned long long)u);
        break;
    }
    case BZON_S8: case BZON_S16: case BZON_S32: case BZON_S64: {
        int64_t i = 0;
        bzon_cursor_int(c, &i);
        s_printf(d, "%lld", (long long)i);
        break;
    }
    case BZON_F16: case BZON_F32: case BZON_F64: {
        double v = 0;
        bzon_cursor_double(c, &v);
        /* the shortest text that reads back as the same f32 or f64 */
        char num[40];
        for (int prec = 1; prec <= 17; prec++) {
            snprintf(num, sizeof num, "%.*g", prec, v);
            if (type == BZON_F64 ? strtod(num, NULL) == v : strtof(num, NULL) == (float)v) break;
        }
        s_puts(d, v != v ? "NaN" : num);
        break;
    }
    case BZON_ENUM: {
        uint32_t i;
        const char *name;
        if (bzon_cursor_enum(c, &i, &name) == BZON_OK) s_printf(d, "\"%s\" (%u)", name, i);
        else s_puts(d, "(index out of range)");
        break;
    }
    case BZON_STRING:
    case BZON_BLOB: {
        uint64_t usize = 0;
        if (bzon_cursor_data_size(c, &usize) != BZON_OK) {
            s_puts(d, "(malformed)");
            break;
        }
        bool z = bzon_cursor_is_compressed(c);
        if (z) s_printf(d, "zlib %llu -> %llu bytes", (unsigned long long)stored_size(ar, c), (unsigned long long)usize);
        else if (type == BZON_BLOB) s_printf(d, "%llu bytes", (unsigned long long)usize);
        if (type == BZON_STRING) {
            const char *s;
            size_t len;
            void *m;
            if (!z && bzon_cursor_string(c, &s, &len) == BZON_OK) {
                tool_preview(d, (const uint8_t *)s, len, 200);
            } else if (z && usize <= PREVIEW_INFLATE_MAX && bzon_cursor_data_alloc(c, &m, &len) == BZON_OK) {
                s_puts(d, "  ");
                tool_preview(d, (const uint8_t *)m, len, 200);
                bzon_free(ar->r, m, len);
            }
        } else if (!z) {
            const void *p;
            size_t len;
            if (bzon_cursor_blob(c, &p, &len) == BZON_OK && len) {
                s_puts(d, " ");
                for (size_t i = 0; i < len && i < 8; i++) s_printf(d, " %02x", ((const uint8_t *)p)[i]);
                if (len > 8) s_puts(d, " ...");
            }
        }
        break;
    }
    case BZON_ARRAY: {
        uint64_t n = bzon_cursor_count(c);
        s_printf(d, "[%llu element%s]", (unsigned long long)n, n == 1 ? "" : "s");
        break;
    }
    case BZON_OBJECT: {
        uint64_t n = object_keys(c);
        s_printf(d, "{%llu key%s}", (unsigned long long)n, n == 1 ? "" : "s");
        break;
    }
    case BZON_MAP: {
        uint64_t n = bzon_cursor_count(c);
        s_printf(d, "{%llu entr%s}", (unsigned long long)n, n == 1 ? "y" : "ies");
        break;
    }
    default: break;
    }
}

/* What the almanac says about the value: "string, nullable, compress, length 20". */
static void schema_text(bzon_cursor c, str *d) {
    const bzal_node *t = cur_node(&c);
    s_puts(d, tool_type_names[t->type]);
    if (t->type == BZON_ENUM) s_printf(d, " of %u", t->count);
    if (t->type == BZON_MAP && bzal_map_key(c.reader->a, t)->type != BZON_STRING)
        s_printf(d, " with %s keys", tool_type_names[bzal_map_key(c.reader->a, t)->type]);
    if (t->flags & BZAL_F_EFF_NULLABLE) s_puts(d, ", nullable");
    if (t->flags & BZAL_F_COMPRESS) s_puts(d, ", compress");
    if (t->flags & BZAL_F_HAS_LENGTH) s_printf(d, ", length %llu", (unsigned long long)t->length);
    if ((t->flags & BZAL_F_INNER_FIXED) && t->type >= BZON_STRING)
        s_printf(d, ", fixed size %llu", (unsigned long long)t->size);
}

/* How the value is stored: compression for strings and blobs, layout for containers.
 * Returns the label for it. */
static const char *storage_text(const archive *ar, bzon_cursor c, str *d) {
    const bzal_node *t = cur_node(&c);
    if (bzon_cursor_is_null(c)) {
        s_puts(d, "a presence tag only");
        return "stored";
    }
    if (t->type == BZON_STRING || t->type == BZON_BLOB) {
        uint64_t usize = 0;
        if (bzon_cursor_data_size(c, &usize) != BZON_OK) {
            s_puts(d, "malformed");
        } else if (bzon_cursor_is_compressed(c)) {
            uint64_t z = stored_size(ar, c);
            s_printf(d, "compressed (zlib): %llu bytes stored, %llu inflated", (unsigned long long)z,
                     (unsigned long long)usize);
            if (usize) s_printf(d, " (%.0f%%)", 100.0 * (double)z / (double)usize);
        } else {
            s_printf(d, "not compressed, %llu bytes%s", (unsigned long long)usize,
                     (t->flags & BZAL_F_COMPRESS) ? " (the almanac allows compression)" : "");
        }
        return "stored";
    }
    if (t->type == BZON_ARRAY) {
        uint64_t n = bzon_cursor_count(c);
        s_printf(d, "%llu element%s, %s", (unsigned long long)n, n == 1 ? "" : "s",
                 (t->flags & BZAL_F_PACKED) ? "packed (no offset table)" : "offset table");
        return "layout";
    }
    if (t->type == BZON_MAP) {
        uint64_t n = bzon_cursor_count(c);
        s_printf(d, "%llu entr%s, %s", (unsigned long long)n, n == 1 ? "y" : "ies",
                 (t->flags & BZAL_F_PACKED) ? "packed values" : "value table");
        return "layout";
    }
    if (t->type == BZON_OBJECT) {
        s_printf(d, "%llu of %u keys present", (unsigned long long)object_keys(c), t->count);
        return "layout";
    }
    s_printf(d, "%llu byte%s, little-endian", (unsigned long long)c.size, c.size == 1 ? "" : "s");
    return "stored";
}

static bool key_required(const bzon_almanac *a, uint16_t id) {
    const bzal_prop *p = (const bzal_prop *)(const void *)(a->block + bzal_keys(a)[id].prop);
    return p->required != 0;
}

/* The bytes of a string or blob, inflated into *owned (bzon_free it) if compressed. */
static bzon_status value_bytes(bzon_cursor c, const uint8_t **p, size_t *n, void **owned) {
    *owned = NULL;
    bzon_status st;
    if (bzon_cursor_is_compressed(c)) {
        st = bzon_cursor_data_alloc(c, owned, n);
        *p = (const uint8_t *)*owned;
    } else if (bzon_cursor_type(c) == BZON_BLOB) {
        const void *v = NULL;
        st = bzon_cursor_blob(c, &v, n);
        *p = (const uint8_t *)v;
    } else {
        const char *s = NULL;
        st = bzon_cursor_string(c, &s, n);
        *p = (const uint8_t *)s;
    }
    return st;
}

/* ---- the value viewer ---------------------------------------------------------------- */

static void viewer_close(app *a) {
    viewer *v = &a->vw;
    if (v->owned) bzon_free(a->ar.r, v->owned, v->n);
    free(v->path);
    free(v->starts);
    memset(v, 0, sizeof *v);
}

static bool viewer_open(app *a, bzon_cursor c, const char *path) {
    viewer *v = &a->vw;
    memset(v, 0, sizeof *v);
    bzon_status st = value_bytes(c, &v->p, &v->n, &v->owned);
    if (st != BZON_OK) {
        set_msg(a, true, "cannot read %s: %s", path, bzon_status_str(st));
        return false;
    }
    v->c = c;
    v->blob = bzon_cursor_type(c) == BZON_BLOB;
    v->path = s_dup(path);
    return true;
}

static void viewer_line(viewer *v, size_t *cap, size_t at) {
    if (v->nlines == *cap) {
        *cap = *cap ? *cap * 2 : 64;
        v->starts = (size_t *)xrealloc(v->starts, *cap * sizeof *v->starts);
    }
    v->starts[v->nlines++] = at;
}

/* Break the text into lines of at most `width` columns, after a space where there is one. */
static void viewer_wrap(viewer *v, int width) {
    if (v->starts && v->wrap == width) return;
    v->wrap = width;
    v->nlines = 0;
    size_t cap = 0, line = 0, brk = 0;   /* brk: just past the last space of this line */
    int col = 0, brk_col = 0;
    viewer_line(v, &cap, 0);
    for (size_t i = 0; i < v->n;) {
        if (v->p[i] == '\n') {
            line = brk = ++i;
            col = brk_col = 0;
            if (i < v->n) viewer_line(v, &cap, i);
            continue;
        }
        if (col == width) {
            bool at_space = brk > line;
            line = at_space ? brk : i;
            col = at_space ? col - brk_col : 0;
            brk = line;
            brk_col = 0;
            viewer_line(v, &cap, line);
        }
        size_t k = u8_len(v->p + i, v->n - i);
        i += k ? k : 1;
        col++;
        if (v->p[i - 1] == ' ') {
            brk = i;
            brk_col = col;
        }
    }
    viewer_line(v, &cap, v->n);   /* the end of the last line */
    v->nlines = v->n ? v->nlines - 1 : 0;
}

static int hex_per_line(const app *a) { return a->cols >= 78 ? 16 : 8; }

static uint64_t viewer_lines(app *a) {
    viewer *v = &a->vw;
    if (v->blob) {
        uint64_t per = (uint64_t)hex_per_line(a);
        return ((uint64_t)v->n + per - 1) / per;
    }
    viewer_wrap(v, a->cols - 2 > 8 ? a->cols - 2 : 8);
    return v->nlines;
}

/* ---- extracting ----------------------------------------------------------------------- */

/* Offer "<file>.<path with dots>.bin" (".txt" for a string) as the name to write. */
static void extract_begin(app *a, bzon_cursor c, const char *path) {
    if (!is_bytes(c)) {
        set_msg(a, true, "only strings and blobs can be written to a file");
        return;
    }
    a->xc = c;
    a->input.n = 0;
    const char *base = base_name(a->ar.path), *ext = extension(base);
    s_putn(&a->input, base, strlen(base) - strlen(ext));
    for (const char *p = path; *p; p++) s_putn(&a->input, *p == '/' ? "." : p, 1);
    s_puts(&a->input, bzon_cursor_type(c) == BZON_BLOB ? ".bin" : ".txt");
    a->prompt = P_EXTRACT;
}

static void extract_write(app *a) {
    const char *dest = a->input.p;
    const uint8_t *p;
    size_t n;
    void *owned;
    bzon_status st = value_bytes(a->xc, &p, &n, &owned);
    if (st != BZON_OK) {
        set_msg(a, true, "cannot read the value: %s", bzon_status_str(st));
        return;
    }
    FILE *f = fopen(dest, "wb");
    if (!f) {
        set_msg(a, true, "cannot create %s: %s", dest, strerror(errno));
    } else {
        bool ok = fwrite(p, 1, n, f) == n;
        ok = fclose(f) == 0 && ok;
        if (ok) {
            set_msg(a, false, "wrote %zu byte%s to %s", n, n == 1 ? "" : "s", dest);
        } else {
            set_msg(a, true, "cannot write %s: %s", dest, strerror(errno));
            remove(dest);
        }
    }
    if (owned) bzon_free(a->ar.r, owned, n);
}

/* A key typed at the "Write to" or "Overwrite?" prompt. */
static void prompt_key(app *a, int k) {
    if (a->prompt == P_OVERWRITE) {
        a->prompt = P_NONE;
        if (k == 'y' || k == 'Y') extract_write(a);
        else set_msg(a, false, "nothing written");
        return;
    }
    if (k == K_ESC) {
        a->prompt = P_NONE;
        set_msg(a, false, "nothing written");
    } else if (k == K_BS) {
        while (a->input.n && ((uint8_t)a->input.p[a->input.n - 1] & 0xC0) == 0x80) a->input.n--;
        if (a->input.n) a->input.n--;
        if (a->input.p) a->input.p[a->input.n] = '\0';
    } else if (k == K_ENTER) {
        if (!a->input.n) return;
        struct stat sb;
        if (stat(a->input.p, &sb) == 0) {
            if (S_ISDIR(sb.st_mode)) {
                set_msg(a, true, "%s is a folder", a->input.p);
                return;
            }
            a->prompt = P_OVERWRITE;
            return;
        }
        a->prompt = P_NONE;
        extract_write(a);
    } else if (k >= 0x20 && k < 0x100) {
        char ch = (char)k;
        s_putn(&a->input, &ch, 1);
    }
}

/* ---- drawing -------------------------------------------------------------------------- */

/* Keep the selection inside the `visible` rows that start at *top. */
static void scroll_to(uint64_t sel, uint64_t *top, int visible, uint64_t n) {
    uint64_t vis = visible > 0 ? (uint64_t)visible : 1;
    if (sel < *top) *top = sel;
    if (sel >= *top + vis) *top = sel - vis + 1;
    if (n <= vis) *top = 0;
    else if (*top > n - vis) *top = n - vis;
}

/* The two bottom rows: a message or prompt, and the keys. Sets the cursor for a prompt. */
static void draw_bottom(app *a, const char *status, const char *keys, int *cur_row, int *cur_col) {
    int r = a->rows - 2;
    *cur_row = -1;
    if (a->prompt == P_EXTRACT) {
        fr_puts(r, S_BOLD, " Write to: ");
        /* a long name scrolls so that its end, where the typing happens, stays visible */
        int room = a->cols - g_fr.used[r] - 1, w = u8_cols(a->input.p ? a->input.p : "", a->input.n);
        const char *s = a->input.p ? a->input.p : "";
        size_t n = a->input.n;
        while (w > room && n) {
            size_t k = u8_len((const uint8_t *)s, n);
            s += k ? k : 1;
            n -= k ? k : 1;
            w--;
        }
        fr_put(r, 0, s, n, INT_MAX);
        *cur_row = r;
        *cur_col = g_fr.used[r];
        keys = "enter write  esc cancel";
    } else if (a->prompt == P_OVERWRITE) {
        fr_printf(r, S_BOLD, " %s exists. Overwrite it? (y/n)", a->input.p);
        keys = "y overwrite  any other key cancels";
    } else if (a->msg[0]) {
        fr_printf(r, a->msg_err ? S_BOLD : 0, " %s%s", a->msg_err ? "error: " : "", a->msg);
    } else if (status) {
        fr_printf(r, S_DIM, " %s", status);
    }
    fr_printf(a->rows - 1, S_DIM, " %s", keys);
}

static void draw_files(app *a, int *cur_row, int *cur_col) {
    fr_puts(0, S_BOLD, " ibzon");
    fr_printf(0, S_DIM, " %s   BZON files for almanac 0x%04x, schema 0x%08x", BZON_TOOLS_VERSION,
              bzon_almanac_id(a->alm), bzon_almanac_fingerprint(a->alm));
    fr_printf(1, 0, " almanac  %s", a->alm_path);
    fr_printf(2, 0, " folder   %s", a->cwd);
    fr_rule(3);
    int top = 4, vis = a->rows - 6;
    scroll_to(a->fsel, &a->ftop, vis, a->nents);
    for (int i = 0; i < vis && a->ftop + (uint64_t)i < a->nents; i++) {
        size_t at = (size_t)a->ftop + (size_t)i;
        const fent *e = &a->ents[at];
        int st = at == a->fsel ? S_REV : 0, r = top + i;
        fr_puts(r, st, at == a->fsel ? "> " : "  ");
        if (e->dir) {
            fr_put(r, st | S_BOLD, e->name, strlen(e->name), a->cols - 4);
            fr_puts(r, st | S_BOLD, "/");
        } else {
            char info[96];
            snprintf(info, sizeof info, "%llu bytes  W=%u%s%s", (unsigned long long)e->size, 2u + ((e->flags >> 1) & 3u),
                     (e->flags & 0x01) ? "  zlib" : "", (e->flags & 0x10) ? "  CRC-32" : "");
            int iw = (int)strlen(info), nw = a->cols - 2 - iw - 3;
            fr_put(r, st, e->name, strlen(e->name), nw > 8 ? nw : 8);
            fr_fill(r, st, a->cols - iw - 1);
            fr_puts(r, st, info);
        }
        if (st) fr_fill(r, st, a->cols);
    }
    if (!a->matching) fr_puts(top + (int)(a->nents < (size_t)vis ? a->nents : 0), S_DIM, "  (no BZON files for this almanac here)");
    char status[200];
    int n = snprintf(status, sizeof status, "%zu BZON file%s for this almanac", a->matching, a->matching == 1 ? "" : "s");
    if (a->others && n > 0 && (size_t)n < sizeof status)
        snprintf(status + n, sizeof status - (size_t)n, "; %zu for other almanacs not shown", a->others);
    draw_bottom(a, status, "up/down move  enter open  left parent folder  . dotfiles  r rescan  q quit", cur_row,
                cur_col);
}

static void draw_container_header(app *a) {
    const archive *ar = &a->ar;
    unsigned w = ar->r->w, iw = ar->r->iw;
    bool z = ar->flags & 0x01, crc = ar->flags & 0x10;
    fr_puts(0, S_BOLD, " ibzon ");
    fr_puts(0, S_BOLD, ar->path);
    fr_printf(1, 0, " file     %zu bytes, format version %u, almanac 0x%04x, schema 0x%08x", ar->len, ar->data[2],
              bzon_almanac_id(a->alm), bzon_almanac_fingerprint(a->alm));
    fr_printf(2, 0, " widths   offsets W=%u, identifiers I=%u", w, iw);
    if (z)
        fr_printf(3, 0, " data     zlib, %zu -> %zu bytes; offsets below count in the inflated data",
                  ar->len - BZON_HEADER_SIZE - w, ar->r->data_size);
    else if (crc)
        fr_printf(3, 0, " data     not compressed, CRC-32 0x%08x", (unsigned)bzon_get_le(ar->data + ar->len - 4, 4));
    else
        fr_puts(3, 0, " data     not compressed, no checksum");
    if (ar->checked == 1) fr_puts(4, 0, " check    valid");
    else if (ar->checked == 2) fr_printf(4, S_BOLD, " check    INVALID: %s", ar->problem);
    else fr_puts(4, S_DIM, " check    not validated yet (press v)");
}

static void draw_archive(app *a, int *cur_row, int *cur_col) {
    archive *ar = &a->ar;
    level *lv = &ar->lv[ar->depth - 1];
    draw_container_header(a);

    /* Where we are, and what it is. */
    str d = { 0 };
    fr_printf(5, S_BOLD, " %s", ar->path_to.n ? ar->path_to.p : "/");
    if (lv->kind != L_SINGLE) {
        s_printf(&d, "  %s, ", tool_type_names[bzon_cursor_type(lv->c)]);
        storage_text(ar, lv->c, &d);
        s_printf(&d, ", %llu bytes at offset %llu", (unsigned long long)lv->c.size, (unsigned long long)offset_of(ar, lv->c));
        if (lv->err != BZON_OK) s_printf(&d, "; error: %s", bzon_status_str(lv->err));
        fr_puts(5, 0, d.p);
    }
    fr_rule(6);

    int top = 7, vis = a->rows - 16;
    scroll_to(lv->sel, &lv->top, vis, lv->n);
    int namew = 4;
    char num[32];
    for (int i = 0; i < vis; i++) {
        row r;
        if (!level_row(lv, lv->top + (uint64_t)i, &r)) break;
        int w = r.key ? u8_cols(r.key, r.key_len) : snprintf(num, sizeof num, "[%llu]", (unsigned long long)r.index);
        if (w > namew) namew = w;
    }
    if (namew > a->cols / 3) namew = a->cols / 3;
    row sel;
    memset(&sel, 0, sizeof sel);
    bool have_sel = false;
    for (int i = 0; i < vis; i++) {
        row r;
        uint64_t at = lv->top + (uint64_t)i;
        if (!level_row(lv, at, &r)) break;
        int st = at == lv->sel ? S_REV : 0, y = top + i;
        if (at == lv->sel) {
            sel = r;
            if (r.key == r.num) sel.key = sel.num;
            have_sel = true;
        }
        fr_puts(y, st, at == lv->sel ? "> " : "  ");
        if (r.key) {
            fr_put(y, st, r.key, r.key_len, namew);
        } else if (lv->kind == L_ARRAY) {
            snprintf(num, sizeof num, "[%llu]", (unsigned long long)r.index);
            fr_puts(y, st, num);
        } else {
            fr_puts(y, st, lv->kind == L_MAP ? "?" : "/");
        }
        fr_fill(y, st, 2 + namew + 2);
        d.n = 0;
        if (r.ok) {
            fr_puts(y, st | S_DIM, tool_type_names[bzon_cursor_type(r.c)]);
            fr_fill(y, st, 2 + namew + 2 + 8);
            value_text(ar, r.c, &d);
            fr_put(y, st | (is_container(r.c) ? S_BOLD : 0), d.p, d.n, INT_MAX);
        } else {
            fr_puts(y, st | S_BOLD, "(malformed: cannot be read)");
        }
        if (st) fr_fill(y, st, a->cols);
    }
    if (!lv->n) fr_puts(top, S_DIM, lv->kind == L_ARRAY ? "  (no elements)" : lv->kind == L_MAP ? "  (no entries)" : "  (no keys present)");

    /* Everything about the selected value. */
    int y = a->rows - 8;
    fr_rule(y++);
    if (have_sel && sel.ok) {
        str p = { 0 };
        s_putn(&p, ar->path_to.p ? ar->path_to.p : "", ar->path_to.n);
        path_add(&p, lv, &sel);
        fr_printf(y++, 0, " path     %s", p.n ? p.p : "/");
        free(p.p);

        d.n = 0;
        schema_text(sel.c, &d);
        if (sel.has_id) s_printf(&d, "; key %u, %s", sel.id, key_required(a->alm, sel.id) ? "required" : "optional");
        fr_printf(y++, 0, " schema   %s", d.p);

        if (bzon_cursor_is_null(sel.c))
            fr_printf(y++, 0, " payload  none (null), at offset %llu", (unsigned long long)offset_of(ar, sel.c));
        else
            fr_printf(y++, 0, " payload  %llu byte%s at offset %llu", (unsigned long long)sel.c.size,
                      sel.c.size == 1 ? "" : "s", (unsigned long long)offset_of(ar, sel.c));

        d.n = 0;
        const char *label = storage_text(ar, sel.c, &d);
        fr_printf(y++, 0, " %-8s %s", label, d.p);

        const char *about = bzal_str(a->alm, cur_node(&sel.c)->description);
        if (about) fr_printf(y++, 0, " about    %s", about);
    }
    free(d.p);

    char status[64];
    snprintf(status, sizeof status, "%llu of %llu", (unsigned long long)(lv->n ? lv->sel + 1 : 0), (unsigned long long)lv->n);
    draw_bottom(a, status, "up/down move  enter open  left back  x extract  v validate  c close  q quit",
                cur_row, cur_col);
}

static void draw_value(app *a, int *cur_row, int *cur_col) {
    viewer *v = &a->vw;
    fr_puts(0, S_BOLD, " ibzon ");
    fr_puts(0, S_BOLD, a->ar.path);
    fr_printf(1, S_BOLD, " %s", v->path[0] ? v->path : "/");
    str d = { 0 };
    s_puts(&d, "  ");
    schema_text(v->c, &d);
    fr_puts(1, 0, d.p);
    d.n = 0;
    storage_text(&a->ar, v->c, &d);
    fr_printf(2, 0, " stored   %s", d.p);
    free(d.p);
    fr_rule(3);

    int top = 4, vis = a->rows - 6;
    uint64_t lines = viewer_lines(a), last_top = lines > (uint64_t)vis ? lines - (uint64_t)vis : 0;
    if (v->top > last_top) v->top = last_top;
    if (!v->n) fr_puts(top, S_DIM, "  (empty)");
    for (int i = 0; i < vis && v->top + (uint64_t)i < lines; i++) {
        uint64_t ln = v->top + (uint64_t)i;
        int y = top + i;
        if (!v->blob) {
            size_t s = v->starts[ln], e = v->starts[ln + 1];
            if (e > s && v->p[e - 1] == '\n') e--;
            fr_puts(y, 0, " ");
            fr_put(y, 0, (const char *)v->p + s, e - s, INT_MAX);
            continue;
        }
        size_t per = (size_t)hex_per_line(a), off = (size_t)ln * per;
        char text[17];
        fr_printf(y, S_DIM, " %08zx ", off);
        for (size_t j = 0; j < per; j++) {
            if (j % 8 == 0) fr_puts(y, 0, " ");
            if (off + j < v->n) {
                uint8_t b = v->p[off + j];
                fr_printf(y, 0, "%02x ", b);
                text[j] = b >= 0x20 && b < 0x7f ? (char)b : '.';
            } else {
                fr_puts(y, 0, "   ");
                text[j] = ' ';
            }
        }
        fr_puts(y, S_DIM, " |");
        fr_put(y, 0, text, per, INT_MAX);
        fr_puts(y, S_DIM, "|");
    }
    char status[128];
    uint64_t shown = lines < v->top + (uint64_t)vis ? lines : v->top + (uint64_t)vis;
    snprintf(status, sizeof status, "%s %llu-%llu of %llu, %zu bytes", v->blob ? "rows" : "lines",
             (unsigned long long)(lines ? v->top + 1 : 0), (unsigned long long)shown, (unsigned long long)lines, v->n);
    draw_bottom(a, status, "up/down scroll  x extract  left back  c close  q quit", cur_row, cur_col);
}

static void draw(app *a, bool flush) {
    int cur_row = -1, cur_col = 0;
    fr_begin(a->rows, a->cols, a->tty);
    if (a->rows < 20 || a->cols < 60) {
        fr_puts(0, 0, "ibzon needs a window of at least 60 x 20");
        a->prompt = P_NONE;
    } else if (a->view == V_FILES) {
        draw_files(a, &cur_row, &cur_col);
    } else if (a->view == V_ARCHIVE) {
        draw_archive(a, &cur_row, &cur_col);
    } else {
        draw_value(a, &cur_row, &cur_col);
    }
    if (flush) fr_flush(a->tty, cur_row, cur_col);
}

/* ---- keys ----------------------------------------------------------------------------- */

/* Move a selection among n rows. Returns false if the key is not a movement. */
static bool move_sel(int k, uint64_t *sel, uint64_t n, int page_rows) {
    uint64_t page = page_rows > 1 ? (uint64_t)page_rows - 1 : 1;
    switch (k) {
    case K_UP: case 'k': if (*sel) --*sel; break;
    case K_DOWN: case 'j': if (*sel + 1 < n) ++*sel; break;
    case K_PGUP: *sel = *sel > page ? *sel - page : 0; break;
    case K_PGDN: case ' ': *sel = n && n - 1 - *sel > page ? *sel + page : n ? n - 1 : 0; break;
    case K_HOME: case 'g': *sel = 0; break;
    case K_END: case 'G': *sel = n ? n - 1 : 0; break;
    default: return false;
    }
    return true;
}

static void open_file(app *a, const char *name) {
    char why[700];
    if (!archive_open(a, name, why, sizeof why)) {
        set_msg(a, true, "%s", why);
        return;
    }
    a->view = V_ARCHIVE;
}

static void close_file(app *a) {
    char *name = s_dup(base_name(a->ar.path));
    if (a->view == V_VALUE) viewer_close(a);
    archive_close(a);
    a->view = V_FILES;
    files_scan(a, name);
    free(name);
}

static void enter_dir(app *a, const char *name) {
    char *from = !strcmp(name, "..") ? s_dup(base_name(a->cwd)) : NULL;
    if (chdir(name) != 0) set_msg(a, true, "cannot open %s: %s", name, strerror(errno));
    else files_scan(a, from);
    free(from);
}

static void files_key(app *a, int k) {
    if (move_sel(k, &a->fsel, a->nents, a->rows - 6)) return;
    const fent *e = a->fsel < a->nents ? &a->ents[a->fsel] : NULL;
    switch (k) {
    case K_ENTER: case K_RIGHT: case 'l':
        if (e && e->dir) enter_dir(a, e->name);
        else if (e) open_file(a, e->name);
        break;
    case K_LEFT: case 'h': case K_BS:
        if (strcmp(a->cwd, "/") != 0) enter_dir(a, "..");
        break;
    case '.':
        a->dotfiles = !a->dotfiles;
        /* fall through */
    case 'r': {
        char *name = e ? s_dup(e->name) : NULL;
        files_scan(a, name);
        free(name);
        break;
    }
    default: break;
    }
}

static void archive_key(app *a, int k) {
    archive *ar = &a->ar;
    level *lv = &ar->lv[ar->depth - 1];
    if (move_sel(k, &lv->sel, lv->n, a->rows - 16)) return;
    row r;
    bool have = level_row(lv, lv->sel, &r) && r.ok;
    str path = { 0 };
    s_putn(&path, ar->path_to.p ? ar->path_to.p : "", ar->path_to.n);
    if (have) path_add(&path, lv, &r);
    switch (k) {
    case K_ENTER: case K_RIGHT: case 'l':
        if (!have) break;
        if (is_container(r.c) && lv->kind != L_SINGLE) {
            path_add(&ar->path_to, lv, &r);
            level_push(ar, r.c);
        } else if (is_bytes(r.c)) {
            if (viewer_open(a, r.c, path.p)) a->view = V_VALUE;
        } else {
            set_msg(a, false, "nothing more to open: the value is shown in full");
        }
        break;
    case K_LEFT: case 'h': case K_BS: case K_ESC:
        if (ar->depth > 1) level_pop(ar);
        else close_file(a);
        break;
    case 'c':
        close_file(a);
        break;
    case 'x': case 'e':
        if (have) extract_begin(a, r.c, path.p);
        break;
    case 'v':
        archive_validate(a);
        if (ar->checked == 1) set_msg(a, false, "the container is valid");
        else set_msg(a, true, "the container is not valid: see \"check\" above");
        break;
    default: break;
    }
    free(path.p);
}

static void value_key(app *a, int k) {
    viewer *v = &a->vw;
    int vis = a->rows - 6;
    uint64_t lines = viewer_lines(a), tops = lines > (uint64_t)vis ? lines - (uint64_t)vis + 1 : 1;
    if (move_sel(k, &v->top, tops, vis)) return;
    switch (k) {
    case K_LEFT: case 'h': case K_BS: case K_ESC: case K_ENTER:
        viewer_close(a);
        a->view = V_ARCHIVE;
        break;
    case 'c':
        close_file(a);
        break;
    case 'x': case 'e':
        extract_begin(a, v->c, v->path);
        break;
    default: break;
    }
}

/* The next key of --play: a character, or a name in angle brackets. */
static int play_key(app *a) {
    static const struct { const char *name; int key; } names[] = {
        { "enter", K_ENTER }, { "esc", K_ESC }, { "up", K_UP }, { "down", K_DOWN }, { "left", K_LEFT },
        { "right", K_RIGHT }, { "pgup", K_PGUP }, { "pgdn", K_PGDN }, { "home", K_HOME }, { "end", K_END },
        { "bs", K_BS }, { "lt", '<' }
    };
    const char *p = a->play;
    if (!*p) return K_EOF;
    const char *end = *p == '<' ? strchr(p, '>') : NULL;
    if (end) {
        size_t n = (size_t)(end - p - 1);
        for (size_t i = 0; i < sizeof names / sizeof *names; i++)
            if (strlen(names[i].name) == n && !strncmp(names[i].name, p + 1, n)) {
                a->play = end + 1;
                return names[i].key;
            }
        die(EXIT_USAGE, "--play: unknown key %.*s", (int)n + 2, p);
    }
    a->play = p + 1;
    return (unsigned char)*p;
}

/* ---- main ----------------------------------------------------------------------------- */

static void usage(FILE *f) {
    fprintf(f,
            "usage: ibzon ALMANAC [FILE | DIRECTORY] [--max-size SIZE]\n"
            "\n"
            "Browse BZON files in the terminal. ALMANAC is a JSON almanac or a .bzal file.\n"
            "With a FILE, open it. Otherwise list the folders and the BZON files written with\n"
            "ALMANAC in DIRECTORY (default: the current directory), to pick one.\n"
            "  --max-size SIZE    limit on inflated data, e.g. 500M or 4G (default 1G)\n"
            "  --play KEYS        run KEYS as if typed, print the last screen as text and exit;\n"
            "                     keys are characters or names: <enter> <esc> <up> <down> <left>\n"
            "                     <right> <pgup> <pgdn> <home> <end> <bs> <lt>\n"
            "  --size COLSxROWS   screen size for --play (default 80x24)\n"
            "\n"
            "Keys: arrows (or h j k l) move, enter opens, left goes back, x writes a string\n"
            "or blob to a file, v validates, c closes the file, q quits.\n");
}

int main(int argc, char **argv) {
    g_prog = "ibzon";
    app a;
    memset(&a, 0, sizeof a);
    a.rows = 24;
    a.cols = 80;
    const char *pos[2], *size = NULL;
    int npos = 0;
    for (int i = 1; i < argc; i++) {
        const char *arg = argv[i];
        bool has_next = i + 1 < argc;
#define NEXT() (has_next ? argv[++i] : (die(EXIT_USAGE, "%s needs a value", arg), (const char *)NULL))
        if (!strcmp(arg, "--help") || !strcmp(arg, "-h")) { usage(stdout); return 0; }
        else if (!strcmp(arg, "--version")) { printf("ibzon %s\n", BZON_TOOLS_VERSION); return 0; }
        else if (!strcmp(arg, "--max-size")) a.max_size = tool_size_arg(arg, NEXT());
        else if (!strcmp(arg, "--play")) a.play = NEXT();
        else if (!strcmp(arg, "--size")) size = NEXT();
        else if (arg[0] == '-' && arg[1]) die(EXIT_USAGE, "unknown option %s", arg);
        else if (npos < 2) pos[npos++] = arg;
        else die(EXIT_USAGE, "too many arguments");
#undef NEXT
    }
    if (npos < 1) { usage(stderr); return EXIT_USAGE; }
    if (size) {
        char end;
        if (!a.play) die(EXIT_USAGE, "--size applies to --play");
        if (sscanf(size, "%dx%d%c", &a.cols, &a.rows, &end) != 2 || a.cols < 1 || a.cols > 1000 || a.rows < 1 ||
            a.rows > 1000)
            die(EXIT_USAGE, "--size needs COLSxROWS, such as 100x30");
    }
    a.tty = !a.play;
    if (a.tty && (!isatty(STDIN_FILENO) || !isatty(STDOUT_FILENO)))
        die(EXIT_USAGE, "needs a terminal (or --play KEYS, to print one screen)");

    a.alm_path = pos[0];
    a.alm = tool_load_almanac(a.alm_path);
    struct stat sb;
    if (npos == 2 && stat(pos[1], &sb) == 0 && S_ISDIR(sb.st_mode)) {
        if (chdir(pos[1]) != 0) die(EXIT_INVALID, "cannot open %s: %s", pos[1], strerror(errno));
        npos = 1;
    }
    if (npos == 2) {
        char why[700];
        if (!archive_open(&a, pos[1], why, sizeof why)) {
            fprintf(stderr, "%s: error: %s\n", g_prog, why);
            return EXIT_INVALID;
        }
        a.view = V_ARCHIVE;
    } else {
        a.view = V_FILES;
        files_scan(&a, NULL);
    }

    if (a.tty) term_enter();
    for (;;) {
        if (a.tty) term_size(&a.rows, &a.cols);
        draw(&a, a.tty);
        int k = a.tty ? term_key() : play_key(&a);
        if (k == K_EOF || k == K_QUIT) break;
        if (k == K_REDRAW || k == K_NONE) continue;
        a.msg[0] = '\0';
        if (a.prompt != P_NONE) prompt_key(&a, k);
        else if (k == 'q') break;
        else if (a.view == V_FILES) files_key(&a, k);
        else if (a.view == V_ARCHIVE) archive_key(&a, k);
        else value_key(&a, k);
    }
    if (a.tty) term_leave();
    else fr_flush(false, -1, 0);

    if (a.view == V_VALUE) viewer_close(&a);
    if (a.view != V_FILES) archive_close(&a);
    for (size_t i = 0; i < a.nents; i++) free(a.ents[i].name);
    free(a.ents);
    free(a.cwd);
    free(a.input.p);
    for (int i = 0; i < g_fr.cap; i++) free(g_fr.line[i].p);
    free(g_fr.line);
    free(g_fr.used);
    bzon_almanac_free(a.alm);
    return 0;
}
