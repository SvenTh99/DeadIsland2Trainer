// Ablauflogik, die von der Windows-Oberflaeche und den Tests gemeinsam genutzt wird.
#pragma once
#include "scanner.h"
#include "uobject.h"
#include "freezer.h"
#include "profile.h"
#include "ue.h"

static const u32 QF_MAX = 64;

struct QuickFindResult {
    u32 n;                                  // Anzahl gespeicherter Treffer
    u32 perEntry[PROFILE_MAX_ENTRIES];      // Treffer je Profileintrag
    u64 addr[QF_MAX];
    u32 val[QF_MAX];
    u8  entry[QF_MAX];
};

// Freeze-Eintraege aus den Kandidaten der Suche bauen (inkl. Objekt-Erkennung).
u32  core_build_freeze(const Scanner* s, const ModuleInfo* m, FreezeItem* out, u32 maxOut, u32* ownersFound);
// Wenn einige Kandidaten in erkannten Spielobjekten liegen, nur diese behalten (Leben liegt in UE
// immer in einem Objekt; der Rest ist meist Zufallsrauschen). Bei <= 3 Kandidaten bleibt alles.
u32  core_prefer_owned(FreezeItem* items, u32 n);
// Profil aus Freeze-Eintraegen mit erkanntem Objekt. false = nichts Verwertbares.
bool core_build_profile(const FreezeItem* items, u32 n, const ModuleInfo* m, VType t, Profile* out);
// Sucht im Spiel nach den im Profil beschriebenen Objekten (ein Durchlauf ueber den Speicher).
void core_quick_find(const Profile* p, const ModuleInfo* m, QuickFindResult* r);
// Groesste Trefferzahl eines Eintrags / Anzahl Eintraege mit mindestens einem Treffer.
u32  core_quick_max_per_entry(const Profile* p, const QuickFindResult* r);
u32  core_quick_entries_found(const Profile* p, const QuickFindResult* r);
u32  core_items_from_quick(const QuickFindResult* r, const Profile* p, const ModuleInfo* m, FreezeItem* out, u32 maxOut);

// Freeze-Eintraege aus den Treffern der Unreal-Analyse.
u32  core_items_from_ue(const UEHealth* h, u32 n, FreezeItem* out, u32 maxOut);
