/* Guest address-space layout (BROWSER_PORT_PLAN.md §4.2). */
#pragma once

#define GUEST_NULL_GUARD   0x00010000u  /* below this nothing is mapped */
#define GUEST_STACK_LO     0x00030000u  /* main-thread stack, 1 MB (PE SizeOfStackReserve) */
#define GUEST_STACK_HI     0x00130000u  /* same top as Windows/Wine, so stack pointers compare */
#define HLE_DATA_LO        0x00140000u  /* guest-visible data owned by the HLE layer */
#define HLE_DATA_HI        0x00380000u  /* (strings, COM objects and vtables, scratch structs) */
#define HLE_THUNK_BASE     0x00380000u  /* one 16-byte slot per HLE entry point; never executed */
#define HLE_THUNK_HI       0x00400000u
#define CALLBACK_RET_MAGIC 0x003FFFF0u  /* return address pushed for host-to-guest calls */
#define EXIT_RET_MAGIC     0x003FFFE0u  /* return address of the PE entry point */
#define IMAGE_LO           0x00400000u
#define IMAGE_HI           0x00A63000u
#define GUEST_HEAP_LO      0x01000000u  /* HeapAlloc / GlobalAlloc / VirtualAlloc */
#define GUEST_HEAP_HI      0x30000000u
#define TEB_ADDR           0x7FFDE000u
#define PEB_ADDR           0x7FFDF000u
