/*
 * Internal JSON parser (to an arena-allocated tree) and writer.
 *
 * Parser properties the library relies on:
 *   - strict RFC 8259 (no comments, no trailing commas), UTF-8 input, optional BOM;
 *   - object members keep document order, and duplicate keys are kept (callers decide);
 *   - numbers keep their exact source text, so integers never pass through double;
 *   - strings are decoded and NUL-terminated (they may also contain NUL: use len);
 *   - every value records the byte offset where it starts, for error messages.
 */
#ifndef BZON_JSON_H
#define BZON_JSON_H

#include "util.h"

typedef enum json_kind {
    JSON_NULL, JSON_FALSE, JSON_TRUE, JSON_NUMBER, JSON_STRING, JSON_ARRAY, JSON_OBJECT
} json_kind;

typedef struct json_val json_val;

typedef struct json_member {
    const char *key;          /* decoded, NUL-terminated */
    size_t      key_len;
    size_t      key_offset;   /* byte offset of the key's opening quote */
    json_val   *val;
} json_member;

struct json_val {
    json_kind kind;
    bool      is_integer;     /* JSON_NUMBER: no fraction and no exponent */
    size_t    offset;         /* byte offset of the value's first character */
    union {
        struct { const char *s; size_t len; } str;   /* JSON_STRING; JSON_NUMBER: source text */
        struct { json_val **items; size_t count; } arr;
        struct { json_member *members; size_t count; } obj;
    } u;
};

typedef struct json_doc {
    bzon_arena arena;
    json_val  *root;
} json_doc;

#define JSON_DEFAULT_MAX_DEPTH 1024u

/* Parse `text[0..len)`. On success the tree lives in doc->arena; free it with
 * json_doc_free (also safe after a failed parse). Errors are BZON_E_JSON (syntax),
 * BZON_E_LIMIT (nesting deeper than max_depth) or BZON_E_NOMEM, with err->offset set. */
bzon_status json_parse(const char *text, size_t len, const bzon_allocator *al, unsigned max_depth,
                       json_doc *doc, bzon_error *err);
void json_doc_free(json_doc *doc);

/* First member named `key` in an object, or NULL. */
const json_member *json_find(const json_val *obj, const char *key);

/* Exact conversion of an integer literal. False if the number has a fraction or
 * exponent, or does not fit. */
bool json_to_u64(const json_val *v, uint64_t *out);
bool json_to_s64(const json_val *v, int64_t *out);

/* Resolve an RFC 6901 JSON pointer; among duplicate keys the last one wins. Returns the
 * deepest value reached (the root for "") and sets *complete to whether the whole
 * pointer resolved. */
const json_val *json_pointer(const json_val *root, const char *ptr, bool *complete);

/* Line and column (both 1-based, column in bytes) of a byte offset. */
void json_line_col(const char *text, size_t len, size_t offset, unsigned long *line, unsigned long *col);

/* Prefix err->message with "line L, column C: " for err->offset. `err` may be NULL. */
void json_error_position(bzon_error *err, const char *text, size_t len);

/* ---- Writer ------------------------------------------------------------- */

#define JSON_WRITER_MAX_DEPTH 4200u   /* above BZON_MAX_DEPTH_LIMIT */

typedef struct json_writer {
    bzon_buffer *buf;
    bool         pretty;
    bool         ok;          /* false once anything failed (allocation or depth) */
    bool         after_key;   /* the next value follows "key": on the same line */
    unsigned     depth;
    uint8_t      has_items[JSON_WRITER_MAX_DEPTH / 8];  /* bit per level */
} json_writer;

void json_writer_init(json_writer *w, bzon_buffer *buf, bool pretty);
void json_begin_object(json_writer *w);
void json_end_object(json_writer *w);
void json_begin_array(json_writer *w);
void json_end_array(json_writer *w);
void json_key(json_writer *w, const char *key, size_t len);
void json_string(json_writer *w, const char *s, size_t len);
void json_u64(json_writer *w, uint64_t v);
void json_s64(json_writer *w, int64_t v);
void json_bool(json_writer *w, bool v);
/* A number already formatted as JSON (e.g. by bzon_format_float). */
void json_number(json_writer *w, const char *text, size_t len);
/* Bytes as a standard base64 string. */
void json_base64(json_writer *w, const void *data, size_t len);
void json_null(json_writer *w);
/* Append the closing newline of a pretty document (no-op when compact). */
void json_finish(json_writer *w);

#endif /* BZON_JSON_H */
