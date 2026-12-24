/**
 * Host checks for registration and the stored device token, on the fake
 * device and server of fake_hal.h: a new board, changed compiled-in
 * tokens, refusals, trials and rollbacks, servers without registration,
 * and power cuts at every write.
 *
 *   make -C test/host test
 */

#include <stdio.h>
#include <string.h>

#include "fake_hal.h"
#include "fake_kv.h"
#include "sota_boot.h"
#include "sota_engine.h"
#include "sota_engine_priv.h"
#include "sota_kv.h"
#include "sota_token.h"
#include "sota_trial.h"

#define REG_A "soto_reg_a"
#define REG_A2 "soto_reg_a2"
#define REG_B "soto_reg_b"

/* A simulated reset leaves the heap behind, as a real one does. */
const char *__asan_default_options(void);
const char *__asan_default_options(void) { return "detect_leaks=0"; }

static int g_failures = 0;

static void check(int cond, const char *msg)
{
    printf("%s  %s\n", cond ? "  ok" : "FAIL", msg);
    if (!cond) g_failures++;
}

static sota_engine_t g_e;
static sota_config_t g_cfg;
static const char *g_tokens[2]; /* The token compiled into each slot's image. */
static int g_reset;
static bool g_init_ok;
static uint32_t g_wait;

static void act_boot(void)
{
    sota_engine_deinit(&g_e);
    sota_engine_waiting = false;
    fake_bootloader(g_reset);
    g_cfg.token = g_tokens[fw.running];
    g_init_ok = sota_engine_init(&g_e, &g_cfg);
    sota_engine_validate_boot(&g_e);
}
static void act_step(void) { g_wait = sota_engine_step(&g_e, true); }

/* 0 when the action returned, else the FAKE_JUMP_* that ended it. */
static int run(void (*action)(void))
{
    int jump = setjmp(fake_reset_target);
    if (!jump) action();
    return jump;
}

static void boot(int reset_reason)
{
    g_reset = reset_reason;
    while (run(act_boot) == FAKE_JUMP_RESTART) g_reset = SOTA_RST_SW;
}

/* A managed step, after the time since the last one has passed. */
static int step(void)
{
    fw.sleep_ms += SOTA_REGISTER_HOLD_MS;
    return run(act_step);
}

static bool stored_is(const char *token)
{
    return fake_kv_str_is("sota_dev_tok", token);
}

static bool checks_in_with(const char *token)
{
    int checks = fs.checks;
    return step() == 0 && fs.checks == checks + 1 && g_e.last_check_ok &&
           strcmp(fs.last_bearer, token) == 0;
}

/* Slot A runs build 1, with this token compiled in, not booted yet. */
static void new_board(const char *compiled)
{
    fake_kv_reset();
    fake_world_reset(true);
    memset(&g_e, 0, sizeof(g_e));
    memset(&g_cfg, 0, sizeof(g_cfg));
    g_tokens[0] = g_tokens[1] = compiled;
    g_cfg.image_build = 1;
    g_cfg.device.device_id = "aa:bb:cc:dd:ee:ff";
    g_cfg.device.framework = "esp_idf";
    g_cfg.device.chip_family = "esp32";
    g_cfg.device.board_id = "board-1";
    g_cfg.device.nvs_schema_version = 1;
    g_cfg.auto_confirm = true;
    g_cfg.auto_reboot = true;
    g_cfg.rollback = true;
    fs.reg_token = REG_A;
}

/* A board that registered with REG_A and uses soto_dev_1. */
static void registered_board(void)
{
    new_board(REG_A);
    boot(SOTA_RST_POWERON);
    step();
}

/* Another image over USB into a slot, with this token compiled in. */
static void usb_flash_slot(int slot, const char *compiled)
{
    fake_usb_flash(slot, 1);
    g_tokens[slot] = compiled;
}

static void usb_flash(const char *compiled)
{
    usb_flash_slot(0, compiled);
    boot(SOTA_RST_POWERON);
}

/* Install build over the air, with this token compiled in, and boot it. */
static void ota_to(uint32_t build, const char *compiled)
{
    fake_server_offer(build, "dep");
    g_tokens[fw.running ^ 1] = compiled;
    check(step() == FAKE_JUMP_RESTART, "the update installs");
    boot(SOTA_RST_SW);
    check(g_e.in_trial, "  and runs as a trial");
}

static void test_new_board(void)
{
    new_board(REG_A);
    boot(SOTA_RST_POWERON);
    check(checks_in_with("soto_dev_1") && stored_is("soto_dev_1") && fs.registrations == 1,
          "a new board registers, stores its token and checks in with it");
    check(strstr(fs.last_register, "\"device_id\":\"aa:bb:cc:dd:ee:ff\"") &&
              strstr(fs.last_register, "\"board_id\":\"board-1\"") &&
              !strstr(fs.last_register, "token_hash"),
          "it sends its id and hardware, and no hash");
    boot(SOTA_RST_POWERON);
    check(checks_in_with("soto_dev_1") && fs.registrations == 1,
          "after a reboot it uses the stored token without registering again");

    new_board(NULL);
    boot(SOTA_RST_POWERON);
    check(!g_init_ok, "no token, compiled in or stored, fails init");

    new_board(REG_A);
    boot(SOTA_RST_POWERON);
    fake_kv_fail_nth(0);
    step();
    check(fs.checks == 0 && stored_is(""), "a token that cannot be stored is not used");
    check(checks_in_with("soto_dev_1"), "  and the next registration gets it again");
}

static void test_refusals(void)
{
    static const char *const refusals[] = {"approval_required", "over_limit", "device_inactive",
                                           "something_new"};
    for (int i = 0; i < 4; ++i) {
        new_board(REG_A);
        fs.refuse = refusals[i];
        boot(SOTA_RST_POWERON);
        step();
        uint32_t wait = g_wait;
        run(act_step);
        run(act_step);
        check(wait == SOTA_DEFAULT_CHECK_INTERVAL_S && fs.registrations == 1 && fs.checks == 0,
              refusals[i]);
        fs.refuse = NULL;
        check(checks_in_with("soto_dev_1"),
              "  waits, however often the app checks, then registers");
    }

    new_board(REG_A);
    boot(SOTA_RST_POWERON);
    fs.up = false;
    run(act_step);
    check(g_wait == 30, "a registration without an answer is retried like a check-in");
    fs.up = true;
    fs.busy_status = 429;
    fs.busy_retry_after_s = 900;
    run(act_step);
    check(g_wait >= 900, "and waits as long as a busy server asks");
    fs.busy_status = 0;
    run(act_step);
    check(g_e.last_check_ok, "until it goes through");
}

/* A rejected token is kept, and so is a report that is waiting. */
static void test_rejected_token(void)
{
    registered_board();
    ota_to(2, REG_A);
    sota_engine_confirm(&g_e);
    check(g_e.outbox.count == 1, "a confirmed report waits");
    strcpy(fs.device_token, "revoked");
    step();
    check(stored_is("soto_dev_1") && g_e.outbox.count == 1 && fs.registrations == 2 &&
              strstr(fs.last_register, "\"current_token_hash\""),
          "a 401 asks to register again and keeps the token and the report");
    check(g_wait == SOTA_DEFAULT_CHECK_INTERVAL_S, "  without quick retries");
    run(act_step);
    check(fs.registrations == 2, "  and not again within a minute, however often the app checks");
    boot(SOTA_RST_POWERON);
    check(stored_is("soto_dev_1") && g_e.outbox.count == 1, "  across a reboot too");
    fs.register_status = 503;
    step();
    check(g_wait == 30, "a registration the server cannot answer right now is retried soon");
    fs.register_status = 0;
    fs.approved = true;
    check(checks_in_with("soto_dev_2") && stored_is("soto_dev_2"),
          "once the owner allows it, the board has a new token in the same check");
    step();
    check(g_e.outbox.count == 0 && fake_server_count("confirmed", NULL) == 1,
          "  and the report arrives");
}

static void test_changed_token_ota(void)
{
    static const char *const compiled[] = {REG_A2, NULL, "soto_proj_x", "soto_dev_x"};
    for (int i = 0; i < 4; ++i) {
        registered_board();
        ota_to(2, compiled[i]);
        check(g_init_ok && checks_in_with("soto_dev_1") && !g_e.in_trial && fs.registrations == 1,
              compiled[i] ? compiled[i] : "no token");
        boot(SOTA_RST_POWERON);
        check(checks_in_with("soto_dev_1") && stored_is("soto_dev_1"),
              "  an OTA to it keeps using the stored token");
    }

    registered_board();
    ota_to(2, REG_A2);
    fs.reg_token = REG_A2;
    step();
    check(checks_in_with("soto_dev_1") && fs.registrations == 2 &&
              strstr(fs.last_register, "\"current_token_hash\""),
          "a new registration token registers after the trial, and the server keeps the token");
    boot(SOTA_RST_POWERON);
    step();
    check(fs.registrations == 2, "  once, also across a reboot");
}

/* ESP-IDF can be configured to give the running image's fingerprint short. */
static void test_short_fingerprint(void)
{
    registered_board();
    g_e.cfg.rollback = g_cfg.rollback = false;
    fake_server_offer(2, "dep");
    g_tokens[1] = "tok";
    fake_kv_cut_after(3); /* the note, then the slot switch, then sota_build */
    step();
    fake_kv_power_on();
    fs.offer_build = 0;
    fw.id_len = 8;
    boot(SOTA_RST_POWERON);
    check(fw.running == 1 && checks_in_with("soto_dev_1"),
          "an update is recognised by a shortened fingerprint");
}

static void test_changed_token_usb(void)
{
    registered_board();
    usb_flash(REG_A);
    check(checks_in_with("soto_dev_1") && fs.registrations == 1,
          "a USB flash with the same token keeps the stored one");

    usb_flash(REG_A2);
    fs.reg_token = REG_A2;
    check(stored_is(""), "a USB flash with another token drops it");
    step();
    check(fs.checks == 2 && fs.registrations == 2, "  so the board waits for the owner's approval");
    fs.approved = true;
    check(checks_in_with("soto_dev_2"), "  and then gets a new one");

    /* Project B, whose server side does not know this board yet. */
    fs.foreign_token = "soto_dev_2";
    fs.device_token[0] = '\0';
    fs.reg_token = REG_B;
    fs.up = false;
    usb_flash(REG_B);
    step();
    boot(SOTA_RST_POWERON);
    fs.up = true;
    check(checks_in_with("soto_dev_3") && !fs.saw_foreign,
          "another project's image gets a token there and never uses the old one");

    usb_flash("tok");
    check(checks_in_with("tok") && stored_is(""), "an image with an older token uses that token");

    registered_board();
    usb_flash(NULL);
    check(checks_in_with("soto_dev_1"), "a USB flash without a token keeps the stored one");

    registered_board();
    usb_flash_slot(0, REG_B);
    fs.reg_token = REG_B;
    fs.foreign_token = "soto_dev_1";
    fs.device_token[0] = '\0';
    fake_kv_fail_from(0);
    boot(SOTA_RST_POWERON);
    step();
    check(!fs.saw_foreign && fs.registrations == 2 && !g_e.last_check_ok,
          "a drop storage refuses, and a new token it cannot save, do not bring the old one back");
}

/* Project B's image over USB, on a boot that cannot erase project A's token. */
static void failed_drop(const char *compiled)
{
    registered_board();
    usb_flash_slot(0, compiled);
    fs.foreign_token = "soto_dev_1";
    fake_kv_fail_nth(0);
    boot(SOTA_RST_POWERON);
    check(stored_is("soto_dev_1"), "a USB flash whose drop fails once");
}

static void test_failed_drop(void)
{
    failed_drop("tok");
    boot(SOTA_RST_POWERON);
    check(checks_in_with("tok") && !fs.saw_foreign && stored_is(""),
          "  drops the old token on the next boot, and never uses it");

    failed_drop("tok");
    ota_to(2, "tok");
    check(checks_in_with("tok") && !fs.saw_foreign && stored_is(""),
          "  does not bring the old token back with an update before the next reboot");

    failed_drop("tok");
    fake_server_offer(2, "dep");
    g_tokens[1] = "tok";
    fake_kv_fail_nth(0);
    check(step() == 0 && fw.boot == 0 && fake_server_count("failed", "update_end_failed") == 1,
          "  is not updated while the old token cannot be erased");
    check(step() == FAKE_JUMP_RESTART && stored_is(""), "  and is once it can");

    failed_drop(REG_B);
    fs.reg_token = REG_B;
    fs.device_token[0] = '\0';
    check(checks_in_with("soto_dev_2"), "  registers with the new project");
    ota_to(2, REG_B);
    check(checks_in_with("soto_dev_2") && stored_is("soto_dev_2") && fs.registrations == 2,
          "  and an update keeps the token it got there");
}

static void compiled_token_board(void)
{
    new_board("tok");
    boot(SOTA_RST_POWERON);
}

/* The stored token is the compiled-in one. */
static void confirmed_board(void)
{
    new_board("soto_dev_old");
    strcpy(fs.device_token, "soto_dev_old");
    fs.confirm_token = true;
    boot(SOTA_RST_POWERON);
    step();
}

static void rotated_board(void)
{
    confirmed_board();
    fs.rotate = true;
    strcpy(fs.pending_token, "soto_dev_next");
    step();
}

/* A stored token, and none compiled in to compare it with. */
static void tokenless_board(void)
{
    registered_board();
    usb_flash(NULL);
}

/* An update that cannot be noted installs only where no token is stored.
 * The new image carries another token than the old one. */
static void test_update_not_noted(void)
{
    static const struct {
        void (*board)(void);
        const char *stored;
        const char *msg;
    } cases[] = {
        {compiled_token_board, "", "an update that cannot be noted installs with no stored token"},
        {confirmed_board, "soto_dev_old", "  but not over a stored copy of the compiled-in one"},
        {registered_board, "soto_dev_1", "  nor over a token from registering"},
        {rotated_board, "soto_dev_next", "  nor over a rotated one"},
        {tokenless_board, "soto_dev_1", "  nor when no token is compiled in"},
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        bool installs = !cases[i].stored[0];
        bool ok = true;
        for (int fault = 0; fault < 3; ++fault) {
            cases[i].board();
            ok = ok && stored_is(cases[i].stored);
            g_e.cfg.rollback = g_cfg.rollback = false;
            fake_server_offer(2, "dep");
            g_tokens[1] = "tok";
            if (fault == 0) fake_kv_fail_nth(0);
            if (fault == 1) fake_kv_fail_from(0);
            fw.no_id = fault == 2;
            int jump = step();
            fake_kv_power_on();
            boot(SOTA_RST_SW);
            ok = ok && jump == (installs ? FAKE_JUMP_RESTART : 0) && fw.running == installs &&
                 stored_is(cases[i].stored);
        }
        check(ok, cases[i].msg);
    }
}

/* The stored token is the old image's compiled-in one, the new image
 * carries another, the note fails and the power is cut n writes later. */
static void test_confirmed_token_outlives_update(void)
{
    static const char *const compiled[] = {"tok", REG_A, NULL};
    bool ok = true;
    for (int i = 0; i < 3; ++i) {
        for (int n = 0; n < 8; ++n) {
            confirmed_board();
            g_e.cfg.rollback = g_cfg.rollback = false;
            fake_server_offer(2, "dep");
            g_tokens[1] = compiled[i];
            fake_kv_fail_nth(0);
            fake_kv_cut_after(n);
            step();
            fake_kv_power_on();
            fs.offer_build = 0;
            boot(SOTA_RST_POWERON);
            ok = ok && stored_is("soto_dev_old") && checks_in_with("soto_dev_old");
        }
    }
    check(ok, "a confirmed token outlives an update to another token, cut after a failed note");
}

/* The image of a rolled-back update, flashed over USB later. */
static void test_usb_of_rolled_back_update(void)
{
    registered_board();
    ota_to(2, "tok");
    sota_engine_timeout_fired(&g_e);
    run(act_step);
    boot(SOTA_RST_SW);
    check(fw.running == 0 && stored_is("soto_dev_1"), "an update that rolled back");
    fs.offer_build = 0;
    fs.foreign_token = "soto_dev_1";
    fake_usb_flash(1, 2);
    fw.flashed[1] = 0; /* the same binary */
    boot(SOTA_RST_POWERON);
    check(fw.running == 1 && checks_in_with("tok") && !fs.saw_foreign,
          "  no longer accounts for its image, flashed over USB");
}

/* Without a trial, the old image can wake from deep sleep once more. */
static void test_wake_before_update_boots(void)
{
    registered_board();
    g_cfg.rollback = g_cfg.auto_reboot = false;
    g_e.cfg.rollback = g_e.cfg.auto_reboot = false;
    fake_server_offer(2, "dep");
    g_tokens[1] = "tok";
    step();
    boot(SOTA_RST_DEEPSLEEP);
    check(fw.running == 0 && fw.boot == 1, "a wake on the old image after an update");
    boot(SOTA_RST_POWERON);
    check(fw.running == 1 && checks_in_with("soto_dev_1"), "  keeps the token for the new one");
}

/* An older release runs the update, leaves its note behind, and installs
 * the next update without one. */
static void test_note_of_an_earlier_update(void)
{
    sota_update_t note;
    registered_board();
    ota_to(2, REG_A);
    bool noted = sota_kv_get_blob("sota_upd_image", &note, sizeof(note)) == SOTA_KV_FOUND;
    step();
    fake_server_offer(3, "dep-3");
    g_tokens[0] = "tok";
    step();
    check(noted && sota_kv_set_blob("sota_upd_image", &note, sizeof(note)),
          "the note of an earlier update");
    boot(SOTA_RST_SW);
    check(fw.running == 0 && checks_in_with("soto_dev_1"),
          "  does not make the next one look like a USB flash");
}

/* Project B's image, flashed over an update that has not booted yet,
 * registers. Then the update's own binary is flashed over USB. */
static void test_usb_of_update_image(void)
{
    registered_board();
    fake_server_offer(2, "dep");
    step();
    g_cfg.auto_confirm = false;
    fs.reg_token = REG_B;
    fs.device_token[0] = '\0';
    fs.offer_build = 0;
    usb_flash_slot(1, REG_B);
    boot(SOTA_RST_POWERON);
    step();
    check(fw.running == 1 && g_e.in_trial && stored_is("soto_dev_2"),
          "an image flashed over an update registers");
    fs.foreign_token = "soto_dev_2";
    fake_usb_flash(0, 2);
    fw.flashed[0] = 0; /* the same binary */
    g_tokens[0] = "tok";
    boot(SOTA_RST_POWERON);
    step();
    check(fw.running == 0 && !fs.saw_foreign && stored_is(""),
          "  and the update's own image, flashed after it, does not use that token");
}

static void test_older_tokens(void)
{
    new_board("tok");
    fs.confirm_token = true;
    boot(SOTA_RST_POWERON);
    check(checks_in_with("tok") && stored_is("") && fs.registrations == 0 &&
              !strstr(fs.last_check, "in_trial"),
          "a project token checks in as before and is never stored");

    new_board("soto_dev_old");
    strcpy(fs.device_token, "soto_dev_old");
    boot(SOTA_RST_POWERON);
    check(checks_in_with("soto_dev_old") && stored_is(""),
          "a compiled-in device token the server does not confirm is not stored");
    fs.confirm_token = true;
    check(checks_in_with("soto_dev_old") && stored_is("soto_dev_old") && fs.registrations == 0,
          "  and is once the server confirms it");

    fs.confirm_token = false;
    sota_kv_erase("sota_tok_src"); /* a cut after the token was stored */
    boot(SOTA_RST_POWERON);
    step();
    fs.rotate = true;
    strcpy(fs.pending_token, "soto_dev_next");
    step();
    usb_flash("soto_dev_old");
    check(checks_in_with("soto_dev_next"),
          "a rebuild with the same token keeps a rotated one, also after a cut while storing");

    registered_board();
    fs.confirm_token = true;
    step();
    check(stored_is("soto_dev_1"), "a confirmed token from registering stays as it is");
}

static void test_rotated_token(void)
{
    registered_board();
    ota_to(2, REG_A2);
    g_e.cfg.auto_confirm = false;
    fs.rotate = true;
    strcpy(fs.pending_token, "soto_dev_next");
    step();
    check(stored_is("soto_dev_1"), "a replacement is not taken during a trial");
    sota_engine_confirm(&g_e);
    step();
    check(stored_is("soto_dev_next") && strcmp(fs.device_token, "soto_dev_1") == 0,
          "outside one it is stored while the old token still works");
    fs.reg_token = REG_A2;
    check(checks_in_with("soto_dev_next") && strcmp(fs.device_token, "soto_dev_next") == 0,
          "and used from the next check-in on");
    check(fs.registrations == 3,
          "  and it keeps its source: a new registration token still registers");

    registered_board();
    fs.rotate = true;
    strcpy(fs.pending_token, "soto_dev_next");
    step();
    boot(SOTA_RST_POWERON);
    check(checks_in_with("soto_dev_next") && fs.registrations == 1,
          "a board with a rotated token does not register again after a reboot");
    usb_flash(REG_A);
    check(stored_is("soto_dev_next"), "  nor lose it to a USB flash with the same token");

    new_board("soto_dev_old");
    strcpy(fs.device_token, "soto_dev_old");
    strcpy(fs.pending_token, "soto_dev_next");
    fs.rotate = true;
    boot(SOTA_RST_POWERON);
    step();
    check(stored_is("soto_dev_next") && checks_in_with("soto_dev_next"),
          "a rotated compiled-in device token is stored and used");

    new_board(REG_A);
    strcpy(fs.pending_token, "soto_dev_\\n1");
    boot(SOTA_RST_POWERON);
    step();
    check(stored_is("") && fs.checks == 0, "a token with a control character is refused");

    registered_board();
    fs.rotate = true;
    strcpy(fs.pending_token, "soto_dev_\\n1");
    step();
    check(stored_is("soto_dev_1"), "  also as a replacement, which leaves the stored one");
}

static void test_old_server(void)
{
    new_board("tok");
    fs.reg_token = NULL;
    boot(SOTA_RST_POWERON);
    ota_to(2, REG_A);
    for (int i = 0; i < 5; ++i) step();
    check(g_e.in_trial && fs.registrations > 0, "without the endpoint a new image stays a trial");
    sota_engine_timeout_fired(&g_e);
    check(run(act_step) == FAKE_JUMP_RESTART, "  that times out");
    boot(SOTA_RST_SW);
    check(fw.running == 0 && checks_in_with("tok"), "  back to the image whose token works");
}

/* A USB flash into either slot while an update's trial is unfinished. */
static void test_usb_during_trial(void)
{
    static const char *const compiled[] = {REG_B, "tok"};
    for (int i = 0; i < 8; ++i) {
        const char *token = compiled[i & 1];
        int slot = i >> 1 & 1;
        bool installed_by_older = i >> 2;
        registered_board();
        fake_server_offer(2, "dep");
        step();
        if (installed_by_older) sota_kv_erase("sota_upd_image");
        boot(SOTA_RST_SW);
        bool trial = g_e.in_trial;
        fs.foreign_token = "soto_dev_1";
        fs.reg_token = REG_B;
        fs.refuse = "over_limit";
        usb_flash_slot(slot, token);
        boot(SOTA_RST_POWERON);
        step();
        check(trial && !fs.saw_foreign && stored_is(""),
              "a USB flash during a trial leaves the old project's token unused");
    }

    /* Flashed before the update's image ever ran. */
    registered_board();
    fake_server_offer(2, "dep");
    step();
    fs.foreign_token = "soto_dev_1";
    usb_flash("tok");
    check(checks_in_with("tok") && !fs.saw_foreign, "  also when the update has not booted yet");
}

/* The update is the first image that can register: only its trial can. */
static void test_trial(void)
{
    new_board("soto_dev_old");
    strcpy(fs.device_token, "soto_dev_old");
    fs.approved = true;
    boot(SOTA_RST_POWERON);
    ota_to(2, REG_A);
    fs.up = false;
    step();
    fs.up = true;
    check(checks_in_with("soto_dev_1") && !g_e.in_trial &&
              strstr(fs.last_register, "\"in_trial\":true") &&
              strstr(fs.last_check, "\"in_trial\":true"),
          "a trial registers and confirms, and tells the server it is a trial");
    check(strcmp(fs.device_token, "soto_dev_old") == 0, "the old token still works");
    check(checks_in_with("soto_dev_1") && strcmp(fs.device_token, "soto_dev_1") == 0 &&
              !strstr(fs.last_check, "in_trial"),
          "  until the new one is used outside the trial");

    /* The trial registers but is not confirmed. */
    new_board("soto_dev_old");
    strcpy(fs.device_token, "soto_dev_old");
    fs.approved = true;
    boot(SOTA_RST_POWERON);
    ota_to(2, REG_A);
    g_e.cfg.auto_confirm = false;
    step();
    check(g_e.in_trial && stored_is("soto_dev_1"), "a trial that registered");
    sota_engine_timeout_fired(&g_e);
    run(act_step);
    boot(SOTA_RST_SW);
    check(fw.running == 0 && checks_in_with("soto_dev_1"),
          "  and rolled back leaves a token the previous image can use");
}

/* A known board, whose update is the first image that can register. */
static void trial_that_registers(void)
{
    new_board("tok");
    strcpy(fs.device_token, "soto_dev_old");
    boot(SOTA_RST_POWERON);
    ota_to(2, REG_A);
}

/* The confirm timeout fires, unless the trial's confirm stopped its timer. */
static bool rolls_back(void)
{
    if (!fw.timer_armed) return false;
    sota_engine_timeout_fired(&g_e);
    if (run(act_step) != FAKE_JUMP_RESTART) return false;
    boot(SOTA_RST_SW);
    return fw.running == 0;
}

static void test_approval_confirms_trial(void)
{
    trial_that_registers();
    int checks = fs.checks;
    step();
    check(!g_e.in_trial && !fw.timer_armed && !fw.wdt_armed && fw.state[1] == IMG_VALID &&
              fs.checks == checks && fs.registrations == 1,
          "a trial whose registration waits for the owner is confirmed without a check-in");
    run(act_step);
    check(fs.registrations == 1, "  asks again no sooner than a minute later");
    step();
    boot(SOTA_RST_POWERON);
    step();
    check(fw.running == 1 && !g_e.in_trial && fs.registrations == 3 && fs.checks == checks,
          "  and keeps asking, also after a reboot, on the new image");
    fs.approved = true;
    check(checks_in_with("soto_dev_1"), "  until the owner allows it, and then checks in");
    step();
    check(fake_server_count("confirmed", NULL) == 1 &&
              fake_server_count("rolled_back", NULL) == 0,
          "  and reports the update confirmed");

    registered_board();
    ota_to(2, REG_A);
    strcpy(fs.device_token, "revoked");
    step();
    check(!g_e.in_trial && fw.state[1] == IMG_VALID && stored_is("soto_dev_1"),
          "a trial whose stored token is rejected is confirmed by that answer too");
}

static void test_other_answers_keep_trial(void)
{
    static const struct {
        const char *status;
        int http;
    } answers[] = {
        {"registration_closed", 0}, {"over_limit", 0},    {"device_inactive", 0},
        {"device_id_required", 0},  {"something_new", 0}, {"keep_token", 0},
        {"approval_required", 403}, {"approval_required", 503},
    };
    for (size_t i = 0; i < sizeof(answers) / sizeof(answers[0]); ++i) {
        trial_that_registers();
        fs.refuse = answers[i].status;
        fs.register_status = answers[i].http;
        step();
        char msg[96];
        snprintf(msg, sizeof(msg), "%s (HTTP %d) does not confirm a trial, which times out",
                 answers[i].status, answers[i].http ? answers[i].http : 200);
        check(fs.registrations == 1 && g_e.in_trial && rolls_back(), msg);
    }

    trial_that_registers();
    g_e.cfg.auto_confirm = false;
    step();
    check(fs.registrations == 1 && g_e.in_trial && rolls_back(),
          "approval_required does not confirm a trial with auto_confirm off");

    registered_board();
    ota_to(2, REG_A);
    strcpy(fs.device_token, "revoked");
    fs.refuse = "keep_token";
    step();
    check(fs.registrations == 2 && g_e.in_trial && rolls_back(),
          "keep_token for a rejected stored token does not confirm a trial");

    trial_that_registers();
    fw.fail_mark_valid = true;
    step();
    bool refused = fs.registrations == 1 && g_e.in_trial;
    fw.fail_mark_valid = false;
    fs.refuse = "over_limit";
    step();
    check(refused && fs.registrations == 2 && g_e.in_trial && rolls_back(),
          "over_limit does not confirm a trial after a confirm the bootloader refused");
}

static int g_requests;
static int g_fire_at;

static void fire_timeout(void)
{
    if (++g_requests == g_fire_at) sota_engine_timeout_fired(&g_e);
}

/* The timeout fires during each request of a trial's check in turn. */
static void test_timeout_between_requests(void)
{
    for (g_fire_at = 1; g_fire_at <= 3; ++g_fire_at) {
        registered_board();
        ota_to(2, REG_A);
        g_e.cfg.auto_confirm = false;
        strcpy(fs.device_token, "revoked"); /* check-in, register, check-in */
        fs.approved = true;
        g_requests = 0;
        fs.on_request = fire_timeout;
        int jump = step();
        fs.on_request = NULL;
        check(g_requests == g_fire_at &&
                  (g_fire_at == 3 ? jump == 0 && g_e.timeout_pending : jump == FAKE_JUMP_RESTART),
              "a timeout during a trial's request rolls back before the next one");
    }

    new_board("tok");
    boot(SOTA_RST_POWERON);
    ota_to(2, REG_A);
    g_requests = 0;
    g_fire_at = 1;
    fs.on_request = fire_timeout;
    int jump = step();
    check(jump == FAKE_JUMP_RESTART && g_requests == 1 && stored_is("soto_dev_1"),
          "one during the first registration rolls back before the check-in, token saved");
    fs.on_request = NULL;
}

/* ---- failed reads -------------------------------------------------------- */

static const char *const k_keys[] = {
    "sota_dev_tok", "sota_tok_src", "sota_image", "sota_upd_image", "sota_trial",
    "sota_conf_pend", "sota_fail_build", "sota_fail_dep", "sota_build", "sota_new_part",
    "sota_prev_part", "sota_staged",
};
#define KEYS (sizeof(k_keys) / sizeof(k_keys[0]))

typedef enum {
    READ_OTA,
    READ_OTA_NO_ROLLBACK,
    READ_OTA_BY_OLDER,
    READ_OTA_BY_OLDER_NO_ROLLBACK,
    READ_OTA_ROLLED_BACK,
    READ_OTA_THEN_ANOTHER,
    READ_USB_SAME_TOKEN,
    READ_USB,
    READ_USB_OVER_UPDATE,
    READ_USB_IN_TRIAL,
} read_case_t;

/* A read that fails: the nth from the change of image on, or every one of
 * key on boot bad_boot, until it recovers after the start of that boot. */
typedef struct {
    int nth; /* -1: none */
    const char *key;
    int bad_boot;
    bool recovers;
} read_fault_t;

/* A boot with this key unreadable (NULL: none), and two check-ins, by which
 * it can be read again or not. */
static void boot_reading(const char *key, bool recovers)
{
    fake_kv_unreadable(key);
    boot(SOTA_RST_POWERON);
    if (recovers) fake_kv_unreadable(NULL);
    for (int i = 0; i < 2; ++i) {
        if (step()) boot(SOTA_RST_SW);
    }
    fake_kv_unreadable(NULL);
}

/* Whether a board whose image changes ends up with the right token. */
static bool settles(read_case_t what, const char *compiled, read_fault_t fault)
{
    bool usb = what >= READ_USB;
    registered_board();
    if (what == READ_OTA_NO_ROLLBACK || what == READ_OTA_BY_OLDER_NO_ROLLBACK) {
        g_e.cfg.rollback = g_cfg.rollback = false;
    }
    if (what == READ_USB_SAME_TOKEN) {
        usb_flash_slot(0, REG_A);
    } else if (what != READ_USB) {
        fake_server_offer(2, "dep");
        g_tokens[1] = compiled;
        step();
        fs.offer_build = 0;
    }
    fake_kv_fail_read(NULL, fault.nth);
    if (what == READ_OTA_BY_OLDER || what == READ_OTA_BY_OLDER_NO_ROLLBACK) {
        sota_kv_erase("sota_upd_image");
    }
    if (what == READ_OTA_ROLLED_BACK) {
        boot(SOTA_RST_SW);
        sota_engine_timeout_fired(&g_e);
        run(act_step);
        g_tokens[0] = compiled; /* the previous image was an update too */
    }
    if (what == READ_USB_IN_TRIAL) {
        g_cfg.auto_confirm = false;
        boot(SOTA_RST_SW);
        step();
        g_cfg.auto_confirm = true;
    }
    if (what == READ_OTA_THEN_ANOTHER) fake_server_offer(3, "dep-3");
    if (usb) {
        usb_flash_slot(0, compiled);
        fs.foreign_token = "soto_dev_1";
        fs.device_token[0] = '\0';
        fs.reg_token = REG_B;
    }
    for (int i = 0; i < 4; ++i) {
        boot_reading(i == fault.bad_boot ? fault.key : NULL, fault.recovers);
        if (!usb && !stored_is("soto_dev_1")) return false;
    }
    if (!usb) return checks_in_with("soto_dev_1");
    const char *own = strcmp(compiled, REG_B) == 0 ? "soto_dev_2" : "tok";
    return !fs.saw_foreign && checks_in_with(own) && !stored_is("soto_dev_1");
}

static void test_unreadable_key(read_case_t what, const char *msg)
{
    static const char *const compiled[] = {"tok", REG_B};
    int bad = 0;
    for (int i = 0; i < 2; ++i) {
        for (size_t k = 0; k < KEYS; ++k) {
            for (int b = 0; b < 6; ++b) {
                read_fault_t fault = {-1, k_keys[k], b / 2, b & 1};
                if (settles(what, compiled[i], fault) || bad++) continue;
                printf("      %s on boot %d, to %s\n", k_keys[k], b / 2, compiled[i]);
            }
        }
        int n = 0;
        do {
            read_fault_t fault = {n, NULL, -1, false};
            if (settles(what, compiled[i], fault) || bad++) continue;
            printf("      read %d, to %s\n", n, compiled[i]);
        } while (++n < 2000 && n < fake_kv_reads());
    }
    check(bad == 0, msg);
}

/* One read of sota_trial fails while a trial runs, then project B's image
 * is flashed over the previous one. */
static void test_failed_trial_read_then_usb(void)
{
    bool ok = true;
    for (int n = 0; n < 4; ++n) {
        registered_board();
        fake_server_offer(2, "dep");
        step();
        fs.offer_build = 0;
        g_cfg.auto_confirm = false;
        fake_kv_fail_read("sota_trial", n);
        boot(SOTA_RST_SW);
        step();
        fake_kv_fail_read(NULL, -1);
        ok = ok && fw.running == 1 && g_e.in_trial && stored_is("soto_dev_1");
        fs.foreign_token = "soto_dev_1";
        usb_flash("soto_proj_b");
        step();
        ok = ok && fw.running == 0 && !fs.saw_foreign && stored_is("");
    }
    check(ok, "one failed read of a running trial does not hide a USB flash from it");
}

/* A trial whose first boot could not read which image it replaced. */
static void unsettled_trial(void)
{
    registered_board();
    fake_server_offer(2, "dep");
    g_tokens[1] = "tok";
    step();
    fs.offer_build = 0;
    g_cfg.auto_confirm = false;
    fake_kv_unreadable("sota_image");
    boot(SOTA_RST_SW);
    fake_kv_unreadable(NULL);
}

static sota_confirm_result_t g_confirm;
static void act_confirm(void) { g_confirm = sota_engine_confirm(&g_e); }

/* The confirmed image stays, is reported once, and keeps the token. */
static bool stays_confirmed(void)
{
    bool ok = g_confirm == SOTA_CONFIRM_DONE && step() == 0 && !g_e.in_trial;
    boot(SOTA_RST_POWERON);
    return ok && checks_in_with("soto_dev_1") && fw.running == 1 && !g_e.in_trial &&
           fake_server_count("confirmed", NULL) == 1 &&
           fake_server_count("rolled_back", NULL) == 0;
}

static void test_confirm_after_failed_read(void)
{
    bool ok = true;
    int n = 0;
    do {
        unsettled_trial();
        g_confirm = SOTA_CONFIRM_NO_TRIAL;
        fake_kv_before_read(n, act_confirm);
        bool stayed = step() == 0;
        if (g_confirm == SOTA_CONFIRM_NO_TRIAL) break;
        ok = ok && stayed && stays_confirmed();
    } while (++n < 200);
    check(ok && n > 10 && n < 200, "a confirm while a check reads storage again is final");

    unsettled_trial();
    fake_kv_fail_from(0);
    act_confirm();
    fake_kv_power_on();
    check(stays_confirmed(), "  and so is one whose record could not be erased");
}

static void test_unreadable_token(void)
{
    registered_board();
    fake_kv_unreadable("sota_dev_tok");
    boot(SOTA_RST_POWERON);
    int checks = fs.checks;
    step();
    check(fs.checks == checks && fs.registrations == 1 && g_wait == 30,
          "a board that cannot read its token does not register again, and retries soon");
    fake_kv_unreadable(NULL);
    check(checks_in_with("soto_dev_1") && fs.registrations == 1, "  and uses it once it can");

    registered_board();
    fake_server_offer(2, "dep");
    g_tokens[1] = REG_B;
    step();
    fake_kv_unreadable("sota_image");
    boot(SOTA_RST_SW);
    step();
    check(g_e.in_trial && fs.registrations == 1, "  a trial waits for its token as well");
    fake_kv_unreadable(NULL);
    check(checks_in_with("soto_dev_1") && !g_e.in_trial, "  and confirms with it");

    registered_board();
    usb_flash(NULL);
    fake_kv_unreadable("sota_dev_tok");
    boot(SOTA_RST_POWERON);
    fake_kv_unreadable(NULL);
    check(g_init_ok && checks_in_with("soto_dev_1"),
          "  also with no token compiled in: a failed read does not fail init");

    rotated_board();
    g_e.cfg.rollback = g_cfg.rollback = false;
    fs.rotate = false;
    fake_kv_unreadable("sota_dev_tok");
    boot(SOTA_RST_POWERON);
    strcpy(fs.device_token, "soto_dev_old"); /* the server takes the compiled-in one */
    step();
    fake_kv_unreadable(NULL);
    check(g_e.last_check_ok && stored_is("soto_dev_next"),
          "a confirmed compiled-in token does not replace a stored one that cannot be read");
    fake_kv_unreadable("sota_dev_tok");
    fake_server_offer(2, "dep");
    g_tokens[1] = "tok";
    fake_kv_fail_from(0);
    int jump = step();
    fake_kv_power_on();
    fake_kv_unreadable(NULL);
    boot(SOTA_RST_POWERON);
    check(jump == 0 && fw.running == 0 && stored_is("soto_dev_next"),
          "an update is refused while a stored token cannot be read");
}

/* A board registers in a trial whose first boot could not read a key. */
static void test_usb_after_failed_read_in_trial(void)
{
    new_board("tok");
    boot(SOTA_RST_POWERON);
    fake_server_offer(2, "dep");
    g_tokens[1] = REG_A;
    step();
    fs.offer_build = 0;
    g_cfg.auto_confirm = false;
    fake_kv_unreadable("sota_fail_build");
    boot(SOTA_RST_SW);
    fake_kv_unreadable(NULL);
    step();
    check(g_e.in_trial && stored_is("soto_dev_1"), "a trial registers after a failed read");
    fs.foreign_token = "soto_dev_1";
    usb_flash("soto_proj_b");
    step();
    check(!fs.saw_foreign && stored_is(""), "  and a USB flash during it still drops the token");
}

/* The running image's key fails once more, after the boot has settled. */
static void test_unreadable_image_before_update(void)
{
    registered_board();
    fake_server_offer(2, "dep");
    g_tokens[1] = "tok";
    fake_kv_unreadable("sota_image");
    sota_engine_reload(&g_e);
    check(step() == 0 && fw.boot == 0,
          "an update is refused when it cannot name the image it replaces");
    sota_engine_reload(&g_e);
    fake_kv_unreadable(NULL);
    check(step() == FAKE_JUMP_RESTART, "  and installs once it can");
    boot(SOTA_RST_SW);
    check(checks_in_with("soto_dev_1"), "  keeping the token");
}

/* ---- power cuts ---------------------------------------------------------- */

/* Boot and step through power cuts until the board has checked in with a
 * token of its own. Returns whether the cut was reached; *ok when it ended
 * with the token the server has for it, stored. */
static bool survive(int reset, bool *ok)
{
    bool cut = false;
    *ok = false;
    for (int boots = 0; boots < 8; ++boots) {
        g_reset = reset;
        int jump = run(act_boot);
        for (int i = 0; !jump && i < 6; ++i) jump = step();
        if (!jump) {
            *ok = g_e.last_check_ok && !g_e.in_trial && stored_is(fs.device_token) &&
                  strcmp(fs.last_bearer, fs.device_token) == 0;
            return cut;
        }
        if (jump == FAKE_JUMP_POWER_CUT) {
            cut = true;
            fake_kv_power_on();
        }
        reset = jump == FAKE_JUMP_POWER_CUT ? SOTA_RST_POWERON : SOTA_RST_SW;
    }
    return cut;
}

/* Whether a board on an image whose token the server has not accepted yet
 * still has its own after another update, with power cut (or storage
 * failing) from the n-th write on, or one write failing. */
typedef enum { FAULT_CUT, FAULT_STORAGE, FAULT_ONE_WRITE } fault_t;

static bool keeps_token(bool rollback, bool trial_fails, fault_t fault, int n, bool *hit)
{
    registered_board();
    g_cfg.rollback = rollback;
    g_tokens[1] = REG_A2;
    fake_server_offer(2, "dep-2");
    step();
    boot(SOTA_RST_SW);
    step();
    fs.reg_token = NULL;
    g_tokens[0] = "tok";
    fake_server_offer(3, "dep-3");
    if (fault == FAULT_ONE_WRITE) {
        fake_kv_fail_nth(n);
    } else if (fault == FAULT_STORAGE) {
        fake_kv_fail_from(n);
    } else {
        fake_kv_cut_after(n);
    }
    int before = fake_kv_writes();
    bool cut = false;
    for (int boots = 0; boots < 5; ++boots) {
        int jump = 0;
        for (int i = 0; !jump && i < 3; ++i) {
            if (trial_fails && g_e.in_trial) {
                sota_engine_timeout_fired(&g_e);
                fs.offer_build = 0;
            }
            jump = step();
        }
        g_reset = jump == FAKE_JUMP_POWER_CUT ? SOTA_RST_POWERON : SOTA_RST_SW;
        cut = cut || jump == FAKE_JUMP_POWER_CUT;
        if (jump || fault == FAULT_STORAGE) fake_kv_power_on();
        while ((jump = run(act_boot)) != 0) {
            cut = cut || jump == FAKE_JUMP_POWER_CUT;
            fake_kv_power_on();
            g_reset = jump == FAKE_JUMP_POWER_CUT ? SOTA_RST_POWERON : SOTA_RST_SW;
        }
    }
    *hit = fault == FAULT_CUT ? cut : n < fake_kv_writes() - before;
    bool ok = stored_is("soto_dev_1") && checks_in_with("soto_dev_1");
    fake_kv_fail_nth(-1);
    return ok;
}

static void test_update_keeps_token(bool rollback, bool trial_fails, const char *msg)
{
    int bad = 0, faults = 0;
    for (int fault = FAULT_CUT; fault <= FAULT_ONE_WRITE; ++fault) {
        bool hit = true;
        for (int n = 0; hit && n < 100; ++n) {
            if (!keeps_token(rollback, trial_fails, (fault_t)fault, n, &hit) && !bad++) {
                printf("      fault %d at write %d\n", fault, n);
            }
            faults += hit;
        }
    }
    check(bad == 0 && faults > 20, msg);
}

typedef enum {
    CUT_NEW,
    CUT_UPDATE,
    CUT_USB_SAME_PROJECT,
    CUT_USB_OTHER_PROJECT,
    CUT_USB_TRIAL,
} cut_t;

static bool cut_run(cut_t what, int n, bool *ok)
{
    if (what == CUT_NEW || what == CUT_UPDATE) {
        new_board(REG_A);
        if (what == CUT_UPDATE) fake_server_offer(2, "dep");
        fake_kv_cut_after(n);
        bool cut = survive(SOTA_RST_POWERON, ok);
        *ok = *ok && fs.issued == 1;
        return cut;
    }
    registered_board();
    fs.approved = true;
    if (what == CUT_USB_TRIAL) {
        fake_server_offer(2, "dep");
        step();
        boot(SOTA_RST_SW);
        fs.offer_build = 0;
    }
    fs.reg_token = what == CUT_USB_SAME_PROJECT ? REG_A2 : REG_B;
    usb_flash_slot(0, fs.reg_token);
    if (what != CUT_USB_SAME_PROJECT) {
        fs.foreign_token = "soto_dev_1";
        fs.device_token[0] = '\0';
    }
    fake_kv_cut_after(n);
    bool cut = survive(SOTA_RST_POWERON, ok);
    *ok = *ok && !fs.saw_foreign && fs.issued == 2;
    return cut;
}

static void test_power_cuts(cut_t what, const char *msg)
{
    int cuts = 0, bad = 0;
    bool ok;
    while (cuts < 100 && cut_run(what, cuts, &ok)) {
        if (!ok && !bad++) printf("      cut after %d writes\n", cuts);
        ++cuts;
    }
    check(cuts > 2 && cuts < 100 && ok && bad == 0, msg);
}

int main(void)
{
    test_new_board();
    test_refusals();
    test_rejected_token();
    test_changed_token_ota();
    test_short_fingerprint();
    test_changed_token_usb();
    test_failed_drop();
    test_update_not_noted();
    test_confirmed_token_outlives_update();
    test_usb_of_rolled_back_update();
    test_wake_before_update_boots();
    test_note_of_an_earlier_update();
    test_usb_of_update_image();
    test_older_tokens();
    test_rotated_token();
    test_old_server();
    test_usb_during_trial();
    test_trial();
    test_approval_confirms_trial();
    test_other_answers_keep_trial();
    test_timeout_between_requests();
    test_unreadable_token();
    test_failed_trial_read_then_usb();
    test_confirm_after_failed_read();
    test_usb_after_failed_read_in_trial();
    test_unreadable_image_before_update();
    test_unreadable_key(READ_OTA, "a failed read after an update keeps the token");
    test_unreadable_key(READ_OTA_NO_ROLLBACK, "  also without rollback");
    test_unreadable_key(READ_OTA_BY_OLDER, "  also when an older release installed it");
    test_unreadable_key(READ_OTA_BY_OLDER_NO_ROLLBACK, "  also both");
    test_unreadable_key(READ_OTA_ROLLED_BACK, "  also after it rolled back");
    test_unreadable_key(READ_OTA_THEN_ANOTHER, "  also with another update offered");
    test_unreadable_key(READ_USB_SAME_TOKEN, "  also after a USB flash with the same token");
    test_unreadable_key(READ_USB, "a failed read after a USB flash never revives the old token");
    test_unreadable_key(READ_USB_OVER_UPDATE, "  also over an update that has not booted");
    test_unreadable_key(READ_USB_IN_TRIAL, "  also after one during a trial");
    test_update_keeps_token(false, false, "faults in an update without rollback keep the token");
    test_update_keeps_token(true, false, "faults in an update that confirms keep the token");
    test_update_keeps_token(true, true, "faults in an update that rolls back keep the token");
    test_power_cuts(CUT_NEW, "power cuts while registering");
    test_power_cuts(CUT_UPDATE, "power cuts while registering and updating");
    test_power_cuts(CUT_USB_SAME_PROJECT, "power cuts after a USB flash with another token");
    test_power_cuts(CUT_USB_OTHER_PROJECT, "power cuts after a USB flash of another project");
    test_power_cuts(CUT_USB_TRIAL, "power cuts after one during a trial");

    printf("\n%s (%d failure%s)\n", g_failures ? "FAILED" : "PASSED", g_failures,
           g_failures == 1 ? "" : "s");
    return g_failures ? 1 : 0;
}
