/**
 * Host checks for the ESP32 port's sota_kv.h reads over a stub nvs.h: a
 * value that is missing is told from one that storage failed to read.
 *
 *   make -C test/host test
 */

#include <stdio.h>
#include <string.h>

#include "nvs.h"
#include "sota_kv.h"

static int g_failures = 0;

static void check(int cond, const char *msg)
{
    printf("%s  %s\n", cond ? "  ok" : "FAIL", msg);
    if (!cond) g_failures++;
}

static esp_err_t g_open, g_size, g_value; /* What each step of a read answers. */
static int g_handles;

esp_err_t nvs_open(const char *ns, nvs_open_mode_t mode, nvs_handle_t *out)
{
    (void)ns; (void)mode;
    *out = 1;
    g_handles += g_open == ESP_OK;
    return g_open;
}
void nvs_close(nvs_handle_t h) { (void)h; --g_handles; }
esp_err_t nvs_get_u8(nvs_handle_t h, const char *key, uint8_t *out)
{
    (void)h; (void)key;
    if (g_value == ESP_OK) *out = 7;
    return g_value;
}
esp_err_t nvs_get_u32(nvs_handle_t h, const char *key, uint32_t *out)
{
    (void)h; (void)key;
    if (g_value == ESP_OK) *out = 7;
    return g_value;
}
/* The value "abc", which is 4 bytes. */
static esp_err_t get_abc(void *out, size_t *len)
{
    esp_err_t err = out ? g_value : g_size;
    if (err != ESP_OK) return err;
    if (out) memcpy(out, "abc", 4);
    *len = 4;
    return ESP_OK;
}
esp_err_t nvs_get_str(nvs_handle_t h, const char *key, char *out, size_t *len)
{
    (void)h; (void)key;
    return get_abc(out, len);
}
esp_err_t nvs_get_blob(nvs_handle_t h, const char *key, void *out, size_t *len)
{
    (void)h; (void)key;
    return get_abc(out, len);
}
esp_err_t nvs_commit(nvs_handle_t h) { (void)h; return ESP_OK; }
esp_err_t nvs_set_u8(nvs_handle_t h, const char *key, uint8_t value)
{
    (void)h; (void)key; (void)value;
    return ESP_OK;
}
esp_err_t nvs_set_u32(nvs_handle_t h, const char *key, uint32_t value)
{
    (void)h; (void)key; (void)value;
    return ESP_OK;
}
esp_err_t nvs_set_str(nvs_handle_t h, const char *key, const char *value)
{
    (void)h; (void)key; (void)value;
    return ESP_OK;
}
esp_err_t nvs_set_blob(nvs_handle_t h, const char *key, const void *value, size_t len)
{
    (void)h; (void)key; (void)value; (void)len;
    return ESP_OK;
}
esp_err_t nvs_erase_key(nvs_handle_t h, const char *key) { (void)h; (void)key; return ESP_OK; }

/* Every kind of read gives this result and closes its handle. */
static bool all_read(esp_err_t open, esp_err_t size, esp_err_t value, sota_kv_read_t want)
{
    uint8_t u8 = 1;
    uint32_t u32 = 1;
    char str[4] = "x", blob[4] = "x";
    g_open = open;
    g_size = size;
    g_value = value;
    bool ok = sota_kv_get_u8("k", &u8) == want && sota_kv_get_u32("k", &u32) == want &&
              sota_kv_get_str("k", str, sizeof(str)) == want &&
              sota_kv_get_blob("k", blob, sizeof(blob)) == want && g_handles == 0;
    return ok && (want == SOTA_KV_FOUND ? u8 == 7 && u32 == 7 && !strcmp(str, "abc")
                                        : u8 == 1 && u32 == 1 && str[0] == 'x' && blob[0] == 'x');
}

int main(void)
{
    check(all_read(ESP_OK, ESP_OK, ESP_OK, SOTA_KV_FOUND), "a value is found");
    check(all_read(ESP_ERR_NVS_NOT_FOUND, ESP_OK, ESP_OK, SOTA_KV_MISSING),
          "nothing stored yet: missing");
    check(all_read(ESP_OK, ESP_ERR_NVS_NOT_FOUND, ESP_ERR_NVS_NOT_FOUND, SOTA_KV_MISSING),
          "no such key: missing");
    check(all_read(ESP_OK, ESP_ERR_NVS_TYPE_MISMATCH, ESP_ERR_NVS_TYPE_MISMATCH, SOTA_KV_MISSING),
          "another type: missing");
    check(all_read(ESP_ERR_NO_MEM, ESP_OK, ESP_OK, SOTA_KV_UNREADABLE) &&
              all_read(ESP_ERR_NVS_NOT_INITIALIZED, ESP_OK, ESP_OK, SOTA_KV_UNREADABLE),
          "a store that does not open: unreadable");
    check(all_read(ESP_OK, ESP_FAIL, ESP_FAIL, SOTA_KV_UNREADABLE) &&
              all_read(ESP_OK, ESP_OK, ESP_FAIL, SOTA_KV_UNREADABLE),
          "a read that fails: unreadable");

    char small[3], big[8];
    g_open = g_size = g_value = ESP_OK;
    check(sota_kv_get_str("k", small, sizeof(small)) == SOTA_KV_MISSING &&
              sota_kv_get_blob("k", big, sizeof(big)) == SOTA_KV_MISSING,
          "a value of another size: missing");

    printf("\n%s (%d failure%s)\n", g_failures ? "FAILED" : "PASSED", g_failures,
           g_failures == 1 ? "" : "s");
    return g_failures ? 1 : 0;
}
