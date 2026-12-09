// Unreal-Engine-Analyse von aussen (wie UE4SS/Dumper, aber ohne DLL-Injektion):
// findet FNamePool (Namen) und GUObjectArray (alle Objekte) im .data-Bereich des Spiels,
// kalibriert die Strukturen selbst und sucht das Leben der Spielfigur PER NAME.
// Dadurch unabhaengig von Adressen und Spiel-Updates.
#pragma once
#include "types.h"
#include "uobject.h"

typedef void (*DiagFn)(void* ctx, const char* line);

struct UEObject {
    u64 ptr;
    u64 cls;
    u64 outer;
    u32 name;    // FName ComparisonIndex
    u32 flags;   // EObjectFlags
};

struct UEHealth {
    u64  addr;          // Adresse des Werts
    u64  owner;         // UObject, das den Wert enthaelt
    u64  vtable;        // *(owner) zur Gueltigkeitspruefung
    u64  outerVtable;   // *(owner->Outer), 0 = keine Pruefung
    u32  value;         // aktueller Wert (Bits)
    u32  target;        // Zielwert (Maximum, falls gefunden)
    u8   type;          // VType
    char desc[112];     // z. B. "DIHealthComponent.Health"
};

struct UEPlayer {       // fuer die Ueberwachung: aendert sich die Spielfigur?
    u64 controller;
    u64 controllerVtable;
    u64 pawn;
    u64 playerState;
    u32 offPawn;        // Offset AcknowledgedPawn/Pawn im PlayerController
    u32 offPlayerState;
    bool pawnIsCharacter;  // Spielfigur ist ein ACharacter (Menue-/Kamera-Pawns sind es meist nicht)
};

// Zustand der Analyse (fuer die Oberflaeche: warten oder aufgeben?)
enum UEStatus : u8 {
    UES_SEARCHING = 0,  // Namen-Tabelle/Objektliste noch nicht gefunden (Spiel startet gerade?)
    UES_WAITING   = 1,  // gefunden, aber die Klassen sind noch nicht aufgebaut (Spiel startet noch)
    UES_FAILED    = 2,  // Klassen vorhanden, Aufbau aber nicht erkannt (Details in der Logdatei)
    UES_READY     = 3
};

struct UEContext;

UEContext* ue_create(const ModuleInfo& m, DiagFn diag, void* diagCtx);
void ue_destroy(UEContext* c);
bool ue_init(UEContext* c);                      // Strukturen suchen + kalibrieren (wiederholbar)
bool ue_ready(const UEContext* c);
UEStatus ue_status(const UEContext* c);
u32  ue_load_objects(UEContext* c);              // Objekttabelle neu einlesen
u32  ue_object_count(const UEContext* c);
// Leben der (lokalen) Spielfigur suchen. Fuellt player (falls != nullptr) auch dann, wenn kein
// Leben gefunden wurde (controller != 0: PlayerController da, pawn != 0: Spielfigur im Spiel).
u32  ue_find_player_health(UEContext* c, UEHealth* out, u32 maxOut, UEPlayer* player);
// true, wenn sich Spielfigur/PlayerState gegenueber 'player' geaendert haben (wenige Lesezugriffe).
bool ue_player_changed(UEContext* c, const UEPlayer* player);
// ---- v2.2
struct UECopy {          // weitere Stelle mit demselben Wert (z. B. versteckte Kopie des Lebens)
    u64  addr;
    u64  owner;
    u64  vtable;
    u64  outerVtable;
    u8   type;           // VT_F32 / VT_I32
    char desc[96];
};
// BoolProperty (auch geerbt, z. B. AActor::bCanBeDamaged): Adresse des Bytes + Bitmaske.
bool ue_find_bool(UEContext* c, u64 obj, const char* name, u64* byteAddr, u8* mask);
// Sucht in den Objekten 4-Byte-Werte gleich v (Float, bei ganzzahligem v auch Int32). Gibt maxOut
// zurueck, wenn es mehr Treffer gibt (dann mehrdeutig).
u32  ue_find_copies(UEContext* c, const u64* objs, u32 nObjs, u32 vBits, const u64* exclude, u32 nEx, UECopy* out, u32 maxOut);
// Wie ue_find_copies, aber Float-Werte zwischen a und b (z. B. Leben vor und nach einem Spiel-Tick,
// wenn das Spiel den Wert waehrend der Suche weiter veraendert, etwa durch Regeneration).
u32  ue_find_copies_range(UEContext* c, const u64* objs, u32 nObjs, u32 aBits, u32 bBits, const u64* exclude, u32 nEx,
                          UECopy* out, u32 maxOut);
// Diagnose ins Log: Zahlen- und Bool-Eigenschaften eines Objekts mit Werten.
void ue_dump_object(UEContext* c, u64 obj);
// Diagnose ins Log: Aenderungen in den Objekten protokollieren (Treffer = sinkende Werte).
void ue_journal_start(UEContext* c, const u64* objs, u32 n);
void ue_journal_step(UEContext* c);
void ue_journal_stop(UEContext* c);
// Sortierte Adressbereiche aller Objekte [start, end).
u64  ue_object_ranges(UEContext* c, const u64** starts, const u64** ends);
bool ue_name(UEContext* c, u32 index, char* out, u32 cap);
