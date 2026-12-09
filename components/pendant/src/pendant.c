#include "pendant.h"

#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#include "driver/usb_serial_jtag.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "board.h"
#include "ctrl_route.h"
#include "ctrl_server.h"
#include "lpc_link.h"
#include "machine.h"
#include "nvs.h"
#include "pendant_fmt.h"
#include "play.h"
#include "usb/hid_host.h"
#include "usb/usb_host.h"

static const char *TAG = "pendant";

#define DONGLE_VID 0x10CE
#define DONGLE_PID 0xEB93
#define NVS_NS BOARD_NVS_OPENZ1_NS
#define NVS_KEY "pendant"
#define NVS_KEY_TOP "pendant_top"  // the CON top speed, mm/min (u16)
#define WHEEL_LOG_US 500000  // wheel clicks are summed up in the log this often
#define PC_CHECK_MS 1000     // a PC on the USB socket at boot shows within this (after its bus reset)
// Transfer errors in a row before giving up. The dongle then resets itself:
// unpolled for about 10 s, it leaves the bus and comes back (seen on a PC),
// which opens it afresh.
#define MAX_ERRORS 3
#define TICK_MS 50           // the pendant task: jog and display
#define DISPLAY_US 1000000   // the display is sent when it changes (else, or after a failure, this often)
#define FEED_SENT_US 600000  // a feed override sent counts until a report this much newer (main polls every 500 ms)

// The dongle's input report (8 bytes): 0x04, a seed, button 1, button 2
// (held together with Fn), step knob, axis knob, wheel clicks (signed), a
// check byte. The codes below are the pendant's.
#define REPORT_ID 0x04

typedef struct {
    uint8_t code;
    const char *name;
} name_t;

static const name_t KEYS[] = {
    {0x01, "Reset"},   {0x02, "Stop"},      {0x03, "Start/Pause"}, {0x04, "Feed+"},  {0x05, "Feed-"},
    {0x06, "Spindle+"}, {0x07, "Spindle-"}, {0x08, "M-Home"},      {0x09, "Safe-Z"}, {0x0A, "W-Home"},
    {0x0B, "S-on/off"}, {0x0C, "Fn"},       {0x0D, "Probe-Z"},     {0x0E, "Continuous"}, {0x0F, "Step"},
    {0x10, "Macro-10"},
};
static const name_t AXES[] = {
    {0x06, "off"}, {0x11, "X"}, {0x12, "Y"}, {0x13, "Z"}, {0x14, "A"}, {0x15, "B"}, {0x16, "C"},
};
static const name_t STEPS[] = {
    {0x0D, "0.001"}, {0x0E, "0.01"}, {0x0F, "0.1"}, {0x10, "1"}, {0x1A, "60%"}, {0x1B, "100%"}, {0x9B, "lead"},
};
#define KEY_RESET 0x01
#define KEY_STOP 0x02
#define KEY_START_PAUSE 0x03
#define KEY_FEED_PLUS 0x04
#define KEY_FEED_MINUS 0x05
#define KEY_SPINDLE_PLUS 0x06
#define KEY_SPINDLE_MINUS 0x07
#define KEY_M_HOME 0x08
#define KEY_SPINDLE_ON_OFF 0x0B
#define KEY_FN 0x0C
#define KEY_CON 0x0E   // "Continuous"
#define KEY_STEP 0x0F  // "Step"
static const name_t CON_STEPS[] = {  // the step knob in CON mode
    {0x0D, "2%"}, {0x0E, "5%"}, {0x0F, "10%"}, {0x10, "30%"}, {0x1A, "60%"}, {0x1B, "100%"}, {0x9B, "lead"},
};

static SemaphoreHandle_t s_lock;   // s_st, s_open, s_q
static SemaphoreHandle_t s_start;  // host_start, from boot and from the web UI
// Held while the display is being sent, so the HID driver's task does not
// close that interface meanwhile (see on_interface).
static SemaphoreHandle_t s_dev;
static _Atomic(hid_host_device_handle_t) s_disp;  // the interface the pendant's reports come from
static pendant_queue_t s_q;                       // wheel clicks not jogged yet
static pendant_status_t s_st = {.axis = "?", .step = "?"};
static int s_open;                 // open HID interfaces of the dongle
static atomic_bool s_on;           // decode reports (the switch, as of now)
// Stages of host_start that are done: a failed start goes on from there.
static bool s_usb_installed, s_hid_installed, s_task;
static SemaphoreHandle_t s_usb_ready;  // usb_task has installed the USB host library, or failed to
// Only the HID driver's task touches these.
static int64_t s_wheel_logged_us;
static int32_t s_wheel_unlogged;
static int s_errors;  // transfer errors in a row
static atomic_bool s_halted;  // Stop sent: the LPC dropped its moves, a held jog cannot run late
// For the pendant task, from the keys: Reset pressed (unlock, if in Alarm);
// Fn held; Fn + S-on/off pressed; Fn + Feed+/Feed- and Spindle+/Spindle-
// presses not yet sent (+1 / -1 each).
static atomic_bool s_unlock, s_fn, s_spindle_toggle, s_home, s_start_pause;
static atomic_uint s_con_top = PENDANT_CONT_TOP_MM_MIN;
static atomic_int s_feed_steps, s_spindle_steps;
static pendant_cont_t s_cont;  // the pendant task's: true continuous jogging
static bool s_stop_held;
static uint8_t s_key_code, s_key2_code;  // the key bytes, as last reported

static const char *name_of(const name_t *t, size_t n, uint8_t code)
{
    for (size_t i = 0; i < n; i++) {
        if (t[i].code == code) {
            return t[i].name;
        }
    }
    return code ? "?" : "";
}
#define NAME(t, c) name_of(t, sizeof(t) / sizeof(t[0]), c)

// The Stop key: halt (0x18), as the web UI's Stop. The LPC stops at once
// and goes to Alarm.
static void stop_key(bool held)
{
    if (held && !s_stop_held) {
        xSemaphoreTake(s_lock, portMAX_DELAY);
        s_q.clicks = 0;
        xSemaphoreGive(s_lock);
        esp_err_t err = lpc_link_send(PTYPE_CTRL_SINGLE, "\x18", 1);
        if (err == ESP_OK) {
            atomic_store(&s_halted, true);
        }
        ESP_LOGW(TAG, "Stop key: halt %s", err == ESP_OK ? "sent to the LPC" : esp_err_to_name(err));
    }
    s_stop_held = held;
}

// True if r is the pendant's input report.
static bool decode(const uint8_t *r, size_t n)
{
    if (n < 7 || r[0] != REPORT_ID) {
        return false;  // another report of the dongle, or not one of the pendant's
    }
    stop_key(r[2] == KEY_STOP || r[3] == KEY_STOP);
    const char *key = NAME(KEYS, r[2]), *axis = NAME(AXES, r[5]);
    int8_t clicks = (int8_t)r[6];
    int64_t now = esp_timer_get_time();
    char was_key[sizeof(s_st.key)], was_axis[sizeof(s_st.axis)], was_step[sizeof(s_st.step)];
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (r[2] != s_key_code && (r[2] == KEY_CON || r[2] == KEY_STEP)) {
        pendant_queue_mode(&s_q, r[2] == KEY_CON, now);
    }
    if (r[2] != s_key_code && r[2] == KEY_RESET) {
        atomic_store(&s_unlock, true);
    }
    if (r[2] == KEY_START_PAUSE && s_key_code == 0) {
        // Pressed on its own: not what is left of an Fn combination when Fn is
        // let go first (as XHC's manual says to).
        atomic_store(&s_start_pause, true);
    }
    atomic_store(&s_fn, r[2] == KEY_FN);
    if (r[2] == KEY_FN && r[3] != s_key2_code) {
        if (r[3] == KEY_FEED_PLUS || r[3] == KEY_FEED_MINUS) {
            atomic_fetch_add(&s_feed_steps, r[3] == KEY_FEED_PLUS ? 1 : -1);
        } else if (r[3] == KEY_SPINDLE_PLUS || r[3] == KEY_SPINDLE_MINUS) {
            atomic_fetch_add(&s_spindle_steps, r[3] == KEY_SPINDLE_PLUS ? 1 : -1);
        } else if (r[3] == KEY_SPINDLE_ON_OFF) {
            atomic_store(&s_spindle_toggle, true);
        } else if (r[3] == KEY_M_HOME) {
            atomic_store(&s_home, true);
        }
    }
    s_key_code = r[2];
    s_key2_code = r[3];
    const char *step = s_q.con ? NAME(CON_STEPS, r[4]) : NAME(STEPS, r[4]);
    snprintf(was_key, sizeof(was_key), "%s", s_st.key);
    snprintf(was_axis, sizeof(was_axis), "%s", s_st.axis);
    snprintf(was_step, sizeof(was_step), "%s", s_st.step);
    snprintf(s_st.key, sizeof(s_st.key), "%s", key);
    snprintf(s_st.axis, sizeof(s_st.axis), "%s", r[5] ? axis : "?");
    snprintf(s_st.step, sizeof(s_st.step), "%s", r[4] ? step : "?");
    s_st.wheel += clicks;
    s_st.reports++;
    // While Fn is held the display shows feeds, not the position: no jogging.
    pendant_queue_clicks(&s_q, r[5], r[4], r[2] == KEY_FN ? 0 : clicks, now);
    xSemaphoreGive(s_lock);

    if (strcmp(key, was_key) != 0 && key[0]) {
        ESP_LOGI(TAG, "%s pressed", key);
    }
    if (strcmp(axis, was_axis) != 0 && r[5]) {
        ESP_LOGI(TAG, "axis %s", axis);
    }
    if (strcmp(step, was_step) != 0 && r[4]) {
        ESP_LOGI(TAG, "step %s", step);
    }
    s_wheel_unlogged += clicks;
    if (s_wheel_unlogged && now - s_wheel_logged_us >= WHEEL_LOG_US) {
        ESP_LOGI(TAG, "wheel %+ld (axis %s, step %s)", (long)s_wheel_unlogged, axis, step);
        s_wheel_unlogged = 0;
        s_wheel_logged_us = now;
    }
    return true;
}

// One more (+1) or one fewer (-1) open interface of the dongle.
static void count_open(int d)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    bool was = s_open > 0;
    s_open += d;
    bool now = s_open > 0;
    s_st.connected = now;
    if (now && !was) {
        s_st.wheel = 0;
        s_st.reports = 0;
    }
    if (!now) {
        s_st.key[0] = '\0';
        s_stop_held = false;  // this task's, as count_open's callers
        s_key_code = s_key2_code = 0;
    }
    xSemaphoreGive(s_lock);
    if (now != was) {
        ESP_LOGI(TAG, "dongle %s", now ? "plugged in" : "unplugged");
    }
}

// The HID driver's task, like on_driver: connects, reports and disconnects
// of the dongle are handled one after another.
static void on_interface(hid_host_device_handle_t h, const hid_host_interface_event_t event, void *arg)
{
    uint8_t r[64];
    size_t n = 0;
    switch (event) {
    case HID_HOST_INTERFACE_EVENT_INPUT_REPORT:
        s_errors = 0;
        if (atomic_load(&s_on) && hid_host_device_get_raw_input_report_data(h, r, sizeof(r), &n) == ESP_OK &&
            decode(r, n)) {
            atomic_store(&s_disp, h);
        }
        break;
    case HID_HOST_INTERFACE_EVENT_TRANSFER_ERROR:
        // The driver does not ask for the next report after an error: ask
        // again, a few times (a stalled endpoint would fail for ever).
        if (++s_errors > MAX_ERRORS) {
            if (s_errors == MAX_ERRORS + 1) {
                ESP_LOGW(TAG, "the dongle keeps failing; it should reset itself (else unplug and replug it)");
            }
            break;
        }
        ESP_LOGW(TAG, "transfer error; restarting the dongle's reports");
        if (hid_host_device_stop(h) != ESP_OK || hid_host_device_start(h) != ESP_OK) {
            ESP_LOGW(TAG, "the dongle does not answer; unplug and replug it");
        }
        break;
    case HID_HOST_INTERFACE_EVENT_DISCONNECTED: {
        // No new display transfer to h from now on; then wait for one under
        // way to end. It ends in this task, so it ends by the driver's
        // timeout (5 s), and the driver frees the device right after this
        // returns: if its completion is still queued then, the driver may
        // touch freed memory (a library limit; a transfer is a few ms, about
        // once a second).
        hid_host_device_handle_t mine = h;
        atomic_compare_exchange_strong(&s_disp, &mine, NULL);
        xSemaphoreTake(s_dev, portMAX_DELAY);
        xSemaphoreGive(s_dev);
        hid_host_device_close(h);
        count_open(-1);
        break;
    }
    default:
        break;
    }
}

// The HID driver's task, once per HID interface of a newly connected device.
// Every interface of the dongle is opened; decode() picks the pendant's
// report. Interfaces never opened need no closing (the driver drops them).
static void on_driver(hid_host_device_handle_t h, const hid_host_driver_event_t event, void *arg)
{
    if (event != HID_HOST_DRIVER_EVENT_CONNECTED) {
        return;
    }
    hid_host_dev_info_t info = {0};
    if (hid_host_get_device_info(h, &info) != ESP_OK || info.VID != DONGLE_VID || info.PID != DONGLE_PID) {
        ESP_LOGI(TAG, "USB device %04x:%04x is not the pendant's dongle; ignored", info.VID, info.PID);
        return;
    }
    const hid_host_device_config_t cfg = {.callback = on_interface};
    if (hid_host_device_open(h, &cfg) != ESP_OK) {
        ESP_LOGW(TAG, "cannot open the pendant's dongle");
        return;
    }
    count_open(+1);  // before the first report
    s_errors = 0;
    if (hid_host_device_start(h) != ESP_OK) {
        ESP_LOGW(TAG, "cannot start the pendant's dongle");
        hid_host_device_close(h);  // its DISCONNECTED event counts it out
    }
}

// The last status report, as the pendant task sees it once per tick.
typedef struct {
    bool fresh;  // reported within MACHINE_STATE_STALE_MS
    int64_t us;  // when it came
    char text[MACHINE_REPORT_MAX];
    char state[MACHINE_STATE_MAX];
    pendant_report_t r;
} status_t;

// True continuous jogging (pendant_cont_t): in CON on the community
// firmware, once no small jog is moving or held. True if it took the tick.
static bool cont_tick(pendant_cont_t *cont, pendant_ready_t *rd, int64_t now, const status_t *st, bool ready,
                      bool community, bool jog_busy)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    bool con = s_q.con;
    char axis = pendant_jog_axis(s_q.axis);
    uint8_t pct = pendant_speed_pct(true, s_q.step);
    if (cont->state == PENDANT_CONT_IDLE && !(con && community && !jog_busy)) {
        if (con && community) {
            s_q.clicks = 0;  // a small (STP) jog still moves or is held: CON waits for it, clicks dropped
        }
        xSemaphoreGive(s_lock);
        return false;  // the small jogs' tick
    }
    bool allowed = con && community && axis && pct && !atomic_load(&s_fn);
    pendant_cont_do_t what = pendant_cont_next(cont, &s_q, now, st->us, ready, allowed, &st->r);
    xSemaphoreGive(s_lock);

    char line[24];
    size_t n;
    esp_err_t err = ESP_OK;
    switch (what) {
    case PENDANT_CONT_START:
        n = pendant_cont_line(line, sizeof(line), axis, cont->dir, pct, atomic_load(&s_con_top));
        err = n ? lpc_link_send(PTYPE_CTRL_MULTI, line, n) : ESP_ERR_INVALID_ARG;
        ESP_LOGI(TAG, "%s%s%s", n ? line : "continuous jog", err == ESP_OK ? "" : " not sent: ",
                 err == ESP_OK ? "" : esp_err_to_name(err));
        if (err != ESP_OK) {
            *cont = (pendant_cont_t){0};
        } else {
            rd->after_us = now;  // standing still must be seen again after it
            rd->still_us = 0;
        }
        break;
    case PENDANT_CONT_KEEP:
        lpc_link_send(PTYPE_CTRL_SINGLE, "\x1a", 1);  // ^Z: keep going
        lpc_link_keepalive();  // and a report, to see it move (not a keepalive in the framed protocol)
        break;
    case PENDANT_CONT_STOP:
        err = lpc_link_send(PTYPE_CTRL_SINGLE, "\x19", 1);  // ^Y: brake (without it the LPC stops in 400 ms)
        ESP_LOGI(TAG, "continuous jog: brake %s", err == ESP_OK ? "sent" : esp_err_to_name(err));
        break;
    default:
        if (cont->state == PENDANT_CONT_STOPPING) {
            lpc_link_keepalive();  // reports, to see it stand still
        }
        break;
    }
    return true;
}

// One jog of the waiting clicks, if pendant_jog_next says so, cut at the
// upper soft limit.
static void jog_tick(int64_t now, const status_t *st)
{
    static pendant_jog_t jog;
    static pendant_ready_t ready;
    static bool was_rotated;
    if (st->fresh && st->r.rotated != was_rotated) {
        was_rotated = st->r.rotated;
        ESP_LOGW(TAG, "%s", was_rotated ? "the work coordinate system is rotated: the wheel does not jog"
                                        : "the work coordinate system is no longer rotated: the wheel jogs again");
    }
    bool ok = pendant_ready(&ready, st->fresh, st->state, &st->r, play_job_busy(), st->us);
    if (atomic_exchange(&s_halted, false)) {
        jog = (pendant_jog_t){0};  // the halt dropped every move: nothing is held any more
        s_cont = (pendant_cont_t){0};
    }
    char lpc[24];
    ctrl_server_lpc_build(lpc, sizeof(lpc));
    bool community = lpc[0] && ctrl_lpc_community(lpc);
    if (cont_tick(&s_cont, &ready, now, st, ok, community, jog.moving || jog.blocked)) {
        return;
    }
    bool ask, was_blocked = jog.blocked;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    int32_t clicks = pendant_jog_next(&jog, &s_q, now, st->us, ok, &st->r, &ask);
    char axis = pendant_jog_axis(s_q.axis);
    uint32_t um = pendant_click_um(s_q.con, s_q.step);
    uint8_t pct = pendant_speed_pct(s_q.con, s_q.step);
    xSemaphoreGive(s_lock);
    if (jog.blocked != was_blocked) {
        ESP_LOGW(TAG, "%s", jog.blocked ? "the last jog is held: wheel ignored until it has run and the wheel rested 1 s"
                            : jog.seen ? "the held jog ran: wheel jogs again"
                                       : "the held jog never ran (refused?): wheel jogs again");
    }
    if (ask) {
        lpc_link_keepalive();
    }
    int32_t cut = pendant_limit_clicks(axis, clicks, um, &st->r);
    if (cut != clicks) {
        ESP_LOGW(TAG, "%c: %ld of %ld clicks not jogged (soft limit, or no position)", axis, (long)(clicks - cut),
                 (long)clicks);
        clicks = cut;
    }
    char line[32];
    if (pct && pct < 100 && !lpc[0]) {
        ESP_LOGW(TAG, "CON jog not sent: the LPC's firmware is not known yet (its speed letter differs)");
        return;
    }
    size_t n = pendant_jog_line(line, sizeof(line), axis, clicks, um, pct, ctrl_lpc_community(lpc));
    if (n == 0) {
        return;
    }
    esp_err_t err = lpc_link_send(PTYPE_CTRL_MULTI, line, n);
    if (err == ESP_OK) {
        pendant_jog_sent(&jog, &ready, now, axis, clicks, um, &st->r);
        ESP_LOGI(TAG, "%s", line);
    } else {
        ESP_LOGW(TAG, "%s not sent: %s", line, esp_err_to_name(err));
    }
}

// The display: work position; RESET while there is no status
// or the machine is in Alarm.
static void display_tick(int64_t now, const status_t *st)
{
    static uint8_t last[PENDANT_DISPLAY_REPORTS][PENDANT_DISPLAY_REPORT_LEN];
    static int64_t sent_us;
    static bool failed;

    if (failed && now - sent_us < DISPLAY_US) {
        return;  // a failed send may have waited for the driver's timeout: not every tick
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    uint8_t axis = s_q.axis;
    bool con = s_q.con, rotary = pendant_rotary(axis);
    xSemaphoreGive(s_lock);
    pendant_display_t d = {.step_mode = !con};
    if (st->fresh) {
        d.feed_pct = st->r.feed_pct < 65535 ? (uint16_t)(st->r.feed_pct + 0.5) : 65535;
        d.spindle_pct = st->r.spindle_pct < 65535 ? (uint16_t)(st->r.spindle_pct + 0.5) : 65535;
    }
    if (st->fresh && atomic_load(&s_fn)) {
        pendant_display_feeds(&d, &st->r);
    } else if (st->fresh) {
        pendant_display_from_report(&d, st->text, rotary);
    }
    d.reset = !st->fresh || strncmp(st->state, "Alarm", 5) == 0;
    uint8_t out[PENDANT_DISPLAY_REPORTS][PENDANT_DISPLAY_REPORT_LEN];
    pendant_display_reports(&d, out);
    // On OFF the pendant drops what it gets: send again at once when the knob
    // leaves it.
    static uint8_t last_axis;
    bool knob_moved = axis != last_axis;
    last_axis = axis;
    if (!knob_moved && memcmp(out, last, sizeof(out)) == 0 && now - sent_us < DISPLAY_US) {
        return;
    }

    xSemaphoreTake(s_dev, portMAX_DELAY);
    hid_host_device_handle_t h = atomic_load(&s_disp);
    esp_err_t err = h ? ESP_OK : ESP_ERR_NOT_FOUND;
    for (int i = 0; h && err == ESP_OK && i < PENDANT_DISPLAY_REPORTS; i++) {
        if (atomic_load(&s_disp) != h) {
            err = ESP_ERR_INVALID_STATE;  // unplugged meanwhile
            break;
        }
        err = hid_class_request_set_report(h, HID_REPORT_TYPE_FEATURE, out[i][0], out[i], sizeof(out[i]));
    }
    xSemaphoreGive(s_dev);
    if (!h) {
        return;  // no report from the pendant yet
    }
    sent_us = now;
    if (err == ESP_OK) {
        memcpy(last, out, sizeof(out));
    } else if (!failed) {
        ESP_LOGW(TAG, "display not sent: %s", esp_err_to_name(err));
    }
    failed = err != ESP_OK;
}

// An override's pressed steps: sent from the last one sent until a report
// from after it shows it (reports come every 500 ms, presses faster).
typedef struct {
    int pct;
    int64_t us;
} sent_t;

static void override_tick(const status_t *st, atomic_int *pressed, sent_t *sent, double reported, int lo, int hi,
                          const char *code, const char *what)
{
    int steps = atomic_exchange(pressed, 0);
    if (!steps || !st->fresh) {
        return;
    }
    int pct = pendant_override_next(sent->us && st->us < sent->us + FEED_SENT_US ? sent->pct : reported, steps, lo, hi);
    if (pct) {
        char line[16];
        int n = snprintf(line, sizeof(line), "%s S%d", code, pct);
        esp_err_t err = lpc_link_send(PTYPE_CTRL_MULTI, line, n);
        if (err == ESP_OK) {
            sent->pct = pct;
            sent->us = esp_timer_get_time();
        }
        ESP_LOGI(TAG, "%s override %d %% %s", what, pct, err == ESP_OK ? "sent" : esp_err_to_name(err));
    }
}

// The keys that act through the LPC: Reset unlocks ($X) a machine in Alarm
// (it does nothing else); Fn + Feed+/Feed- and Spindle+/Spindle- set the
// overrides (M220, M223); Fn + S-on/off starts (M3, Idle, a tool in it) or
// stops (M5) the spindle, never while a job runs; Fn + M-Home homes ($H).
static void keys_tick(const status_t *st)
{
    // Start/Pause (pendant_start_pause), not during a continuous jog: a feed
    // hold would freeze the LPC inside it (it then ignores ^Z and ^Y), and the
    // resume would add one more jog move.
    static pendant_sp_state_t sps;
    if (atomic_exchange(&s_start_pause, false)) {
        pendant_sp_t a = st->fresh ? pendant_start_pause(&sps, st->state, st->us, play_job_busy()) : PENDANT_SP_NONE;
        static const char *const what[] = {
            [PENDANT_SP_HOLD] = "pause (feed hold)", [PENDANT_SP_RESUME] = "resume",
            [PENDANT_SP_RESUME_JOB] = "resume the job"};
        esp_err_t err = ESP_OK;
        if (!st->fresh) {
            ESP_LOGW(TAG, "Start/Pause: no fresh status from the LPC, nothing sent");
        } else if (a == PENDANT_SP_NONE) {
            ESP_LOGI(TAG, "Start/Pause: the machine is %s, nothing to pause or resume", st->state);
        } else if (s_cont.state != PENDANT_CONT_IDLE) {
            ESP_LOGW(TAG, "Start/Pause: a continuous jog runs (stop the wheel first), nothing sent");
        } else {
            err = a == PENDANT_SP_HOLD     ? lpc_link_send(PTYPE_CTRL_SINGLE, "!", 1)
                  : a == PENDANT_SP_RESUME ? lpc_link_send(PTYPE_CTRL_SINGLE, "~", 1)
                                           : lpc_link_send(PTYPE_CTRL_MULTI, "resume", 6);
            if (err == ESP_OK) {
                pendant_start_pause_sent(&sps, a, esp_timer_get_time());
                lpc_link_keepalive();  // a report soon, to see it
            }
            ESP_LOGW(TAG, "Start/Pause: %s %s", what[a], err == ESP_OK ? "sent" : esp_err_to_name(err));
        }
    }
    if (s_cont.state != PENDANT_CONT_IDLE) {
        return;  // a console line would hold back the LPC's ^Z, ^Y and halt until it runs: later
    }
    if (atomic_exchange(&s_unlock, false)) {
        if (st->fresh && strncmp(st->state, "Alarm", 5) == 0) {
            esp_err_t err = lpc_link_send(PTYPE_CTRL_MULTI, "$X", 2);
            ESP_LOGW(TAG, "Reset key: unlock %s (after an Alarm the position may be off)",
                     err == ESP_OK ? "sent to the LPC" : esp_err_to_name(err));
        } else {
            ESP_LOGI(TAG, "Reset key: the machine is not in Alarm, nothing to unlock");
        }
    }
    static pendant_spindle_t sp;
    int64_t now = esp_timer_get_time();
    if (st->fresh) {
        pendant_spindle_watch(&sp, &st->r, st->us);
    }
    if (!st->fresh || pendant_spindle_dwell(&sp, &st->r, st->state, now)) {
        // A line now could hold back the halt: the presses are dropped.
        if (atomic_exchange(&s_feed_steps, 0) | atomic_exchange(&s_spindle_steps, 0) |
            atomic_exchange(&s_spindle_toggle, false) | atomic_exchange(&s_home, false)) {
            ESP_LOGW(TAG, "the spindle is starting or stopping: key ignored (wait, or use Stop)");
        }
        return;
    }
    // A console line is held back while the LPC runs a blocking loop (homing,
    // probing: state Home and others) and on the community firmware holds the
    // halt back with it: lines go only while Idle or Run. In Run during a job
    // (the overrides, as the app sends them) a dwell or tool change inside the
    // job can still hold one, and Stop with it, until it ends; so can a loop
    // that reports Run (a probe from the console, the app's continuous jog) or
    // a console G4 that reports Idle: the status cannot tell those apart.
    bool line_ok = strcmp(st->state, "Idle") == 0 || strcmp(st->state, "Run") == 0;
    if (atomic_exchange(&s_home, false)) {
        // Fn + M-Home: home ($H; it also unlocks), from Idle or Alarm, the spindle still.
        bool idle = strcmp(st->state, "Idle") == 0, alarm = strncmp(st->state, "Alarm", 5) == 0;
        if (play_job_busy() || st->r.atc || !(idle || alarm) || st->r.rpm > 0) {
            ESP_LOGW(TAG, "M-Home: homes only from Idle or Alarm, with no job and the spindle still");
        } else {
            esp_err_t err = lpc_link_send(PTYPE_CTRL_MULTI, "$H", 2);
            ESP_LOGW(TAG, "M-Home: homing %s", err == ESP_OK ? "sent" : esp_err_to_name(err));
        }
    }
    if (!line_ok) {
        if (atomic_exchange(&s_feed_steps, 0) | atomic_exchange(&s_spindle_steps, 0) |
            atomic_exchange(&s_spindle_toggle, false)) {
            ESP_LOGW(TAG, "the machine is %s: key ignored", st->state);
        }
        return;
    }
    static sent_t feed, spindle;
    override_tick(st, &s_feed_steps, &feed, st->r.feed_pct, 10, 200, "M220", "feed");
    override_tick(st, &s_spindle_steps, &spindle, st->r.spindle_pct, 50, 200, "M223", "spindle");
    if (atomic_exchange(&s_spindle_toggle, false)) {
        char line[16];
        int n = 0;
        bool start = false;
        if (play_job_busy() || st->r.atc) {
            ESP_LOGW(TAG, "S-on/off: a job or a tool change runs; use Stop or Pause instead");
        } else if (st->r.rpm > 0) {
            n = snprintf(line, sizeof(line), "M5");
        } else if (strcmp(st->state, "Idle") != 0) {
            ESP_LOGW(TAG, "S-on/off: the spindle starts only while the machine is Idle");
        } else if (st->r.laser) {
            ESP_LOGW(TAG, "S-on/off: laser mode is on: M3 would fire the laser, so the spindle stays off");
        } else if (!pendant_spindle_tool_ok(&st->r)) {
            ESP_LOGW(TAG, "S-on/off: no tool in the spindle (tool %d): set it in the app first", st->r.tool);
        } else {
            n = snprintf(line, sizeof(line), "M3 S%d", pendant_spindle_rpm(&st->r));
            start = true;
        }
        if (n > 0) {
            esp_err_t err = lpc_link_send(PTYPE_CTRL_MULTI, line, n);
            if (err == ESP_OK) {
                *(start ? &sp.on_us : &sp.off_us) = now;
            }
            ESP_LOGW(TAG, "S-on/off: %s %s", line, err == ESP_OK ? "sent" : esp_err_to_name(err));
        }
    }
}

static void pendant_task(void *arg)
{
    static status_t st;
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(TICK_MS));
        if (!atomic_load(&s_on)) {
            continue;
        }
        int64_t now = esp_timer_get_time();
        st.fresh = machine_get_report_at(st.text, sizeof(st.text), &st.us) &&
                   machine_status_state(st.text, strlen(st.text), st.state, sizeof(st.state));
        if (!st.fresh) {
            st.state[0] = '\0';
        }
        pendant_parse_report(st.text, &st.r);
        keys_tick(&st);
        jog_tick(now, &st);
        display_tick(now, &st);
    }
}

// The USB host library's task. It installs the library itself, pinned to
// core 1: the USB interrupt is allocated on the installing core, and from the
// web server's task, level 1 only, there was none free (seen on the Z1).
// *arg gets the result.
static void usb_task(void *arg)
{
    const usb_host_config_t host = {.intr_flags = ESP_INTR_FLAG_LOWMED};
    esp_err_t err = usb_host_install(&host);
    *(esp_err_t *)arg = err;
    xSemaphoreGive(s_usb_ready);
    if (err != ESP_OK) {
        vTaskDelete(NULL);
    }
    for (;;) {
        uint32_t flags;
        usb_host_lib_handle_events(portMAX_DELAY, &flags);
        if (flags & USB_HOST_LIB_EVENT_FLAGS_NO_CLIENTS) {
            usb_host_device_free_all();
        }
    }
}

// USB host mode, from now until the next restart. Each stage runs once; a
// start that failed half-way goes on where it stopped.
static esp_err_t host_start(void)
{
    xSemaphoreTake(s_start, portMAX_DELAY);
    esp_err_t err = ESP_OK;
    if (!s_usb_installed) {
        ESP_LOGI(TAG, "USB host mode: the USB console stops until the next restart");
        static esp_err_t installed;
        err = xTaskCreatePinnedToCore(usb_task, "usb_host", 4096, &installed, 5, NULL, 1) == pdPASS ? ESP_OK
                                                                                               : ESP_ERR_NO_MEM;
        if (err == ESP_OK) {
            xSemaphoreTake(s_usb_ready, portMAX_DELAY);
            err = installed;
        }
        s_usb_installed = err == ESP_OK;
    }
    if (err == ESP_OK && !s_hid_installed) {
        const hid_host_driver_config_t hid = {
            .create_background_task = true,
            .task_priority = 5,
            .stack_size = 4096,
            .core_id = tskNO_AFFINITY,
            .callback = on_driver,
        };
        err = hid_host_install(&hid);
        s_hid_installed = err == ESP_OK;
    }
    if (err == ESP_OK && !s_task) {
        s_task = xTaskCreate(pendant_task, "pendant", 4096, NULL, 4, NULL) == pdPASS;
        err = s_task ? ESP_OK : ESP_ERR_NO_MEM;
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "USB host mode: %s", esp_err_to_name(err));
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_st.active = s_hid_installed;
    s_st.skipped = s_st.skipped && !s_st.active;
    xSemaphoreGive(s_lock);
    xSemaphoreGive(s_start);
    return err;
}

static esp_err_t save_enabled(bool on)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_NS, NVS_READWRITE, &h);
    if (err == ESP_OK) {
        err = nvs_set_u8(h, NVS_KEY, on ? 1 : 0);
        if (err == ESP_OK) {
            err = nvs_commit(h);
        }
        nvs_close(h);
    }
    return err;
}

static esp_err_t save_con_top(uint16_t mm_min)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_NS, NVS_READWRITE, &h);
    if (err == ESP_OK) {
        err = nvs_set_u16(h, NVS_KEY_TOP, mm_min);
        if (err == ESP_OK) {
            err = nvs_commit(h);
        }
        nvs_close(h);
    }
    return err;
}

static void load_con_top(void)
{
    nvs_handle_t h;
    uint16_t v = 0;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        nvs_get_u16(h, NVS_KEY_TOP, &v);
        nvs_close(h);
    }
    atomic_store(&s_con_top, pendant_cont_top_ok(v) ? v : PENDANT_CONT_TOP_MM_MIN);
}

bool pendant_cont_top_valid(unsigned mm_min)
{
    return pendant_cont_top_ok(mm_min);
}

esp_err_t pendant_set_con_top(unsigned mm_min)
{
    if (!pendant_cont_top_ok(mm_min)) {
        return ESP_ERR_INVALID_ARG;
    }
    esp_err_t err = save_con_top(mm_min);
    if (err == ESP_OK) {
        atomic_store(&s_con_top, mm_min);
        ESP_LOGI(TAG, "CON top speed %u mm/min", mm_min);
    }
    return err;
}

static bool load_enabled(void)
{
    nvs_handle_t h;
    uint8_t v = 0;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        nvs_get_u8(h, NVS_KEY, &v);
        nvs_close(h);
    }
    return v == 1;
}

// A PC on the USB socket (its start-of-frame packets reach the console).
// Needs the console on USB-Serial-JTAG (CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG):
// otherwise this is always false and the way back below is gone.
static bool pc_on_usb(void)
{
    for (int ms = 0; ms < PC_CHECK_MS; ms += 10) {
        if (usb_serial_jtag_is_connected()) {
            return true;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    return false;
}

static void set_on(bool on)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_st.enabled = on;
    xSemaphoreGive(s_lock);
    atomic_store(&s_on, on);
}

esp_err_t pendant_start(void)
{
    s_lock = xSemaphoreCreateMutex();
    s_start = xSemaphoreCreateMutex();
    s_dev = xSemaphoreCreateMutex();
    s_usb_ready = xSemaphoreCreateBinary();
    if (!s_lock || !s_start || !s_dev || !s_usb_ready) {
        return ESP_ERR_NO_MEM;
    }
    load_con_top();
    bool on = load_enabled();
    set_on(on);
    if (!on) {
        return ESP_OK;
    }
    // The way back if the web UI cannot be reached: a PC on the socket.
    if (pc_on_usb()) {
        ESP_LOGW(TAG, "a PC is on the USB socket: pendant mode is skipped for this boot (USB console kept)");
        xSemaphoreTake(s_lock, portMAX_DELAY);
        s_st.skipped = true;
        xSemaphoreGive(s_lock);
        return ESP_OK;
    }
    return host_start();
}

void pendant_status(pendant_status_t *out)
{
    if (!s_lock) {
        memset(out, 0, sizeof(*out));
        return;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    *out = s_st;
    xSemaphoreGive(s_lock);
    out->con_top = atomic_load(&s_con_top);
}

esp_err_t pendant_set_enabled(bool on)
{
    if (!s_lock) {
        return ESP_ERR_INVALID_STATE;
    }
    esp_err_t err = on ? host_start() : ESP_OK;  // the switch is kept only once it works
    if (err == ESP_OK) {
        err = save_enabled(on);
    }
    if (err != ESP_OK) {
        return err;
    }
    set_on(on);
    ESP_LOGI(TAG, "pendant %s", on ? "on" : "off (USB console back after the next restart)");
    return ESP_OK;
}
