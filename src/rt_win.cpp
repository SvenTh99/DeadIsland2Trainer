// Minimale Laufzeitumgebung fuer den Build ohne C-Runtime (clang + lld-link, kein Visual Studio noetig).
#include "types.h"
#include "win32.h"

extern "C" {

int _fltused = 0;   // MSVC-ABI: Marker fuer Gleitkomma-Nutzung

void* memset(void* d, int c, usize n) {
    void* r = d;
    __asm__ volatile("rep stosb" : "+D"(d), "+c"(n) : "a"(c) : "memory");
    return r;
}

void* memcpy(void* d, const void* s, usize n) {
    void* r = d;
    __asm__ volatile("rep movsb" : "+D"(d), "+S"(s), "+c"(n) : : "memory");
    return r;
}

void* memmove(void* d, const void* s, usize n) {
    u8* dd = (u8*)d;
    const u8* ss = (const u8*)s;
    if (dd == ss || n == 0) return d;
    if (dd < ss || dd >= ss + n) {
        __asm__ volatile("rep movsb" : "+D"(dd), "+S"(ss), "+c"(n) : : "memory");
    } else {
        dd += n - 1;
        ss += n - 1;
        __asm__ volatile("std\n\trep movsb\n\tcld" : "+D"(dd), "+S"(ss), "+c"(n) : : "memory");
    }
    return d;
}

int memcmp(const void* a, const void* b, usize n) {
    const u8* x = (const u8*)a;
    const u8* y = (const u8*)b;
    for (usize i = 0; i < n; i++)
        if (x[i] != y[i]) return x[i] < y[i] ? -1 : 1;
    return 0;
}

int _purecall() { ExitProcess(3); }

}  // extern "C"

// Stack-Probe fuer grosse Stackframes (wie ___chkstk_ms aus compiler-rt):
// RAX = Groesse; tastet jede 4-KB-Seite an, veraendert RSP nicht.
__asm__(
    ".text\n"
    ".globl __chkstk\n"
    "__chkstk:\n"
    "    pushq %rcx\n"
    "    pushq %rax\n"
    "    cmpq  $0x1000, %rax\n"
    "    leaq  24(%rsp), %rcx\n"
    "    jb    2f\n"
    "1:\n"
    "    subq  $0x1000, %rcx\n"
    "    testq %rcx, (%rcx)\n"
    "    subq  $0x1000, %rax\n"
    "    cmpq  $0x1000, %rax\n"
    "    ja    1b\n"
    "2:\n"
    "    subq  %rax, %rcx\n"
    "    testq %rcx, (%rcx)\n"
    "    popq  %rax\n"
    "    popq  %rcx\n"
    "    retq\n");

extern "C" void trainer_main();

// Einstiegspunkt (statt mainCRTStartup)
extern "C" void trainer_entry() {
    trainer_main();
    ExitProcess(0);
}
