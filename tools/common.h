/* Helpers shared by the command-line tools (bzonc, bzon, ibzon). */
#ifndef BZON_TOOLS_COMMON_H
#define BZON_TOOLS_COMMON_H

#include "bzon.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>

#ifndef BZON_TOOLS_VERSION
#define BZON_TOOLS_VERSION "0.0.0"
#endif

extern const char *g_prog;   /* program name for messages */

#if defined(__GNUC__) || defined(__clang__)
#ifdef __MINGW32__
#define TOOL_PRINTF(f, a) __attribute__((format(gnu_printf, f, a)))
#else
#define TOOL_PRINTF(f, a) __attribute__((format(printf, f, a)))
#endif
#define TOOL_NORETURN __attribute__((noreturn))
#elif defined(_MSC_VER)
#define TOOL_PRINTF(f, a)
#define TOOL_NORETURN __declspec(noreturn)
#else
#define TOOL_PRINTF(f, a)
#define TOOL_NORETURN
#endif

/* Print "prog: error: ..." and exit with `code`. */
TOOL_NORETURN TOOL_PRINTF(2, 3) void die(int code, const char *fmt, ...);
void *xrealloc(void *p, size_t n);

/* Growable NUL-terminated string. */
typedef struct str {
    char  *p;
    size_t n, cap;
} str;

void s_putn(str *s, const char *t, size_t n);
void s_puts(str *s, const char *t);
TOOL_PRINTF(2, 3) void s_printf(str *s, const char *fmt, ...);
char *s_dup(const char *t);

/* Call first in main: on Windows, stdin and stdout must not translate line endings. */
void binary_stdio(void);

/* Whole files; "-" is stdin or stdout. read_file dies with exit code 1 on failure. */
char *read_file(const char *path, size_t *len);
void  write_file(const char *path, const void *data, size_t len);

const char *base_name(const char *path);
const char *extension(const char *path);
bool        ends_with(const char *s, const char *suffix);

/* 1-based line and column of a byte offset in text. */
void line_col(const char *text, size_t len, uint64_t offset, unsigned *line, unsigned *col);

/* Report an error in a text input as "file:line:col: error: message (at path)". The
 * "line L, column C: " prefix the library puts on parse errors is not repeated. */
void report_text_error(const char *file, const char *text, size_t len, const bzon_error *e);

/* A --max-size style argument: a positive byte count with an optional K, M or G (powers
 * of 1024). Dies with exit code 2 if `v` is not one. */
uint64_t tool_size_arg(const char *opt, const char *v);

/* Type names as the almanac spells them, indexed by bzon_type. */
extern const char *const tool_type_names[];

/* Append a short, quoted preview of text: at most `max` bytes, cut on a UTF-8 boundary. */
void tool_preview(str *out, const uint8_t *p, size_t n, size_t max);

/* The text form of a map key (SPEC §6.6), from the key cursor that
 * bzon_cursor_map_entry_at gives: the string itself, an integer in decimal, or an enum
 * value's name. Integers are written to `num`. False if the key cannot be read. */
bool tool_map_key_text(bzon_cursor key, char num[24], const char **text, size_t *len);

/* Load a JSON almanac or a .bzal file (checked as untrusted); dies with exit code 1. */
bzon_almanac *tool_load_almanac(const char *path);

#endif
