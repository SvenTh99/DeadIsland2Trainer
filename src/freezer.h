// Haelt die gefundenen Werte im Hintergrund auf dem Zielwert ("einfrieren").
#pragma once
#include "types.h"

static const u32 FREEZE_MAX = 32;

enum FreezeKind : u8 {
    FZ_VALUE    = 0,  // Wert auf target halten
    FZ_BITCLEAR = 1   // Bit(s) target (Maske, 1 Byte) geloescht halten, z. B. AActor::bCanBeDamaged
};

struct FreezeItem {
    u64 addr;
    u64 owner;        // 0 = keine Objektpruefung
    u64 vtable;       // erwartet: *(owner)
    u64 outerVtable;  // erwartet: *(owner->Outer), 0 = nicht pruefen
    u32 target;       // Zielwert (Bits) bzw. Bitmaske
    u8  type;
    u8  active;
    u8  kind;         // FreezeKind
    u8  pad;
    // Statistik (schreibt der Freeze-Thread, liest die Oberflaeche mit __atomic_load_n)
    u32 corrections;  // erfolgreiche Korrekturen
    u32 fails;        // fehlgeschlagene Schreibzugriffe
    u32 lastErr;      // Fehlercode des letzten fehlgeschlagenen Schreibzugriffs
    u32 lastDip;      // Wert vor der letzten Korrektur (Bits)
    u32 minSeen;      // kleinster Wert vor einer Korrektur (Bits), nur gueltig wenn corrections > 0
};

struct Freezer {
    FreezeItem items[FREEZE_MAX];
    u32 count;
    u32 intervalMs;
    volatile i32 enabled;
    volatile i32 busy;
    volatile i32 stale;    // Anzahl seit dem Einschalten deaktivierter Eintraege
    volatile i32 writes;   // Anzahl Korrekturen (Statistik)
    volatile i32 quit;
};

void freezer_init(Freezer* f, u32 intervalMs);
bool freezer_start(Freezer* f);                       // startet den Hintergrund-Thread
void freezer_enable(Freezer* f, const FreezeItem* items, u32 n);
u32  freezer_add(Freezer* f, const FreezeItem* items, u32 n); // weitere Eintraege anhaengen (Statistik bleibt)
void freezer_disable(Freezer* f);                     // wartet, bis der Thread nicht mehr schreibt
bool freezer_is_enabled(const Freezer* f);
u32  freezer_active(const Freezer* f);
void freezer_tick(Freezer* f);                        // ein Durchlauf (fuer Tests)
