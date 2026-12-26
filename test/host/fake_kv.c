/**
 * fake_kv.c - see fake_kv.h. Types are kept, as NVS keeps them: a read of
 * another type fails.
 */

#include "fake_kv.h"

#include <string.h>

#include "sota_kv.h"

enum { T_U8, T_U32, T_STR, T_BLOB };

typedef struct {
    char key[16];
    int type;
    size_t len;
    unsigned char data[256];
} entry_t;

static entry_t s_entries[32];
static size_t s_count;
static int s_budget = -1;
static int s_writes;
static int s_fail_at = -1;
static int s_fail_from = -1;
static const char *s_unreadable;
static int s_reads;
static const char *s_read_fail_key;
static int s_read_fail_at = -1;
static int s_read_hook_at = -1;
static void (*s_read_hook)(void);
static void (*s_cut_hook)(void);

void fake_kv_reset(void)
{
    memset(s_entries, 0, sizeof(s_entries));
    s_count = 0;
    s_budget = -1;
    s_writes = 0;
    s_fail_at = -1;
    s_fail_from = -1;
    s_unreadable = NULL;
    s_reads = 0;
    s_read_fail_at = -1;
    s_read_hook_at = -1;
}

void fake_kv_cut_after(int n) { s_budget = n; }
void fake_kv_fail_nth(int n) { s_fail_at = n; }
void fake_kv_set_cut_hook(void (*hook)(void)) { s_cut_hook = hook; }
void fake_kv_fail_from(int n) { s_fail_from = n; }
void fake_kv_fail_read(const char *key, int n)
{
    s_read_fail_key = key;
    s_read_fail_at = n;
}
void fake_kv_before_read(int n, void (*hook)(void))
{
    s_read_hook_at = n;
    s_read_hook = hook;
}
int fake_kv_reads(void) { return s_reads; }
void fake_kv_unreadable(const char *key) { s_unreadable = key; }
void fake_kv_power_on(void) { s_budget = s_fail_from = -1; }
int fake_kv_writes(void) { return s_writes; }
size_t fake_kv_count(void) { return s_count; }

static entry_t *find(const char *key)
{
    for (size_t i = 0; i < s_count; ++i) {
        if (strcmp(s_entries[i].key, key) == 0) return &s_entries[i];
    }
    return NULL;
}

bool fake_kv_str_is(const char *key, const char *value)
{
    const entry_t *e = find(key);
    return e ? e->type == T_STR && strcmp((const char *)e->data, value) == 0 : !value[0];
}

bool fake_kv_step(void)
{
    if (s_budget == 0) {
        if (s_cut_hook) s_cut_hook();
        return false;
    }
    if (s_budget > 0) --s_budget;
    return true;
}

/* One write is allowed through the budget. NVS keys are at most 15 chars. */
static bool may_write(const char *key)
{
    if (strlen(key) > 15) return false;
    if (s_fail_at >= 0 && s_fail_at-- == 0) return false;
    if (s_fail_from == 0) return false;
    if (s_fail_from > 0) --s_fail_from;
    if (!fake_kv_step()) return false;
    ++s_writes;
    return true;
}

static bool put(const char *key, int type, const void *data, size_t len)
{
    if (len > sizeof(s_entries[0].data) || !may_write(key)) return false;
    entry_t *e = find(key);
    if (!e) {
        if (s_count == sizeof(s_entries) / sizeof(s_entries[0])) return false;
        e = &s_entries[s_count++];
        strcpy(e->key, key);
    }
    e->type = type;
    e->len = len;
    memcpy(e->data, data, len);
    return true;
}

static bool may_read(const char *key)
{
    ++s_reads;
    if (s_read_hook_at >= 0 && s_read_hook_at-- == 0) s_read_hook();
    if (s_unreadable && strcmp(s_unreadable, key) == 0) return false;
    bool counts = !s_read_fail_key || strcmp(s_read_fail_key, key) == 0;
    return !(counts && s_read_fail_at >= 0 && s_read_fail_at-- == 0);
}

/* Copies a value of this type, of len bytes, or for a string at most len. */
static sota_kv_read_t get(const char *key, int type, void *out, size_t len)
{
    if (!may_read(key)) return SOTA_KV_UNREADABLE;
    const entry_t *e = find(key);
    if (!e || e->type != type) return SOTA_KV_MISSING;
    if (type == T_STR ? e->len > len : e->len != len) return SOTA_KV_MISSING;
    memcpy(out, e->data, e->len);
    return SOTA_KV_FOUND;
}

sota_kv_read_t sota_kv_get_u8(const char *key, uint8_t *out) { return get(key, T_U8, out, 1); }
sota_kv_read_t sota_kv_get_u32(const char *key, uint32_t *out) { return get(key, T_U32, out, 4); }
sota_kv_read_t sota_kv_get_str(const char *key, char *out, size_t cap)
{
    return get(key, T_STR, out, cap);
}
sota_kv_read_t sota_kv_get_blob(const char *key, void *out, size_t len)
{
    return get(key, T_BLOB, out, len);
}

bool sota_kv_set_u8(const char *key, uint8_t value) { return put(key, T_U8, &value, 1); }
bool sota_kv_set_u32(const char *key, uint32_t value) { return put(key, T_U32, &value, 4); }
bool sota_kv_set_str(const char *key, const char *value)
{
    return put(key, T_STR, value, strlen(value) + 1);
}
bool sota_kv_set_blob(const char *key, const void *value, size_t len)
{
    return put(key, T_BLOB, value, len);
}

bool sota_kv_erase(const char *key)
{
    entry_t *e = find(key);
    if (!may_write(key)) return false;
    if (e) {
        *e = s_entries[--s_count];
        memset(&s_entries[s_count], 0, sizeof(entry_t));
    }
    return true;
}
