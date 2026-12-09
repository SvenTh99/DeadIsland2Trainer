// Dead Island 2 Trainer - Grundtypen (freestanding, ohne CRT-Header)
#pragma once

typedef unsigned char      u8;
typedef unsigned short     u16;
typedef unsigned int       u32;
typedef unsigned long long u64;
typedef signed char        i8;
typedef signed short       i16;
typedef signed int         i32;
typedef signed long long   i64;
typedef decltype(sizeof(0)) usize;

static_assert(sizeof(void*) == 8, "64-Bit-Build erforderlich");
static_assert(sizeof(u64) == 8 && sizeof(u32) == 4 && sizeof(u16) == 2, "Typgroessen");

static inline void mem_copy(void* d, const void* s, u64 n) { __builtin_memcpy(d, s, (usize)n); }
static inline void mem_zero(void* d, u64 n) { __builtin_memset(d, 0, (usize)n); }
static inline bool mem_equal(const void* a, const void* b, u64 n) {
    const u8* x = (const u8*)a;
    const u8* y = (const u8*)b;
    for (u64 i = 0; i < n; i++)
        if (x[i] != y[i]) return false;
    return true;
}
static inline u64 min_u64(u64 a, u64 b) { return a < b ? a : b; }
static inline u64 max_u64(u64 a, u64 b) { return a > b ? a : b; }

static inline u16 rd16(const u8* p) { u16 v; __builtin_memcpy(&v, p, 2); return v; }
static inline u32 rd32(const u8* p) { u32 v; __builtin_memcpy(&v, p, 4); return v; }
static inline u64 rd64(const u8* p) { u64 v; __builtin_memcpy(&v, p, 8); return v; }

static inline u32   f32_bits(float f) { u32 u; __builtin_memcpy(&u, &f, 4); return u; }
static inline float bits_f32(u32 u)   { float f; __builtin_memcpy(&f, &u, 4); return f; }
static inline bool  f32_finite(u32 b) { return ((b >> 23) & 0xFFu) != 0xFFu; }

// Datentyp des gesuchten Werts. Unreal-Spiele speichern Leben praktisch immer als float.
enum VType : u8 { VT_F32 = 0, VT_I32 = 1 };

// Plausibler Wert VOR einer Aenderung (Leben > 0).
static inline bool value_plausible_old(VType t, u32 b) {
    if (t == VT_F32) {
        if (!f32_finite(b)) return false;
        float f = bits_f32(b);
        return f >= 1.0f && f <= 1000000.0f;
    }
    i32 v = (i32)b;
    return v >= 1 && v <= 1000000;
}
// Plausibler aktueller Wert (0 = tot ist erlaubt).
static inline bool value_plausible(VType t, u32 b) {
    if (t == VT_F32) {
        if (!f32_finite(b)) return false;
        float f = bits_f32(b);
        return f >= 0.0f && f <= 1000000.0f;
    }
    i32 v = (i32)b;
    return v >= 0 && v <= 1000000;
}
static inline bool value_greater(VType t, u32 a, u32 b) {
    if (t == VT_F32) return bits_f32(a) > bits_f32(b);
    return (i32)a > (i32)b;
}
static inline u32 value_max(VType t, u32 a, u32 b) { return value_greater(t, b, a) ? b : a; }
