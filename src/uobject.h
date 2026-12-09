// Erkennung von Unreal-Engine-Objekten (UObject) im Spielspeicher.
// Damit wird gespeichert, IN WELCHEM Objekt das Leben liegt, sodass es beim
// naechsten Spielstart ohne neue Suche wiedergefunden werden kann.
#pragma once
#include "types.h"

struct ModuleInfo {
    u64  base, size;              // Hauptmodul DeadIsland-Win64-Shipping.exe
    u64  rdataBegin, rdataEnd;    // .rdata-Sektion (dort liegen die vtables)
    u32  timestamp, sizeOfImage;  // identifizieren die Spielversion
    bool hasRdata;
    u64  dataBegin, dataEnd;      // .data-Sektion (statische Globale wie FNamePool, GUObjectArray)
    bool hasData;
};

typedef bool (*PeReadFn)(void* ctx, u64 offset, void* buf, u64 size);
bool pe_parse(PeReadFn rd, void* ctx, u64 imageBase, u64 imageSize, ModuleInfo* out);

struct OwnerInfo {
    u64 owner;        // Adresse des UObject, das den Wert enthaelt
    u32 offset;       // Wertadresse - owner
    u64 vtable;       // vtable des Objekts (absolut)
    u64 outerVtable;  // vtable von owner->Outer (absolut), 0 = unbekannt
};

// hdr = die ersten 0x28 Bytes eines Objekts (UObjectBase-Layout UE4)
bool uobject_header_ok(const ModuleInfo& m, const u8* hdr);
bool find_owner(const ModuleInfo& m, u64 valueAddr, OwnerInfo* out);
