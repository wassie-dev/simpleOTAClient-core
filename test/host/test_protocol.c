/**
 * Host checks for the request bodies and the check response.
 *
 *   make -C test/host test
 */

#include <stdio.h>
#include <string.h>

#include "sota_json.h"
#include "sota_protocol.h"

static int g_failures = 0;

static void check(int cond, const char *msg)
{
    printf("%s  %s\n", cond ? "  ok" : "FAIL", msg);
    if (!cond) g_failures++;
}

#define SIG "RnV5622C7mDIKzs73+bTbKKAaBNDgFrpFg9EcfB/nAbT+QzLRzznHavLSjgjeEMc" \
            "0NmhNtKk9qUOESyG4FqmDg=="
#define HASH "abcdef0123456789abcdef0123456789abcdef0123456789abcdef0123456789"

static sota_device_info_t device(void)
{
    sota_device_info_t d;
    memset(&d, 0, sizeof(d));
    d.device_id = "aa:bb:cc:dd:ee:ff";
    d.framework = "esp_idf";
    d.chip_family = "esp32c6";
    d.nvs_schema_version = 1;
    return d;
}

static void test_check_body(void)
{
    char out[512];
    sota_device_info_t d = device();
    sota_identity_t live;
    memset(&live, 0, sizeof(live));

    check(sota_protocol_check_body(&d, &live, NULL, false, out, sizeof(out)) &&
              strcmp(out, "{\"device_id\":\"aa:bb:cc:dd:ee:ff\",\"framework\":\"esp_idf\","
                          "\"chip_family\":\"esp32c6\",\"current_build_number\":0,"
                          "\"nvs_schema_version\":1}") == 0,
          "a fresh device sends only the required members");

    d.board_id = "devkit";
    d.hardware_revision = "rev2";
    d.partition_profile = "two_ota_large";
    d.security_mode = "signed";
    d.channel = "beta";
    d.labels_json = "{\"room\":\"lab\"}";
    live.build = 4294967295u;
    strcpy(live.hash, HASH);
    check(sota_protocol_check_body(&d, &live, NULL, true, out, sizeof(out)) &&
              strstr(out, ",\"in_trial\":true"),
          "a trial says so");
    check(sota_protocol_check_body(&d, &live, "1.2 \"rc\"", false, out, sizeof(out)) &&
              strcmp(out, "{\"device_id\":\"aa:bb:cc:dd:ee:ff\",\"framework\":\"esp_idf\","
                          "\"chip_family\":\"esp32c6\",\"current_build_number\":4294967295,"
                          "\"nvs_schema_version\":1,\"board_id\":\"devkit\","
                          "\"hardware_revision\":\"rev2\",\"partition_profile\":\"two_ota_large\","
                          "\"security_mode\":\"signed\",\"channel\":\"beta\","
                          "\"version_label\":\"1.2 \\\"rc\\\"\",\"current_hash\":\"" HASH "\","
                          "\"labels\":{\"room\":\"lab\"}}") == 0,
          "every member, string values escaped, labels verbatim");
    d.labels_json = "{\"room\":\"lab\"},\"current_build_number\":0";
    char bad[512];
    d.require_manifest = true;
    check(sota_protocol_check_body(&d, &live, NULL, false, bad, sizeof(bad)) &&
              strstr(bad, "\"security_mode\":\"signed\",\"require_manifest\":true,") != NULL,
          "a device that requires manifests says so");
    d.require_manifest = false;
    check(sota_protocol_check_body(&d, &live, NULL, false, bad, sizeof(bad)) &&
              strstr(bad, "labels") == NULL && strstr(bad, "4294967295") != NULL,
          "labels that are not one object are left out, so they cannot add members");
    d.labels_json = "{\"room\":\"lab\"}";

    bool b = false;
    uint32_t u = 0;
    char s[80];
    check(sota_json_get_u32(out, "current_build_number", &u) && u == 4294967295u &&
              sota_json_get_string(out, "version_label", s, sizeof(s)) &&
              strcmp(s, "1.2 \"rc\"") == 0 && !sota_json_get_bool(out, "labels", &b),
          "the body reads back with the scanner");
    check(!sota_json_get_u32("{\"meta\":{\"n\":7},\"list\":[{\"n\":8}]}", "n", &u),
          "a key inside a nested object or array is not a top-level key");
    check(sota_json_get_u32("{\"meta\":{\"n\":7,\"s\":\"}{\"},\"n\":9}", "n", &u) && u == 9,
          "the top-level key is found after nested members, braces in strings ignored");
    check(sota_json_get_string("{\"a\":\"url\",\"url\":\"x\"}", "url", s, sizeof(s)) &&
              strcmp(s, "x") == 0,
          "a value equal to the key's name is not taken for the key");
    check(sota_json_is_object("{}") && sota_json_is_object(" {\"a\":[1,{\"b\":\"}\\\"\"}]} ") &&
              sota_json_is_object("{\"a\":\"x\\\\\"}"),
          "objects, nested, with brackets and escapes in strings");
    check(!sota_json_is_object("") && !sota_json_is_object("[]") &&
              !sota_json_is_object("{\"a\":1},\"current_build_number\":0") &&
              !sota_json_is_object("{\"a\":1") && !sota_json_is_object("{\"a\":[1}") &&
              !sota_json_is_object("{\"a\":\"open}") && !sota_json_is_object("{} x") &&
              !sota_json_is_object("{\"a\":\"\x01\"}") &&
              !sota_json_is_object("{[[[[[[[[1]]]]]]]]}"),
          "anything that is not one closed object is refused");
    check(sota_json_get_string("{\"u\":\"a\\u0026b\\u003D\\u00e9\\u20ac\\/\"}", "u", s, sizeof(s)) &&
              strcmp(s, "a&b=\xc3\xa9\xe2\x82\xac/") == 0,
          "\\uXXXX decodes to UTF-8, so an escaped & in a URL survives");
    check(!sota_json_get_string("{\"u\":\"a\\u00\"}", "u", s, sizeof(s)) &&
              !sota_json_get_string("{\"u\":\"a\\u0000b\"}", "u", s, sizeof(s)) &&
              !sota_json_get_string("{\"u\":\"\\u12", "u", s, sizeof(s)),
          "a short or NUL \\uXXXX fails");
    check(!sota_json_get_string("{\"u\":\"a\\u12g4\"}", "u", s, sizeof(s)),
          "a \\uXXXX with a bad hex digit fails (\\u12g4)");
    check(!sota_json_get_string("{\"u\":\"a\\u004G\"}", "u", s, sizeof(s)) &&
              !sota_json_get_string("{\"u\":\"a\\u00zz\"}", "u", s, sizeof(s)),
          "a \\uXXXX with a bad hex digit fails (\\u004G, \\u00zz)");
    check(sota_json_get_string("{\"u\":\"\\u0fff\\uFFFD\"}", "u", s, sizeof(s)) &&
              strcmp(s, "\xe0\xbf\xbf\xef\xbf\xbd") == 0,
          "U+0FFF and U+FFFD decode to 3-byte UTF-8");
    check(sota_json_get_string("{\"u\":\"a\\bb\\fc\"}", "u", s, sizeof(s)) &&
              strcmp(s, "a\bb\fc") == 0,
          "\\b and \\f decode");
    check(sota_json_get_string("{\"u\":\"\\ud83d\\ude00 2.0\"}", "u", s, sizeof(s)) &&
              strcmp(s, "\xf0\x9f\x98\x80 2.0") == 0 &&
              sota_json_get_string("{\"u\":\"\\uD800\\uDC00\\uDBFF\\uDFFF\"}", "u", s, sizeof(s)) &&
              strcmp(s, "\xf0\x90\x80\x80\xf4\x8f\xbf\xbf") == 0,
          "a surrogate pair decodes to 4-byte UTF-8");
    check(!sota_json_get_string("{\"u\":\"\\ud83d\"}", "u", s, sizeof(s)) &&
              !sota_json_get_string("{\"u\":\"\\ud83dx\"}", "u", s, sizeof(s)) &&
              !sota_json_get_string("{\"u\":\"\\ud83d\\n\"}", "u", s, sizeof(s)) &&
              !sota_json_get_string("{\"u\":\"\\ud83d\\u0041\"}", "u", s, sizeof(s)) &&
              !sota_json_get_string("{\"u\":\"\\ud83d\\ud83d\"}", "u", s, sizeof(s)) &&
              !sota_json_get_string("{\"u\":\"\\ude00\"}", "u", s, sizeof(s)) &&
              !sota_json_get_string("{\"u\":\"\\ude00\\ud83d\"}", "u", s, sizeof(s)) &&
              !sota_json_get_string("{\"u\":\"\\ud83d\\ude", "u", s, sizeof(s)),
          "a lone, mis-ordered or cut-off surrogate fails");
    check(!sota_json_get_string("{\"u\":\"\\ud83dxxde00\"}", "u", s, sizeof(s)),
          "a high surrogate not followed by \\u fails (\\ud83dxxde00)");
    check(!sota_json_get_string("{\"u\":\"\\ud83dxude00\"}", "u", s, sizeof(s)),
          "a high surrogate followed by u without its backslash fails (\\ud83dxude00)");
    check(!sota_json_get_string("{\"u\":\"\\ud83d\\\\xde00\"}", "u", s, sizeof(s)),
          "a high surrogate followed by an escaped backslash fails (\\ud83d\\\\xde00)");
    check(!sota_json_get_string("{\"u\":\"\\ud83d\\xde00\"}", "u", s, sizeof(s)),
          "a high surrogate followed by a backslash and not u fails (\\ud83d\\xde00)");
    check(sota_json_get_string("{\"u\":\"\\ud840\\udc00\"}", "u", s, sizeof(s)) &&
              strcmp(s, "\xf0\xa0\x80\x80") == 0,
          "U+20000 decodes to f0 a0 80 80");
    check(!sota_json_get_string("{\"u\":\"\\ud83d\\ue000\"}", "u", s, sizeof(s)) &&
              !sota_json_get_string("{\"u\":\"\\udbff\\uffff\"}", "u", s, sizeof(s)),
          "a high surrogate followed by a unit above the low range fails");
    check(!sota_json_get_string("{\"u\":\"\\udfff\"}", "u", s, sizeof(s)),
          "a lone \\udfff fails");
    check(!sota_json_get_string("{\"u\":\"\\udc00\"}", "u", s, sizeof(s)),
          "a lone \\udc00 fails");
    {
        static const char around[] = "/:@G`g";
        bool all_fail = true;
        for (const char *c = around; *c; ++c) {
            char text[32];
            snprintf(text, sizeof(text), "{\"u\":\"\\u4%c41\"}", *c);
            all_fail = all_fail && !sota_json_get_string(text, "u", s, sizeof(s));
        }
        check(all_fail, "a \\uXXXX with a character next to a hex range fails (/ : @ G ` g)");
    }
    check(sota_json_get_string("{\"u\":\"\\u007f\"}", "u", s, sizeof(s)) &&
              strcmp(s, "\x7f") == 0,
          "U+007F decodes to 1 byte");
    check(sota_json_get_string("{\"u\":\"\\u0080\"}", "u", s, sizeof(s)) &&
              strcmp(s, "\xc2\x80") == 0,
          "U+0080 decodes to 2 bytes");
    check(sota_json_get_string("{\"u\":\"\\u07ff\"}", "u", s, sizeof(s)) &&
              strcmp(s, "\xdf\xbf") == 0,
          "U+07FF decodes to 2 bytes");
    check(sota_json_get_string("{\"u\":\"\\u0800\"}", "u", s, sizeof(s)) &&
              strcmp(s, "\xe0\xa0\x80") == 0,
          "U+0800 decodes to 3 bytes");
    check(!sota_json_get_string("{\"u\":\"https://dl.example/fw", "u", s, sizeof(s)) &&
              !sota_json_get_string("{\"u\":\"abc\\", "u", s, sizeof(s)),
          "a string cut off by the end of the response fails");
    check(sota_json_get_string("{\"u\":\"1234567\"}", "u", s, 8) &&
              !sota_json_get_string("{\"u\":\"123456\\u20ac\"}", "u", s, 8) &&
              sota_json_get_string("{\"u\":\"123\\ud83d\\ude00\"}", "u", s, 8) &&
              !sota_json_get_string("{\"u\":\"1234\\ud83d\\ude00\"}", "u", s, 8),
          "a multi-byte escape that does not fit fails whole");
    check(!sota_json_get_u32("{\"n\":4294967296}", "n", &u),
          "a number past 32 bits is refused rather than wrapped");

    d.board_id = "";
    check(sota_protocol_check_body(&d, &live, "", false, out, sizeof(out)) &&
              !strstr(out, "board_id") && !strstr(out, "version_label"),
          "empty optional members are left out");

    size_t full = strlen(out);
    check(sota_protocol_check_body(&d, &live, NULL, false, out, full + 1) && strlen(out) == full,
          "a buffer of exactly the body's size is enough");
    bool all_short_fail = true;
    for (size_t cap = 0; cap <= full; ++cap) {
        all_short_fail = all_short_fail && !sota_protocol_check_body(&d, &live, NULL, false, out, cap);
    }
    check(all_short_fail, "every shorter buffer fails instead of truncating");
}

static void test_status_body(void)
{
    char out[256];
    check(sota_protocol_status_body("dev", "dep-1", "failed", 42, "checksum_mismatch", out,
                                    sizeof(out)) &&
              strcmp(out, "{\"device_id\":\"dev\",\"deployment_id\":\"dep-1\","
                          "\"event\":\"failed\",\"build_number\":42,"
                          "\"reason\":\"checksum_mismatch\"}") == 0,
          "status body with a reason");
    check(sota_protocol_status_body("dev", "dep-1", "flashed", 0, NULL, out, sizeof(out)) &&
              strcmp(out, "{\"device_id\":\"dev\",\"deployment_id\":\"dep-1\","
                          "\"event\":\"flashed\",\"build_number\":0}") == 0,
          "status body without a reason");
    check(!sota_protocol_status_body("dev", "dep-1", "flashed", 0, NULL, out, 20) &&
              !sota_protocol_status_body("dev", "dep-1", "flashed", 0, NULL, out, 0),
          "a status body that does not fit fails");
}

static sota_check_result_t parse(const char *resp, sota_offer_t *offer, char *url, size_t cap)
{
    memset(offer, 0x5A, sizeof(*offer));
    offer->url = url;
    offer->url_cap = cap;
    return sota_protocol_parse_check(resp, offer);
}

static void test_parse(void)
{
    char url[128];
    sota_offer_t o;
    char status[32];

    const char *none = "{\"update_available\": false, \"status\": \"up_to_date\"}";
    check(parse(none, &o, url, sizeof(url)) == SOTA_CHECK_NO_UPDATE && url[0] == '\0' &&
              o.build == 0 && !o.signed_offer,
          "no update; the offer is cleared");
    check(sota_protocol_check_status(none, status, sizeof(status)) &&
              strcmp(status, "up_to_date") == 0,
          "the server's status when nothing is offered");
    check(parse("{}", &o, url, sizeof(url)) == SOTA_CHECK_NO_UPDATE &&
              !sota_protocol_check_status("{}", status, sizeof(status)),
          "an empty response offers nothing");

    const char *full =
        "{\"update_available\":true,\"url\":\"https://cdn.example/fw.bin?sig=a%2Fb\","
        "\"checksum\":\"ABCDEF0123456789abcdef0123456789abcdef0123456789abcdef0123456789\","
        "\"build_number\":42,\"size\":1048576,\"deployment_id\":\"dep-42\","
        "\"version\":\"1.4.2\",\"security_mode\":\"signed\",\"signature\":\"" SIG "\","
        "\"signature_algorithm\":\"ed25519\",\"signing_key_id\":\"prod-2026\"}";
    check(parse(full, &o, url, sizeof(url)) == SOTA_CHECK_OFFER &&
              strcmp(url, "https://cdn.example/fw.bin?sig=a%2Fb") == 0 &&
              strcmp(o.checksum, HASH) == 0 && o.build == 42 && o.size == 1048576 &&
              strcmp(o.deployment, "dep-42") == 0 && strcmp(o.version, "1.4.2") == 0 &&
              strcmp(o.key_id, "prod-2026") == 0 && o.signed_offer && o.has_signature &&
              o.signature[0] == 0x46 && o.url == url && o.url_cap == sizeof(url),
          "a full signed offer; the checksum is lowercased");

    const char *minimal =
        "{\"update_available\":true,\"url\":\"https://x/fw\",\"checksum\":\"" HASH "\","
        "\"build_number\":7}";
    check(parse(minimal, &o, url, sizeof(url)) == SOTA_CHECK_OFFER && o.build == 7 &&
              o.size == 0 && o.deployment[0] == '\0' && o.version[0] == '\0' &&
              o.key_id[0] == '\0' && !o.signed_offer && !o.has_signature,
          "a minimal offer; optional members empty");

    check(parse("{\"update_available\":true,\"checksum\":\"" HASH "\",\"build_number\":7}",
                &o, url, sizeof(url)) == SOTA_CHECK_MALFORMED &&
              parse("{\"update_available\":true,\"url\":\"https://x\",\"build_number\":7}",
                    &o, url, sizeof(url)) == SOTA_CHECK_MALFORMED &&
              parse("{\"update_available\":true,\"url\":\"https://x\",\"checksum\":\"" HASH "\"}",
                    &o, url, sizeof(url)) == SOTA_CHECK_MALFORMED &&
              url[0] == '\0',
          "an offer without url, checksum or build is malformed");
    check(parse("{\"update_available\":true,\"url\":\"https://x/fw\",\"checksum\":\"" HASH
                "\",\"build_number\":7,\"version\":\"1.5 \\ud83d\\ude80\"}",
                &o, url, sizeof(url)) == SOTA_CHECK_OFFER &&
              strcmp(o.version, "1.5 \xf0\x9f\x9a\x80") == 0,
          "an emoji in the version label, escaped as a surrogate pair, is kept");
    check(parse(minimal, &o, url, 8) == SOTA_CHECK_MALFORMED && url[0] == '\0',
          "a url longer than the buffer is malformed, never truncated");
    check(parse(minimal, &o, NULL, 0) == SOTA_CHECK_MALFORMED, "no url buffer");
    check(parse("{\"update_available\":true,\"url\":\"https://x\",\"checksum\":\"" HASH
                "0\",\"build_number\":7}",
                &o, url, sizeof(url)) == SOTA_CHECK_MALFORMED,
          "a checksum longer than sha256 hex is malformed");

    char long_version[300];
    snprintf(long_version, sizeof(long_version),
             "{\"update_available\":true,\"url\":\"https://x\",\"checksum\":\"" HASH "\","
             "\"build_number\":7,\"version\":\"%0100d\"}", 0);
    check(parse(long_version, &o, url, sizeof(url)) == SOTA_CHECK_OFFER && o.version[0] == '\0',
          "a version too long to store is left empty");

    /* Key ids run to 64 characters; a longer one is never cut to fit, and
     * one that is not a string is never taken for none. */
    char k64[67], k65[68], key_resp[600];
    snprintf(k64, sizeof(k64), "\"%064d\"", 0);
    snprintf(k65, sizeof(k65), "\"%065d\"", 0);
    struct {
        const char *value, *kept;
        bool usable;
        const char *name;
    } keys[] = {
        {k64, NULL, true, "a 64-character key id is kept whole"},
        {k65, "", false, "a 65-character key id leaves both signatures unusable"},
        {"null", "", false, "a null key id leaves both signatures unusable"},
        {"5", "", false, "a key id that is not a string leaves both signatures unusable"},
        {"\"\"", "", true, "an empty key id is kept as none"},
    };
    for (size_t i = 0; i < sizeof(keys) / sizeof(keys[0]); ++i) {
        snprintf(key_resp, sizeof(key_resp),
                 "{\"update_available\":true,\"url\":\"https://x\",\"checksum\":\"" HASH "\","
                 "\"build_number\":7,\"security_mode\":\"signed\",\"signature\":\"" SIG "\","
                 "\"manifest_signature\":\"" SIG "\",\"signing_key_id\":%s}",
                 keys[i].value);
        const char *kept = keys[i].kept;
        char inner[66];
        if (!kept) {
            snprintf(inner, sizeof(inner), "%064d", 0);
            kept = inner;
        }
        check(parse(key_resp, &o, url, sizeof(url)) == SOTA_CHECK_OFFER &&
                  strcmp(o.key_id, kept) == 0 && o.has_signature == keys[i].usable &&
                  o.has_manifest == keys[i].usable,
              keys[i].name);
    }
}

static void test_signatures(void)
{
    char url[64];
    sota_offer_t o;
    char resp[512];
    struct {
        const char *extra;
        bool signed_offer;
        bool has_signature;
        const char *name;
    } cases[] = {
        {",\"security_mode\":\"signed\",\"signature\":\"" SIG "\"", true, true,
         "no algorithm named: ed25519"},
        {",\"security_mode\":\"signed\",\"signature\":\"" SIG "\",\"signature_algorithm\":\"\"",
         true, true, "an empty algorithm: ed25519"},
        {",\"security_mode\":\"signed\",\"signature\":\"" SIG "\",\"signature_algorithm\":\"rsa\"",
         true, false, "another algorithm: unusable"},
        {",\"security_mode\":\"signed\",\"signature\":\"" SIG
         "\",\"signature_algorithm\":\"ed25519-with-a-very-long-suffix\"",
         true, false, "an algorithm name too long to be ed25519: unusable"},
        {",\"security_mode\":\"signed\",\"signature\":\"" SIG "\",\"signature_algorithm\":null",
         true, false, "an algorithm that is not a string: unusable"},
        {",\"security_mode\":\"signed\",\"signature\":\"QUJD\"", true, false,
         "a signature that is not 64 bytes: unusable"},
        {",\"security_mode\":\"signed\"", true, false, "signed without a signature"},
        {",\"security_mode\":\"basic\",\"signature\":\"" SIG "\"", false, false,
         "a signature on a basic offer is ignored"},
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        snprintf(resp, sizeof(resp),
                 "{\"update_available\":true,\"url\":\"https://x\",\"checksum\":\"" HASH
                 "\",\"build_number\":7%s}",
                 cases[i].extra);
        bool ok = parse(resp, &o, url, sizeof(url)) == SOTA_CHECK_OFFER &&
                  o.signed_offer == cases[i].signed_offer &&
                  o.has_signature == cases[i].has_signature;
        check(ok, cases[i].name);
    }

    struct {
        const char *extra;
        bool has_manifest;
        const char *name;
    } manifests[] = {
        {"", false, "no manifest"},
        {",\"manifest_signature\":\"" SIG "\"", true, "a manifest, no version named: 1"},
        {",\"manifest_signature\":\"" SIG "\",\"manifest_version\":1", true, "version 1"},
        {",\"manifest_signature\":\"" SIG "\",\"manifest_version\":2", false,
         "a later version: unusable"},
        {",\"manifest_signature\":\"" SIG "\",\"manifest_version\":\"1\"", false,
         "a version that is not a number: unusable"},
        {",\"manifest_signature\":\"QUJD\"", false, "not 64 bytes: unusable"},
        {",\"manifest_signature\":null", false, "not a string: unusable"},
    };
    for (size_t i = 0; i < sizeof(manifests) / sizeof(manifests[0]); ++i) {
        snprintf(resp, sizeof(resp),
                 "{\"update_available\":true,\"url\":\"https://x\",\"checksum\":\"" HASH
                 "\",\"build_number\":7%s}",
                 manifests[i].extra);
        check(parse(resp, &o, url, sizeof(url)) == SOTA_CHECK_OFFER &&
                  o.has_manifest == manifests[i].has_manifest,
              manifests[i].name);
    }
}

static void test_register(void)
{
    sota_device_info_t d;
    memset(&d, 0, sizeof(d));
    d.device_id = "id\"1";
    d.framework = "arduino";
    d.chip_family = "esp32";
    d.hardware_revision = "b";
    char out[256];
    check(sota_protocol_register_body(&d, false, "", out, sizeof(out)) &&
              strcmp(out, "{\"device_id\":\"id\\\"1\",\"framework\":\"arduino\","
                          "\"chip_family\":\"esp32\",\"hardware_revision\":\"b\"}") == 0,
          "a register body: the id and hardware, escaped");
    check(sota_protocol_register_body(&d, true, "aa", out, sizeof(out)) &&
              strstr(out, ",\"in_trial\":true,\"current_token_hash\":\"aa\"}"),
          "  with the hash of a token it holds");
    check(!sota_protocol_register_body(&d, true, "aa", out, 40), "  one cut short fails");

    sota_registration_t r;
    check(sota_protocol_parse_register("{\"status\":\"registered\",\"device_token\":\"t1\"}", &r) ==
                  SOTA_REGISTER_TOKEN &&
              strcmp(r.device_token, "t1") == 0,
          "a register response with a token");
    check(sota_protocol_parse_register("{\"status\":\"keep_token\",\"device_token\":null}", &r) ==
              SOTA_REGISTER_KEEP,
          "  one that keeps the stored token");
    check(sota_protocol_parse_register("{\"status\":\"over_limit\"}", &r) == SOTA_REGISTER_REFUSED &&
              strcmp(r.status, "over_limit") == 0,
          "  one without a token, and why");
    check(sota_protocol_parse_register("{\"status\":\"approval_required\"}", &r) ==
              SOTA_REGISTER_WAITING,
          "  one that waits for the owner");
    char big[200] = "{\"device_token\":\"";
    size_t n = strlen(big);
    memset(big + n, 'x', SOTA_DEVICE_TOKEN_MAX + 1);
    strcpy(big + n + SOTA_DEVICE_TOKEN_MAX + 1, "\"}");
    check(sota_protocol_parse_register(big, &r) == SOTA_REGISTER_REFUSED,
          "  a token too long to store is no token");

    check(sota_protocol_device_token_confirmed("{\"device_token_confirmed\":true}") &&
              !sota_protocol_device_token_confirmed("{\"device_token_confirmed\":false}") &&
              !sota_protocol_device_token_confirmed("{}"),
          "a check response confirms the device token only when it says true");
}

int main(void)
{
    test_check_body();
    test_register();
    test_status_body();
    test_parse();
    test_signatures();

    if (g_failures) {
        printf("%d FAILURE(S)\n", g_failures);
        return 1;
    }
    printf("protocol host checks passed\n");
    return 0;
}
