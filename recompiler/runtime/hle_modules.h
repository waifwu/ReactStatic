/* Fake module handles and GetProcAddress support (hle_core.c). */
#pragma once
#include <stdint.h>

uint32_t hle_module_handle(const char *name);     /* 0 if the DLL is not emulated */
const char *hle_module_name(uint32_t handle);     /* "DDRAW.DLL", or NULL */
uint32_t hle_proc_address(const char *dll, const char *name); /* thunk address, or 0 */
