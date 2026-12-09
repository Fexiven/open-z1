#pragma once
// An XHC WHB04B-6 wireless pendant (its USB dongle, 10ce:eb93) on the Z1's
// USB socket, in USB host mode.
//  - The wheel jogs the axis of the axis knob (X, Y, Z, A; never B or C).
//    Step key (STP, the default): a click is one step of the step knob (0.001
//    to 1 mm, degrees on A) at the max rate. Continuous key (CON): the knob's
//    2 to 100 % set the speed, and a click is as many hundredths of a mm; on
//    the community firmware CON runs the axis smoothly while the wheel turns,
//    at 2 to 100 % of 600 mm/min ($J -c, braked when it stops;
//    src/pendant_fmt.h).
//    Only while no job runs and the machine stands still: Idle, or only the
//    spindle turning (from 10 s after it started). Clicks during a jog wait,
//    at most 5, and are dropped 1 s after the last one. X, Y and Z stop at
//    the upper soft limit (src/pendant_fmt.h).
//  - Start/Pause pauses a running job or move (feed hold) and resumes it.
//  - Stop halts the machine (as the web UI's Stop); Reset unlocks a machine
//    in Alarm ($X); Step and Continuous switch the mode; Fn + Feed+/Feed-
//    and Fn + Spindle+/Spindle- set the overrides in 10 % steps; Fn +
//    S-on/off starts the spindle (Idle, a tool set) or stops it (no job);
//    Fn + M-Home homes ($H, from Idle or Alarm, the spindle still);
//    the macro keys do nothing.
//  - The display shows the work position, and the feed override ("F:") in
//    its top line after Feed+/Feed-; while Fn is held, the rows X, Y, Z show
//    feed (mm/min), spindle (rpm) and feed override (%), and the wheel does
//    not jog. On OFF the pendant keeps its last picture.
//
// Off by default. While on, the USB socket is the dongle's host: no USB
// console (the web UI's log stays). A soft restart may keep the socket in host
// mode until the console starts again; download mode still works by holding
// BOOT while switching the machine on. If a PC is on the USB socket at boot,
// pendant mode is skipped for that boot: the way back to the console when
// the web UI cannot be reached.

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

typedef struct {
    bool enabled;     // the web UI's switch (kept in NVS)
    bool active;      // USB host mode runs (from switching on until the next restart)
    bool skipped;     // on, but this boot skipped it: a PC was on the USB socket
    bool connected;   // the dongle is plugged in
    char axis[4];     // "X".."C", "off", "?"
    char step[8];     // "0.001", "0.01", "0.1", "1", "60%", "100%", "lead", "?"
    char key[16];     // the button held now, "" for none
    int32_t wheel;    // wheel clicks since the dongle was plugged in (signed)
    uint32_t reports; // input reports since then
    uint16_t con_top; // CON's top speed, mm/min (300, 600, 1000; the community firmware's continuous jog)
} pendant_status_t;

// Call once at startup: starts USB host mode if the switch is on.
esp_err_t pendant_start(void);

void pendant_status(pendant_status_t *out);

// On: starts USB host mode now. Off: stops decoding now; the USB socket is
// back to a console after the next restart.
esp_err_t pendant_set_enabled(bool on);

// CON's top speed (300, 600 or 1000 mm/min), kept in NVS. ESP_ERR_INVALID_ARG
// for any other value.
esp_err_t pendant_set_con_top(unsigned mm_min);
bool pendant_cont_top_valid(unsigned mm_min);
