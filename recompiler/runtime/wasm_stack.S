/* mbr_set_sp(sp): set the C shadow stack pointer (the wasm global __stack_pointer).
 * The JSPI fiber backend (hle_thread.c) gives every guest thread its own shadow stack and
 * swaps the pointer at each switch. Emscripten has such a function too, but its name
 * changed between versions; this one is ours. */
	.globaltype	__stack_pointer, i32
	.globl	mbr_set_sp
	.type	mbr_set_sp,@function
mbr_set_sp:
	.functype	mbr_set_sp (i32) -> ()
	local.get	0
	global.set	__stack_pointer
	end_function
