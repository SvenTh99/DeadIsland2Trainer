// Werte-Suche wie bei Cheat Engine: Speicherabbild -> Filter (gesunken/gestiegen/gleich).
#pragma once
#include "types.h"
#include "platform.h"

enum FilterKind : u8 { FK_DECREASED = 0, FK_INCREASED = 1, FK_UNCHANGED = 2 };

enum ScanResult : i32 {
    SR_OK         =  0,
    SR_NO_MEMORY  = -1,
    SR_NO_DISK    = -2,
    SR_TEMPFILE   = -3,
    SR_IO         = -4,
    SR_NO_REGIONS = -5,
    SR_STATE      = -6,   // falsche Reihenfolge (z. B. "unveraendert" als erster Schritt)
    SR_TOO_MANY   = -7
};

typedef void (*ProgressFn)(void* ctx, u32 percent);

struct RegionEntry { u64 base; u64 size; };

struct Scanner {
    VType type;
    // Schritt 1: Abbild des gesamten beschreibbaren Spielspeichers (temporaere Datei)
    plat::TempFile* snap;
    RegionEntry* regions;
    u64 regionCount, regionCap;
    u64 snapBytes;
    // Ab Schritt 2: Kandidatenliste, nach Adresse sortiert
    u64* addr;
    u32* val;    // letzter gelesener Wert (Bits)
    u32* maxv;   // groesster beobachteter Wert = volles Leben
    u64 count, cap;
    bool haveCandidates;
    // Beobachtung zwischen zwei Schritten (nur bei ueberschaubarer Kandidatenzahl):
    // kleinster/groesster Wert seit dem letzten Schritt. Damit vergleichen F2/F3 nicht mit einem
    // veralteten Wert, wenn das Leben zwischendurch weiter nachgewachsen ist.
    u32* lo;
    u32* hi;
    u64 trackCap;
    bool trackOn;
    // Puffer
    u8* bufA;
    u8* bufB;
    u8* pageOk;
};

void scanner_init(Scanner* s);
void scanner_reset(Scanner* s);
void scanner_free(Scanner* s);
i32  scanner_snapshot(Scanner* s, ProgressFn pf, void* pctx);
// Abbild nur der angegebenen (sortierten) Bereiche, z. B. aller Unreal-Objekte - viel kleiner und schneller.
i32  scanner_snapshot_ranges(Scanner* s, const u64* starts, const u64* ends, u64 n, ProgressFn pf, void* pctx);
// F2 (FK_DECREASED): Wert jetzt kleiner als der hoechste Wert seit dem letzten Schritt.
// F3 (FK_INCREASED): Wert jetzt groesser als der kleinste Wert seit dem letzten Schritt.
// F4 (FK_UNCHANGED): Werte neu einlesen, dann ~0,6 s stillstehend UND auf dem bisherigen Hoechststand
//                    ("voll") - unabhaengig davon, wie der Wert beim letzten Schritt war.
i32  scanner_filter(Scanner* s, FilterKind k, ProgressFn pf, void* pctx);
// Ein Beobachtungsdurchlauf (regelmaessig zwischen den Schritten aufrufen). false = nicht aktiv.
bool scanner_track(Scanner* s);
i32  scanner_set_candidates(Scanner* s, const u64* addrs, const u32* vals, u64 n);
// Zaehlt (und behaelt bei apply=true) nur Kandidaten, die in einem der sortierten, nicht
// ueberlappenden Bereiche [starts[i], ends[i]) liegen. Liegt keiner darin, bleibt alles unveraendert.
u64  scanner_keep_in_ranges(Scanner* s, const u64* starts, const u64* ends, u64 n, bool apply);
static inline bool scanner_active(const Scanner* s) { return s->snap != nullptr || s->haveCandidates; }
