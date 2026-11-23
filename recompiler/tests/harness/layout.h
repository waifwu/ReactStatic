/* Guest address layout shared by the oracle (Windows/x86, Wine) and the lifted test
 * driver (native). Test snippets are linked at T_TEXT_BASE; every snippet reads and
 * writes only the data block at T_DATA_BASE and its own stack below T_STACK_INIT.
 * Must match tests/lib/layout.py. Addresses stay below 0x1000000 because the lifter
 * names labels and functions with six hex digits. */
#pragma once
#define T_TEXT_BASE  0x00D00000u
#define T_TEXT_MAX   0x00200000u   /* bytes */
#define T_DATA_BASE  0x00F00000u
#define T_DATA_SIZE  0x00010000u
#define T_STACK_LO   0x00F80000u
#define T_STACK_HI   0x00FC0000u
#define T_STACK_INIT (T_STACK_HI - 0x1000u)  /* esp at snippet entry ([esp] = return address) */
#define T_SENTINEL   0x00EFFFF0u             /* return address pushed by the lifted driver */

/* case file (little endian u32 words):
 *   'MBRT' version text_base text_size text[text_size, padded to 4] n_snippets
 *   per snippet: entry n_inputs mem_size, then per input: regs[8] mem[mem_size]
 * result file:
 *   'MBRR' version n_snippets
 *   per snippet: entry n_inputs mem_size, then per input: status regs[8] mem[mem_size]
 * status: 0 returned normally, 1 trapped (exception / lifter trap), 2 returned to a
 * wrong address */
#define T_MAGIC_CASES  0x5452424Du
#define T_MAGIC_RESULT 0x5252424Du
#define T_VERSION 1u
