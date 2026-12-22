/* setjmp/longjmp for a build without a C runtime (x86, MSVC).
 * Saves the callee-saved registers, the stack pointer as it is after
 * emu_setjmp returns, and the return address. */
#include "cpu.h"

__declspec(naked) int __cdecl emu_setjmp(emu_jmp_buf b)
{
    __asm {
        mov edx, [esp + 4]
        mov [edx], ebx
        mov [edx + 4], esi
        mov [edx + 8], edi
        mov [edx + 12], ebp
        lea eax, [esp + 4]
        mov [edx + 16], eax
        mov eax, [esp]
        mov [edx + 20], eax
        xor eax, eax
        ret
    }
}

__declspec(naked) void __cdecl emu_longjmp(emu_jmp_buf b, int v)
{
    __asm {
        mov edx, [esp + 4]
        mov eax, [esp + 8]
        test eax, eax
        jnz nonzero
        inc eax
    nonzero:
        mov ebx, [edx]
        mov esi, [edx + 4]
        mov edi, [edx + 8]
        mov ebp, [edx + 12]
        mov esp, [edx + 16]
        jmp dword ptr [edx + 20]
    }
}
