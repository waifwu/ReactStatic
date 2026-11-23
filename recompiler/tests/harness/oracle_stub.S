/* Oracle stub (i686 COFF, GNU as): run one test snippet natively.
 * g_in/g_out hold eax ecx edx ebx esp ebp esi edi. g_in.esp is esp *before* the
 * call, so the snippet sees esp = g_in.esp - 4 with its return address at [esp]. */
.intel_syntax noprefix
.data
.globl _g_in, _g_out, _g_code, _g_host_esp
.balign 4
_g_in:       .fill 8, 4, 0
_g_out:      .fill 8, 4, 0
_g_code:     .long 0
_g_host_esp: .long 0
.text
.globl _run_snippet, _snippet_recover
_run_snippet:
    pushad
    mov [_g_host_esp], esp
    mov esp, [_g_in+16]
    mov eax, [_g_in+0]
    mov ecx, [_g_in+4]
    mov edx, [_g_in+8]
    mov ebx, [_g_in+12]
    mov ebp, [_g_in+20]
    mov esi, [_g_in+24]
    mov edi, [_g_in+28]
    call dword ptr [_g_code]
    mov [_g_out+0], eax
    mov [_g_out+4], ecx
    mov [_g_out+8], edx
    mov [_g_out+12], ebx
    mov [_g_out+16], esp
    mov [_g_out+20], ebp
    mov [_g_out+24], esi
    mov [_g_out+28], edi
    mov esp, [_g_host_esp]
    fninit
    cld
    popad
    xor eax, eax
    ret
/* the vectored exception handler resumes here with esp = g_host_esp */
_snippet_recover:
    fninit
    cld
    popad
    mov eax, 1
    ret
