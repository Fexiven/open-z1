#pragma once
// Pure parts of the pendant (host-tested): the jog decisions, the display
// packets and the jog line for the LPC.

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// What the pendant's display shows.
typedef struct {
    double row[3];     // the three rows: X Y Z, or A B C
    uint16_t feed_pct;    // feed override, %: "F:" after the Feed+/Feed- keys
    uint16_t spindle_pct; // spindle override, %
    bool step_mode;    // "STP" (else "CON"), with the step knob's value or percentage
    bool reset;        // the "RESET" mark: no status, or the machine is in Alarm
} pendant_display_t;

// The display as the pendant takes it: three feature reports of 8 bytes,
// each its ID 0x06 and 7 bytes of one 21-byte block (a header, a mode byte,
// three rows as 16-bit whole and 15-bit fraction (1/10000) with the sign in
// bit 15, then feed and spindle, little-endian). The rows are labelled
// "X".."C", work coordinates by XHC's manual. The feed and spindle fields
// carry the overrides in % (as LinuxCNC's driver sends them); the pendant
// shows "F:<feed>" in the top line after the Feed+/Feed- keys. With the axis
// knob on OFF it keeps its last picture and takes no new one.
#define PENDANT_DISPLAY_REPORTS 3
#define PENDANT_DISPLAY_REPORT_LEN 8
void pendant_display_reports(const pendant_display_t *d,
                             uint8_t out[PENDANT_DISPLAY_REPORTS][PENDANT_DISPLAY_REPORT_LEN]);

// The numbers of an LPC status report the pendant uses; a missing one is 0.
typedef struct {
    double mpos[4];  // machine position X Y Z A
    bool mpos_ok[4]; // each a number in the report
    double feed;     // current feed, mm/min (first value of F)
    double rpm;      // current spindle speed (first value of S)
    double feed_pct; // feed override, % (third value of F; 100 if absent)
    double spindle_pct; // spindle override, % (third value of S; 100 if absent)
    double rpm_target;  // programmed spindle speed (second value of S)
    int tool;           // the tool in the spindle (first value of T; -1 if absent)
    bool laser;         // laser mode (first value of L not 0): M3 would fire the laser
    bool atc;        // A: present: a tool change or another LPC script runs
    bool rotated;    // R: (community firmware) not 0: a rotated work coordinate system
} pendant_report_t;
void pendant_parse_report(const char *report, pendant_report_t *r);

// The rows from an LPC status report: WPos (else MPos). rotary: rows A, B,
// C, of which only A is a real axis here (B and C show 0). A missing value
// shows 0.
void pendant_display_from_report(pendant_display_t *d, const char *report, bool rotary);

// While Fn is held: the rows show the current feed (mm/min), the spindle
// speed (rpm) and the feed override (%), as whole numbers, instead of the
// position (the labels stay X Y Z or A B C).
void pendant_display_feeds(pendant_display_t *d, const pendant_report_t *r);

// Fn + Feed+/Feed- or Spindle+/Spindle- pressed steps times (+ up, - down):
// the next override, steps × 10 % from the current one rounded to 10 % (so
// 105 % and one up gives 120 %), within lo to hi % but never against the press
// (an override above hi set elsewhere is not lowered by a +). 0: nothing to
// send. Feed: 10 to 200 % (M220); spindle: 50 to 200 % (M223; Makera's
// firmware takes 50 to 200, the community's 10 to 300).
int pendant_override_next(double current, int steps, int lo, int hi);

// Fn + S-on/off. The spindle starts (M3) only with a tool in it: 1 to 999
// (both firmwares halt on M3 without one, or with the probe), at its last
// programmed speed, else PENDANT_SPINDLE_RPM.
#define PENDANT_SPINDLE_RPM 10000
bool pendant_spindle_tool_ok(const pendant_report_t *r);
int pendant_spindle_rpm(const pendant_report_t *r);

// The LPC dwells after M3 and M5 (delay_on/off: 8 and 4 s on Makera's
// firmware, 3 and 3 s on the community's by default; the Z1's config sets
// none). A console line then waits:
// on the community firmware it holds back even the halt until the dwell ends,
// on Makera's an M5 is ignored. So while one may run, the keys send no line:
// within PENDANT_SPIN_US of our M3 or of the spindle starting to turn, within
// PENDANT_SPIN_DOWN_US of our M5 or of it stopping (anyone's M5), and while
// Idle with the spindle still turning.
#define PENDANT_SPIN_DOWN_US 5000000
typedef struct {
    int64_t on_us, off_us;  // our last M3; our last M5, or the spindle seen stopping
    int64_t spin_us;        // turning (rpm above 0) since, in reports (0: not)
} pendant_spindle_t;
void pendant_spindle_watch(pendant_spindle_t *s, const pendant_report_t *r, int64_t report_us);
bool pendant_spindle_dwell(const pendant_spindle_t *s, const pendant_report_t *r, const char *state, int64_t now);

// Start/Pause, as the app and the web UI: Run (a job or a move) holds (feed
// hold, !), Hold resumes (~), a job paused by the app (Pause, suspend)
// resumes (the console line "resume": it drives back to the cut and may
// restart the spindle); otherwise nothing (a job is started from the app).
// Until a report from PENDANT_SETTLE_US after our last action comes (reports
// may be 500 ms old), the state is the one that action makes: a quick second
// press does the opposite, never the same again.
typedef enum { PENDANT_SP_NONE, PENDANT_SP_HOLD, PENDANT_SP_RESUME, PENDANT_SP_RESUME_JOB } pendant_sp_t;
typedef struct {
    int64_t acted_us;  // our last action sent (0: none)
    bool held;         // it was a hold
} pendant_sp_state_t;
pendant_sp_t pendant_start_pause(const pendant_sp_state_t *s, const char *state, int64_t report_us, bool job_busy);
void pendant_start_pause_sent(pendant_sp_state_t *s, pendant_sp_t a, int64_t now);

// The jog line for the LPC, "$J X-0.010": clicks wheel clicks of step_um
// micrometres (or 1/1000 degree on A) on axis, at speed_pct of the axis' max
// rate (0 or 100: the max rate, no speed given). The speed is a scale of the
// max rate: "F0.30" on Makera's firmware, "S0.30" on the community firmware,
// where F is mm/min (a wrong F there would crawl at 0.3 mm/min: the caller
// sends a speed only once the LPC's firmware is known). Returns the
// length, or 0 if it does not fit, clicks is 0 or axis is not X, Y, Z or A (on
// the Z1 the LPC's B motor is the tool changer's).
size_t pendant_jog_line(char *out, size_t cap, char axis, int32_t clicks, uint32_t step_um, uint8_t speed_pct,
                        bool community);

// The pendant's knob codes: the step in micrometres (1/1000 degree on A),
// 0 if the step knob is not on a step (60%, 100%, lead: no STP jog); the
// axis to jog, 0 for none (off, B, C); A, B or C selected.
uint32_t pendant_step_um(uint8_t step_code);

// The wheel's two modes, switched by the pendant's Step and Continuous keys
// (as LinuxCNC's driver does). STP: a click is one step of the step knob, at
// the max rate. CON: the knob reads 2, 5, 10, 30, 60, 100 %, and a click is
// that many hundredths of a millimetre (100 %: 1 mm) at that percentage of the
// max rate, so the axis follows the wheel slowly and finely or fast. Per
// click: the distance in micrometres (0: no jog) and the speed (0: max rate).
uint8_t pendant_con_pct(uint8_t step_code);
uint32_t pendant_click_um(bool con, uint8_t step_code);
uint8_t pendant_speed_pct(bool con, uint8_t step_code);
char pendant_jog_axis(uint8_t axis_code);
bool pendant_rotary(uint8_t axis_code);

// Jogging. Times are microseconds.
#define PENDANT_MAX_CLICKS 5           // clicks that may wait while a jog moves
#define PENDANT_CLICK_STALE_US 1000000 // waiting clicks are dropped this long after the last one
#define PENDANT_KNOB_SETTLE_US 150000  // clicks count only this long after a knob turned
#define PENDANT_FRESH_US 150000        // a jog needs a status report this new when it is sent
// A report this long after a jog shows the move under way. An assumption,
// to be measured on the machine: the LPC starts a $J line within it.
#define PENDANT_SETTLE_US 100000
// A jog must be seen moving its axis within PENDANT_SEEN_US and end within
// PENDANT_MOVE_TIMEOUT_US. Otherwise the LPC holds it (a dwell: it answers
// status queries but runs console lines only afterwards), and the wheel is
// ignored until that jog has run (or PENDANT_GIVEUP_US passed: a jog the LPC
// refused) and then rested PENDANT_QUIET_US: at most one jog runs late (in
// a dwell longer than PENDANT_GIVEUP_US, e.g. a console G4 P30, two can).
#define PENDANT_SEEN_US 1000000
#define PENDANT_MOVE_TIMEOUT_US 3000000
#define PENDANT_GIVEUP_US 20000000
#define PENDANT_QUIET_US 1000000
// The spindle: the Z1 reports Run while it turns. Run with feed 0 counts as
// standing still once it lasted PENDANT_STILL_US (a move also starts with a
// moment of feed 0), and only PENDANT_SPIN_US after Run with the spindle
// began (the LPC dwells after M3; the dwell check above is the real guard).
#define PENDANT_STILL_US 600000
#define PENDANT_SPIN_US 10000000
// The upper soft limit: machine position -1 on X, Y and Z (the homed position
// is 0), as measured on one Z1; a jog past it puts the machine in Alarm. A
// convenience only (the LPC's own limit is the guard): with leveling active
// the LPC checks another Z, in G20 MPos is in inches (the cut is then too
// strict). Moves down and other limits are not cut.
#define PENDANT_UPPER_LIMIT_UM (-1000)

// Wheel clicks not jogged yet, and the knobs they belong to.
typedef struct {
    int32_t clicks;
    int64_t click_us;  // the last click
    uint8_t axis, step;
    int64_t knob_us;   // the last knob turn
    bool con;          // CON mode (else STP)
} pendant_queue_t;

// A report's knobs and wheel clicks. A knob turn or the wheel turned back
// drops the waiting clicks; clicks right after a knob turn (its codes may
// still be settling) and beyond PENDANT_MAX_CLICKS are dropped. The
// report's check byte is not verified (its algorithm is unknown): a corrupt
// wheel byte can still queue up to PENDANT_MAX_CLICKS clicks.
void pendant_queue_clicks(pendant_queue_t *q, uint8_t axis, uint8_t step, int8_t clicks, int64_t now);

// The Step (con false) or Continuous key: a mode change drops the waiting
// clicks and counts as a knob turn.
void pendant_queue_mode(pendant_queue_t *q, bool con, int64_t now);

// Whether the machine stands ready for a jog, from report to report.
typedef struct {
    int64_t spin_us;   // Run with the spindle on since (0: not)
    int64_t still_us;  // Run with feed 0 since (0: not)
    int64_t after_us;  // reports older than this do not count (the last jog)
} pendant_ready_t;

// From the last report (fresh: not stale; its state word, its numbers, when
// it came) and whether a job runs: Idle with the spindle off, or Run with
// feed 0 and the spindle on (see above); never in a rotated work coordinate
// system (the community firmware's $J follows it: a diagonal move that the
// limit cut and the seen check would get wrong), never during a tool change or
// another LPC script that reports A: (console G-code streamed line by line,
// and scripts without A:, are not seen).
bool pendant_ready(pendant_ready_t *s, bool fresh, const char *state, const pendant_report_t *r, bool job,
                   int64_t report_us);

// clicks on axis, cut to stay at or below the upper soft limit (whole clicks;
// positive moves on X, Y and Z). None at all without the axis' machine
// position: a jog is then not seen moving (pendant_jog_next).
int32_t pendant_limit_clicks(char axis, int32_t clicks, uint32_t step_um, const pendant_report_t *r);

typedef struct {
    bool moving;     // a jog was sent and is not known to have ended
    bool seen;       // its axis was seen moving half the way (Z reads about 0.35 mm
                     // higher while moving: an up Z jog may count early; ending it
                     // still needs a ready report)
    bool blocked;    // the last jog was held: the wheel waits for it, then to rest
    int64_t moved_us;
    int axis;        // the jog's axis (0..3: X Y Z A), start and distance
    double start, delta;
} pendant_jog_t;

// Once per tick: the clicks to jog now (0: none). report_us, r: the last
// status report and when it came; ready: pendant_ready for it. *ask: send a
// status query now. A jog goes out only on a fresh ready report, and the next
// only once the last was seen moving and a report from after it is ready;
// meanwhile clicks wait (see pendant_queue_t).
int32_t pendant_jog_next(pendant_jog_t *j, pendant_queue_t *q, int64_t now, int64_t report_us, bool ready,
                         const pendant_report_t *r, bool *ask);

// The jog of clicks has been sent now, from report r.
void pendant_jog_sent(pendant_jog_t *j, pendant_ready_t *s, int64_t now, char axis, int32_t clicks, uint32_t step_um,
                      const pendant_report_t *r);

// True continuous jogging, in CON mode on the community firmware: `$J -c`
// starts the axis at a speed (the knob's %) in the wheel's direction, the LPC
// plans it on its own (smooth, for simple cuts), ^Z keeps it going and ^Y
// brakes it; it stops by itself 400 ms after the last ^Z, and before its soft
// limits. It runs while the wheel turns: a pause of PENDANT_CONT_IDLE_US, the
// wheel turned back, a knob turned or anything else that ends CON brakes it.
// A new start waits until the machine stands still again.
// The knob's % are of a top speed set in the web UI (PENDANT_CONT_TOPS; 600:
// 2 % = 12, 100 % = 600 mm/min, on every axis; °/min on A), not of the max rate: each start moves at least about
// 2 fr²/(2 acc) + 2 × 0.05 s × fr however briefly the wheel turns (the LPC
// queues accelerate, coast, coast, brake), on the Z1 (150 mm/s²) up to about
// 0.4, 1.7, 3.5 mm at 300, 600, 1000 mm/min but 22 mm at its 3000. Fast
// travel is STP's 1 mm step.
// A start not seen moving within PENDANT_SEEN_US was held (a dwell: the
// LPC reads nothing more until it runs): no new start until it ran or
// PENDANT_GIVEUP_US passed, so at most one runs late. The LPC brakes before
// its soft limits itself (the community firmware's upper one is -1 on X, Y, Z;
// the lower ones from the config), on homed axes only (the Z1 homes at
// power-on). A console line from another client during
// a run (the web UI, the app) holds back ^Y and the halt until the LPC has run
// it: then it stops by the 400 ms keepalive timeout.
#define PENDANT_CONT_TOP_MM_MIN 600  // the default
bool pendant_cont_top_ok(unsigned mm_min);  // one of 300, 600, 1000
#define PENDANT_CONT_IDLE_US 250000     // the wheel at rest this long: brake
#define PENDANT_CONT_KEEP_US 100000     // ^Z this often while it runs (the LPC needs one per 400 ms)
#define PENDANT_CONT_STOP_MIN_US 600000 // braking lasts at least this (a $J within 500 ms of a ^Y is dropped)
#define PENDANT_CONT_STOP_TIMEOUT_US 3000000  // ran, braked, not still by then: may start again anyway

typedef enum { PENDANT_CONT_NONE, PENDANT_CONT_START, PENDANT_CONT_KEEP, PENDANT_CONT_STOP } pendant_cont_do_t;

typedef struct {
    enum { PENDANT_CONT_IDLE, PENDANT_CONT_RUNNING, PENDANT_CONT_STOPPING } state;
    int dir;                  // +1 / -1 while running
    uint8_t axis, step;       // the knobs it was started with
    bool seen;                // it was seen moving (feed above 0, or its axis moved)
    double start;             // its axis' machine position at the start
    int64_t since_us;         // the last state change
    int64_t started_us;       // the last start
    int64_t click_us;         // the last click that keeps it running
    int64_t keep_us;          // the last ^Z
} pendant_cont_t;

// Once per tick: what to send now. allowed: CON on the community firmware
// with a jog axis, a percentage and Fn not held;
// ready, report_us, r as for pendant_jog_next. Takes the waiting clicks from q.
pendant_cont_do_t pendant_cont_next(pendant_cont_t *c, pendant_queue_t *q, int64_t now, int64_t report_us,
                                    bool ready, bool allowed, const pendant_report_t *r);

// The start line, "$J -c X-1 F180": axis, its direction and pct of top
// (mm/min, the community firmware's F). 0 if it does not fit, the axis is not
// X, Y, Z or A, or top is not one of pendant_cont_top_ok's.
size_t pendant_cont_line(char *out, size_t cap, char axis, int dir, uint8_t pct, unsigned top);
