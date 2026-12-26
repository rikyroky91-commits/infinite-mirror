/*
 * Infinite Mirror - the PC as a Bluetooth keyboard and mouse, to control the iPhone or iPad that is being mirrored
 * (AirPlay itself has no way back). iOS shows a pointer when AssistiveTouch is on.
 *
 * It uses the "HID over GATT" profile from Windows' own Bluetooth (Windows 11, adapter with the peripheral role).
 * Reports to the GUI: "@@HID waiting" (visible to the phone), "@@HID connected", "@@HID off",
 * "@@HID unavailable <why>".
 *
 * This program is free software; you can redistribute it and/or modify it under the terms of the
 * GNU General Public License as published by the Free Software Foundation; either version 3 of the
 * License, or (at your option) any later version.
 */

#ifndef BLE_HID_H
#define BLE_HID_H

#ifdef __cplusplus
extern "C" {
#endif

#include <stdbool.h>

/* returns at once; everything happens on a thread of its own, reports included */
void ble_hid_start(void);
void ble_hid_stop(void);

#ifdef __cplusplus
}
#endif

#endif
