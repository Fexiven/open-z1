#pragma once
// App versions as in CONFIG_APP_PROJECT_VER: up to four dot-separated numbers,
// e.g. "1.1.0" or a date "2026.12.07" (a second release that day "2026.12.07.1"),
// optionally followed by "-<anything>" (ignored). Pure, host-tested.

#include <stdbool.h>

// Compares the numeric parts of a and b: <0, 0 or >0. A version that does not
// start with a number sorts below every numbered one.
int ota_version_cmp(const char *a, const char *b);
