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
static int g_reset;
static bool g_init_ok;
static uint32_t g_wait;

static void act_boot(void)
{
    sota_engine_deinit(&g_e);
    sota_engine_waiting = false;
    fake_bootloader(g_reset);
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
    char v[SOTA_DEVICE_TOKEN_MAX + 1];
    return sota_kv_get_str("sota_dev_tok", v, sizeof(v)) ? strcmp(v, token) == 0 : !token[0];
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
    g_cfg.token = compiled;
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

/* Another image over USB, with this token compiled in. */
static void usb_flash(const char *compiled)
{
    fw.project++;
    g_cfg.token = compiled;
    boot(SOTA_RST_POWERON);
}

/* Install build over the air, with this token compiled in, and boot it. */
static void ota_to(uint32_t build, const char *compiled)
{
    fake_server_offer(build, "dep");
    check(step() == FAKE_JUMP_RESTART, "the update installs");
    g_cfg.token = compiled;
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
    step();
    check(fs.registrations == 2, "  once");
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
    fw.project++;
    g_cfg.token = REG_B;
    fs.foreign_token = "soto_dev_1";
    fake_kv_fail_nth(0);
    boot(SOTA_RST_POWERON);
    step();
    check(!fs.saw_foreign, "a drop that storage refuses still keeps the old token out of use");
    boot(SOTA_RST_POWERON);
    check(stored_is(""), "  and is made up for on the next boot");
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
    g_cfg.token = "tok";
    boot(SOTA_RST_SW);
    check(fw.running == 0 && checks_in_with("tok"), "  back to the image whose token works");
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
    g_cfg.token = "soto_dev_old";
    boot(SOTA_RST_SW);
    check(fw.running == 0 && checks_in_with("soto_dev_1"),
          "  and rolled back leaves a token the previous image can use");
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

typedef enum { CUT_NEW, CUT_UPDATE, CUT_USB_SAME_PROJECT, CUT_USB_OTHER_PROJECT } cut_t;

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
    fw.project++;
    g_cfg.token = fs.reg_token = what == CUT_USB_SAME_PROJECT ? REG_A2 : REG_B;
    if (what == CUT_USB_OTHER_PROJECT) {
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
    test_changed_token_usb();
    test_older_tokens();
    test_rotated_token();
    test_old_server();
    test_trial();
    test_timeout_between_requests();
    test_power_cuts(CUT_NEW, "power cuts while registering");
    test_power_cuts(CUT_UPDATE, "power cuts while registering and updating");
    test_power_cuts(CUT_USB_SAME_PROJECT, "power cuts after a USB flash with another token");
    test_power_cuts(CUT_USB_OTHER_PROJECT, "power cuts after a USB flash of another project");

    printf("\n%s (%d failure%s)\n", g_failures ? "FAILED" : "PASSED", g_failures,
           g_failures == 1 ? "" : "s");
    return g_failures ? 1 : 0;
}
