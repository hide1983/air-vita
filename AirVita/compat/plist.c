/*
 * Minimal libplist-compatible implementation for AirVita (PS Vita).
 * Binary plist (bplist00) reader/writer + XML writer.
 *
 * Copyright (c) 2026 AirVita contributors. LGPL-2.1-or-later.
 */
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <math.h>

#include "plist/plist.h"

typedef struct node_s node_t;

struct node_s {
    plist_type type;
    union {
        uint8_t b;
        uint64_t u;
        double r;
    } v;
    char *str;          /* string (UTF-8, NUL-terminated) or data bytes */
    uint64_t len;       /* string/data length */
    /* containers */
    node_t **items;     /* array values / dict values */
    char **keys;        /* dict keys */
    uint32_t count;
    uint32_t cap;
};

/* ------------------------------------------------------------------ */
/* node construction                                                  */
/* ------------------------------------------------------------------ */

static node_t *node_new(plist_type type)
{
    node_t *n = calloc(1, sizeof(node_t));
    if (n) {
        n->type = type;
    }
    return n;
}

plist_t plist_new_dict(void)   { return node_new(PLIST_DICT); }
plist_t plist_new_array(void)  { return node_new(PLIST_ARRAY); }

plist_t plist_new_string(const char *val)
{
    node_t *n = node_new(PLIST_STRING);
    if (!n) return NULL;
    if (!val) val = "";
    n->len = strlen(val);
    n->str = malloc(n->len + 1);
    if (!n->str) { free(n); return NULL; }
    memcpy(n->str, val, n->len + 1);
    return n;
}

plist_t plist_new_bool(uint8_t val)
{
    node_t *n = node_new(PLIST_BOOLEAN);
    if (n) n->v.b = val ? 1 : 0;
    return n;
}

plist_t plist_new_uint(uint64_t val)
{
    node_t *n = node_new(PLIST_INT);
    if (n) n->v.u = val;
    return n;
}

plist_t plist_new_int(int64_t val)
{
    return plist_new_uint((uint64_t) val);
}

plist_t plist_new_real(double val)
{
    node_t *n = node_new(PLIST_REAL);
    if (n) n->v.r = val;
    return n;
}

plist_t plist_new_data(const char *val, uint64_t length)
{
    node_t *n = node_new(PLIST_DATA);
    if (!n) return NULL;
    n->len = length;
    n->str = malloc(length ? length : 1);
    if (!n->str) { free(n); return NULL; }
    if (length && val) memcpy(n->str, val, length);
    return n;
}

void plist_free(plist_t plist)
{
    node_t *n = plist;
    if (!n) return;
    for (uint32_t i = 0; i < n->count; i++) {
        plist_free(n->items[i]);
        if (n->keys) free(n->keys[i]);
    }
    free(n->items);
    free(n->keys);
    free(n->str);
    free(n);
}

void plist_mem_free(void *ptr)
{
    free(ptr);
}

plist_type plist_get_node_type(plist_t node)
{
    node_t *n = node;
    return n ? n->type : PLIST_NONE;
}

static int container_grow(node_t *n, int with_keys)
{
    if (n->count < n->cap) return 0;
    uint32_t cap = n->cap ? n->cap * 2 : 8;
    node_t **items = realloc(n->items, cap * sizeof(node_t *));
    if (!items) return -1;
    n->items = items;
    if (with_keys) {
        char **keys = realloc(n->keys, cap * sizeof(char *));
        if (!keys) return -1;
        n->keys = keys;
    }
    n->cap = cap;
    return 0;
}

/* ------------------------------------------------------------------ */
/* arrays / dicts                                                     */
/* ------------------------------------------------------------------ */

uint32_t plist_array_get_size(plist_t node)
{
    node_t *n = node;
    return (n && n->type == PLIST_ARRAY) ? n->count : 0;
}

plist_t plist_array_get_item(plist_t node, uint32_t idx)
{
    node_t *n = node;
    if (!n || n->type != PLIST_ARRAY || idx >= n->count) return NULL;
    return n->items[idx];
}

void plist_array_append_item(plist_t node, plist_t item)
{
    node_t *n = node;
    if (!n || n->type != PLIST_ARRAY || !item) return;
    if (container_grow(n, 0) < 0) return;
    n->items[n->count++] = item;
}

uint32_t plist_dict_get_size(plist_t node)
{
    node_t *n = node;
    return (n && n->type == PLIST_DICT) ? n->count : 0;
}

plist_t plist_dict_get_item(plist_t node, const char *key)
{
    node_t *n = node;
    if (!n || n->type != PLIST_DICT || !key) return NULL;
    for (uint32_t i = 0; i < n->count; i++) {
        if (!strcmp(n->keys[i], key)) return n->items[i];
    }
    return NULL;
}

void plist_dict_set_item(plist_t node, const char *key, plist_t item)
{
    node_t *n = node;
    if (!n || n->type != PLIST_DICT || !key || !item) return;
    for (uint32_t i = 0; i < n->count; i++) {
        if (!strcmp(n->keys[i], key)) {
            if (n->items[i] != item) plist_free(n->items[i]);
            n->items[i] = item;
            return;
        }
    }
    if (container_grow(n, 1) < 0) return;
    size_t klen = strlen(key);
    char *k = malloc(klen + 1);
    if (!k) return;
    memcpy(k, key, klen + 1);
    n->keys[n->count] = k;
    n->items[n->count] = item;
    n->count++;
}

/* ------------------------------------------------------------------ */
/* getters                                                            */
/* ------------------------------------------------------------------ */

void plist_get_string_val(plist_t node, char **val)
{
    node_t *n = node;
    if (!val) return;
    *val = NULL;
    if (!n || (n->type != PLIST_STRING && n->type != PLIST_KEY)) return;
    *val = malloc(n->len + 1);
    if (*val) memcpy(*val, n->str, n->len + 1);
}

const char *plist_get_string_ptr(plist_t node, uint64_t *length)
{
    node_t *n = node;
    if (!n || n->type != PLIST_STRING) return NULL;
    if (length) *length = n->len;
    return n->str;
}

void plist_get_bool_val(plist_t node, uint8_t *val)
{
    node_t *n = node;
    if (n && val && n->type == PLIST_BOOLEAN) *val = n->v.b;
}

void plist_get_uint_val(plist_t node, uint64_t *val)
{
    node_t *n = node;
    if (!n || !val) return;
    if (n->type == PLIST_INT || n->type == PLIST_UID) *val = n->v.u;
}

void plist_get_int_val(plist_t node, int64_t *val)
{
    node_t *n = node;
    if (!n || !val) return;
    if (n->type == PLIST_INT || n->type == PLIST_UID) *val = (int64_t) n->v.u;
}

void plist_get_real_val(plist_t node, double *val)
{
    node_t *n = node;
    if (!n || !val) return;
    if (n->type == PLIST_REAL || n->type == PLIST_DATE) *val = n->v.r;
}

void plist_get_data_val(plist_t node, char **val, uint64_t *length)
{
    node_t *n = node;
    if (!val || !length) return;
    *val = NULL;
    *length = 0;
    if (!n || n->type != PLIST_DATA) return;
    *val = malloc(n->len ? n->len : 1);
    if (!*val) return;
    memcpy(*val, n->str, n->len);
    *length = n->len;
}

const char *plist_get_data_ptr(plist_t node, uint64_t *length)
{
    node_t *n = node;
    if (!n || n->type != PLIST_DATA) return NULL;
    if (length) *length = n->len;
    return n->str;
}

/* ------------------------------------------------------------------ */
/* growable byte buffer                                               */
/* ------------------------------------------------------------------ */

typedef struct {
    unsigned char *data;
    size_t len;
    size_t cap;
    int error;
} buf_t;

static void buf_reserve(buf_t *b, size_t extra)
{
    if (b->error) return;
    if (b->len + extra <= b->cap) return;
    size_t cap = b->cap ? b->cap : 256;
    while (cap < b->len + extra) cap *= 2;
    unsigned char *d = realloc(b->data, cap);
    if (!d) { b->error = 1; return; }
    b->data = d;
    b->cap = cap;
}

static void buf_put(buf_t *b, const void *src, size_t n)
{
    buf_reserve(b, n);
    if (b->error) return;
    memcpy(b->data + b->len, src, n);
    b->len += n;
}

static void buf_byte(buf_t *b, unsigned char c)
{
    buf_put(b, &c, 1);
}

static void buf_str(buf_t *b, const char *s)
{
    buf_put(b, s, strlen(s));
}

static void buf_be(buf_t *b, uint64_t v, int size)
{
    for (int i = size - 1; i >= 0; i--) {
        buf_byte(b, (unsigned char) (v >> (8 * i)));
    }
}

/* ------------------------------------------------------------------ */
/* UTF-8 <-> UTF-16                                                   */
/* ------------------------------------------------------------------ */

static int is_ascii(const char *s, uint64_t len)
{
    for (uint64_t i = 0; i < len; i++) {
        if ((unsigned char) s[i] & 0x80) return 0;
    }
    return 1;
}

/* decode one UTF-8 code point; returns bytes consumed (>=1) */
static int utf8_decode(const unsigned char *s, uint64_t len, uint32_t *cp)
{
    unsigned char c = s[0];
    if (c < 0x80) { *cp = c; return 1; }
    if ((c & 0xE0) == 0xC0 && len >= 2) {
        *cp = ((uint32_t)(c & 0x1F) << 6) | (s[1] & 0x3F);
        return 2;
    }
    if ((c & 0xF0) == 0xE0 && len >= 3) {
        *cp = ((uint32_t)(c & 0x0F) << 12) | ((uint32_t)(s[1] & 0x3F) << 6) | (s[2] & 0x3F);
        return 3;
    }
    if ((c & 0xF8) == 0xF0 && len >= 4) {
        *cp = ((uint32_t)(c & 0x07) << 18) | ((uint32_t)(s[1] & 0x3F) << 12) |
              ((uint32_t)(s[2] & 0x3F) << 6) | (s[3] & 0x3F);
        return 4;
    }
    *cp = 0xFFFD;
    return 1;
}

static void utf8_encode(buf_t *b, uint32_t cp)
{
    if (cp < 0x80) {
        buf_byte(b, (unsigned char) cp);
    } else if (cp < 0x800) {
        buf_byte(b, (unsigned char) (0xC0 | (cp >> 6)));
        buf_byte(b, (unsigned char) (0x80 | (cp & 0x3F)));
    } else if (cp < 0x10000) {
        buf_byte(b, (unsigned char) (0xE0 | (cp >> 12)));
        buf_byte(b, (unsigned char) (0x80 | ((cp >> 6) & 0x3F)));
        buf_byte(b, (unsigned char) (0x80 | (cp & 0x3F)));
    } else {
        buf_byte(b, (unsigned char) (0xF0 | (cp >> 18)));
        buf_byte(b, (unsigned char) (0x80 | ((cp >> 12) & 0x3F)));
        buf_byte(b, (unsigned char) (0x80 | ((cp >> 6) & 0x3F)));
        buf_byte(b, (unsigned char) (0x80 | (cp & 0x3F)));
    }
}

/* ------------------------------------------------------------------ */
/* binary plist writer                                                */
/* ------------------------------------------------------------------ */

typedef struct {
    node_t **objs;      /* flattened objects; keys are stored as string nodes */
    uint32_t count;
    uint32_t cap;
    node_t **tmp_keys;  /* temporary key nodes to free afterwards */
    uint32_t tmp_count;
    uint32_t tmp_cap;
    int error;
} flat_t;

static uint32_t flat_add(flat_t *f, node_t *n)
{
    if (f->count == f->cap) {
        uint32_t cap = f->cap ? f->cap * 2 : 32;
        node_t **o = realloc(f->objs, cap * sizeof(node_t *));
        if (!o) { f->error = 1; return 0; }
        f->objs = o;
        f->cap = cap;
    }
    f->objs[f->count] = n;
    return f->count++;
}

static node_t *flat_key(flat_t *f, const char *key)
{
    node_t *k = plist_new_string(key);
    if (!k) { f->error = 1; return NULL; }
    if (f->tmp_count == f->tmp_cap) {
        uint32_t cap = f->tmp_cap ? f->tmp_cap * 2 : 32;
        node_t **t = realloc(f->tmp_keys, cap * sizeof(node_t *));
        if (!t) { f->error = 1; plist_free(k); return NULL; }
        f->tmp_keys = t;
        f->tmp_cap = cap;
    }
    f->tmp_keys[f->tmp_count++] = k;
    return k;
}

/* Objects are numbered in pre-order; each container's references are
 * computed while writing, so we need a stable index per node. */
typedef struct {
    node_t *node;
    uint32_t *refs;   /* for containers: dict = keys then values */
    uint32_t nrefs;
} entry_t;

static int flatten(flat_t *f, entry_t **entries, uint32_t *nentries, uint32_t *ecap,
                   node_t *n, uint32_t *out_index, int depth)
{
    if (depth > 64 || f->error) return -1;
    uint32_t idx = flat_add(f, n);
    if (f->error) return -1;
    if (*nentries == *ecap) {
        uint32_t cap = *ecap ? *ecap * 2 : 32;
        entry_t *e = realloc(*entries, cap * sizeof(entry_t));
        if (!e) return -1;
        *entries = e;
        *ecap = cap;
    }
    uint32_t my = (*nentries)++;
    (*entries)[my].node = n;
    (*entries)[my].refs = NULL;
    (*entries)[my].nrefs = 0;
    *out_index = idx;

    if (n->type == PLIST_ARRAY || n->type == PLIST_DICT) {
        uint32_t nrefs = n->type == PLIST_DICT ? n->count * 2 : n->count;
        uint32_t *refs = nrefs ? malloc(nrefs * sizeof(uint32_t)) : NULL;
        if (nrefs && !refs) return -1;
        if (n->type == PLIST_DICT) {
            for (uint32_t i = 0; i < n->count; i++) {
                node_t *k = flat_key(f, n->keys[i]);
                if (!k) { free(refs); return -1; }
                uint32_t kidx;
                if (flatten(f, entries, nentries, ecap, k, &kidx, depth + 1) < 0) { free(refs); return -1; }
                refs[i] = kidx;
            }
            for (uint32_t i = 0; i < n->count; i++) {
                uint32_t vidx;
                if (flatten(f, entries, nentries, ecap, n->items[i], &vidx, depth + 1) < 0) { free(refs); return -1; }
                refs[n->count + i] = vidx;
            }
        } else {
            for (uint32_t i = 0; i < n->count; i++) {
                uint32_t vidx;
                if (flatten(f, entries, nentries, ecap, n->items[i], &vidx, depth + 1) < 0) { free(refs); return -1; }
                refs[i] = vidx;
            }
        }
        (*entries)[my].refs = refs;
        (*entries)[my].nrefs = nrefs;
    }
    return 0;
}

static int int_size(uint64_t v)
{
    if (v <= 0xFF) return 1;
    if (v <= 0xFFFF) return 2;
    if (v <= 0xFFFFFFFFULL) return 4;
    return 8;
}

static void write_marker_len(buf_t *b, unsigned char marker, uint64_t len)
{
    if (len < 15) {
        buf_byte(b, (unsigned char) (marker | len));
    } else {
        buf_byte(b, (unsigned char) (marker | 0x0F));
        int s = int_size(len);
        int p = s == 1 ? 0 : s == 2 ? 1 : s == 4 ? 2 : 3;
        buf_byte(b, (unsigned char) (0x10 | p));
        buf_be(b, len, s);
    }
}

static void write_object(buf_t *b, entry_t *e, int ref_size)
{
    node_t *n = e->node;
    switch (n->type) {
    case PLIST_BOOLEAN:
        buf_byte(b, n->v.b ? 0x09 : 0x08);
        break;
    case PLIST_NULL:
    case PLIST_NONE:
        buf_byte(b, 0x00);
        break;
    case PLIST_INT:
    case PLIST_UID:
        if (n->type == PLIST_UID) {
            int s = int_size(n->v.u);
            buf_byte(b, (unsigned char) (0x80 | (s - 1)));
            buf_be(b, n->v.u, s);
        } else if (n->v.u > 0x7FFFFFFFFFFFFFFFULL) {
            /* unsigned 64-bit value above INT64_MAX: 16-byte integer */
            buf_byte(b, 0x14);
            buf_be(b, 0, 8);
            buf_be(b, n->v.u, 8);
        } else {
            int s = int_size(n->v.u);
            int p = s == 1 ? 0 : s == 2 ? 1 : s == 4 ? 2 : 3;
            buf_byte(b, (unsigned char) (0x10 | p));
            buf_be(b, n->v.u, s);
        }
        break;
    case PLIST_REAL:
    case PLIST_DATE: {
        uint64_t bits;
        memcpy(&bits, &n->v.r, 8);
        buf_byte(b, n->type == PLIST_DATE ? 0x33 : 0x23);
        buf_be(b, bits, 8);
        break;
    }
    case PLIST_DATA:
        write_marker_len(b, 0x40, n->len);
        buf_put(b, n->str, (size_t) n->len);
        break;
    case PLIST_STRING:
    case PLIST_KEY:
        if (is_ascii(n->str, n->len)) {
            write_marker_len(b, 0x50, n->len);
            buf_put(b, n->str, (size_t) n->len);
        } else {
            /* convert to UTF-16BE */
            buf_t u = {0};
            uint64_t i = 0, units = 0;
            while (i < n->len) {
                uint32_t cp;
                i += utf8_decode((const unsigned char *) n->str + i, n->len - i, &cp);
                if (cp >= 0x10000) {
                    cp -= 0x10000;
                    buf_be(&u, 0xD800 | (cp >> 10), 2);
                    buf_be(&u, 0xDC00 | (cp & 0x3FF), 2);
                    units += 2;
                } else {
                    buf_be(&u, cp, 2);
                    units++;
                }
            }
            write_marker_len(b, 0x60, units);
            if (!u.error && u.len) buf_put(b, u.data, u.len);
            if (u.error) b->error = 1;
            free(u.data);
        }
        break;
    case PLIST_ARRAY:
        write_marker_len(b, 0xA0, n->count);
        for (uint32_t i = 0; i < e->nrefs; i++) buf_be(b, e->refs[i], ref_size);
        break;
    case PLIST_DICT:
        write_marker_len(b, 0xD0, n->count);
        for (uint32_t i = 0; i < e->nrefs; i++) buf_be(b, e->refs[i], ref_size);
        break;
    }
}

plist_err_t plist_to_bin(plist_t plist, char **plist_bin, uint32_t *length)
{
    if (!plist || !plist_bin || !length) return PLIST_ERR_INVALID_ARG;
    *plist_bin = NULL;
    *length = 0;

    flat_t f = {0};
    entry_t *entries = NULL;
    uint32_t nentries = 0, ecap = 0, top = 0;
    plist_err_t ret = PLIST_ERR_NO_MEM;

    if (flatten(&f, &entries, &nentries, &ecap, plist, &top, 0) < 0 || f.error) {
        goto out;
    }

    int ref_size = int_size(nentries);
    if (ref_size == 8) ref_size = 4; /* never happens in practice */

    buf_t b = {0};
    buf_put(&b, "bplist00", 8);
    uint64_t *offsets = malloc(nentries * sizeof(uint64_t));
    if (!offsets) goto out;
    for (uint32_t i = 0; i < nentries; i++) {
        offsets[i] = b.len;
        write_object(&b, &entries[i], ref_size);
    }
    uint64_t table_offset = b.len;
    int off_size = int_size(table_offset);
    for (uint32_t i = 0; i < nentries; i++) buf_be(&b, offsets[i], off_size);
    free(offsets);

    /* trailer */
    for (int i = 0; i < 6; i++) buf_byte(&b, 0);
    buf_byte(&b, (unsigned char) off_size);
    buf_byte(&b, (unsigned char) ref_size);
    buf_be(&b, nentries, 8);
    buf_be(&b, top, 8);
    buf_be(&b, table_offset, 8);

    if (b.error) {
        free(b.data);
        goto out;
    }
    *plist_bin = (char *) b.data;
    *length = (uint32_t) b.len;
    ret = PLIST_ERR_SUCCESS;

out:
    for (uint32_t i = 0; i < nentries; i++) free(entries[i].refs);
    free(entries);
    for (uint32_t i = 0; i < f.tmp_count; i++) plist_free(f.tmp_keys[i]);
    free(f.tmp_keys);
    free(f.objs);
    return ret;
}

/* ------------------------------------------------------------------ */
/* binary plist reader                                                */
/* ------------------------------------------------------------------ */

typedef struct {
    const unsigned char *data;
    uint64_t len;
    uint64_t *offsets;
    uint64_t num_objects;
    int ref_size;
    uint8_t *visiting;   /* recursion guard against reference cycles */
} reader_t;

static uint64_t read_be(const unsigned char *p, int size)
{
    uint64_t v = 0;
    for (int i = 0; i < size; i++) v = (v << 8) | p[i];
    return v;
}

/* reads a length that follows a marker with low nibble 0xF */
static int read_len(reader_t *r, uint64_t *pos, unsigned char marker, uint64_t *out)
{
    uint64_t len = marker & 0x0F;
    if (len == 0x0F) {
        if (*pos + 1 > r->len) return -1;
        unsigned char m = r->data[*pos];
        if ((m & 0xF0) != 0x10) return -1;
        int s = 1 << (m & 0x0F);
        if (s > 8 || *pos + 1 + s > r->len) return -1;
        len = read_be(r->data + *pos + 1, s);
        *pos += 1 + s;
    }
    *out = len;
    return 0;
}

static node_t *read_object(reader_t *r, uint64_t ref, int depth);

static node_t *read_object(reader_t *r, uint64_t ref, int depth)
{
    if (ref >= r->num_objects || depth > 64 || r->visiting[ref]) return NULL;
    uint64_t pos = r->offsets[ref];
    if (pos >= r->len) return NULL;
    unsigned char marker = r->data[pos++];
    unsigned char hi = marker & 0xF0;
    node_t *n = NULL;

    switch (hi) {
    case 0x00:
        if (marker == 0x08 || marker == 0x09) {
            n = plist_new_bool(marker == 0x09);
        } else {
            n = node_new(PLIST_NULL);
        }
        break;
    case 0x10: {
        int s = 1 << (marker & 0x0F);
        if (s > 16 || pos + s > r->len) return NULL;
        uint64_t v = s == 16 ? read_be(r->data + pos + 8, 8) : read_be(r->data + pos, s);
        n = plist_new_uint(v);
        break;
    }
    case 0x20:
    case 0x30: {
        int s = (hi == 0x30) ? 8 : 1 << (marker & 0x0F);
        if (pos + s > r->len) return NULL;
        double d = 0;
        if (s == 4) {
            uint32_t bits = (uint32_t) read_be(r->data + pos, 4);
            float fl;
            memcpy(&fl, &bits, 4);
            d = fl;
        } else if (s == 8) {
            uint64_t bits = read_be(r->data + pos, 8);
            memcpy(&d, &bits, 8);
        } else {
            return NULL;
        }
        n = plist_new_real(d);
        if (n && hi == 0x30) n->type = PLIST_DATE;
        break;
    }
    case 0x40: {
        uint64_t len;
        if (read_len(r, &pos, marker, &len) < 0 || pos + len > r->len) return NULL;
        n = plist_new_data((const char *) r->data + pos, len);
        break;
    }
    case 0x50: {
        uint64_t len;
        if (read_len(r, &pos, marker, &len) < 0 || pos + len > r->len) return NULL;
        n = node_new(PLIST_STRING);
        if (!n) return NULL;
        n->str = malloc(len + 1);
        if (!n->str) { free(n); return NULL; }
        memcpy(n->str, r->data + pos, len);
        n->str[len] = 0;
        n->len = len;
        break;
    }
    case 0x60: {
        uint64_t units;
        if (read_len(r, &pos, marker, &units) < 0 || pos + units * 2 > r->len) return NULL;
        buf_t b = {0};
        for (uint64_t i = 0; i < units; i++) {
            uint32_t cp = (uint32_t) read_be(r->data + pos + 2 * i, 2);
            if (cp >= 0xD800 && cp <= 0xDBFF && i + 1 < units) {
                uint32_t lo = (uint32_t) read_be(r->data + pos + 2 * (i + 1), 2);
                if (lo >= 0xDC00 && lo <= 0xDFFF) {
                    cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                    i++;
                }
            }
            utf8_encode(&b, cp);
        }
        buf_byte(&b, 0);
        if (b.error) { free(b.data); return NULL; }
        n = node_new(PLIST_STRING);
        if (!n) { free(b.data); return NULL; }
        n->str = (char *) b.data;
        n->len = b.len - 1;
        break;
    }
    case 0x80: {
        int s = (marker & 0x0F) + 1;
        if (pos + s > r->len) return NULL;
        n = plist_new_uint(read_be(r->data + pos, s));
        if (n) n->type = PLIST_UID;
        break;
    }
    case 0xA0:
    case 0xD0: {
        uint64_t count;
        if (read_len(r, &pos, marker, &count) < 0) return NULL;
        uint64_t nrefs = hi == 0xD0 ? count * 2 : count;
        if (count > r->num_objects || pos + nrefs * r->ref_size > r->len) return NULL;
        n = node_new(hi == 0xD0 ? PLIST_DICT : PLIST_ARRAY);
        if (!n) return NULL;
        r->visiting[ref] = 1;
        for (uint64_t i = 0; i < count; i++) {
            if (hi == 0xA0) {
                uint64_t vref = read_be(r->data + pos + i * r->ref_size, r->ref_size);
                node_t *v = read_object(r, vref, depth + 1);
                if (!v) { plist_free(n); n = NULL; break; }
                plist_array_append_item(n, v);
            } else {
                uint64_t kref = read_be(r->data + pos + i * r->ref_size, r->ref_size);
                uint64_t vref = read_be(r->data + pos + (count + i) * r->ref_size, r->ref_size);
                node_t *k = read_object(r, kref, depth + 1);
                if (!k || k->type != PLIST_STRING) { plist_free(k); plist_free(n); n = NULL; break; }
                node_t *v = read_object(r, vref, depth + 1);
                if (!v) { plist_free(k); plist_free(n); n = NULL; break; }
                plist_dict_set_item(n, k->str, v);
                plist_free(k);
            }
        }
        r->visiting[ref] = 0;
        break;
    }
    default:
        return NULL;
    }
    return n;
}

plist_err_t plist_from_bin(const char *plist_bin, uint32_t length, plist_t *plist)
{
    if (!plist) return PLIST_ERR_INVALID_ARG;
    *plist = NULL;
    if (!plist_bin || length < 8 + 32) return PLIST_ERR_INVALID_ARG;
    if (memcmp(plist_bin, "bplist00", 8)) return PLIST_ERR_FORMAT;

    const unsigned char *d = (const unsigned char *) plist_bin;
    const unsigned char *trailer = d + length - 32;
    int off_size = trailer[6];
    int ref_size = trailer[7];
    uint64_t num_objects = read_be(trailer + 8, 8);
    uint64_t top = read_be(trailer + 16, 8);
    uint64_t table_offset = read_be(trailer + 24, 8);

    if (off_size < 1 || off_size > 8 || ref_size < 1 || ref_size > 8 ||
        num_objects == 0 || num_objects > length || top >= num_objects ||
        table_offset < 8 || table_offset + num_objects * off_size > (uint64_t) length - 32) {
        return PLIST_ERR_PARSE;
    }

    reader_t r;
    r.data = d;
    r.len = length - 32;
    r.num_objects = num_objects;
    r.ref_size = ref_size;
    r.offsets = malloc(num_objects * sizeof(uint64_t));
    r.visiting = calloc(num_objects, 1);
    if (!r.offsets || !r.visiting) {
        free(r.offsets);
        free(r.visiting);
        return PLIST_ERR_NO_MEM;
    }
    for (uint64_t i = 0; i < num_objects; i++) {
        r.offsets[i] = read_be(d + table_offset + i * off_size, off_size);
    }
    node_t *root = read_object(&r, top, 0);
    free(r.offsets);
    free(r.visiting);
    if (!root) return PLIST_ERR_PARSE;
    *plist = root;
    return PLIST_ERR_SUCCESS;
}

/* ------------------------------------------------------------------ */
/* XML writer (used for debug logging only)                           */
/* ------------------------------------------------------------------ */

static void xml_indent(buf_t *b, int depth)
{
    for (int i = 0; i < depth; i++) buf_byte(b, '\t');
}

static void xml_escape(buf_t *b, const char *s, uint64_t len)
{
    for (uint64_t i = 0; i < len; i++) {
        switch (s[i]) {
        case '<': buf_str(b, "&lt;"); break;
        case '>': buf_str(b, "&gt;"); break;
        case '&': buf_str(b, "&amp;"); break;
        default: buf_byte(b, (unsigned char) s[i]); break;
        }
    }
}

static void xml_base64(buf_t *b, const unsigned char *d, uint64_t len)
{
    static const char tbl[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    for (uint64_t i = 0; i < len; i += 3) {
        uint32_t v = (uint32_t) d[i] << 16;
        if (i + 1 < len) v |= (uint32_t) d[i + 1] << 8;
        if (i + 2 < len) v |= d[i + 2];
        buf_byte(b, tbl[(v >> 18) & 63]);
        buf_byte(b, tbl[(v >> 12) & 63]);
        buf_byte(b, i + 1 < len ? tbl[(v >> 6) & 63] : '=');
        buf_byte(b, i + 2 < len ? tbl[v & 63] : '=');
    }
}

static void xml_node(buf_t *b, node_t *n, int depth)
{
    char tmp[64];
    xml_indent(b, depth);
    switch (n->type) {
    case PLIST_BOOLEAN:
        buf_str(b, n->v.b ? "<true/>\n" : "<false/>\n");
        break;
    case PLIST_INT:
    case PLIST_UID:
        snprintf(tmp, sizeof(tmp), "<integer>%llu</integer>\n", (unsigned long long) n->v.u);
        buf_str(b, tmp);
        break;
    case PLIST_REAL:
    case PLIST_DATE:
        snprintf(tmp, sizeof(tmp), "<real>%f</real>\n", n->v.r);
        buf_str(b, tmp);
        break;
    case PLIST_STRING:
    case PLIST_KEY:
        buf_str(b, "<string>");
        xml_escape(b, n->str, n->len);
        buf_str(b, "</string>\n");
        break;
    case PLIST_DATA:
        /* same layout as libplist (UxPlay's log filter relies on it):
         * <data> on its own line, base64 in 64-char lines, </data> */
        buf_str(b, "<data>\n");
        for (uint64_t off = 0; off < n->len; off += 48) {
            uint64_t chunk = n->len - off > 48 ? 48 : n->len - off;
            xml_indent(b, depth);
            xml_base64(b, (const unsigned char *) n->str + off, chunk);
            buf_byte(b, '\n');
        }
        xml_indent(b, depth);
        buf_str(b, "</data>\n");
        break;
    case PLIST_ARRAY:
        buf_str(b, "<array>\n");
        for (uint32_t i = 0; i < n->count; i++) xml_node(b, n->items[i], depth + 1);
        xml_indent(b, depth);
        buf_str(b, "</array>\n");
        break;
    case PLIST_DICT:
        buf_str(b, "<dict>\n");
        for (uint32_t i = 0; i < n->count; i++) {
            xml_indent(b, depth + 1);
            buf_str(b, "<key>");
            xml_escape(b, n->keys[i], strlen(n->keys[i]));
            buf_str(b, "</key>\n");
            xml_node(b, n->items[i], depth + 1);
        }
        xml_indent(b, depth);
        buf_str(b, "</dict>\n");
        break;
    default:
        buf_str(b, "<null/>\n");
        break;
    }
}

plist_err_t plist_to_xml(plist_t plist, char **plist_xml, uint32_t *length)
{
    if (!plist || !plist_xml || !length) return PLIST_ERR_INVALID_ARG;
    buf_t b = {0};
    buf_str(&b, "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
                "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" "
                "\"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
                "<plist version=\"1.0\">\n");
    xml_node(&b, plist, 0);
    buf_str(&b, "</plist>\n");
    buf_byte(&b, 0);
    if (b.error) {
        free(b.data);
        *plist_xml = NULL;
        *length = 0;
        return PLIST_ERR_NO_MEM;
    }
    *plist_xml = (char *) b.data;
    *length = (uint32_t) (b.len - 1);
    return PLIST_ERR_SUCCESS;
}
