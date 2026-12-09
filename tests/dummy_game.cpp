// Simuliertes "Spiel" fuer die automatischen Tests - bildet die fuer den Trainer relevanten
// Strukturen eines Unreal-Engine-4.25-Spiels nach:
//  - FNamePool (Namen-Tabelle) und GUObjectArray (Objektliste) als statische Globale im .data-Bereich
//  - UClass-Objekte mit SuperStruct/ChildProperties/PropertiesSize, FField-Eigenschaften (FloatProperty ...)
//  - PlayerController -> AcknowledgedPawn (BP_Jacob_C) -> DIHealthComponent.Health (float)
//  - PlayerState -> DIAttributeSet.Health (GAS: FGameplayAttributeData)
//  - zweiter Koop-Spieler (NetConnection statt LocalPlayer), 40 Zombies mit derselben Komponentenklasse
//  - HUD-Widget mit Kopie des Lebens, 128 MB staendig wechselnde Daten, passive Regeneration wie in DI2
// Steuerung ueber stdin: info, damage <x>, heal, get, getgas, respawn, despawn, spawn, levelup,
//                        regen on|off, freebig, shoot, reload, ammo, quit
//   v2.2: hidden on|off  - das "echte" Leben liegt unbenannt bei Komponente+0x1C0, die Eigenschaft
//                          Health ist nur eine Kopie, die das Spiel jeden Tick neu setzt
//         godrespect on|off - Schaden wird ignoriert, wenn AActor::bCanBeDamaged geloescht ist
//         getreal, getbit  - echtes Leben bzw. Bitfeld-Byte mit bCanBeDamaged ausgeben
// Mit --staged startet das "Spiel" wie das echte DI2 schrittweise (der Trainer haengt sich frueh an):
//   Start: nur Klassen ohne Eigenschaften, Namen-Tabelle mit 2 Bloecken
//   boot:  Eigenschaften entstehen (ihre Namen landen in NEUEN Namen-Bloecken), Hauptmenue mit
//          PlayerController ohne Spielfigur
//   play:  Spielstand geladen - Spielwelt, Spielfigur, Zombies (wieder neue Namen-Bloecke)
#include <math.h>
#include <pthread.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#include <atomic>

// ---------------------------------------------------------------- Grundstrukturen (UE 4.25-Layout)

struct FName { uint32_t index; uint32_t number; };

struct Obj {                       // UObjectBase
    const uint64_t* vt;
    uint32_t flags;
    int32_t index;
    Obj* cls;
    FName name;
    Obj* outer;
};
static_assert(sizeof(Obj) == 0x28, "UObjectBase");

struct FFieldClass { FName name; uint64_t id; uint64_t castFlags; uint32_t classFlags; uint32_t pad; FFieldClass* super; void* defaultObj; };

struct FField {                    // FProperty
    const uint64_t* vt;
    FFieldClass* cls;
    void* owner;
    uint64_t ownerIsUObject;
    FField* next;
    FName name;
    uint32_t flags;
    uint32_t pad;
    int32_t arrayDim;
    int32_t elementSize;
    uint64_t propertyFlags;
    uint16_t repIndex;
    uint8_t repCond;
    uint8_t pad2;
    int32_t offset;
    FName repNotify;
    FField* linkNext;
    FField* nextRef;
    FField* destructorNext;
    FField* postConstructNext;
    Obj* structPtr;                // FStructProperty::Struct / FObjectProperty::PropertyClass
};
static_assert(offsetof(FField, next) == 0x20 && offsetof(FField, name) == 0x28, "FField");
static_assert(offsetof(FField, offset) == 0x4C && offsetof(FField, structPtr) == 0x78 && sizeof(FField) == 0x80, "FProperty");

struct NamePool { uint64_t lock; uint32_t currentBlock; uint32_t cursor; uint8_t* blocks[8192]; };
struct UObjectItem { Obj* object; int32_t flags; int32_t clusterRoot; int32_t serial; int32_t pad; };
static_assert(sizeof(UObjectItem) == 24, "FUObjectItem");
struct ChunkedArray { UObjectItem** objects; UObjectItem* pre; int32_t maxElements; int32_t numElements; int32_t maxChunks; int32_t numChunks; };
struct UObjectArray { int32_t firstGC, lastNonGC, maxNotGC; uint8_t open; uint8_t pad[3]; ChunkedArray objs; };

__attribute__((section(".data"), used)) NamePool g_namePool;
__attribute__((section(".data"), used)) UObjectArray g_objArray;
__attribute__((section(".data"), used)) UObjectItem* g_chunkTable[33];
__attribute__((section(".data"), used)) FFieldClass FC_Float, FC_Int, FC_Struct, FC_Object, FC_Bool;

static const uint64_t VT_UCLASS[4]     = {0xC1A55, 1, 2, 3};
static const uint64_t VT_HEALTHCOMP[4] = {0x4EA17, 1, 2, 3};
static const uint64_t VT_PLAYER[4]     = {0x91A7E, 1, 2, 3};
static const uint64_t VT_ZOMBIE[4]     = {0x20B1E, 1, 2, 3};
static const uint64_t VT_LEVEL[4]      = {0x1E7E1, 1, 2, 3};
static const uint64_t VT_WIDGET[4]     = {0x31D6E, 1, 2, 3};
static const uint64_t VT_DEAD[4]       = {0xDEAD0, 1, 2, 3};
static const uint64_t VT_PC[4]         = {0x9C001, 1, 2, 3};
static const uint64_t VT_PS[4]         = {0x95001, 1, 2, 3};
static const uint64_t VT_ATTR[4]       = {0xA77E5, 1, 2, 3};
static const uint64_t VT_PLAYEROBJ[4]  = {0x9A7E2, 1, 2, 3};
static const uint64_t VT_FFIELD[4]     = {0xFF1E1, 1, 2, 3};
static const uint64_t VT_GAD[4]        = {0x6AD00, 1, 2, 3};

static const size_t COMP_SIZE = 0x200, ACTOR_SIZE = 0x980, WIDGET_SIZE = 0x300, PC_SIZE = 0x620, PS_SIZE = 0x400, ATTR_SIZE = 0x80;
static const size_t HEALTH_OFF = 0x1A4, MAXH_OFF = 0x1A8, AMMO_OFF = 0x1B8, UI_OFF = 0x90;
static const size_t REAL_OFF = 0x1C0;              // unbenanntes (nicht reflektiertes) echtes Leben
static const size_t ACTOR_FLAGS = 0x5C;            // Bitfeld-Byte in AActor, Bit 7 = bCanBeDamaged
static const uint8_t CANBEDAMAGED = 0x80;
static const size_t REVIVE_OFF = 0x8F0;            // BP_Jacob_C.HealthFractionOnRevive (Fehlgriff in v2.1)
static const size_t GAS_HEALTH = 0x30, GAS_MAXH = 0x40;    // FGameplayAttributeData {vtable, BaseValue, CurrentValue}
static const size_t PC_PLAYERSTATE = 0x228, PC_PAWN = 0x250, PC_PLAYER = 0x298, PC_ACKPAWN = 0x2A0;
static const int NZ = 40;
static const size_t NOISE_CHUNKS = 8, NOISE_BYTES = 16u << 20, NOISE_COUNT = NOISE_BYTES / 4;
static const uint32_t RF_CDO = 0x10;

static uint32_t rng = 12345;
static uint32_t rnd() { rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5; return rng; }
static float frand(float a, float b) { return a + (b - a) * (float)(rnd() / 4294967296.0); }
static uint64_t now_ms() { timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return (uint64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000; }

// ---------------------------------------------------------------- Namen + Objektliste

static uint32_t add_name(const char* s) {
    const size_t len = strlen(s);
    uint32_t size = (uint32_t)(2 + len);
    size = (size + 1) & ~1u;
    if (!g_namePool.blocks[0]) g_namePool.blocks[0] = (uint8_t*)calloc(1, 0x20000);
    if (g_namePool.cursor + size > 0x20000) {
        g_namePool.currentBlock++;
        g_namePool.blocks[g_namePool.currentBlock] = (uint8_t*)calloc(1, 0x20000);
        g_namePool.cursor = 0;
    }
    uint8_t* e = g_namePool.blocks[g_namePool.currentBlock] + g_namePool.cursor;
    const uint16_t hdr = (uint16_t)((len << 6) | (((len * 7) % 32) << 1));   // bIsWide=0, Probe-Hash, Len
    memcpy(e, &hdr, 2);
    memcpy(e + 2, s, len);
    const uint32_t id = (g_namePool.currentBlock << 16) | (g_namePool.cursor >> 1);
    g_namePool.cursor += size;
    return id;
}

static void register_obj(Obj* o) {
    const int32_t idx = g_objArray.objs.numElements++;
    const int32_t ch = idx / 65536;
    if (!g_chunkTable[ch]) {
        g_chunkTable[ch] = (UObjectItem*)calloc(65536, sizeof(UObjectItem));
        g_objArray.objs.numChunks = ch + 1;
    }
    g_chunkTable[ch][idx % 65536].object = o;
    o->index = idx;
}
static void unregister_obj(Obj* o) { g_chunkTable[o->index / 65536][o->index % 65536].object = nullptr; }

static Obj* g_classClass;

static Obj* alloc_obj(size_t size, const uint64_t* vt, Obj* cls, Obj* outer, const char* name, uint32_t flags = 0) {
    Obj* o = (Obj*)malloc(size);
    float* body = (float*)o;
    for (size_t i = 0; i < size / 4; i++) body[i] = frand(0, 500);
    o->vt = vt; o->flags = flags; o->cls = cls; o->name = { add_name(name), 0 }; o->outer = outer;
    register_obj(o);
    return o;
}
static void set_ptr(Obj* o, size_t off, const void* p) { *(const void**)((char*)o + off) = p; }
static float& F(Obj* o, size_t off) { return *(float*)((char*)o + off); }
static int32_t& I(Obj* o, size_t off) { return *(int32_t*)((char*)o + off); }

static Obj* make_class(const char* name, Obj* super, int32_t size, Obj* meta = nullptr) {
    Obj* c = (Obj*)calloc(1, 0x400);                 // gross genug fuer UClass und BlueprintGeneratedClass
    c->vt = VT_UCLASS; c->flags = 0x1; c->cls = meta ? meta : g_classClass; c->name = { add_name(name), 0 };
    set_ptr(c, 0x40, super);                          // SuperStruct
    *(int32_t*)((char*)c + 0x58) = size;              // PropertiesSize
    *(int32_t*)((char*)c + 0x5C) = 8;                 // MinAlignment
    register_obj(c);
    return c;
}
struct PendingProp { Obj* strct; FFieldClass* type; const char* name; int32_t off; Obj* structPtr; uint8_t mask; };
static PendingProp g_pending[256];
static int g_pendingCount = 0;
static bool g_defer = false;

static FField* add_prop(Obj* strct, FFieldClass* type, const char* name, int32_t off, Obj* structPtr = nullptr) {
    if (g_defer) { g_pending[g_pendingCount++] = { strct, type, name, off, structPtr, 0 }; return nullptr; }
    FField* f = (FField*)calloc(1, sizeof(FField));
    f->vt = VT_FFIELD; f->cls = type; f->owner = strct; f->ownerIsUObject = 1;
    f->name = { add_name(name), 0 }; f->arrayDim = 1; f->elementSize = 4; f->offset = off; f->structPtr = structPtr;
    FField** link = (FField**)((char*)strct + 0x50);  // ChildProperties
    while (*link) link = &(*link)->next;
    *link = f;
    return f;
}

static void add_bool_bit(Obj* strct, const char* name, int32_t off, uint8_t mask) {
    if (g_defer) { g_pending[g_pendingCount++] = { strct, &FC_Bool, name, off, nullptr, mask }; return; }
    FField* f = add_prop(strct, &FC_Bool, name, off);
    if (!f) return;
    uint8_t* sub = (uint8_t*)&f->structPtr;   // FBoolProperty: FieldSize, ByteOffset, ByteMask, FieldMask
    sub[0] = 1; sub[1] = 0; sub[2] = mask; sub[3] = mask;
    f->elementSize = 1;
}

static void fill_names_to_next_block() {       // schiebt die naechsten Namen in einen neuen Block
    const uint32_t start = g_namePool.currentBlock;
    char buf[64];
    int i = 0;
    while (g_namePool.currentBlock == start) {
        snprintf(buf, sizeof buf, "Filler_%06d_ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqr", i++);
        add_name(buf);
    }
}

// ---------------------------------------------------------------- Spielwelt

static pthread_mutex_t g_mx = PTHREAD_MUTEX_INITIALIZER;
static Obj *level, *widget, *localPlayer, *pc, *playerState, *attrSet;
static Obj *playerActor, *playerComp;
static Obj *bpJacob, *healthCompClass, *zombieClass, *widgetClass;
static Obj *bpPCC, *diPSC, *diAttrC, *localPlayerC, *netConnC, *levelC, *meshC;
static Obj *menuLevel, *menuPC, *menuPawn, *spectatorC;
static bool g_staged = false;
static Obj *zombieActors[NZ], *zombieComps[NZ];
static float g_max = 237.5f;
static float* noise[NOISE_CHUNKS];
static std::atomic<bool> g_quit{false};
static bool g_regen = true;
static bool g_hidden = false;
static bool g_godRespect = false;
static uint64_t g_lastDamage = 0;

static void set_gas(Obj* attr, size_t off, float base, float cur) {
    set_ptr(attr, off, VT_GAD);
    F(attr, off + 8) = base;
    F(attr, off + 12) = cur;
}

static void spawn_player() {
    playerActor = alloc_obj(ACTOR_SIZE, VT_PLAYER, bpJacob, level, "BP_Jacob_C_0");
    playerComp = alloc_obj(COMP_SIZE, VT_HEALTHCOMP, healthCompClass, playerActor, "HealthComponent");
    F(playerComp, HEALTH_OFF) = g_max;
    F(playerComp, MAXH_OFF) = g_max;
    F(playerComp, REAL_OFF) = g_max;
    *((uint8_t*)playerActor + ACTOR_FLAGS) = CANBEDAMAGED | 0x07;   // weitere Flags im selben Byte
    F(playerActor, REVIVE_OFF) = 1.0f;
    F(playerComp, 0x1AC) = 5.0f;      // HealthRegenRate
    F(playerComp, 0x1B0) = 1.0f;      // HealthRegenDelay
    I(playerComp, AMMO_OFF) = 120;
    set_ptr(playerActor, 0x880, playerComp);
    set_ptr(pc, PC_ACKPAWN, playerActor);
    set_ptr(pc, PC_PAWN, playerActor);
}

static void kill_obj(Obj* o) {
    o->vt = VT_DEAD;                  // wie ein C++-Destruktor
    unregister_obj(o);
    free(o);
}

static void build_classes() {
    // Feste Anfangsnamen wie in UnrealNames.inl
    const char* first[] = { "None", "ByteProperty", "IntProperty", "BoolProperty", "FloatProperty", "ObjectProperty",
                            "NameProperty", "DelegateProperty", "DoubleProperty", "ArrayProperty", "StructProperty" };
    for (const char* n : first) add_name(n);
    FC_Float.name = { add_name("FloatProperty"), 0 };
    FC_Int.name = { add_name("IntProperty"), 0 };
    FC_Struct.name = { add_name("StructProperty"), 0 };
    FC_Object.name = { add_name("ObjectProperty"), 0 };
    FC_Bool.name = { add_name("BoolProperty"), 0 };

    g_objArray.objs.objects = g_chunkTable;
    g_objArray.objs.maxElements = 33 * 65536;
    g_objArray.objs.maxChunks = 33;

    // Index 0: ein Paket-Objekt (in UE meist "/Script/CoreUObject")
    g_classClass = (Obj*)calloc(1, 0x200);
    Obj* pkg = (Obj*)calloc(1, 0x40);
    pkg->vt = VT_UCLASS; pkg->name = { add_name("/Script/CoreUObject"), 0 };
    register_obj(pkg);
    g_classClass->vt = VT_UCLASS; g_classClass->flags = 1; g_classClass->cls = g_classClass;
    g_classClass->name = { add_name("Class"), 0 };
    *(int32_t*)((char*)g_classClass + 0x58) = 0x200;
    register_obj(g_classClass);

    Obj* objectC = make_class("Object", nullptr, 0x28);
    set_ptr(g_classClass, 0x40, objectC);
    Obj* actorC = make_class("Actor", objectC, 0x220);
    Obj* scriptStructC = make_class("ScriptStruct", objectC, 0xC0);
    Obj* tickFn = (Obj*)calloc(1, 0x200);
    tickFn->vt = VT_UCLASS; tickFn->cls = scriptStructC; tickFn->name = { add_name("ActorTickFunction"), 0 };
    *(int32_t*)((char*)tickFn + 0x58) = 0x30;
    register_obj(tickFn);
    add_prop(actorC, &FC_Struct, "PrimaryActorTick", 0x28, tickFn);
    add_prop(actorC, &FC_Float, "CustomTimeDilation", 0x58);
    add_bool_bit(actorC, "bCanBeDamaged", (int32_t)ACTOR_FLAGS, CANBEDAMAGED);
    add_prop(actorC, &FC_Object, "Owner", 0x120);
    add_prop(actorC, &FC_Object, "Instigator", 0x128);
    Obj* pawnC = make_class("Pawn", actorC, 0x280);
    add_prop(pawnC, &FC_Object, "PlayerState", 0x240);
    add_prop(pawnC, &FC_Object, "Controller", 0x258);
    spectatorC = make_class("SpectatorPawn", pawnC, 0x2A0);     // Kamera-Figur im Hauptmenue
    Obj* charC = make_class("Character", pawnC, 0x4C0);
    add_prop(charC, &FC_Object, "Mesh", 0x280);
    Obj* controllerC = make_class("Controller", actorC, 0x2A0);
    add_prop(controllerC, &FC_Object, "PlayerState", (int32_t)PC_PLAYERSTATE);
    add_prop(controllerC, &FC_Object, "Pawn", (int32_t)PC_PAWN);
    add_prop(controllerC, &FC_Object, "Character", 0x260);
    Obj* pcC = make_class("PlayerController", controllerC, 0x570);
    add_prop(pcC, &FC_Object, "Player", (int32_t)PC_PLAYER);
    add_prop(pcC, &FC_Object, "AcknowledgedPawn", (int32_t)PC_ACKPAWN);
    Obj* bpgcC = make_class("BlueprintGeneratedClass", nullptr, 0x300);
    Obj* diPCC = make_class("DIPlayerController", pcC, 0x600);
    bpPCC = make_class("BP_DIPlayerController_C", diPCC, (int32_t)PC_SIZE, bpgcC);
    Obj* compC = make_class("ActorComponent", objectC, 0xB0);
    add_prop(compC, &FC_Struct, "PrimaryComponentTick", 0x30);
    healthCompClass = make_class("DIHealthComponent", compC, (int32_t)COMP_SIZE);
    add_prop(healthCompClass, &FC_Object, "HealthBarWidget", 0x190);            // Objekt -> ignorieren
    add_prop(healthCompClass, &FC_Float, "Health", (int32_t)HEALTH_OFF);
    add_prop(healthCompClass, &FC_Float, "MaxHealth", (int32_t)MAXH_OFF);
    add_prop(healthCompClass, &FC_Float, "HealthRegenRate", 0x1AC);
    add_prop(healthCompClass, &FC_Float, "HealthRegenDelay", 0x1B0);
    add_prop(healthCompClass, &FC_Bool, "bIsDead", 0x1B4);
    Obj* diCharC = make_class("DIPlayerCharacter", charC, 0x900);
    add_prop(diCharC, &FC_Object, "HealthComponent", 0x880);
    add_prop(diCharC, &FC_Float, "HealthFractionOnRevive", (int32_t)REVIVE_OFF);
    bpJacob = make_class("BP_Jacob_C", diCharC, (int32_t)ACTOR_SIZE, bpgcC);
    zombieClass = make_class("DIZombieCharacter", charC, (int32_t)ACTOR_SIZE);
    add_prop(zombieClass, &FC_Object, "HealthComponent", 0x880);
    Obj* gad = (Obj*)calloc(1, 0x200);
    gad->vt = VT_UCLASS; gad->cls = scriptStructC; gad->name = { add_name("GameplayAttributeData"), 0 };
    *(int32_t*)((char*)gad + 0x58) = 0x10;
    register_obj(gad);
    add_prop(gad, &FC_Float, "BaseValue", 0x8);
    add_prop(gad, &FC_Float, "CurrentValue", 0xC);
    Obj* attrBaseC = make_class("AttributeSet", objectC, 0x30);
    diAttrC = make_class("DIAttributeSet", attrBaseC, (int32_t)ATTR_SIZE);
    add_prop(diAttrC, &FC_Struct, "Health", (int32_t)GAS_HEALTH, gad);
    add_prop(diAttrC, &FC_Struct, "MaxHealth", (int32_t)GAS_MAXH, gad);
    add_prop(diAttrC, &FC_Struct, "Stamina", 0x50, gad);
    add_prop(diAttrC, &FC_Struct, "MaxStamina", 0x60, gad);
    Obj* psC = make_class("PlayerState", actorC, 0x320);
    add_prop(psC, &FC_Float, "Score", 0x228);
    add_prop(psC, &FC_Int, "PlayerId", 0x22C);
    diPSC = make_class("DIPlayerState", psC, (int32_t)PS_SIZE);
    add_prop(diPSC, &FC_Object, "AttributeSet", 0x3A0);
    Obj* playerC = make_class("Player", objectC, 0x48);
    localPlayerC = make_class("LocalPlayer", playerC, 0x258);
    netConnC = make_class("NetConnection", playerC, 0x1000);
    levelC = make_class("Level", objectC, 0x200);
    widgetClass = make_class("DIHudWidget", objectC, (int32_t)WIDGET_SIZE);
    meshC = make_class("StaticMesh", objectC, 0x100);
    Obj* pkgC = make_class("Package", objectC, 0x80);
    for (int i = 0; i < 200; i++) {                 // Pakete etc. - die Objektliste ist schon beim Start gross
        Obj* p = (Obj*)calloc(1, 0x80);
        p->vt = VT_LEVEL; p->cls = pkgC; p->name = { add_name("/Script/Package"), 0 };
        register_obj(p);
    }
}

static void build_cdos() {
    // Klassen-Standardobjekte (CDOs) - muessen ignoriert werden
    Obj* cdoComp = alloc_obj(COMP_SIZE, VT_HEALTHCOMP, healthCompClass, nullptr, "Default__DIHealthComponent", RF_CDO);
    F(cdoComp, HEALTH_OFF) = 100.0f;
    Obj* cdoPC = alloc_obj(PC_SIZE, VT_PC, bpPCC, nullptr, "Default__BP_DIPlayerController_C", RF_CDO);
    set_ptr(cdoPC, PC_ACKPAWN, nullptr);
}

static void build_menu() {                       // Hauptmenue: PlayerController ohne Spielfigur
    menuLevel = alloc_obj(0x200, VT_LEVEL, levelC, nullptr, "MainMenu");
    localPlayer = alloc_obj(0x258, VT_PLAYEROBJ, localPlayerC, nullptr, "LocalPlayer_0");
    menuPC = alloc_obj(PC_SIZE, VT_PC, bpPCC, menuLevel, "BP_DIPlayerController_C_0");
    menuPawn = alloc_obj(0x2A0, VT_LEVEL, spectatorC, menuLevel, "SpectatorPawn_0");
    set_ptr(menuPC, PC_PLAYER, localPlayer);
    set_ptr(menuPC, PC_PAWN, menuPawn);
    set_ptr(menuPC, PC_ACKPAWN, menuPawn);
    set_ptr(menuPC, PC_PLAYERSTATE, nullptr);
}

static void build_level() {
    if (menuPC) { kill_obj(menuPC); menuPC = nullptr; }
    if (menuPawn) { kill_obj(menuPawn); menuPawn = nullptr; }
    level = alloc_obj(0x200, VT_LEVEL, levelC, nullptr, "PersistentLevel");
    if (!localPlayer) localPlayer = alloc_obj(0x258, VT_PLAYEROBJ, localPlayerC, nullptr, "LocalPlayer_0");
    playerState = alloc_obj(PS_SIZE, VT_PS, diPSC, level, "DIPlayerState_0");
    attrSet = alloc_obj(ATTR_SIZE, VT_ATTR, diAttrC, playerState, "DIAttributeSet_0");
    set_gas(attrSet, GAS_HEALTH, g_max, g_max);
    set_gas(attrSet, GAS_MAXH, g_max, g_max);
    set_gas(attrSet, 0x50, 100, 100);
    set_gas(attrSet, 0x60, 100, 100);
    set_ptr(playerState, 0x3A0, attrSet);
    pc = alloc_obj(PC_SIZE, VT_PC, bpPCC, level, "BP_DIPlayerController_C_0");
    set_ptr(pc, PC_PLAYER, localPlayer);
    set_ptr(pc, PC_PLAYERSTATE, playerState);
    spawn_player();

    // zweiter Spieler (Koop-Gast auf dem Host): darf NICHT eingefroren werden
    Obj* netConn = alloc_obj(0x1000, VT_PLAYEROBJ, netConnC, nullptr, "IpConnection_0");
    Obj* rps = alloc_obj(PS_SIZE, VT_PS, diPSC, level, "DIPlayerState_1");
    Obj* rattr = alloc_obj(ATTR_SIZE, VT_ATTR, diAttrC, rps, "DIAttributeSet_1");
    set_gas(rattr, GAS_HEALTH, 180, 180);
    set_gas(rattr, GAS_MAXH, 180, 180);
    Obj* ractor = alloc_obj(ACTOR_SIZE, VT_PLAYER, bpJacob, level, "BP_Jacob_C_1");
    Obj* rcomp = alloc_obj(COMP_SIZE, VT_HEALTHCOMP, healthCompClass, ractor, "HealthComponent");
    F(rcomp, HEALTH_OFF) = 180; F(rcomp, MAXH_OFF) = 180;
    Obj* rpc = alloc_obj(PC_SIZE, VT_PC, bpPCC, level, "BP_DIPlayerController_C_1");
    set_ptr(rpc, PC_PLAYER, netConn);
    set_ptr(rpc, PC_PLAYERSTATE, rps);
    set_ptr(rpc, PC_ACKPAWN, ractor);
    set_ptr(rpc, PC_PAWN, ractor);

    for (int i = 0; i < NZ; i++) {
        zombieActors[i] = alloc_obj(ACTOR_SIZE, VT_ZOMBIE, zombieClass, level, "DIZombie");
        zombieComps[i] = alloc_obj(COMP_SIZE, VT_HEALTHCOMP, healthCompClass, zombieActors[i], "HealthComponent");
        F(zombieComps[i], MAXH_OFF) = frand(40, 400);
        F(zombieComps[i], HEALTH_OFF) = F(zombieComps[i], MAXH_OFF);
    }
    // viele weitere Objekte wie in einem echten Spiel (Meshes, Materialien ...)
    for (int i = 0; i < 6000; i++) {
        Obj* m = alloc_obj(0x100, VT_LEVEL, meshC, level, "SM_Prop");
        F(m, 0x80) = 237.5f;                         // zufaellig gleicher Wert wie das Leben
    }
    widget = alloc_obj(WIDGET_SIZE, VT_WIDGET, widgetClass, level, "DIHudWidget_0");
    F(widget, UI_OFF) = g_max;
    for (size_t c = 0; c < NOISE_CHUNKS; c++) {
        noise[c] = (float*)mmap(nullptr, NOISE_BYTES, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        for (size_t i = 0; i < NOISE_COUNT; i++) noise[c][i] = frand(0, 2000);
    }
}

static void* game_thread(void*) {
    while (!g_quit) {
        pthread_mutex_lock(&g_mx);
        if (playerComp && attrSet && widget) {
            float& h = F(playerComp, g_hidden ? REAL_OFF : HEALTH_OFF);
            // passive Regeneration wie in DI2: kurz nach dem letzten Treffer, dann stetig bis zum Maximum
            if (g_regen && h < g_max && now_ms() - g_lastDamage > 150) {
                h = fminf(g_max, h + 1.0f);
                F(attrSet, GAS_HEALTH + 12) = fminf(g_max, F(attrSet, GAS_HEALTH + 12) + 1.0f);
            }
            if (g_hidden) F(playerComp, HEALTH_OFF) = h;  // sichtbare Kopie wird jeden Tick neu gesetzt
            F(widget, UI_OFF) = h;                       // UI-Bindung
        }
        for (int i = 0; i < NZ; i++) {
            if (!zombieComps[i]) continue;
            float& h = F(zombieComps[i], HEALTH_OFF);
            if (rnd() % 50 == 0) h = fmaxf(0, h - frand(5, 40));
            else if (h < F(zombieComps[i], MAXH_OFF)) h += 0.25f;
        }
        for (int k = 0; k < 20000; k++) {
            float* c = noise[rnd() % NOISE_CHUNKS];
            if (!c) continue;
            float& v = c[rnd() % NOISE_COUNT];
            switch (rnd() % 4) {
                case 0: v -= frand(0.1f, 5); break;
                case 1: v += frand(0.1f, 5); break;
                case 2: v = frand(0, 2000); break;
                default: v *= 0.99f; break;
            }
        }
        for (int k = 0; k < 4096 && noise[0]; k++) {   // Countdown-Timer
            float& v = noise[0][k];
            v -= 0.016f;
            if (v < 1) v = 1000;
        }
        pthread_mutex_unlock(&g_mx);
        usleep(5000);
    }
    return nullptr;
}

int main(int argc, char** argv) {
    setvbuf(stdout, nullptr, _IOLBF, 0);
    g_staged = argc > 1 && !strcmp(argv[1], "--staged");
    if (g_staged) {
        g_defer = true;                    // Klassen ja, Eigenschaften erst bei "boot"
        build_classes();
        g_defer = false;
        fill_names_to_next_block();        // Namen-Tabelle hat beim Anhaengen des Trainers 2 Bloecke
    } else {
        build_classes();
        build_cdos();
        build_level();
    }
    pthread_t th;
    pthread_create(&th, nullptr, game_thread, nullptr);

    char line[256];
    while (fgets(line, sizeof line, stdin)) {
        pthread_mutex_lock(&g_mx);
        if (!strncmp(line, "info", 4)) {
            printf("INFO pid=%d health=%p comp=%p actor=%p ui=%p max=%.3f z0=%p gas=%p pc=%p\n", (int)getpid(),
                   playerComp ? (void*)&F(playerComp, HEALTH_OFF) : nullptr, (void*)playerComp, (void*)playerActor,
                   widget ? (void*)&F(widget, UI_OFF) : nullptr, g_max,
                   zombieComps[0] ? (void*)&F(zombieComps[0], HEALTH_OFF) : nullptr,
                   attrSet ? (void*)&F(attrSet, GAS_HEALTH + 12) : nullptr, pc ? (void*)pc : (void*)menuPC);
        } else if (!strncmp(line, "boot", 4)) {
            if (g_staged && g_pendingCount) {
                fill_names_to_next_block();        // Eigenschaftsnamen landen in einem NEUEN Block
                for (int i = 0; i < g_pendingCount; i++) {
                    if (g_pending[i].mask) add_bool_bit(g_pending[i].strct, g_pending[i].name, g_pending[i].off, g_pending[i].mask);
                    else add_prop(g_pending[i].strct, g_pending[i].type, g_pending[i].name, g_pending[i].off, g_pending[i].structPtr);
                }
                g_pendingCount = 0;
                build_cdos();
                build_menu();
            }
            printf("OK blocks=%u\n", g_namePool.currentBlock + 1);
        } else if (!strncmp(line, "play", 4)) {
            if (g_staged && !level && !g_pendingCount) {
                fill_names_to_next_block();
                build_level();
            }
            printf("OK blocks=%u\n", g_namePool.currentBlock + 1);
        } else if (!strncmp(line, "hidden", 6)) {
            g_hidden = strstr(line, "on") != nullptr;
            if (g_hidden && playerComp) F(playerComp, REAL_OFF) = F(playerComp, HEALTH_OFF);
            printf("OK hidden=%d\n", g_hidden ? 1 : 0);
        } else if (!strncmp(line, "godrespect", 10)) {
            g_godRespect = strstr(line, "on") != nullptr;
            printf("OK godrespect=%d\n", g_godRespect ? 1 : 0);
        } else if (!strncmp(line, "regen", 5)) {
            g_regen = strstr(line, "on") != nullptr;
            printf("OK regen=%d\n", g_regen ? 1 : 0);
        } else if (!strncmp(line, "getgas", 6)) {
            printf("GAS %.3f\n", attrSet ? F(attrSet, GAS_HEALTH + 12) : -1.0f);
        } else if (!strncmp(line, "spawn", 5)) {
            if (!playerComp && pc) spawn_player();
            printf("OK\n");
        } else if (!playerComp && strncmp(line, "quit", 4)) {
            printf("NOPLAYER\n");                  // waehrend "Ladebildschirm"
        } else if (!strncmp(line, "despawn", 7)) {
            set_ptr(pc, PC_ACKPAWN, nullptr);
            set_ptr(pc, PC_PAWN, nullptr);
            kill_obj(playerComp);
            kill_obj(playerActor);
            playerComp = nullptr;
            playerActor = nullptr;
            printf("OK\n");
        } else if (!strncmp(line, "damage", 6)) {
            const float d = (float)atof(line + 6);
            if (g_godRespect && !(*((uint8_t*)playerActor + ACTOR_FLAGS) & CANBEDAMAGED)) {
                printf("OK IGNORED\n");          // wie APawn::ShouldTakeDamage
            } else {
                float& h = F(playerComp, g_hidden ? REAL_OFF : HEALTH_OFF);
                h = fmaxf(0, h - d);
                if (g_hidden) F(playerComp, HEALTH_OFF) = h;
                F(attrSet, GAS_HEALTH + 12) = fmaxf(0, F(attrSet, GAS_HEALTH + 12) - d);
                g_lastDamage = now_ms();
                printf("OK %.3f\n", h);
            }
        } else if (!strncmp(line, "getreal", 7)) {
            printf("REAL %.3f\n", F(playerComp, REAL_OFF));
        } else if (!strncmp(line, "getbit", 6)) {
            printf("BIT %u\n", (unsigned)*((uint8_t*)playerActor + ACTOR_FLAGS));
        } else if (!strncmp(line, "heal", 4)) {
            F(playerComp, HEALTH_OFF) = g_max;
            F(playerComp, REAL_OFF) = g_max;
            F(attrSet, GAS_HEALTH + 12) = g_max;
            printf("OK %.3f\n", g_max);
        } else if (!strncmp(line, "get", 3)) {
            printf("HEALTH %.3f\n", F(playerComp, HEALTH_OFF));
        } else if (!strncmp(line, "respawn", 7)) {
            Obj* oa = playerActor;
            Obj* oc = playerComp;
            spawn_player();                        // neue Objekte (neue Adressen), PlayerController zeigt darauf
            kill_obj(oc);
            kill_obj(oa);
            printf("OK\n");
        } else if (!strncmp(line, "levelup", 7)) {
            g_max += 50;
            F(playerComp, MAXH_OFF) = g_max;
            F(playerComp, HEALTH_OFF) = g_max;
            F(playerComp, REAL_OFF) = g_max;
            set_gas(attrSet, GAS_MAXH, g_max, g_max);
            set_gas(attrSet, GAS_HEALTH, g_max, g_max);
            printf("OK %.3f\n", g_max);
        } else if (!strncmp(line, "freebig", 7)) {
            munmap(noise[5], NOISE_BYTES);         // Speicher verschwindet zwischen zwei Suchschritten
            noise[5] = nullptr;
            printf("OK\n");
        } else if (!strncmp(line, "shoot", 5)) {
            I(playerComp, AMMO_OFF) -= 7;
            printf("OK %d\n", I(playerComp, AMMO_OFF));
        } else if (!strncmp(line, "reload", 6)) {
            I(playerComp, AMMO_OFF) = 120;
            printf("OK %d\n", I(playerComp, AMMO_OFF));
        } else if (!strncmp(line, "ammo", 4)) {
            printf("AMMO %d addr=%p\n", I(playerComp, AMMO_OFF), (void*)&I(playerComp, AMMO_OFF));
        } else if (!strncmp(line, "quit", 4)) {
            pthread_mutex_unlock(&g_mx);
            break;
        } else {
            printf("ERR\n");
        }
        pthread_mutex_unlock(&g_mx);
    }
    g_quit = true;
    pthread_join(th, nullptr);
    return 0;
}
