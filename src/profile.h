// Gespeichertes Profil: beschreibt, in welchem Objekttyp und an welchem Offset
// das Leben liegt. Gilt nur fuer genau die Spielversion, mit der es erstellt wurde.
#pragma once
#include "types.h"
#include "uobject.h"

static const u32 PROFILE_MAGIC       = 0x54324944u;   // "DI2T"
static const u32 PROFILE_VERSION     = 1;
static const u32 PROFILE_MAX_ENTRIES = 8;

struct ProfileEntry {
    u64 vtableRva;        // vtable des Objekts relativ zur Modulbasis
    u64 outerVtableRva;   // vtable des Outer-Objekts (z. B. Spielfigur), 0 = keine Pruefung
    u32 offset;           // Offset des Werts im Objekt
    u32 reserved;
};

struct Profile {
    u32 magic;
    u32 version;
    u32 exeTimestamp;
    u32 exeSizeOfImage;
    u8  type;
    u8  count;
    u8  pad[6];
    ProfileEntry entries[PROFILE_MAX_ENTRIES];
};
static_assert(sizeof(ProfileEntry) == 24, "ProfileEntry-Layout");
static_assert(sizeof(Profile) == 24 + 24 * PROFILE_MAX_ENTRIES, "Profile-Layout");

static inline bool profile_valid(const Profile& p) {
    return p.magic == PROFILE_MAGIC && p.version == PROFILE_VERSION &&
           p.count >= 1 && p.count <= PROFILE_MAX_ENTRIES && p.type <= VT_I32;
}
static inline bool profile_matches(const Profile& p, const ModuleInfo& m) {
    return profile_valid(p) && p.exeTimestamp == m.timestamp && p.exeSizeOfImage == m.sizeOfImage;
}
