#include "pendant_fmt.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "machine.h"

#define DISPLAY_LEN (PENDANT_DISPLAY_REPORTS * (PENDANT_DISPLAY_REPORT_LEN - 1))
#define REPORT_ID 0x06

static void put16(uint8_t *p, uint32_t v)
{
    p[0] = v & 0xFF;
    p[1] = (v >> 8) & 0xFF;
}

static void put_row(uint8_t *p, double v)
{
    bool neg = v < 0;
    double a = neg ? -v : v;
    if (!(a < 65535.9999)) {  // also NaN
        a = v == v ? 65535.9999 : 0;
    }
    uint32_t scaled = (uint32_t)(a * 10000.0 + 0.5);
    put16(p, scaled / 10000);
    put16(p + 2, (scaled % 10000) | (neg && scaled ? 0x8000 : 0));
}

void pendant_display_reports(const pendant_display_t *d,
                             uint8_t out[PENDANT_DISPLAY_REPORTS][PENDANT_DISPLAY_REPORT_LEN])
{
    uint8_t b[DISPLAY_LEN] = {0};
    put16(b, 0xFDFE);  // header
    b[2] = 0xFE;       // seed
    // Mode: "STP" (1) or "CON" (0) in bits 0-1, "RESET" bit 6. Bit 7 clear:
    // the axes read "X".."C", which XHC's manual calls work coordinates
    // (set, "X1".."C1": machine coordinates).
    b[3] = (d->step_mode ? 0x01 : 0x00) | (d->reset ? 0x40 : 0);
    for (int i = 0; i < 3; i++) {
        put_row(b + 4 + 4 * i, d->row[i]);
    }
    put16(b + 16, d->feed_pct);
    put16(b + 18, d->spindle_pct);
    for (int i = 0; i < PENDANT_DISPLAY_REPORTS; i++) {
        out[i][0] = REPORT_ID;
        memcpy(&out[i][1], b + i * (PENDANT_DISPLAY_REPORT_LEN - 1), PENDANT_DISPLAY_REPORT_LEN - 1);
    }
}

// The first n comma-separated numbers of the field name; the missing ones 0,
// with ok[i] (if given) false.
static void field_values(const char *report, const char *name, double *v, bool *ok, int n)
{
    char text[MACHINE_REPORT_MAX];
    for (int i = 0; i < n; i++) {
        v[i] = 0;
        if (ok) {
            ok[i] = false;
        }
    }
    if (!machine_status_field(report, name, text, sizeof(text))) {
        return;
    }
    const char *p = text;
    for (int i = 0; i < n && *p; i++) {
        char *end;
        double x = strtod(p, &end);
        if (end != p && x == x) {
            v[i] = x;
            if (ok) {
                ok[i] = true;
            }
        }
        p = strchr(p, ',');
        if (!p) {
            break;
        }
        p++;
    }
}

void pendant_parse_report(const char *report, pendant_report_t *r)
{
    field_values(report, "MPos", r->mpos, r->mpos_ok, 4);
    double f[3];
    field_values(report, "F", f, NULL, 3);
    r->feed = f[0];
    r->feed_pct = f[2] > 0 ? f[2] : 100;
    double s[3];
    field_values(report, "S", s, NULL, 3);
    r->rpm = s[0];
    r->rpm_target = s[1];
    r->spindle_pct = s[2] > 0 ? s[2] : 100;
    double t;
    bool t_ok;
    field_values(report, "T", &t, &t_ok, 1);
    r->tool = t_ok && t > -1000000 && t < 1000000 ? (int)t : -1;
    double l;
    field_values(report, "L", &l, NULL, 1);
    r->laser = l != 0;
    r->atc = strstr(report, "|A:") != NULL;
    double rot;
    field_values(report, "R", &rot, NULL, 1);
    r->rotated = rot != 0;
}

void pendant_display_feeds(pendant_display_t *d, const pendant_report_t *r)
{
    d->row[0] = (int)(r->feed + 0.5);
    d->row[1] = (int)(r->rpm + 0.5);
    d->row[2] = (int)(r->feed_pct + 0.5);
}

int pendant_override_next(double current, int steps, int lo, int hi)
{
    if (steps == 0 || !(current > 0 && current < 100000)) {
        return 0;
    }
    int now = (int)(current + 0.5), pct = (int)(current / 10 + 0.5) * 10 + 10 * steps;
    if (steps > 0) {
        pct = pct > hi ? hi : pct;
        return pct > now ? pct : 0;
    }
    pct = pct < lo ? lo : pct;
    return pct < now ? pct : 0;
}

bool pendant_spindle_tool_ok(const pendant_report_t *r)
{
    return r->tool >= 1 && r->tool <= 999;
}

int pendant_spindle_rpm(const pendant_report_t *r)
{
    return r->rpm_target >= 1 && r->rpm_target <= 100000 ? (int)(r->rpm_target + 0.5) : PENDANT_SPINDLE_RPM;
}

void pendant_display_from_report(pendant_display_t *d, const char *report, bool rotary)
{
    double pos[4];
    field_values(report, strstr(report, "|WPos:") ? "WPos" : "MPos", pos, NULL, 4);
    if (rotary) {
        d->row[0] = pos[3];
        d->row[1] = 0;
        d->row[2] = 0;
    } else {
        for (int i = 0; i < 3; i++) {
            d->row[i] = pos[i];
        }
    }
}

size_t pendant_jog_line(char *out, size_t cap, char axis, int32_t clicks, uint32_t step_um, uint8_t speed_pct,
                        bool community)
{
    if (clicks == 0 || step_um == 0 || !axis || !strchr("XYZA", axis)) {
        return 0;
    }
    uint64_t um = (uint64_t)(clicks < 0 ? -(int64_t)clicks : clicks) * step_um;
    char speed[8] = "";
    if (speed_pct > 0 && speed_pct < 100) {
        snprintf(speed, sizeof(speed), " %c0.%02u", community ? 'S' : 'F', speed_pct);
    }
    int n = snprintf(out, cap, "$J %c%s%llu.%03llu%s", axis, clicks < 0 ? "-" : "", (unsigned long long)(um / 1000),
                     (unsigned long long)(um % 1000), speed);
    return n > 0 && (size_t)n < cap ? (size_t)n : 0;
}

uint32_t pendant_step_um(uint8_t step_code)
{
    switch (step_code) {
    case 0x0D: return 1;
    case 0x0E: return 10;
    case 0x0F: return 100;
    case 0x10: return 1000;
    default: return 0;
    }
}

uint8_t pendant_con_pct(uint8_t step_code)
{
    switch (step_code) {
    case 0x0D: return 2;
    case 0x0E: return 5;
    case 0x0F: return 10;
    case 0x10: return 30;
    case 0x1A: return 60;
    case 0x1B: return 100;
    default: return 0;  // lead
    }
}

uint32_t pendant_click_um(bool con, uint8_t step_code)
{
    return con ? pendant_con_pct(step_code) * 10u : pendant_step_um(step_code);
}

uint8_t pendant_speed_pct(bool con, uint8_t step_code)
{
    return con ? pendant_con_pct(step_code) : 0;
}

char pendant_jog_axis(uint8_t axis_code)
{
    switch (axis_code) {
    case 0x11: return 'X';
    case 0x12: return 'Y';
    case 0x13: return 'Z';
    case 0x14: return 'A';
    default: return 0;
    }
}

bool pendant_rotary(uint8_t axis_code)
{
    return axis_code >= 0x14 && axis_code <= 0x16;
}

void pendant_queue_clicks(pendant_queue_t *q, uint8_t axis, uint8_t step, int8_t clicks, int64_t now)
{
    if (axis != q->axis || step != q->step) {
        q->clicks = 0;
        q->axis = axis;
        q->step = step;
        q->knob_us = now;
    }
    if ((int32_t)clicks * q->clicks < 0) {
        q->clicks = 0;
    }
    if (clicks && now - q->knob_us >= PENDANT_KNOB_SETTLE_US && pendant_jog_axis(axis) &&
        pendant_click_um(q->con, step)) {
        int32_t c = q->clicks + clicks;
        q->clicks = c > PENDANT_MAX_CLICKS ? PENDANT_MAX_CLICKS : c < -PENDANT_MAX_CLICKS ? -PENDANT_MAX_CLICKS : c;
        q->click_us = now;
    }
}

bool pendant_ready(pendant_ready_t *s, bool fresh, const char *state, const pendant_report_t *r, bool job,
                   int64_t report_us)
{
    bool run = fresh && strcmp(state, "Run") == 0;
    bool idle = fresh && strcmp(state, "Idle") == 0;
    bool ok = !job && !r->atc && !r->rotated;
    if (!ok || !run || r->rpm <= 0) {
        s->spin_us = 0;
    } else if (!s->spin_us) {
        s->spin_us = report_us;
    }
    if (!ok || !run || r->feed != 0 || r->rpm <= 0) {
        s->still_us = 0;
    } else if (!s->still_us && report_us >= s->after_us) {
        s->still_us = report_us;
    }
    if (!ok || report_us < s->after_us) {
        return false;
    }
    if (idle) {
        return r->rpm <= 0;  // else the spindle still runs down after M5 (the LPC dwells)
    }
    return run && s->spin_us && s->still_us && report_us - s->spin_us >= PENDANT_SPIN_US &&
           report_us - s->still_us >= PENDANT_STILL_US;
}

// ceil(mm * 1000), without libm.
static int64_t ceil_um(double mm)
{
    double x = mm * 1000 - 1e-6;
    int64_t i = (int64_t)x;
    return x > (double)i ? i + 1 : i;
}

static int axis_index(char axis)
{
    return axis == 'A' ? 3 : axis - 'X';
}

void pendant_queue_mode(pendant_queue_t *q, bool con, int64_t now)
{
    if (con != q->con) {
        q->con = con;
        q->clicks = 0;
        q->knob_us = now;
    }
}

int32_t pendant_limit_clicks(char axis, int32_t clicks, uint32_t step_um, const pendant_report_t *r)
{
    if (!axis || !strchr("XYZA", axis)) {
        return clicks;  // not a jog axis: pendant_jog_line refuses it
    }
    double mm = r->mpos[axis_index(axis)];
    if (!r->mpos_ok[axis_index(axis)] || !(mm > -100000 && mm < 100000)) {
        return 0;  // no position (or a nonsense one): no jog
    }
    if (clicks <= 0 || step_um == 0 || axis == 'A') {
        return clicks;
    }
    int64_t room = PENDANT_UPPER_LIMIT_UM - ceil_um(mm);
    int64_t most = room > 0 ? room / step_um : 0;
    return clicks < most ? clicks : (int32_t)most;
}

void pendant_jog_sent(pendant_jog_t *j, pendant_ready_t *s, int64_t now, char axis, int32_t clicks, uint32_t step_um,
                      const pendant_report_t *r)
{
    j->moving = true;
    j->seen = false;
    j->moved_us = now;
    j->axis = axis_index(axis);
    j->start = r->mpos[j->axis];
    j->delta = (double)clicks * step_um / 1000.0;
    s->after_us = now;  // feed 0 must last again from now on
    s->still_us = 0;
}

int32_t pendant_jog_next(pendant_jog_t *j, pendant_queue_t *q, int64_t now, int64_t report_us, bool ready,
                         const pendant_report_t *r, bool *ask)
{
    *ask = false;
    if (j->moving) {
        double d = r->mpos[j->axis] - j->start;
        double half = (j->delta > 0 ? j->delta : -j->delta) / 2 - 0.00005;  // MPos has 4 decimals
        if (r->mpos_ok[j->axis] && report_us >= j->moved_us && (j->delta > 0 ? d : -d) >= half) {
            j->seen = true;
        }
        int64_t age = now - j->moved_us;
        if (j->seen && ready && report_us >= j->moved_us + PENDANT_SETTLE_US) {
            j->moving = false;  // it ran
        } else if (age > PENDANT_GIVEUP_US) {
            j->moving = false;  // never ran: the LPC refused it
        } else if (!j->blocked && ((!j->seen && age > PENDANT_SEEN_US) || age > PENDANT_MOVE_TIMEOUT_US)) {
            j->blocked = true;  // held
        }
    }
    if (j->blocked) {
        q->clicks = 0;
        if (!j->moving && now - q->click_us >= PENDANT_QUIET_US) {
            j->blocked = false;
        }
        *ask = j->moving;
        return 0;
    }
    if (j->moving) {
        *ask = true;
        return 0;
    }
    if (q->clicks == 0) {
        return 0;
    }
    if (now - q->click_us > PENDANT_CLICK_STALE_US) {
        q->clicks = 0;
        return 0;
    }
    if (now - report_us > PENDANT_FRESH_US) {
        *ask = true;  // the clicks wait for a fresh report
        return 0;
    }
    int32_t c = ready ? q->clicks : 0;
    q->clicks = 0;
    return c;
}

static void cont_to(pendant_cont_t *c, int state, int64_t now)
{
    c->state = state;
    c->since_us = now;
}

// The run was seen: a report from after the start with feed, or its axis moved.
static void cont_watch(pendant_cont_t *c, int64_t report_us, const pendant_report_t *r)
{
    int ax = pendant_jog_axis(c->axis) == 'A' ? 3 : pendant_jog_axis(c->axis) - 'X';
    double d = r->mpos[ax] - c->start;
    if (report_us >= c->started_us && (r->feed > 0 || (r->mpos_ok[ax] && (d > 0.005 || d < -0.005)))) {
        c->seen = true;
    }
}

pendant_cont_do_t pendant_cont_next(pendant_cont_t *c, pendant_queue_t *q, int64_t now, int64_t report_us,
                                    bool ready, bool allowed, const pendant_report_t *r)
{
    int32_t clicks = q->clicks;
    switch (c->state) {
    case PENDANT_CONT_IDLE:
        if (clicks == 0) {
            return PENDANT_CONT_NONE;
        }
        q->clicks = 0;
        int ax = pendant_jog_axis(q->axis) == 'A' ? 3 : pendant_jog_axis(q->axis) - 'X';
        if (!allowed || !ready || now - q->click_us > PENDANT_CLICK_STALE_US || now - report_us > PENDANT_FRESH_US ||
            ax < 0 || ax > 3 || !r->mpos_ok[ax]) {
            return PENDANT_CONT_NONE;  // dropped: a start needs a fresh report, the machine still, its position
        }
        c->dir = clicks > 0 ? 1 : -1;
        c->axis = q->axis;
        c->step = q->step;
        c->seen = false;
        c->start = r->mpos[ax];
        c->click_us = q->click_us;
        c->keep_us = now;
        c->started_us = now;
        cont_to(c, PENDANT_CONT_RUNNING, now);
        return PENDANT_CONT_START;
    case PENDANT_CONT_RUNNING:
        q->clicks = 0;
        cont_watch(c, report_us, r);
        if (clicks && (clicks > 0 ? 1 : -1) == c->dir) {
            c->click_us = q->click_us;
        }
        if (!allowed || q->axis != c->axis || q->step != c->step || (clicks && (clicks > 0 ? 1 : -1) != c->dir) ||
            now - c->click_us > PENDANT_CONT_IDLE_US || (!c->seen && now - c->since_us > PENDANT_SEEN_US)) {
            cont_to(c, PENDANT_CONT_STOPPING, now);
            return PENDANT_CONT_STOP;
        }
        if (now - c->keep_us >= PENDANT_CONT_KEEP_US) {
            c->keep_us = now;
            return PENDANT_CONT_KEEP;
        }
        return PENDANT_CONT_NONE;
    default:  // stopping: clicks meanwhile are dropped
        q->clicks = 0;
        cont_watch(c, report_us, r);  // a held start may still run
        if (now - c->since_us < PENDANT_CONT_STOP_MIN_US) {
            return PENDANT_CONT_NONE;
        }
        if (c->seen ? (ready && report_us >= c->since_us + PENDANT_SETTLE_US) ||
                          now - c->since_us > PENDANT_CONT_STOP_TIMEOUT_US
                    : now - c->started_us > PENDANT_GIVEUP_US) {
            cont_to(c, PENDANT_CONT_IDLE, now);
        }
        return PENDANT_CONT_NONE;
    }
}

bool pendant_cont_top_ok(unsigned mm_min)
{
    return mm_min == 300 || mm_min == 600 || mm_min == 1000;
}

size_t pendant_cont_line(char *out, size_t cap, char axis, int dir, uint8_t pct, unsigned top)
{
    if (!axis || !strchr("XYZA", axis) || pct == 0 || pct > 100 || !pendant_cont_top_ok(top)) {
        return 0;
    }
    unsigned feed = pct * top / 100;
    int n = snprintf(out, cap, "$J -c %c%s1 F%u", axis, dir < 0 ? "-" : "", feed ? feed : 1);
    return n > 0 && (size_t)n < cap ? (size_t)n : 0;
}

void pendant_spindle_watch(pendant_spindle_t *s, const pendant_report_t *r, int64_t report_us)
{
    if (r->rpm <= 0) {
        if (s->spin_us) {
            s->off_us = report_us;  // it stopped: someone's M5 may still dwell
        }
        s->spin_us = 0;
    } else if (!s->spin_us) {
        s->spin_us = report_us;
    }
}

pendant_sp_t pendant_start_pause(const pendant_sp_state_t *s, const char *state, int64_t report_us, bool job_busy)
{
    if (s->acted_us && report_us < s->acted_us + PENDANT_SETTLE_US) {
        state = s->held ? "Hold" : "Run";
    }
    if (strcmp(state, "Run") == 0) {
        return PENDANT_SP_HOLD;
    }
    if (strncmp(state, "Hold", 4) == 0) {
        return PENDANT_SP_RESUME;
    }
    if (strcmp(state, "Pause") == 0 && job_busy) {
        return PENDANT_SP_RESUME_JOB;
    }
    return PENDANT_SP_NONE;
}

void pendant_start_pause_sent(pendant_sp_state_t *s, pendant_sp_t a, int64_t now)
{
    if (a != PENDANT_SP_NONE) {
        s->acted_us = now;
        s->held = a == PENDANT_SP_HOLD;
    }
}

bool pendant_spindle_dwell(const pendant_spindle_t *s, const pendant_report_t *r, const char *state, int64_t now)
{
    return (s->on_us && now - s->on_us < PENDANT_SPIN_US) || (s->off_us && now - s->off_us < PENDANT_SPIN_DOWN_US) ||
           (s->spin_us && now - s->spin_us < PENDANT_SPIN_US) || (r->rpm > 0 && strcmp(state, "Idle") == 0);
}
