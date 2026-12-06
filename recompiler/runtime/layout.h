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
/* The heap, four parts (allocators in hle_kernel32.c). Sized from measured peaks, not from
 * what Windows offers, because in the wasm build all of [0, GUEST_TOP) is one fixed block
 * the browser must find room for (PROGRESS-wasm.md, "Memory"). */
#define GUEST_HEAP_LO      0x01000000u  /* small blocks of HeapAlloc / GlobalAlloc, 32 MiB */
#define GUEST_REGION_LO    0x03000000u  /* 64 KB-granular regions: large blocks, HLE-internal memory, 304 MiB */
#define GUEST_REGION_HI    0x16000000u
#define GUEST_VA_LO        GUEST_REGION_HI /* VirtualAlloc, 16 MiB */
#define GUEST_ARENA_LO     0x17000000u  /* DirectSound buffers and file views, 48 MiB */
#define GUEST_HEAP_HI      0x1A000000u
#define GUEST_TOP          GUEST_HEAP_HI /* nothing guest-visible lies above this (wasm: the host's own data starts here) */
/* Main-thread TEB and PEB. Windows puts them just below 2 GB (0x7FFDE000); they sit in the
 * gap above the stack instead, so that the whole guest space ends at GUEST_TOP and a wasm
 * build with guest address = linear-memory offset does not need a 2 GB memory. The game
 * only reaches them through fs: (checked: native frames.log hashes are unchanged). */
#define TEB_ADDR           0x0013E000u
#define PEB_ADDR           0x0013F000u
