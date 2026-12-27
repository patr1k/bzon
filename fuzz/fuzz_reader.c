/*
 * Lazy reading: open without validation and touch everything through cursors (every
 * accessor, iteration, lookups by name, id, index, map key and path). Nothing may crash or read
 * out of bounds. Then, if the container passes full validation, the same walk must
 * never report a malformed container, and lookups must agree with iteration.
 * Selector flags: 0x08 verify the checksum, 0x10 max_uncompressed_size 4096.
 */
#include "fuzz.h"

typedef struct walk {
    long           budget;      /* values left to visit: element counts can be huge */
    bool           validated;
    const uint8_t *in;          /* input bytes, to pick indexes and key ids */
    size_t         in_n, in_i;
} walk;

static unsigned next_byte(walk *w) {
    if (!w->in_n) return 0;
    return w->in[w->in_i++ % w->in_n];
}

/* After validation, nothing may be malformed. */
static void ok_status(const walk *w, bzon_status st) {
    FZ_CHECK(st != BZON_E_ARG);
    if (w->validated) FZ_CHECK(st != BZON_E_FORMAT && st != BZON_E_ZLIB);
}

static bool same_value(bzon_cursor a, bzon_cursor b) {
    return a.payload == b.payload && a.size == b.size && a.schema == b.schema && a.flags == b.flags;
}

static void visit(walk *w, bzon_cursor c, unsigned depth);

/* A map: entries by index, each found again by its key, in strictly ascending order. */
static void visit_map(walk *w, bzon_cursor c, unsigned depth, bool null) {
    bzon_cursor v, again;
    const char *key, *prev = NULL;
    size_t len, prev_len = 0;
    bzon_iter it = bzon_iter_begin(c);   /* maps have no iterator */
    FZ_CHECK(!bzon_iter_next(&it, NULL, NULL) && bzon_iter_status(&it) == BZON_E_TYPE);
    uint64_t count = bzon_cursor_count(c);
    if (null) {
        FZ_CHECK(count == 0);
        FZ_CHECK(bzon_cursor_map_get(c, "a", 1, &v) == BZON_E_TYPE);
        FZ_CHECK(bzon_cursor_map_entry(c, 0, &key, &len, &v) == BZON_E_TYPE);
        return;
    }
    for (uint64_t i = 0; i < count && w->budget > 0; i++) {
        bzon_status st = bzon_cursor_map_entry(c, i, &key, &len, &v);
        ok_status(w, st);
        if (w->validated) FZ_CHECK(st == BZON_OK);
        if (st != BZON_OK) {
            ok_status(w, bzon_cursor_map_entry(c, i, &key, &len, NULL));   /* the key alone */
            continue;
        }
        bzon_status gs = bzon_cursor_map_get(c, key, len, &again);
        ok_status(w, gs);
        if (w->validated) {
            FZ_CHECK(gs == BZON_OK && same_value(v, again));
            if (prev) {
                size_t m = len < prev_len ? len : prev_len;
                int d = m ? memcmp(prev, key, m) : 0;
                FZ_CHECK(d < 0 || (d == 0 && prev_len < len));
            }
            prev = key;
            prev_len = len;
        }
        visit(w, v, depth + 1);
    }
    if (w->validated && w->budget > 0)
        FZ_CHECK(bzon_cursor_map_entry(c, count, &key, &len, &v) == BZON_E_RANGE);

    /* Lookups the data did not suggest. */
    char probe[4];
    for (int k = 0; k < 3; k++) {
        size_t n = next_byte(w) % (sizeof probe + 1);
        for (size_t i = 0; i < n; i++) probe[i] = (char)next_byte(w);
        ok_status(w, bzon_cursor_map_get(c, probe, n, &again));
        ok_status(w, bzon_cursor_map_entry(c, next_byte(w), &key, &len, &again));
    }
    ok_status(w, bzon_cursor_key(c, "hp", &again));
    ok_status(w, bzon_cursor_path(c, "/hero/tags/0", &again));
    ok_status(w, bzon_cursor_path(c, "/r/k/deep", &again));
    FZ_CHECK(bzon_cursor_index(c, 0, &again) == BZON_E_TYPE);
    FZ_CHECK(bzon_cursor_key_id(c, 1, &again) == BZON_E_TYPE);
}

static void visit(walk *w, bzon_cursor c, unsigned depth) {
    if (--w->budget < 0 || depth > 40) return;
    bzon_type t = bzon_cursor_type(c);
    FZ_CHECK(t != BZON_REF);
    bool null = bzon_cursor_is_null(c);

    bool b;
    int64_t i;
    uint64_t u;
    double d;
    uint32_t ix;
    const char *name;
    ok_status(w, bzon_cursor_bool(c, &b));
    ok_status(w, bzon_cursor_int(c, &i));
    ok_status(w, bzon_cursor_uint(c, &u));
    ok_status(w, bzon_cursor_double(c, &d));
    bzon_status st = bzon_cursor_enum(c, &ix, &name);
    ok_status(w, st);
    if (st == BZON_OK) FZ_CHECK(name != NULL);

    const char *s;
    const void *p;
    size_t n;
    ok_status(w, bzon_cursor_string(c, &s, &n));
    ok_status(w, bzon_cursor_blob(c, &p, &n));
    (void)bzon_cursor_is_compressed(c);
    uint64_t size;
    st = bzon_cursor_data_size(c, &size);
    ok_status(w, st);
    if (st == BZON_OK && (t == BZON_STRING || t == BZON_BLOB) && !null) {
        uint8_t small[64];
        bzon_status cs = bzon_cursor_data_copy(c, small, sizeof small);
        if (size > sizeof small) FZ_CHECK(cs == BZON_E_ARG);
        else ok_status(w, cs);
        void *m;
        size_t len;
        bzon_status as = bzon_cursor_data_alloc(c, &m, &len);
        ok_status(w, as);
        if (as == BZON_OK) {
            FZ_CHECK(len == size);
            if (len <= sizeof small && cs == BZON_OK) FZ_CHECK(len == 0 || memcmp(m, small, len) == 0);
            bzon_free(c.reader, m, len);
        }
    }

    if (t == BZON_MAP) {
        visit_map(w, c, depth, null);
        return;
    }
    if (t != BZON_ARRAY && t != BZON_OBJECT) return;
    if (null) {
        bzon_iter nit = bzon_iter_begin(c);
        FZ_CHECK(!bzon_iter_next(&nit, NULL, NULL) && bzon_iter_status(&nit) == BZON_E_TYPE);
        FZ_CHECK(bzon_cursor_count(c) == 0);
        return;
    }
    uint64_t count = bzon_cursor_count(c);
    bzon_iter it = bzon_iter_begin(c);
    const char *key;
    bzon_cursor v, again;
    uint64_t seen = 0;
    while (w->budget > 0 && bzon_iter_next(&it, &key, &v)) {
        if (t == BZON_OBJECT) {
            FZ_CHECK(key != NULL);
            st = bzon_cursor_key(c, key, &again);
            ok_status(w, st);
            if (w->validated) FZ_CHECK(st == BZON_OK && same_value(v, again));
        } else if (seen < 4 || (next_byte(w) & 7) == 0) {
            st = bzon_cursor_index(c, seen, &again);
            ok_status(w, st);
            if (w->validated) FZ_CHECK(st == BZON_OK && same_value(v, again));
        }
        seen++;
        visit(w, v, depth + 1);
    }
    ok_status(w, bzon_iter_status(&it));
    if (w->validated && w->budget > 0) {
        if (bzon_iter_status(&it) != BZON_OK)
            fprintf(stderr, "iteration of a %s failed: %s\n", t == BZON_ARRAY ? "array" : "object",
                    bzon_status_str(bzon_iter_status(&it)));
        FZ_CHECK(bzon_iter_status(&it) == BZON_OK);
        if (t == BZON_ARRAY) {
            FZ_CHECK(seen == count);
            FZ_CHECK(bzon_cursor_index(c, count, &again) == BZON_E_RANGE);
        }
    }

    /* Lookups the data did not suggest. */
    for (int k = 0; k < 3; k++) {
        uint16_t id = (uint16_t)(next_byte(w) | (next_byte(w) & 1u) << 8);
        ok_status(w, bzon_cursor_key_id(c, id, &again));
        ok_status(w, bzon_cursor_index(c, next_byte(w), &again));
    }
    ok_status(w, bzon_cursor_key(c, "name", &again));
    ok_status(w, bzon_cursor_path(c, "/0/employee/name", &again));
    ok_status(w, bzon_cursor_path(c, "/tree/kids/1/next/v", &again));
    ok_status(w, bzon_cursor_path(c, "/sprites/hero/x", &again));
    ok_status(w, bzon_cursor_path(c, "/textures/ui~1button", &again));
}

static void walk_reader(const bzon_almanac *a, const uint8_t *data, size_t size, const bzon_decode_opts *o,
                        bool validate) {
    bzon_decode_opts vo = *o;
    vo.validate = validate;
    bzon_reader *r;
    if (bzon_reader_open(a, data, size, &vo, NULL, &r, NULL) != BZON_OK) return;
    walk w = { 20000, validate, data, size, 0 };
    visit(&w, bzon_root(r), 0);
    if (validate) {
        bzon_doc *doc = bzon_doc_new(NULL);
        bzon_value *v;
        FZ_CHECK(doc && bzon_cursor_to_value(bzon_root(r), doc, &v) == BZON_OK);
        bzon_doc_free(doc);
    }
    bzon_reader_close(r);
}

static int check_input(const uint8_t *data, size_t size) {
    if (size < 1) return 0;
    uint8_t sel = data[0];
    const bzon_almanac *a = fz_almanac(sel);
    bzon_decode_opts o;
    memset(&o, 0, sizeof o);
    o.verify_checksum = (sel & 0x08) != 0;
    if (sel & 0x10) o.max_uncompressed_size = 4096;
    walk_reader(a, data + 1, size - 1, &o, false);
    walk_reader(a, data + 1, size - 1, &o, true);
    return 0;
}

/* As given, and with the checksum fixed so mutations get past it. */
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    check_input(data, size);
    if (size < 1) return 0;
    uint8_t *fixed = fz_fix_crc(data + 1, size - 1, false);
    if (fixed) {
        uint8_t *in = (uint8_t *)malloc(size);
        FZ_CHECK(in);
        in[0] = data[0];
        memcpy(in + 1, fixed, size - 1);
        check_input(in, size);
        free(in);
        free(fixed);
    }
    return 0;
}
