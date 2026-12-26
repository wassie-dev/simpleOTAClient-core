/**
 * fake_hal.h - the rest of the HAL for the engine tests: a two-slot device
 * with an ESP-IDF-like bootloader, a scripted server, and the application
 * hooks. The key-value store is fake_kv.h.
 *
 * sota_sys_restart(), sota_boot_rollback() and a power cut (fake_kv's cut
 * hook) longjmp to fake_reset_target, as a real reset leaves the code.
 */

#ifndef FAKE_HAL_H
#define FAKE_HAL_H

#include <setjmp.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "sota_app.h"

#define FAKE_SLOT_A 0x10000u
#define FAKE_SLOT_B 0x110000u

enum { FAKE_JUMP_RESTART = 1, FAKE_JUMP_POWER_CUT = 2 };

enum { IMG_UNDEFINED, IMG_NEW, IMG_PENDING, IMG_VALID, IMG_INVALID, IMG_ABORTED };

typedef struct {
    bool bl_rollback;      /**< The bootloader supports app rollback. */
    uint32_t build[2];     /**< The build each slot holds, 0 = none. */
    uint32_t project;      /**< Part of each image's fingerprint, with its build. */
    uint32_t flashed[2];   /**< USB flashes of each slot, part of its image's fingerprint. */
    bool no_id;            /**< A written image's fingerprint cannot be read. */
    size_t id_len;         /**< Characters of the running image's fingerprint, 0 = all. */
    int state[2];          /**< IMG_* per slot. */
    int boot;              /**< Slot the next boot selects. */
    int running;
    int reset_reason;
    bool fail_begin, fail_finish, fail_boot_set, fail_mark_valid, fail_timer, fail_write;
    bool other_chip;       /**< sota_image_accepts() refuses the download. */
    bool timer_armed;
    uint32_t timer_s;
    bool wdt_armed;
    uint32_t sleep_ms;     /**< Total slept. */
    uint32_t random;       /**< What sota_sys_random() returns; reset to the middle. */
    int writing;           /**< Slot being written, -1 when none. */
    uint8_t written[8192];
    size_t written_len;
} fake_world_t;

typedef struct {
    bool up;
    int busy_status;       /**< Answer every request with this status, 0 = serve. */
    uint32_t busy_retry_after_s; /**< The Retry-After sent with busy_status. */
    int check_status;      /**< The check-in's HTTP status instead of an answer, 0 = answer. */
    const char *version;   /**< The offer's version as JSON text, NULL = "<build>.0.0". */
    uint32_t offer_build;  /**< 0: nothing offered. */
    char deployment[32];
    uint8_t image[5000];
    size_t image_len;
    char checksum[65];
    bool chunked;          /**< No Content-Length on the download. */
    uint32_t offer_size;   /**< The size the offer states, 0 = the image's. */
    bool no_size;          /**< The offer leaves out its size. */
    const char *url;       /**< The offer's URL, NULL = https://dl.example/fw.bin. */
    int dl_status;
    int dl_fail_at;        /**< Byte offset where the download breaks, -1 = never. */
    int dl_fail_with;      /**< What a read returns from there on. */
    bool offer_old;        /**< Offer the build even when the device runs it or newer. */
    bool corrupt;          /**< Flip a byte of the download. */
    const char *extra;     /**< More JSON members for the offer, or NULL. */
    size_t dl_pos;
    const char *redirect[5]; /**< Location of each redirect before the image, NULL ends. */
    int redirects_done;
    char opened[128];        /**< The URL the last download opened. */
    char log[64][48];      /**< "event reason" of each status received. */
    int log_count;
    int checks;
    char last_check[1024]; /**< The body of the last check-in. */

    /* Tokens, next to "tok", which always works. An issued token is pending
     * until a check-in outside a trial uses it, which retires the old one. */
    const char *reg_token;   /**< The registration token taken, NULL = no such endpoint. */
    char device_token[64];   /**< The device's token in use, empty = none. */
    char pending_token[64];  /**< Issued, not used outside a trial yet. */
    bool approved;           /**< The owner allows one registration of a known device. */
    int register_status;     /**< Fail registrations with this HTTP status, 0 = answer.
                                  refuse, when set, is still the body. */
    const char *refuse;      /**< The status in the body of registration answers, NULL = decide. */
    bool confirm_token;      /**< Check-ins say the device token is this device's. */
    bool rotate;             /**< Check-ins hand out the pending token. */
    int issued;              /**< Tokens made. */
    int registrations;       /**< Requests to the register endpoint. */
    char last_register[1024]; /**< The body of the last one. */
    char last_bearer[64];    /**< The token of the last check-in or status post. */
    bool saw_foreign;        /**< One of those carried foreign_token. */
    const char *foreign_token; /**< A token that must not be used, or NULL. */
    void (*on_request)(void); /**< Runs before each request is answered. */
} fake_server_t;

extern fake_world_t fw;
extern fake_server_t fs;
extern jmp_buf fake_reset_target;

extern sota_event_id_t fake_events[64];
extern int fake_event_count;
extern int fake_wakes;
extern bool fake_put_off; /**< sota_app_can_update() answers false. */

/** Slot A runs build 1, confirmed; slot B is empty. Clears the server. */
void fake_world_reset(bool bl_rollback);

/** Offer build to every device below it, as deployment dep. */
void fake_server_offer(uint32_t build, const char *dep);

/** Flash another image, with this build, into a slot over USB; it boots next. */
void fake_usb_flash(int slot, uint32_t build);

/** A reset with reason: pick the slot the bootloader starts. A deep-sleep
 *  wake resumes the image that slept. */
void fake_bootloader(int reset_reason);

/** Statuses received with this event (and reason, unless NULL). */
int fake_server_count(const char *event, const char *reason);

/** Events emitted with this id. */
int fake_event_seen(sota_event_id_t id);

#endif /* FAKE_HAL_H */
