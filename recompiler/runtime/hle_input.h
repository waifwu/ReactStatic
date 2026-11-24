/* Controllers and input mapping (hle_input.c): DirectInput joysticks for the game, the host's
 * mapping of physical pads and keys onto them, and the scripted virtual controllers. */
#pragma once
#include <stdint.h>
#include "hle.h"

/* IDirectInput8::EnumDevices: offers the virtual joysticks (MBR_PADS) to the game's callback. */
uint32_t hle_input_EnumDevices(HleCtx *c);
/* The joystick a CreateDevice GUID names, or -1. */
int hle_input_joy_of_guid(uint32_t guid);
/* IDirectInputDevice8::GetDeviceState and SetProperty for virtual joystick `slot`. */
void hle_input_joy_state(int slot, uint32_t out, uint32_t n);
void hle_input_joy_property(int slot, uint32_t prop, uint32_t header);

/* Once per frame, at the frame boundary (hle_frame.c): read the host's pads, apply the
 * mapping, merge the scripted controllers, and latch what GetDeviceState returns until the
 * next call. Also takes configuration changes from the page (browser). */
void hle_input_frame(unsigned frame);

/* Keyboard remap: host keys (DIK-indexed) as the game should see them. Identity without a
 * keyboard configuration. */
const uint8_t *hle_keymap_apply(const uint8_t *host);

/* Script names: "PAD1.A", "PAD2.START", "PAD1.B9", ... -> code >= 0x100 in the script's key
 * space (hle_frame.c), or -1. Axis names "PAD1.LX" (LX LY RX RY) -> index for the axis table. */
#define HLE_PAD_CODE_BASE 0x100
#define HLE_PAD_CODES 0x100      /* 4 pads x 64 controls */
int hle_input_pad_code(const char *name);
int hle_input_pad_axis(const char *name);

/* hle_frame.c: the scripted controllers' state (indexed by code - HLE_PAD_CODE_BASE, and by
 * axis index), and whether the script drives any. */
const uint8_t *hle_script_pads(void);
const float *hle_script_axes(void);
int hle_script_uses_pads(void);
