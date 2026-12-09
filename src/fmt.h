// Mini-Formatierer fuer Diagnosezeilen (ASCII, ohne C-Runtime).
#pragma once
#include "types.h"

struct Fmt { char b[320]; u32 n; };

static inline void f_init(Fmt& f) { f.n = 0; f.b[0] = 0; }
static inline void f_c(Fmt& f, char c) {
    if (f.n + 1 < sizeof(f.b)) { f.b[f.n++] = c; f.b[f.n] = 0; }
}
static inline void f_s(Fmt& f, const char* s) { while (s && *s) f_c(f, *s++); }
static inline void f_u(Fmt& f, u64 v) {
    char t[24];
    int k = 0;
    do { t[k++] = (char)('0' + v % 10); v /= 10; } while (v);
    while (k) f_c(f, t[--k]);
}
static inline void f_i(Fmt& f, i64 v) {
    if (v < 0) { f_c(f, '-'); v = -v; }
    f_u(f, (u64)v);
}
static inline void f_x(Fmt& f, u64 v) {
    f_s(f, "0x");
    char t[17];
    int k = 0;
    do { t[k++] = "0123456789ABCDEF"[v & 15]; v >>= 4; } while (v);
    while (k) f_c(f, t[--k]);
}
static inline void f_f(Fmt& f, float v) {   // eine Nachkommastelle
    if (v != v) { f_s(f, "NaN"); return; }
    if (v < 0) { f_c(f, '-'); v = -v; }
    if (v > 1e15f) { f_s(f, "inf"); return; }
    const u64 x = (u64)((double)v * 10.0 + 0.5);
    f_u(f, x / 10);
    f_c(f, '.');
    f_c(f, (char)('0' + x % 10));
}
