#pragma once
// Where a Z1 keeps its factory data in NVS. Read-only for this firmware: never
// write or erase it.

#define BOARD_NVS_FACTORY_NS "factory"
#define BOARD_NVS_MACHINE_SN "machine_sn"

// open-z1's own settings (camera, pendant).
#define BOARD_NVS_OPENZ1_NS "open-z1"
