#include "ue.h"
#include "platform.h"
#include "memutil.h"
#include "fmt.h"

// Unreal-Strukturen (Shipping-Build). Die Offsets werden beim Start an bekannten Klassen
// (Class, Object, Actor) geprueft und bei Bedarf aus mehreren Varianten ausgewaehlt:
//   UObject:  +0x08 Flags  +0x0C InternalIndex  +0x10 Class  +0x18 Name  +0x20 Outer
//   UStruct:  SuperStruct (+0x40), danach Children (+0x48) und ChildProperties (+0x50, ab 4.25)
//   FField (4.25-5.0): +0x08 FFieldClass*  +0x20 Next  +0x28 Name    FProperty: +0x4C Offset_Internal
//   FField (5.1+):     +0x08 FFieldClass*  +0x18 Next  +0x20 Name    FProperty: +0x44 Offset_Internal
//   UProperty (<=4.24): UObject in UStruct::Children, +0x28 Next, +0x44 Offset_Internal
// WICHTIG: Die Namen-Tabelle (FNamePool) waechst, solange das Spiel laedt. Neue Bloecke werden
// laufend nachgelesen - sonst sind die Namen spaet erzeugter Eigenschaften unlesbar (Fehler in v2.0).

static const u32 RF_ClassDefaultObject = 0x10;
static const u32 RF_ArchetypeObject    = 0x20;
static const u32 IF_Unreachable        = 0x10000000;   // EInternalObjectFlags (FUObjectItem::Flags)
static const u32 IF_PendingKill        = 0x20000000;
static const u32 NAME_CAP   = 1u << 17;
static const u32 CLASS_CAP  = 1u << 17;
static const u64 SPAN_MAX   = 0x40000;    // Objektkoepfe in Bereichen bis 256 KB am Stueck lesen
static const u64 SPAN_GAP   = 0x1000;     // ... solange die Luecke zum naechsten Objekt hoechstens 4 KB ist
static const u32 MAX_BLOCKS = 8192;
static const u32 MAX_CAND   = 4096;       // Objekte, die der Spielfigur/dem PlayerState gehoeren
static const u32 HPC_CAP    = 16384;      // Klassen-Cache fuer die Health-Suche
static const u32 HPE_CAP    = 16384;
static const u32 JMAX       = 6;          // Objekte im Aenderungs-Journal
static const u32 JSIZE      = 0x4000;     // ... je hoechstens 16 KB
static const u32 WAIT_LIMIT = 20;         // so oft "Klassen noch nicht aufgebaut", dann gilt es als Fehler

enum PropModel : u8 { PM_FFIELD = 0, PM_UPROPERTY = 1 };

struct UELayout {
    u32 structSuper, structList, structSize;
    u32 fieldClass, fieldNext, fieldName;
    u32 propOffset, propStruct;
    u32 itemSize;
    u32 nameLenShift;
    u8  model;
};

struct HPEntry { u32 off; u8 type; u8 isMax; u8 pad[2]; char desc[56]; };
struct HPClass { u64 cls; u32 name; u32 first; u16 count; u8 healthClass; u8 pad; };
struct JNames { u32 off; u8 isInt; char name[43]; };
struct JObj {
    u64 obj;
    u32 size;
    u32 nNames;
    char cls[48];
    u8* prev;             // zuletzt protokollierter Wert je Feld
    u8* last;             // letzte Probe (fuer die Erkennung laufend wechselnder Felder)
    u8* streak;           // Proben in Folge mit Aenderung
    u8* down;             // ... davon mindestens eine Abnahme
    u8* mute;             // Zaehler pro 4-Byte-Feld: Anzahl Logzeilen (stumm ab Grenze)
    u64* lastLog;         // Zeit der letzten Logzeile pro Feld
    JNames* names;        // reflektierte Zahlen-Eigenschaften (Offset -> Name)
    bool gone;
};
struct NameSlot  { u32 key; char s[60]; };
struct ClassSlot { u64 cls; u64 super; u32 name; i32 size; i8 isPC; i8 isWidget; i8 pad[6]; };

struct UEContext {
    ModuleInfo m;
    DiagFn diag;
    void* diagCtx;
    bool namesOk, objectsOk, layoutOk;
    UEStatus status;
    u32 waitCount;
    bool dumped;
    UELayout L;
    u64 namePool;
    u32 nameBlockCount;
    u64 nameRefreshMs;
    u64 nameBlocks[MAX_BLOCKS];
    u64 objArray;
    i32 numElements, maxElements, numChunks;
    UEObject* objs;
    u32* objItemFlags;
    u32 objCount, objCap;
    u64* mapKey;          // Objektadresse -> Index (offene Adressierung)
    u32* mapVal;
    u32 mapCap;
    bool mapValid;
    NameSlot* names;
    ClassSlot* classes;
    u64* rStart;
    u64* rEnd;
    u64 rCount;
    bool rangesValid;
    u8* buf;
    u8* pageOk;
    u64 classClass;
    u8* spanBuf;          // Lesepuffer fuer zusammenhaengende Objektbereiche
    u64* sortKey;         // Objektadressen (sortiert)
    u64* sortVal;         // Index | Item-Flags << 32
    u32 sortCap;
    u64 lastLoadMs;
    struct HPClass* hpc;  // Klasse -> Liste ihrer Health-Eigenschaften (einmal pro Klasse ermittelt)
    struct HPEntry* hpe;
    u32 hpeCount;
    struct JObj* jobj;    // Aenderungs-Journal (Diagnose)
    u32 jCount;
    u32 jLines;
    u8* jTmp;
    u64 lastSig;          // PlayerController/Spielfigur der letzten Suche (Log nur bei Aenderung)
    u32 lastHits;
    u64 dumpedPawn;       // fuer diese Spielfigur wurde die Kandidatenliste schon ins Log geschrieben
};

// ================================================================ Helfer

static inline bool canon(u64 p)  { return p >= 0x10000ull && p < 0x00007FFFFFFFFFFFull; }
static inline bool canon8(u64 p) { return canon(p) && (p & 7) == 0; }
static u64 qptr(u64 a) { u64 v = 0; if (!plat::proc_read(a, &v, 8)) return 0; return v; }
static u32 q32(u64 a)  { u32 v = 0; if (!plat::proc_read(a, &v, 4)) return 0; return v; }

static void diag(UEContext* c, const Fmt& f) { if (c->diag) c->diag(c->diagCtx, f.b); }
static void diags(UEContext* c, const char* s) { Fmt f; f_init(f); f_s(f, "UE: "); f_s(f, s); diag(c, f); }

static char lower(char ch) { return (ch >= 'A' && ch <= 'Z') ? (char)(ch + 32) : ch; }
static bool eq(const char* a, const char* b) {
    while (*a && *b) { if (*a != *b) return false; a++; b++; }
    return *a == *b;
}
static bool contains_ci(const char* s, const char* sub) {
    for (; *s; s++) {
        const char* a = s;
        const char* b = sub;
        while (*a && *b && lower(*a) == lower(*b)) { a++; b++; }
        if (!*b) return true;
    }
    return false;
}
static bool eq_ci(const char* a, const char* b) {
    while (*a && *b) { if (lower(*a) != lower(*b)) return false; a++; b++; }
    return *a == *b;
}
static u32 str_len(const char* s) { u32 n = 0; while (s[n]) n++; return n; }
static bool ends_with(const char* s, const char* suf) {
    const u32 a = str_len(s), b = str_len(suf);
    return a >= b && eq(s + a - b, suf);
}
static void str_copy(char* d, const char* s, u32 cap) {
    u32 i = 0;
    while (s[i] && i + 1 < cap) { d[i] = s[i]; i++; }
    d[i] = 0;
}
static void str_cat(char* d, const char* s, u32 cap) {
    u32 i = 0;
    while (d[i]) i++;
    while (*s && i + 1 < cap) d[i++] = *s++;
    d[i] = 0;
}

// ================================================================ Namen (FNamePool)

// Liest die Blockliste des FNamePool neu ein (sie waechst, solange das Spiel Inhalte laedt).
// Bloecke werden nie verschoben, nur angehaengt.
static void refresh_name_blocks(UEContext* c, bool force) {
    if (!c->namesOk) return;
    const u64 now = plat::now_ms();
    if (!force && now - c->nameRefreshMs < 200) return;
    c->nameRefreshMs = now;
    u8 hdr[16];
    if (!plat::proc_read(c->namePool, hdr, sizeof(hdr))) return;
    const u32 cur = rd32(hdr + 8);
    if (cur >= MAX_BLOCKS - 1) return;
    const u32 want = cur + 1;
    if (want <= c->nameBlockCount) return;
    const u32 first = c->nameBlockCount;
    u64 tmp[256];
    u32 have = first;
    while (have < want) {
        const u32 n = want - have > 256 ? 256 : want - have;
        if (!plat::proc_read(c->namePool + 16 + 8ull * have, tmp, 8ull * n)) break;
        u32 ok = 0;
        while (ok < n && canon8(tmp[ok])) { c->nameBlocks[have + ok] = tmp[ok]; ok++; }
        have += ok;
        if (ok < n) break;   // Block wird gerade angelegt - spaeter nochmal
    }
    if (have > first) {
        c->nameBlockCount = have;
        Fmt f;
        f_init(f);
        f_s(f, "UE: Namen-Tabelle gewachsen: ");
        f_u(f, have);
        f_s(f, " Bloecke");
        diag(c, f);
    }
}

static bool name_raw(UEContext* c, u32 idx, char* out, u32 cap) {
    out[0] = 0;
    const u32 block = idx >> 16, off = (idx & 0xFFFF) * 2;
    if (block >= MAX_BLOCKS) return false;
    if (block >= c->nameBlockCount || !c->nameBlocks[block]) {
        refresh_name_blocks(c, false);
        if (block >= c->nameBlockCount || !c->nameBlocks[block]) return false;
    }
    const u64 e = c->nameBlocks[block] + off;
    u8 hdr[2];
    if (!plat::proc_read(e, hdr, 2)) return false;
    const u16 h = rd16(hdr);
    const bool wide = (h & 1) != 0;
    const u32 len = (u32)(h >> c->L.nameLenShift) & (c->L.nameLenShift == 6 ? 0x3FFu : 0x7FFFu);
    if (len == 0 || len > 1024) return false;
    u32 n = len < cap - 1 ? len : cap - 1;
    if (!wide) {
        if (!plat::proc_read(e + 2, out, n)) return false;
    } else {
        u16 tmp[64];
        if (n > 63) n = 63;
        if (!plat::proc_read(e + 2, tmp, n * 2)) return false;
        for (u32 i = 0; i < n; i++) out[i] = tmp[i] < 128 ? (char)tmp[i] : '?';
    }
    out[n] = 0;
    for (u32 i = 0; i < n; i++)
        if ((u8)out[i] < 32 || (u8)out[i] > 126) { out[0] = 0; return false; }
    return true;
}

// Nur erfolgreich gelesene Namen werden zwischengespeichert: ein Name, der jetzt noch nicht
// lesbar ist (neuer Block), kann es eine Sekunde spaeter sein.
bool ue_name(UEContext* c, u32 idx, char* out, u32 cap) {
    out[0] = 0;
    if (!c->namesOk) return false;
    const u32 h = (idx * 2654435761u) & (NAME_CAP - 1);
    u32 freeSlot = 0xFFFFFFFFu;
    for (u32 probe = 0; probe < 16; probe++) {
        NameSlot& s = c->names[(h + probe) & (NAME_CAP - 1)];
        if (s.key == idx + 1) { str_copy(out, s.s, cap); return out[0] != 0; }
        if (s.key == 0) { freeSlot = (h + probe) & (NAME_CAP - 1); break; }
    }
    char tmp[60];
    if (!name_raw(c, idx, tmp, sizeof(tmp))) return false;
    if (freeSlot != 0xFFFFFFFFu) {
        NameSlot& s = c->names[freeSlot];
        s.key = idx + 1;
        str_copy(s.s, tmp, sizeof(s.s));
    }
    str_copy(out, tmp, cap);
    return out[0] != 0;
}

// ================================================================ Struktur-Suche im .data-Bereich

static u8* read_data(UEContext* c, u64* sizeOut) {
    const u64 begin = c->m.dataBegin & ~(MU_PAGE - 1);
    if (c->m.dataEnd <= begin) return nullptr;
    u64 size = (c->m.dataEnd - begin + MU_PAGE - 1) & ~(MU_PAGE - 1);
    if (size > (512ull << 20)) size = 512ull << 20;
    u8* d = (u8*)plat::mem_alloc(size);
    if (!d) return nullptr;
    for (u64 off = 0; off < size; off += MU_CHUNK) {
        const u64 n = min_u64(MU_CHUNK, size - off);
        read_tolerant(begin + off, d + off, n, c->pageOk);
    }
    *sizeOut = size;
    return d;
}

static bool find_name_pool(UEContext* c, const u8* d, u64 n, u64 base) {
    for (u64 p = 0; p + 40 <= n; p += 8) {
        const u32 cur = rd32(d + p + 8), cursor = rd32(d + p + 12);
        if (cur > MAX_BLOCKS - 2 || cursor == 0 || cursor >= 0x20000) continue;
        if (p + 16 + 8ull * (cur + 2) > n) continue;
        const u64 b0 = rd64(d + p + 16);
        if (!canon8(b0)) continue;
        bool ok = true;
        for (u32 i = 1; i <= cur && ok; i++) ok = canon8(rd64(d + p + 16 + 8ull * i));
        if (!ok || rd64(d + p + 16 + 8ull * (cur + 1)) != 0) continue;
        u8 e[24];
        if (!plat::proc_read(b0, e, sizeof(e))) continue;
        const u16 h0 = rd16(e);
        u32 shift = 0;
        if (!(h0 & 1) && (h0 >> 6) == 4) shift = 6;          // UE 4.23+: Len:10 (mit Probe-Hash)
        else if (!(h0 & 1) && (h0 >> 1) == 4) shift = 1;     // Len:15 (case preserving / UE5)
        if (!shift || !mem_equal(e + 2, "None", 4)) continue;
        if ((u32)(rd16(e + 6) >> shift) != 12 || !mem_equal(e + 8, "ByteProperty", 12)) continue;
        c->namePool = base + p;
        c->nameBlockCount = cur + 1;
        for (u32 i = 0; i <= cur; i++) c->nameBlocks[i] = rd64(d + p + 16 + 8ull * i);
        c->L.nameLenShift = shift;
        Fmt f;
        f_init(f);
        f_s(f, "UE: FNamePool bei ");
        f_x(f, c->namePool);
        f_s(f, " (");
        f_u(f, c->nameBlockCount);
        f_s(f, " Bloecke, Header-Shift ");
        f_u(f, shift);
        f_s(f, ")");
        diag(c, f);
        return true;
    }
    diags(c, "FNamePool nicht gefunden");
    return false;
}

static bool find_object_array(UEContext* c, const u8* d, u64 n, u64 base) {
    static const u32 itemSizes[3] = { 24, 32, 16 };
    for (u64 p = 0; p + 32 <= n; p += 8) {
        const u64 objects = rd64(d + p);
        if (!canon8(objects)) continue;
        const i32 maxE = (i32)rd32(d + p + 16), num = (i32)rd32(d + p + 20);
        const i32 maxC = (i32)rd32(d + p + 24), numC = (i32)rd32(d + p + 28);
        if (maxE < 0x10000 || maxE > 0x10000000) continue;
        if (num < 64 || num > maxE) continue;
        if (maxC != (maxE + 0xFFFF) / 0x10000) continue;
        if (numC < (num + 0xFFFF) / 0x10000 || numC > maxC) continue;
        const u64 pre = rd64(d + p + 8);
        if (pre && !canon(pre)) continue;
        const u64 chunk0 = qptr(objects);
        if (!canon8(chunk0)) continue;
        for (u32 s = 0; s < 3; s++) {
            const u32 isz = itemSizes[s];
            u8 items[64 * 32];
            if (!plat::proc_read(chunk0, items, 64ull * isz)) continue;
            u32 match = 0, nonNull = 0;
            for (u32 i = 1; i < 64; i++) {
                const u64 obj = rd64(items + i * isz);
                if (!canon8(obj)) continue;
                nonNull++;
                if (q32(obj + 0x0C) == i) match++;
            }
            if (match >= 16 && match * 10 >= nonNull * 8) {
                c->objArray = base + p;
                c->maxElements = maxE;
                c->numElements = num;
                c->numChunks = numC;
                c->L.itemSize = isz;
                Fmt f;
                f_init(f);
                f_s(f, "UE: GUObjectArray bei ");
                f_x(f, c->objArray);
                f_s(f, " (");
                f_u(f, (u64)num);
                f_s(f, " Eintraege, Item ");
                f_u(f, isz);
                f_s(f, " B)");
                diag(c, f);
                return true;
            }
        }
    }
    diags(c, "GUObjectArray nicht gefunden");
    return false;
}

// ================================================================ Objekte

static bool push_obj(UEContext* c, const UEObject& o, u32 itemFlags) {
    if (c->objCount == c->objCap) {
        const u32 nc = c->objCap ? c->objCap * 2 : 65536;
        UEObject* no = (UEObject*)plat::mem_realloc(c->objs, (u64)nc * sizeof(UEObject));
        if (!no) return false;
        c->objs = no;
        u32* nf = (u32*)plat::mem_realloc(c->objItemFlags, (u64)nc * 4);
        if (!nf) return false;
        c->objItemFlags = nf;
        c->objCap = nc;
    }
    c->objs[c->objCount] = o;
    c->objItemFlags[c->objCount] = itemFlags;
    c->objCount++;
    return true;
}

static void sort_sift(u64* a, u64* b, u64 i, u64 n) {
    for (;;) {
        u64 l = 2 * i + 1, m = i;
        if (l < n && a[l] > a[m]) m = l;
        if (l + 1 < n && a[l + 1] > a[m]) m = l + 1;
        if (m == i) return;
        u64 t = a[i]; a[i] = a[m]; a[m] = t;
        t = b[i]; b[i] = b[m]; b[m] = t;
        i = m;
    }
}
static void sort_pairs(u64* a, u64* b, u64 n) {   // Heapsort nach a, b wandert mit
    if (n < 2) return;
    for (u64 i = n / 2; i-- > 0;) sort_sift(a, b, i, n);
    for (u64 e = n - 1; e > 0; e--) {
        u64 t = a[0]; a[0] = a[e]; a[e] = t;
        t = b[0]; b[0] = b[e]; b[e] = t;
        sort_sift(a, b, 0, e);
    }
}

static void take_header(UEContext* c, u64 obj, u64 val, const u8* h) {
    const u32 idx = (u32)val;
    if (rd32(h + 0x0C) != idx) return;          // InternalIndex muss passen
    UEObject o;
    o.ptr = obj;
    o.cls = rd64(h + 0x10);
    o.outer = rd64(h + 0x20);
    o.name = rd32(h + 0x18);
    o.flags = rd32(h + 0x08);
    push_obj(c, o, (u32)(val >> 32));
}

// Liest alle Objekte: zuerst die Objektliste (wenige grosse Lesezugriffe), dann die Objektkoepfe
// nach Adresse sortiert in zusammenhaengenden Bereichen - schnell auch bei Hunderttausenden Objekten.
u32 ue_load_objects(UEContext* c) {
    const u64 t0 = plat::now_ms();
    c->objCount = 0;
    c->rangesValid = false;
    c->mapValid = false;
    if (!c->objectsOk) return 0;
    u8 hdr[32];
    if (!plat::proc_read(c->objArray, hdr, sizeof(hdr))) return 0;
    const u64 chunks = rd64(hdr);
    const i32 num = (i32)rd32(hdr + 20), numC = (i32)rd32(hdr + 28);
    if (!canon8(chunks) || num <= 0 || num > c->maxElements || numC <= 0 || numC > 1024) return 0;
    c->numElements = num;
    c->numChunks = numC;
    if ((u32)num > c->sortCap) {
        const u32 cap = (u32)num + 65536;
        u64* k = (u64*)plat::mem_realloc(c->sortKey, (u64)cap * 8);
        if (!k) return 0;
        c->sortKey = k;
        u64* v = (u64*)plat::mem_realloc(c->sortVal, (u64)cap * 8);
        if (!v) return 0;
        c->sortVal = v;
        c->sortCap = cap;
    }
    u64* cp = (u64*)plat::mem_alloc(8ull * (u64)numC);
    if (!cp) return 0;
    if (!plat::proc_read(chunks, cp, 8ull * (u64)numC)) { plat::mem_free(cp); return 0; }
    const u32 isz = c->L.itemSize;
    u32 n = 0;
    for (i32 ch = 0; ch < numC; ch++) {
        if (!canon8(cp[ch])) continue;
        const i32 cnt = num - ch * 65536 < 65536 ? num - ch * 65536 : 65536;
        if (cnt <= 0) break;
        const u64 bytes = ((u64)cnt * isz + MU_PAGE - 1) & ~(MU_PAGE - 1);
        if (bytes > MU_CHUNK) break;
        if (!read_tolerant(cp[ch], c->buf, bytes, c->pageOk)) continue;
        for (i32 i = 0; i < cnt && n < c->sortCap; i++) {
            const u8* it = c->buf + (u64)i * isz;
            const u64 obj = rd64(it);
            if (!canon8(obj)) continue;
            c->sortKey[n] = obj;
            c->sortVal[n] = (u64)(u32)(ch * 65536 + i) | ((u64)rd32(it + 8) << 32);
            n++;
        }
    }
    plat::mem_free(cp);
    sort_pairs(c->sortKey, c->sortVal, n);

    u32 i = 0;
    while (i < n) {
        const u64 start = c->sortKey[i];
        u64 end = start + 0x28;
        u32 j = i + 1;
        while (j < n && c->sortKey[j] <= end + SPAN_GAP && c->sortKey[j] + 0x28 - start <= SPAN_MAX) {
            if (c->sortKey[j] + 0x28 > end) end = c->sortKey[j] + 0x28;
            j++;
        }
        if (plat::proc_read(start, c->spanBuf, end - start)) {
            for (u32 k = i; k < j; k++) take_header(c, c->sortKey[k], c->sortVal[k], c->spanBuf + (c->sortKey[k] - start));
        } else {
            for (u32 k = i; k < j; k++) {   // Bereich teilweise unlesbar: einzeln
                u8 h[0x28];
                if (plat::proc_read(c->sortKey[k], h, sizeof(h))) take_header(c, c->sortKey[k], c->sortVal[k], h);
            }
        }
        i = j;
    }
    c->lastLoadMs = plat::now_ms() - t0;
    return c->objCount;
}

u32 ue_object_count(const UEContext* c) { return c->objCount; }

// Adresse -> Index der Objektliste (fuer die Outer-Kette)
static inline u32 map_hash(u64 p, u32 cap) { return (u32)(((p >> 3) * 0x9E3779B97F4A7C15ull) >> 32) & (cap - 1); }

static bool map_build(UEContext* c) {
    if (c->mapValid) return true;
    u32 cap = 1024;
    while (cap < c->objCount * 2u) cap <<= 1;
    if (cap > c->mapCap) {
        u64* k = (u64*)plat::mem_realloc(c->mapKey, (u64)cap * 8);
        if (!k) return false;
        c->mapKey = k;
        u32* v = (u32*)plat::mem_realloc(c->mapVal, (u64)cap * 4);
        if (!v) return false;
        c->mapVal = v;
        c->mapCap = cap;
    }
    cap = c->mapCap;
    mem_zero(c->mapKey, (u64)cap * 8);
    for (u32 i = 0; i < c->objCount; i++) {
        u32 h = map_hash(c->objs[i].ptr, cap);
        while (c->mapKey[h] && c->mapKey[h] != c->objs[i].ptr) h = (h + 1) & (cap - 1);
        c->mapKey[h] = c->objs[i].ptr;
        c->mapVal[h] = i;
    }
    c->mapValid = true;
    return true;
}

static i32 map_find(const UEContext* c, u64 p) {
    if (!c->mapValid || !p) return -1;
    u32 h = map_hash(p, c->mapCap);
    while (c->mapKey[h]) {
        if (c->mapKey[h] == p) return (i32)c->mapVal[h];
        h = (h + 1) & (c->mapCap - 1);
    }
    return -1;
}

// ================================================================ Klassen + Eigenschaften

static ClassSlot* class_info(UEContext* c, u64 cls) {
    if (!canon8(cls)) return nullptr;
    const u32 h = (u32)(((cls >> 4) * 2654435761ull) & (CLASS_CAP - 1));
    for (u32 probe = 0; probe < 64; probe++) {
        ClassSlot& s = c->classes[(h + probe) & (CLASS_CAP - 1)];
        if (s.cls == cls) return &s;
        if (s.cls == 0) {
            u8 hdr[0x68];
            if (!plat::proc_read(cls, hdr, sizeof(hdr))) return nullptr;
            s.cls = cls;
            s.name = rd32(hdr + 0x18);
            s.super = c->layoutOk ? rd64(hdr + c->L.structSuper) : 0;
            s.size = c->layoutOk ? (i32)rd32(hdr + c->L.structSize) : 0;
            s.isPC = -1;
            s.isWidget = -1;
            return &s;
        }
    }
    return nullptr;
}

// complete = false, wenn ein Klassenname der Kette (noch) nicht lesbar war - dann das Ergebnis nicht merken
static bool class_is_ex(UEContext* c, u64 cls, const char* name, bool* complete) {
    for (int depth = 0; depth < 64 && cls; depth++) {
        ClassSlot* s = class_info(c, cls);
        if (!s) { if (complete) *complete = false; return false; }
        char n[60];
        if (ue_name(c, s->name, n, sizeof(n))) { if (eq(n, name)) return true; }
        else if (complete) *complete = false;
        cls = s->super;
    }
    return false;
}
static bool class_is(UEContext* c, u64 cls, const char* name) { return class_is_ex(c, cls, name, nullptr); }


static bool class_name(UEContext* c, u64 cls, char* out, u32 cap) {
    ClassSlot* s = class_info(c, cls);
    if (!s) { str_copy(out, "?", cap); return false; }
    return ue_name(c, s->name, out, cap);
}

struct PropInfo {
    u64  field;
    u64  owner;           // Struktur/Klasse, zu der die Eigenschaft gehoert
    i32  offset;
    u8   sub[4];          // erste Bytes nach FProperty (FBoolProperty: FieldSize, ByteOffset, ByteMask, FieldMask)
    char type[40];
    char name[60];
};
typedef bool (*PropCb)(UEContext* c, void* ctx, const PropInfo& p);   // false = abbrechen

static bool read_node(u64 f, u8* fh) {
    if (plat::proc_read(f, fh, 0x80)) return true;
    mem_zero(fh, 0x80);
    return plat::proc_read(f, fh, 0x50);
}

static void node_type(UEContext* c, const UELayout& L, const u8* fh, char* out, u32 cap) {
    out[0] = 0;
    if (L.model == PM_FFIELD) {
        const u64 fc = rd64(fh + L.fieldClass);
        if (canon8(fc)) ue_name(c, q32(fc), out, cap);
    } else {
        const u64 cls = rd64(fh + 0x10);
        if (canon8(cls)) ue_name(c, q32(cls + 0x18), out, cap);
    }
}

static void for_each_prop(UEContext* c, u64 strct, bool withSupers, PropCb cb, void* ctx) {
    for (int depth = 0; depth < 64 && canon8(strct); depth++) {
        u64 f = qptr(strct + c->L.structList);
        for (int k = 0; k < 4096 && canon8(f); k++) {
            u8 fh[0x80];
            if (!read_node(f, fh)) break;
            PropInfo pi;
            pi.field = f;
            pi.owner = strct;
            pi.offset = (i32)rd32(fh + c->L.propOffset);
            mem_copy(pi.sub, fh + (c->L.propStruct <= 0x7C ? c->L.propStruct : 0x7C), 4);
            node_type(c, c->L, fh, pi.type, sizeof(pi.type));
            ue_name(c, rd32(fh + c->L.fieldName), pi.name, sizeof(pi.name));
            if (!cb(c, ctx, pi)) return;
            f = rd64(fh + c->L.fieldNext);
        }
        if (!withSupers) break;
        strct = qptr(strct + c->L.structSuper);
    }
}

struct FindPropCtx { const char* want; i32 off; u64 field; };
static bool find_prop_cb(UEContext*, void* ctx, const PropInfo& p) {
    FindPropCtx* x = (FindPropCtx*)ctx;
    if (eq(p.name, x->want)) { x->off = p.offset; x->field = p.field; return false; }
    return true;
}
static i32 find_prop_offset(UEContext* c, u64 cls, const char* name) {
    FindPropCtx x = { name, -1, 0 };
    for_each_prop(c, cls, true, find_prop_cb, &x);
    return x.off;
}

// ================================================================ Diagnose (Rohdaten ins Log)

static void annotate(UEContext* c, u64 v, Fmt& f) {
    if (!canon8(v)) {
        char n[60];
        if (v && (v >> 32) == 0 && ue_name(c, (u32)v, n, sizeof(n))) { f_s(f, "  FName? '"); f_s(f, n); f_s(f, "'"); }
        return;
    }
    u8 h[0x30];
    if (!plat::proc_read(v, h, sizeof(h))) { f_s(f, "  (unlesbar)"); return; }
    char n1[60], n2[60];
    const u64 cls = rd64(h + 0x10);
    if (canon8(cls) && ue_name(c, rd32(h + 0x18), n1, sizeof(n1))) {
        n2[0] = 0;
        ue_name(c, q32(cls + 0x18), n2, sizeof(n2));
        f_s(f, "  UObject '");
        f_s(f, n1);
        f_s(f, "' (");
        f_s(f, n2);
        f_s(f, ")");
    }
    const u64 fc = rd64(h + 0x08);
    if (canon8(fc) && ue_name(c, q32(fc), n1, sizeof(n1))) {
        f_s(f, "  FField? ");
        f_s(f, n1);
        if (ue_name(c, rd32(h + 0x28), n2, sizeof(n2))) { f_s(f, " '"); f_s(f, n2); f_s(f, "'@28"); }
        if (ue_name(c, rd32(h + 0x20), n2, sizeof(n2))) { f_s(f, " '"); f_s(f, n2); f_s(f, "'@20"); }
    }
}

static void dump_block(UEContext* c, const char* title, u64 addr, u32 len) {
    Fmt f;
    f_init(f);
    f_s(f, "UE-Diagnose ");
    f_s(f, title);
    f_s(f, " @");
    f_x(f, addr);
    diag(c, f);
    u8 b[0xC0];
    if (len > sizeof(b)) len = sizeof(b);
    if (!plat::proc_read(addr, b, len)) { diags(c, "  (nicht lesbar)"); return; }
    for (u32 off = 0; off < len; off += 8) {
        f_init(f);
        f_s(f, "  +");
        f_x(f, off);
        f_s(f, " = ");
        f_x(f, rd64(b + off));
        annotate(c, rd64(b + off), f);
        diag(c, f);
    }
}

static void dump_layout(UEContext* c, u64 actorClass, u32 sc) {
    if (c->dumped) return;
    c->dumped = true;
    dump_block(c, "Klasse Actor", actorClass, 0xC0);
    if (!sc) return;
    for (u32 rel = 0x08; rel <= 0x10; rel += 8) {
        const u64 head = qptr(actorClass + sc + rel);
        if (!canon8(head)) continue;
        Fmt t;
        f_init(t);
        f_s(t, "erstes Element der Liste bei Actor+");
        f_x(t, sc + rel);
        dump_block(c, t.b, head, 0x80);
    }
}

// ================================================================ Kalibrierung

struct LayoutCand {
    u8 model;
    u8 listRel;        // Eigenschaftsliste relativ zu SuperStruct
    u8 cls, next, name;
    u8 nProp, nStruct;
    u8 prop[5];
    u8 strct[3];
    const char* label;
};
static const LayoutCand LAYOUTS[3] = {
    { PM_FFIELD,    0x10, 0x08, 0x20, 0x28, 5, 3, { 0x4C, 0x44, 0x48, 0x50, 0x54 }, { 0x78, 0x70, 0x80 }, "FField UE4.25-5.0" },
    { PM_FFIELD,    0x10, 0x08, 0x18, 0x20, 4, 3, { 0x44, 0x4C, 0x3C, 0x48, 0 },    { 0x70, 0x78, 0x68 }, "FField UE5.1+" },
    { PM_UPROPERTY, 0x08, 0x10, 0x28, 0x18, 4, 3, { 0x44, 0x4C, 0x40, 0x48, 0 },    { 0x70, 0x78, 0x68 }, "UProperty UE4.24-" },
};

struct WalkStats { u32 nodes, props, funcs, badType, badName; u32 offOk[5]; u64 structNode; };

static void walk_layout(UEContext* c, u64 strct, u32 sc, const LayoutCand& lc, i32 size, WalkStats* w) {
    mem_zero(w, sizeof(*w));
    UELayout L = c->L;
    L.model = lc.model;
    L.fieldClass = lc.cls;
    u64 f = qptr(strct + sc + lc.listRel);
    for (u32 k = 0; k < 64 && canon8(f); k++) {
        u8 fh[0x80];
        if (!read_node(f, fh)) break;
        char type[60], name[60];
        node_type(c, L, fh, type, sizeof(type));
        ue_name(c, rd32(fh + lc.name), name, sizeof(name));
        w->nodes++;
        if (ends_with(type, "Property")) {
            w->props++;
            for (u32 i = 0; i < lc.nProp; i++) {
                const i32 o = (i32)rd32(fh + lc.prop[i]);
                if (o >= 0x28 && o < size) w->offOk[i]++;
            }
            if (!w->structNode && eq(type, "StructProperty")) w->structNode = f;
        } else if (lc.model == PM_UPROPERTY && ends_with(type, "Function")) {
            w->funcs++;
        } else {
            w->badType++;
        }
        if (!name[0]) w->badName++;
        f = rd64(fh + lc.next);
    }
}

// Ergebnis: UES_READY, UES_WAITING (Klassen noch nicht aufgebaut) oder UES_FAILED
static UEStatus calibrate(UEContext* c) {
    u64 classClass = 0;
    for (u32 i = 0; i < c->objCount && !classClass; i++) {
        const UEObject& o = c->objs[i];
        if (o.cls != o.ptr) continue;
        char n[60];
        if (ue_name(c, o.name, n, sizeof(n)) && eq(n, "Class")) classClass = o.ptr;
    }
    if (!classClass) { diags(c, "Metaklasse 'Class' (noch) nicht gefunden"); return UES_WAITING; }

    u64 objectClass = 0, actorClass = 0;
    for (u32 i = 0; i < c->objCount && (!objectClass || !actorClass); i++) {
        const UEObject& o = c->objs[i];
        if (o.cls != classClass) continue;
        char n[60];
        if (!ue_name(c, o.name, n, sizeof(n))) continue;
        if (eq(n, "Object")) objectClass = o.ptr;
        else if (eq(n, "Actor")) actorClass = o.ptr;
    }
    if (!objectClass || !actorClass) { diags(c, "Klassen 'Object'/'Actor' (noch) nicht gefunden"); return UES_WAITING; }

    static const u32 superCands[4] = { 0x40, 0x30, 0x48, 0x38 };
    u32 sc = 0;
    for (u32 i = 0; i < 4 && !sc; i++)
        if (qptr(actorClass + superCands[i]) == objectClass && qptr(objectClass + superCands[i]) == 0) sc = superCands[i];
    if (!sc) {
        diags(c, "UStruct-Layout nicht erkannt (SuperStruct)");
        dump_layout(c, actorClass, 0);
        return UES_FAILED;
    }

    // Groesse: UObject ist 0x28 Bytes gross (PropertiesSize von 'Object')
    u32 sizeOff = 0;
    if (q32(objectClass + sc + 0x18) == 0x28) sizeOff = sc + 0x18;
    else if (q32(objectClass + sc + 0x10) == 0x28) sizeOff = sc + 0x10;
    i32 actorSize = 0;

    // alle Varianten durchprobieren und die mit den meisten gueltigen Eintraegen nehmen
    WalkStats best;
    mem_zero(&best, sizeof(best));
    i32 bestIdx = -1, bestScore = 0;
    u32 anyNodes = 0;
    WalkStats ws[3];
    for (u32 li = 0; li < 3; li++) {
        const LayoutCand& lc = LAYOUTS[li];
        const u32 so = sizeOff ? sizeOff : (lc.model == PM_FFIELD ? sc + 0x18 : sc + 0x10);
        i32 size = (i32)q32(actorClass + so);
        if (size < 0x80 || size > 0x10000) size = 0x10000;
        walk_layout(c, actorClass, sc, lc, size, &ws[li]);
        const WalkStats& w = ws[li];
        anyNodes += w.nodes;
        const bool ok = w.nodes >= 3 && w.props >= 3 && w.badType * 4 <= w.nodes && w.badName * 2 <= w.nodes;
        const i32 score = (i32)(w.props + w.funcs) * 2 - (i32)(w.badType + w.badName);
        if (ok && score > bestScore) { bestScore = score; bestIdx = (i32)li; best = w; actorSize = size; }
    }

    if (bestIdx < 0) {
        if (anyNodes == 0) {
            c->waitCount++;
            if (c->waitCount < WAIT_LIMIT) { diags(c, "Klassen noch nicht aufgebaut (Spiel startet noch)"); return UES_WAITING; }
        }
        Fmt f;
        f_init(f);
        f_s(f, "UE: Eigenschafts-Layout nicht erkannt (SuperStruct ");
        f_x(f, sc);
        for (u32 li = 0; li < 3; li++) {
            f_s(f, li ? "; " : ": ");
            f_s(f, LAYOUTS[li].label);
            f_s(f, " ");
            f_u(f, ws[li].nodes);
            f_s(f, "/");
            f_u(f, ws[li].props);
            f_s(f, "/");
            f_u(f, ws[li].badType);
            f_s(f, "/");
            f_u(f, ws[li].badName);
        }
        f_s(f, " [Eintraege/Eigenschaften/Typ falsch/Name fehlt])");
        diag(c, f);
        dump_layout(c, actorClass, sc);
        return UES_FAILED;
    }

    const LayoutCand& lc = LAYOUTS[bestIdx];
    c->L.model = lc.model;
    c->L.structSuper = sc;
    c->L.structList = sc + lc.listRel;
    c->L.structSize = sizeOff ? sizeOff : (lc.model == PM_FFIELD ? sc + 0x18 : sc + 0x10);
    c->L.fieldClass = lc.cls;
    c->L.fieldNext = lc.next;
    c->L.fieldName = lc.name;
    u32 bp = 0;
    for (u32 i = 1; i < lc.nProp; i++)
        if (best.offOk[i] > best.offOk[bp]) bp = i;
    c->L.propOffset = lc.prop[bp];
    c->L.propStruct = lc.strct[0];
    c->layoutOk = true;   // fuer class_is/for_each_prop
    mem_zero(c->classes, (u64)CLASS_CAP * sizeof(ClassSlot));   // Cache mit endgueltigem Layout neu fuellen
    mem_zero(c->hpc, (u64)HPC_CAP * sizeof(HPClass));
    c->hpeCount = 0;

    // FStructProperty::Struct pruefen: muss auf ein UScriptStruct zeigen (z. B. PrimaryActorTick)
    bool structOk = false;
    if (best.structNode) {
        for (u32 i = 0; i < lc.nStruct && !structOk; i++) {
            const u64 st = qptr(best.structNode + lc.strct[i]);
            if (canon8(st) && class_is(c, qptr(st + 0x10), "ScriptStruct")) { c->L.propStruct = lc.strct[i]; structOk = true; }
        }
    }
    c->classClass = classClass;

    Fmt f;
    f_init(f);
    f_s(f, "UE: Layout OK (");
    f_s(f, lc.label);
    f_s(f, ", SuperStruct ");
    f_x(f, c->L.structSuper);
    f_s(f, ", Liste ");
    f_x(f, c->L.structList);
    f_s(f, ", Groesse ");
    f_x(f, c->L.structSize);
    f_s(f, ", Offset_Internal ");
    f_x(f, c->L.propOffset);
    f_s(f, ", Struct ");
    f_x(f, c->L.propStruct);
    f_s(f, structOk ? "" : "?");
    f_s(f, ", Actor: ");
    f_u(f, best.props);
    f_s(f, " Eigenschaften, ");
    f_x(f, (u64)actorSize);
    f_s(f, " Bytes; ");
    f_u(f, c->objCount);
    f_s(f, " Objekte in ");
    f_u(f, c->lastLoadMs);
    f_s(f, " ms gelesen)");
    diag(c, f);
    return UES_READY;
}

// ================================================================ Oeffentlich: Start

UEContext* ue_create(const ModuleInfo& m, DiagFn d, void* dctx) {
    UEContext* c = (UEContext*)plat::mem_alloc(sizeof(UEContext));
    if (!c) return nullptr;
    mem_zero(c, sizeof(UEContext));
    c->m = m;
    c->diag = d;
    c->diagCtx = dctx;
    c->names = (NameSlot*)plat::mem_alloc((u64)NAME_CAP * sizeof(NameSlot));
    c->classes = (ClassSlot*)plat::mem_alloc((u64)CLASS_CAP * sizeof(ClassSlot));
    c->buf = (u8*)plat::mem_alloc(MU_CHUNK);
    c->pageOk = (u8*)plat::mem_alloc(MU_CHUNK / MU_PAGE);
    c->spanBuf = (u8*)plat::mem_alloc(SPAN_MAX + 0x100);
    c->hpc = (HPClass*)plat::mem_alloc((u64)HPC_CAP * sizeof(HPClass));
    c->hpe = (HPEntry*)plat::mem_alloc((u64)HPE_CAP * sizeof(HPEntry));
    c->jobj = (JObj*)plat::mem_alloc(JMAX * sizeof(JObj));
    c->jTmp = (u8*)plat::mem_alloc(JSIZE);
    if (!c->names || !c->classes || !c->buf || !c->pageOk || !c->spanBuf || !c->hpc || !c->hpe || !c->jobj || !c->jTmp) {
        ue_destroy(c);
        return nullptr;
    }
    mem_zero(c->names, (u64)NAME_CAP * sizeof(NameSlot));
    mem_zero(c->classes, (u64)CLASS_CAP * sizeof(ClassSlot));
    mem_zero(c->hpc, (u64)HPC_CAP * sizeof(HPClass));
    mem_zero(c->jobj, JMAX * sizeof(JObj));
    c->L.nameLenShift = 6;
    c->L.itemSize = 24;
    c->status = UES_SEARCHING;
    return c;
}

static void journal_free(UEContext* c);

void ue_destroy(UEContext* c) {
    if (!c) return;
    if (c->jobj) journal_free(c);
    plat::mem_free(c->hpc);
    plat::mem_free(c->hpe);
    plat::mem_free(c->jobj);
    plat::mem_free(c->jTmp);
    plat::mem_free(c->names);
    plat::mem_free(c->classes);
    plat::mem_free(c->buf);
    plat::mem_free(c->pageOk);
    plat::mem_free(c->spanBuf);
    plat::mem_free(c->sortKey);
    plat::mem_free(c->sortVal);
    plat::mem_free(c->objs);
    plat::mem_free(c->objItemFlags);
    plat::mem_free(c->mapKey);
    plat::mem_free(c->mapVal);
    plat::mem_free(c->rStart);
    plat::mem_free(c->rEnd);
    plat::mem_free(c);
}

bool ue_ready(const UEContext* c) { return c && c->namesOk && c->objectsOk && c->layoutOk; }
UEStatus ue_status(const UEContext* c) { return c ? c->status : UES_SEARCHING; }

bool ue_init(UEContext* c) {
    if (ue_ready(c)) { c->status = UES_READY; return true; }
    if (!c->namesOk || !c->objectsOk) {
        u64 n = 0;
        u8* d = read_data(c, &n);
        if (!d) { diags(c, ".data-Bereich nicht lesbar"); c->status = UES_SEARCHING; return false; }
        const u64 base = c->m.dataBegin & ~(MU_PAGE - 1);
        Fmt f;
        f_init(f);
        f_s(f, "UE: durchsuche .data ");
        f_x(f, base);
        f_s(f, " (");
        f_u(f, n >> 20);
        f_s(f, " MB)");
        diag(c, f);
        if (!c->namesOk) c->namesOk = find_name_pool(c, d, n, base);
        if (!c->objectsOk) c->objectsOk = find_object_array(c, d, n, base);
        plat::mem_free(d);
        if (!c->namesOk || !c->objectsOk) { c->status = UES_SEARCHING; return false; }
    }
    refresh_name_blocks(c, true);
    if (!ue_load_objects(c)) { diags(c, "Objekttabelle leer"); c->status = UES_SEARCHING; return false; }
    c->status = calibrate(c);
    return c->status == UES_READY;
}

// ================================================================ Leben der Spielfigur finden

static bool is_excluded_word(const char* n) {
    static const char* const bad[] = {
        "max", "peak", "regen", "recover", "rate", "delay", "percent", "pct", "ratio", "scale", "mult",
        "modif", "threshold", "bonus", "damage", "cooldown", "time", "duration", "speed", "segment",
        "chunk", "default", "initial", "start", "base", "min", "limit", "cap", "bar", "widget",
        "display", "lerp", "target", "prev", "last", "old", "delta", "change", "debug", "cost",
        "visual", "ui", "hud", "anim", "fx", "sound", "audio",
        // v2.2: Werte, die kein aktuelles Leben sind (im echten Spiel: HealthFractionOnRevive)
        "revive", "fraction", "respawn", "downed", "gain", "restore", "factor", "drain", "loss", "lost",
        "missing", "fill" };
    for (u32 i = 0; i < sizeof(bad) / sizeof(bad[0]); i++)
        if (contains_ci(n, bad[i])) return true;
    return false;
}
// Klasse (oder Oberklasse) heisst z. B. "...HealthComponent" - aber nicht "...HealthBar..." o. ae.
static bool is_health_class(UEContext* c, u64 cls) {
    for (int depth = 0; depth < 64 && cls; depth++) {
        ClassSlot* s = class_info(c, cls);
        if (!s) return false;
        char n[60];
        if (ue_name(c, s->name, n, sizeof(n)) && contains_ci(n, "health") && !is_excluded_word(n)) return true;
        cls = s->super;
    }
    return false;
}
static bool is_health_name(const char* n) {
    const bool h = contains_ci(n, "health") || eq_ci(n, "hp") || contains_ci(n, "hitpoint");
    return h && !is_excluded_word(n);
}
static bool is_max_health_name(const char* n) {
    return contains_ci(n, "health") && (contains_ci(n, "max") || contains_ci(n, "peak")) &&
           !contains_ci(n, "regen") && !contains_ci(n, "rate") && !contains_ci(n, "delay") && !contains_ci(n, "percent") &&
           !contains_ci(n, "fraction") && !contains_ci(n, "revive") && !contains_ci(n, "mult") && !contains_ci(n, "bonus");
}
// In einer Klasse mit "Health" im Namen (z. B. HealthComponent) heisst der Wert oft nur "Current"/"Value"
static bool is_value_like(const char* n) {
    const bool v = contains_ci(n, "current") || eq_ci(n, "value") || eq_ci(n, "amount") || eq_ci(n, "points") ||
                   eq_ci(n, "hp") || eq_ci(n, "life");
    return v && !is_excluded_word(n);
}
static bool is_max_like(const char* n) {
    return eq_ci(n, "max") || eq_ci(n, "maxvalue") || eq_ci(n, "maximum") || eq_ci(n, "maxamount") ||
           eq_ci(n, "maxpoints") || eq_ci(n, "maxhp") || eq_ci(n, "peak") || eq_ci(n, "peakvalue");
}
static bool is_value_name(const char* n) {   // Felder innerhalb eines Health-Structs
    if (eq_ci(n, "BaseValue")) return true;  // GAS: FGameplayAttributeData::BaseValue
    return !is_excluded_word(n);
}
static bool struct_has_health_name(UEContext* c, u64 st) {
    char sn[60];
    return canon8(st) && ue_name(c, q32(st + 0x18), sn, sizeof(sn)) && contains_ci(sn, "health") && !is_excluded_word(sn);
}

// ---------------------------------------------------------------- Klassen-Cache: Health-Eigenschaften je Klasse

static void hp_push(UEContext* c, HPClass* hc, u32 off, u8 type, u8 isMax, const char* a, const char* b) {
    if (c->hpeCount >= HPE_CAP || hc->count >= 64) return;
    for (u32 i = hc->first; i < hc->first + hc->count; i++)
        if (c->hpe[i].off == off) return;
    HPEntry& e = c->hpe[c->hpeCount++];
    hc->count++;
    e.off = off;
    e.type = type;
    e.isMax = isMax;
    str_copy(e.desc, a, sizeof(e.desc));
    if (b) { str_cat(e.desc, ".", sizeof(e.desc)); str_cat(e.desc, b, sizeof(e.desc)); }
}

struct HPInner { UEContext* c; HPClass* hc; u32 base; const char* outer; u8 mode; bool done; };   // mode 0 Werte, 1 Maximum, 2 nur wertartige Namen
static bool hp_inner_cb(UEContext* c, void* ctx, const PropInfo& p) {
    HPInner* x = (HPInner*)ctx;
    if (!eq(p.type, "FloatProperty") || p.offset < 0 || p.offset > 0x100) return true;
    const u32 off = x->base + (u32)p.offset;
    if (x->mode == 1) {
        if (eq_ci(p.name, "CurrentValue") || eq_ci(p.name, "Current") || eq_ci(p.name, "Value") || !is_excluded_word(p.name)) {
            hp_push(c, x->hc, off, VT_F32, 1, x->outer, p.name);
            return false;
        }
        return true;
    }
    if (is_max_health_name(p.name) || is_max_like(p.name)) { hp_push(c, x->hc, off, VT_F32, 1, x->outer, p.name); return true; }
    const bool ok = x->mode == 0 ? is_value_name(p.name) : (is_health_name(p.name) || is_value_like(p.name));
    if (ok) hp_push(c, x->hc, off, VT_F32, 0, x->outer, p.name);
    return true;
}

struct HPBuild { HPClass* hc; bool healthClass; };
static bool hp_build_cb(UEContext* c, void* ctx, const PropInfo& p) {
    HPBuild* b = (HPBuild*)ctx;
    if (p.offset < 0x28 || p.offset > 0x100000) return true;
    const bool isFloat = eq(p.type, "FloatProperty");
    const bool isInt = eq(p.type, "IntProperty");
    const bool isStruct = eq(p.type, "StructProperty");
    if (!isFloat && !isInt && !isStruct) return true;
    const u64 st = isStruct ? qptr(p.field + c->L.propStruct) : 0;
    if (isStruct && (!canon8(st) || !class_is(c, qptr(st + 0x10), "ScriptStruct"))) return true;

    if (is_max_health_name(p.name) || (b->healthClass && is_max_like(p.name))) {
        if (isFloat) hp_push(c, b->hc, (u32)p.offset, VT_F32, 1, p.name, nullptr);
        else if (isStruct) {
            HPInner x = { c, b->hc, (u32)p.offset, p.name, 1, false };
            for_each_prop(c, st, true, hp_inner_cb, &x);
        }
        return true;
    }
    const bool byName = is_health_name(p.name) || (b->healthClass && is_value_like(p.name));
    if (isFloat || isInt) {
        if (byName) hp_push(c, b->hc, (u32)p.offset, isFloat ? VT_F32 : VT_I32, 0, p.name, nullptr);
        return true;
    }
    if (byName || struct_has_health_name(c, st)) {
        HPInner x = { c, b->hc, (u32)p.offset, p.name, 0, false };
        for_each_prop(c, st, true, hp_inner_cb, &x);
    } else if (b->healthClass) {   // Struct in einer Health-Klasse: nur Felder mit Health-/Wert-Namen
        HPInner x = { c, b->hc, (u32)p.offset, p.name, 2, false };
        for_each_prop(c, st, true, hp_inner_cb, &x);
    }
    return true;
}

static HPClass* hp_class(UEContext* c, u64 cls) {
    ClassSlot* cs = class_info(c, cls);
    if (!cs) return nullptr;
    const u32 h = (u32)(((cls >> 4) * 2654435761ull) & (HPC_CAP - 1));
    HPClass* slot = nullptr;
    for (u32 probe = 0; probe < 64; probe++) {
        HPClass& e = c->hpc[(h + probe) & (HPC_CAP - 1)];
        if (e.cls == cls && e.name == cs->name) return &e;
        if (e.cls == cls || e.cls == 0) { slot = &e; break; }   // neu oder veraltet (Klasse ersetzt)
    }
    if (!slot || c->hpeCount + 64 > HPE_CAP) return nullptr;
    slot->cls = cls;
    slot->name = cs->name;
    slot->first = c->hpeCount;
    slot->count = 0;
    slot->healthClass = is_health_class(c, cls) ? 1 : 0;
    HPBuild b = { slot, slot->healthClass != 0 };
    for_each_prop(c, cls, true, hp_build_cb, &b);
    return slot;
}

// ---------------------------------------------------------------- Diagnose: Datenmodell

static bool is_engine_base(const char* n) {
    static const char* const base[] = {
        "Object", "Actor", "Pawn", "Character", "Controller", "PlayerController", "PlayerState", "Info",
        "ActorComponent", "SceneComponent", "PrimitiveComponent", "MeshComponent", "SkinnedMeshComponent",
        "SkeletalMeshComponent", "StaticMeshComponent", "MovementComponent", "NavMovementComponent",
        "PawnMovementComponent", "CharacterMovementComponent", "ShapeComponent", "CapsuleComponent" };
    for (u32 i = 0; i < sizeof(base) / sizeof(base[0]); i++)
        if (eq(n, base[i])) return true;
    return false;
}

struct DumpCtx { UEContext* c; u64 obj; Fmt* f; u32 count; u32 maxCount; bool bools; };
static bool dump_prop_cb(UEContext* c, void* ctx, const PropInfo& p) {
    DumpCtx* d = (DumpCtx*)ctx;
    const bool fl = eq(p.type, "FloatProperty"), in = eq(p.type, "IntProperty"), st = eq(p.type, "StructProperty");
    const bool bo = d->bools && eq(p.type, "BoolProperty");
    const bool other = eq(p.type, "DoubleProperty") || eq(p.type, "ByteProperty") || eq(p.type, "UInt32Property") ||
                       eq(p.type, "Int64Property") || eq(p.type, "Int16Property") || eq(p.type, "UInt16Property");
    if (!fl && !in && !st && !other && !bo) return true;
    if (d->count >= d->maxCount) return false;
    d->count++;
    Fmt& f = *d->f;
    if (f.n > 230) {
        diag(c, f);
        f_init(f);
        f_s(f, "      ");
    }
    f_s(f, " ");
    f_s(f, p.name);
    if (fl || in) {
        u32 v = 0;
        plat::proc_read(d->obj + (u64)p.offset, &v, 4);
        f_s(f, "=");
        if (fl) f_f(f, bits_f32(v)); else f_i(f, (i32)v);
    } else if (bo) {
        u8 b = 0;
        const u8 mask = p.sub[3] ? p.sub[3] : (p.sub[2] ? p.sub[2] : 1);
        plat::proc_read(d->obj + (u64)p.offset + p.sub[1], &b, 1);
        f_s(f, (b & mask) ? "=1" : "=0");
    } else if (st) {
        char sn[60];
        const u64 s = qptr(p.field + c->L.propStruct);
        f_s(f, ":");
        if (canon8(s) && ue_name(c, q32(s + 0x18), sn, sizeof(sn))) f_s(f, sn); else f_s(f, "Struct");
    } else {
        f_s(f, ":");
        f_s(f, p.type);
    }
    f_s(f, "@");
    f_x(f, (u64)(u32)p.offset);
    return true;
}

static void dump_object(UEContext* c, u64 obj, const char* prefix, u32 maxProps, bool bools) {
    u64 cls = qptr(obj + 0x10);
    char cn[60];
    class_name(c, cls, cn, sizeof(cn));
    Fmt f;
    f_init(f);
    f_s(f, prefix);
    f_s(f, cn);
    f_s(f, " @");
    f_x(f, obj);
    f_s(f, ":");
    DumpCtx d = { c, obj, &f, 0, maxProps, bools };
    for (int depth = 0; depth < 16 && canon8(cls); depth++) {
        char nm[60];
        class_name(c, cls, nm, sizeof(nm));
        if (is_engine_base(nm)) break;
        f_s(f, " [");
        f_s(f, nm);
        f_s(f, "]");
        for_each_prop(c, cls, false, dump_prop_cb, &d);
        ClassSlot* s = class_info(c, cls);
        cls = s ? s->super : 0;
    }
    diag(c, f);
}

void ue_dump_object(UEContext* c, u64 obj) {
    if (!ue_ready(c) || !canon8(obj)) return;
    dump_object(c, obj, "UE-Objekt ", 120, true);
}

static void dump_candidates(UEContext* c, const u64* cand, u32 n) {
    diags(c, "Keine Health-Eigenschaft gefunden. Zahlenwerte der Spielfigur und ihrer Unterobjekte:");
    for (u32 k = 0; k < n && k < 48; k++) dump_object(c, cand[k], "  ", 40, false);
}

// ---------------------------------------------------------------- Suche

static bool is_widget(UEContext* c, u64 cls) {
    ClassSlot* cs = class_info(c, cls);
    if (!cs) return false;
    if (cs->isWidget >= 0) return cs->isWidget != 0;
    bool complete = true;
    const bool w = class_is_ex(c, cls, "Widget", &complete) || class_is_ex(c, cls, "WidgetTree", &complete);
    if (w || complete) cs->isWidget = w ? 1 : 0;
    return w;
}

u32 ue_find_player_health(UEContext* c, UEHealth* out, u32 maxOut, UEPlayer* player) {
    if (player) mem_zero(player, sizeof(*player));
    if (!ue_ready(c)) return 0;
    refresh_name_blocks(c, true);
    if (!ue_load_objects(c)) { diags(c, "Objekttabelle leer"); return 0; }
    const u64 loadMs = c->lastLoadMs;

    // 1) PlayerController finden (lokale bevorzugt)
    struct PC { u64 obj, pawn, ps; u32 offPawn, offPS; bool local; };
    PC pcs[16];
    u32 npc = 0;
    u64 sig = 0x9E3779B97F4A7C15ull;
    for (u32 i = 0; i < c->objCount && npc < 16; i++) {
        const UEObject& o = c->objs[i];
        if (o.flags & (RF_ClassDefaultObject | RF_ArchetypeObject)) continue;
        if (c->objItemFlags[i] & (IF_Unreachable | IF_PendingKill)) continue;
        ClassSlot* cs = class_info(c, o.cls);
        if (!cs) continue;
        i8 isPC = cs->isPC;
        if (isPC < 0) {
            bool complete = true;
            isPC = class_is_ex(c, o.cls, "PlayerController", &complete) ? 1 : 0;
            if (isPC || complete) cs->isPC = isPC;
        }
        if (!isPC) continue;
        PC p;
        mem_zero(&p, sizeof(p));
        p.obj = o.ptr;
        const i32 offAck = find_prop_offset(c, o.cls, "AcknowledgedPawn");
        const i32 offPawn = find_prop_offset(c, o.cls, "Pawn");
        const i32 offPS = find_prop_offset(c, o.cls, "PlayerState");
        const i32 offPlayer = find_prop_offset(c, o.cls, "Player");
        if (offAck > 0) { p.pawn = qptr(o.ptr + offAck); p.offPawn = (u32)offAck; }
        if (!canon8(p.pawn) && offPawn > 0) { p.pawn = qptr(o.ptr + offPawn); p.offPawn = (u32)offPawn; }
        if (!canon8(p.pawn)) p.pawn = 0;
        if (offPS > 0) { p.ps = qptr(o.ptr + offPS); p.offPS = (u32)offPS; }
        if (!canon8(p.ps)) p.ps = 0;
        if (offPlayer > 0) {
            const u64 pl = qptr(o.ptr + offPlayer);
            if (canon8(pl)) p.local = class_is(c, qptr(pl + 0x10), "LocalPlayer");
        }
        sig = (sig ^ p.obj ^ (p.pawn << 1) ^ (p.ps << 2) ^ (p.local ? 1 : 0)) * 0x100000001B3ull;
        pcs[npc++] = p;
    }
    const bool logIt = sig != c->lastSig;
    c->lastSig = sig;
    if (logIt) {
        for (u32 i = 0; i < npc; i++) {
            char cn[60], pn[60];
            class_name(c, qptr(pcs[i].obj + 0x10), cn, sizeof(cn));
            if (pcs[i].pawn) class_name(c, qptr(pcs[i].pawn + 0x10), pn, sizeof(pn)); else str_copy(pn, "-", sizeof(pn));
            Fmt f;
            f_init(f);
            f_s(f, "UE: PlayerController ");
            f_s(f, cn);
            f_s(f, pcs[i].local ? " (lokal)" : "");
            f_s(f, " -> Pawn ");
            f_s(f, pn);
            f_s(f, " ");
            f_x(f, pcs[i].pawn);
            f_s(f, ", PlayerState ");
            f_x(f, pcs[i].ps);
            diag(c, f);
        }
    }
    if (!npc) {
        if (logIt) {
            Fmt f;
            f_init(f);
            f_s(f, "UE: kein PlayerController (Hauptmenue/Ladebildschirm?), ");
            f_u(f, c->objCount);
            f_s(f, " Objekte (");
            f_u(f, loadMs);
            f_s(f, " ms)");
            diag(c, f);
        }
        c->lastHits = 0;
        return 0;
    }
    bool anyLocal = false;
    for (u32 i = 0; i < npc; i++)
        if (pcs[i].local) anyLocal = true;

    // lokalen Spieler merken (auch ohne Spielfigur: dann ist man im Menue)
    u32 sel = 0xFFFFFFFFu;
    for (u32 i = 0; i < npc && sel == 0xFFFFFFFFu; i++)
        if ((!anyLocal || pcs[i].local) && pcs[i].pawn) sel = i;
    for (u32 i = 0; i < npc && sel == 0xFFFFFFFFu; i++)
        if (!anyLocal || pcs[i].local) sel = i;
    if (sel == 0xFFFFFFFFu) sel = 0;
    const PC& me = pcs[sel];
    if (player) {
        player->controller = me.obj;
        player->controllerVtable = qptr(me.obj);
        player->pawn = me.pawn;
        player->playerState = me.ps;
        player->offPawn = me.offPawn;
        player->offPlayerState = me.offPS;
    }
    const bool pawnIsChar = me.pawn && class_is(c, qptr(me.pawn + 0x10), "Character");
    if (player) player->pawnIsCharacter = pawnIsChar;
    if (!me.pawn && !me.ps) {
        if (logIt) diags(c, "PlayerController ohne Spielfigur (Hauptmenue/Ladebildschirm)");
        c->lastHits = 0;
        return 0;
    }

    // 2) Kandidatenobjekte: Spielfigur, PlayerState, PlayerController und alles, was ihnen gehoert
    //    (Outer-Kette: Komponenten, AttributeSets, deren Unterobjekte). Keine UI-Widgets.
    u64* cand = (u64*)plat::mem_alloc(MAX_CAND * 8ull);
    u8* cdepth = (u8*)plat::mem_alloc(MAX_CAND);
    if (!cand || !cdepth) { plat::mem_free(cand); plat::mem_free(cdepth); return 0; }
    u32 nCand = 0;
    const u64 roots[3] = { me.pawn, me.ps, me.obj };
    const u32 rootDepth[3] = { 3, 3, 1 };
    for (u32 r = 0; r < 3; r++)
        if (roots[r]) { cand[nCand] = roots[r]; cdepth[nCand] = 0; nCand++; }
    if (map_build(c)) {
        for (u32 d = 1; d <= 3 && nCand < MAX_CAND; d++) {          // nach Tiefe sortiert einsammeln
            for (u32 i = 0; i < c->objCount && nCand < MAX_CAND; i++) {
                const UEObject& o = c->objs[i];
                if (o.flags & (RF_ClassDefaultObject | RF_ArchetypeObject)) continue;
                if (c->objItemFlags[i] & (IF_Unreachable | IF_PendingKill)) continue;
                u64 up = o.outer;
                for (u32 k = 1; k < d && up; k++) {
                    const i32 j = map_find(c, up);
                    up = j >= 0 ? c->objs[j].outer : 0;
                }
                if (!up) continue;
                bool hit = false;
                for (u32 r = 0; r < 3 && !hit; r++)
                    if (roots[r] && up == roots[r] && d <= rootDepth[r]) hit = true;
                if (!hit || o.ptr == me.pawn || o.ptr == me.ps || o.ptr == me.obj) continue;
                if (is_widget(c, o.cls)) continue;
                cand[nCand] = o.ptr;
                cdepth[nCand] = (u8)d;
                nCand++;
            }
        }
    }

    // 3) Eigenschaften der Kandidaten nach Namen durchsuchen (Liste je Klasse nur einmal ermitteln)
    u32 nOut = 0;
    for (u32 k = 0; k < nCand && nOut < maxOut; k++) {
        const u64 obj = cand[k];
        const u64 cls = qptr(obj + 0x10);
        if (!canon8(cls)) continue;
        HPClass* hc = hp_class(c, cls);
        if (!hc || !hc->count) continue;
        u32 maxBits = 0;
        bool maxFound = false;
        for (u32 e = hc->first; e < hc->first + hc->count && !maxFound; e++) {
            if (!c->hpe[e].isMax) continue;
            u32 v = 0;
            if (plat::proc_read(obj + c->hpe[e].off, &v, 4) && value_plausible_old(VT_F32, v)) { maxBits = v; maxFound = true; }
        }
        char cn[60];
        class_name(c, cls, cn, sizeof(cn));
        const u64 vt = qptr(obj);
        const u64 outer = qptr(obj + 0x20);
        const u64 ovt = canon8(outer) ? qptr(outer) : 0;
        for (u32 e = hc->first; e < hc->first + hc->count && nOut < maxOut; e++) {
            const HPEntry& he = c->hpe[e];
            if (he.isMax) continue;
            u32 v = 0;
            if (!plat::proc_read(obj + he.off, &v, 4) || !value_plausible_old((VType)he.type, v)) continue;
            UEHealth& h = out[nOut];
            mem_zero(&h, sizeof(h));
            h.addr = obj + he.off;
            h.owner = obj;
            h.vtable = vt;
            h.outerVtable = ovt;
            h.type = he.type;
            h.value = v;
            h.target = v;
            if (maxFound && h.type == VT_F32 && value_greater(VT_F32, maxBits, v) &&
                bits_f32(maxBits) <= bits_f32(v) * 50.0f + 1000.0f)
                h.target = maxBits;
            str_copy(h.desc, cn, sizeof(h.desc));
            str_cat(h.desc, ".", sizeof(h.desc));
            str_cat(h.desc, he.desc, sizeof(h.desc));
            if (logIt) {
                Fmt f;
                f_init(f);
                f_s(f, "UE: Treffer ");
                f_s(f, h.desc);
                f_s(f, " @");
                f_x(f, h.addr);
                f_s(f, " = ");
                if (h.type == VT_F32) f_f(f, bits_f32(h.value)); else f_i(f, (i32)h.value);
                f_s(f, " (Ziel ");
                if (h.type == VT_F32) f_f(f, bits_f32(h.target)); else f_i(f, (i32)h.target);
                f_s(f, ")");
                diag(c, f);
            }
            nOut++;
        }
    }
    const bool logSum = logIt || nOut != c->lastHits;
    c->lastHits = nOut;
    if (logSum) {
        Fmt f;
        f_init(f);
        f_s(f, "UE: ");
        f_u(f, c->objCount);
        f_s(f, " Objekte (");
        f_u(f, loadMs);
        f_s(f, " ms), ");
        f_u(f, npc);
        f_s(f, " PlayerController, ");
        f_u(f, nCand);
        f_s(f, " Kandidatenobjekte, ");
        f_u(f, nOut);
        f_s(f, " Health-Werte");
        diag(c, f);
    }
    if (!nOut && pawnIsChar && c->dumpedPawn != me.pawn) {
        c->dumpedPawn = me.pawn;
        dump_candidates(c, cand, nCand);
    }
    plat::mem_free(cand);
    plat::mem_free(cdepth);
    return nOut;
}

bool ue_player_changed(UEContext* c, const UEPlayer* p) {
    (void)c;
    if (!p->controller) return true;
    if (qptr(p->controller) != p->controllerVtable) return true;
    if (p->offPawn) {
        u64 pawn = qptr(p->controller + p->offPawn);
        if (!canon8(pawn)) pawn = 0;
        if (pawn != p->pawn) return true;
    }
    if (p->offPlayerState) {
        u64 ps = qptr(p->controller + p->offPlayerState);
        if (!canon8(ps)) ps = 0;
        if (ps != p->playerState) return true;
    }
    return false;
}

// ================================================================ Objektbereiche

u64 ue_object_ranges(UEContext* c, const u64** starts, const u64** ends) {
    if (!c->rangesValid) {
        plat::mem_free(c->rStart);
        plat::mem_free(c->rEnd);
        c->rStart = (u64*)plat::mem_alloc((u64)c->objCount * 8 + 8);
        c->rEnd = (u64*)plat::mem_alloc((u64)c->objCount * 8 + 8);
        c->rCount = 0;
        if (!c->rStart || !c->rEnd) return 0;
        for (u32 i = 0; i < c->objCount; i++) {
            ClassSlot* cs = class_info(c, c->objs[i].cls);
            if (!cs || cs->size < 0x28 || cs->size > 0x400000) continue;
            c->rStart[c->rCount] = c->objs[i].ptr;
            c->rEnd[c->rCount] = c->objs[i].ptr + (u64)cs->size;
            c->rCount++;
        }
        sort_pairs(c->rStart, c->rEnd, c->rCount);
        c->rangesValid = true;
    }
    *starts = c->rStart;
    *ends = c->rEnd;
    return c->rCount;
}

// ================================================================ v2.2: Unverwundbar-Schalter, Kopien, Journal

struct FindBoolCtx { const char* want; i32 off; u8 sub[4]; bool found; };
static bool find_bool_cb(UEContext*, void* ctx, const PropInfo& p) {
    FindBoolCtx* x = (FindBoolCtx*)ctx;
    if (eq(p.type, "BoolProperty") && eq(p.name, x->want)) {
        x->off = p.offset;
        mem_copy(x->sub, p.sub, 4);
        x->found = true;
        return false;
    }
    return true;
}

bool ue_find_bool(UEContext* c, u64 obj, const char* name, u64* byteAddr, u8* mask) {
    if (!ue_ready(c) || !canon8(obj)) return false;
    FindBoolCtx x;
    mem_zero(&x, sizeof(x));
    x.want = name;
    x.off = -1;
    for_each_prop(c, qptr(obj + 0x10), true, find_bool_cb, &x);
    // FBoolProperty: FieldSize (1..8), ByteOffset (0..7), ByteMask, FieldMask
    if (!x.found || x.off < 0x28 || x.sub[0] < 1 || x.sub[0] > 8 || x.sub[1] > 7) return false;
    const u8 m = x.sub[3] ? x.sub[3] : (x.sub[2] ? x.sub[2] : 1);
    *byteAddr = obj + (u64)x.off + x.sub[1];
    *mask = m;
    return true;
}

// Name der reflektierten Eigenschaft an einem Offset (auch "Struct+0x8")
struct PropAtCtx { u32 off; char* out; u32 cap; bool found; };
static bool prop_at_cb(UEContext* c, void* ctx, const PropInfo& p) {
    PropAtCtx* x = (PropAtCtx*)ctx;
    if (p.offset < 0) return true;
    const u32 po = (u32)p.offset;
    if (po == x->off && !eq(p.type, "StructProperty")) {
        str_copy(x->out, p.name, x->cap);
        x->found = true;
        return false;
    }
    if (eq(p.type, "StructProperty") && x->off >= po) {
        const u64 st = qptr(p.field + c->L.propStruct);
        const u32 sz = canon8(st) ? q32(st + c->L.structSize) : 0;
        if (sz && sz < 0x1000 && x->off < po + sz) {
            Fmt f;
            f_init(f);
            f_s(f, p.name);
            f_s(f, "+");
            f_x(f, x->off - po);
            str_copy(x->out, f.b, x->cap);
            x->found = true;
            return false;
        }
    }
    return true;
}
static bool prop_name_at(UEContext* c, u64 cls, u32 off, char* out, u32 cap) {
    out[0] = 0;
    PropAtCtx x = { off, out, cap, false };
    for_each_prop(c, cls, true, prop_at_cb, &x);
    return x.found;
}

static u32 obj_size(UEContext* c, u64 obj) {
    ClassSlot* cs = class_info(c, qptr(obj + 0x10));
    u32 size = cs && cs->size > 0 ? (u32)cs->size : 0x400;
    if (size < 0x30) size = 0x30;
    if (size > JSIZE) size = JSIZE;
    return size;
}

static inline float fabs_f(float x) { return x < 0 ? -x : x; }

u32 ue_find_copies(UEContext* c, const u64* objs, u32 nObjs, u32 vBits, const u64* exclude, u32 nEx, UECopy* out, u32 maxOut) {
    return ue_find_copies_range(c, objs, nObjs, vBits, vBits, exclude, nEx, out, maxOut);
}

u32 ue_find_copies_range(UEContext* c, const u64* objs, u32 nObjs, u32 aBits, u32 bBits, const u64* exclude, u32 nEx,
                         UECopy* out, u32 maxOut) {
    if (!ue_ready(c)) return 0;
    float lo = bits_f32(aBits), hi = bits_f32(bBits);
    if (!f32_finite(lo) || !f32_finite(hi)) return 0;
    if (lo > hi) { const float t = lo; lo = hi; hi = t; }
    if (lo < 1.0f || hi > 1e7f) return 0;
    const float v = hi;
    float tol = v * 1e-5f;
    if (tol < 0.01f) tol = 0.01f;
    // Ganzzahl-Vergleich nur fuer einen exakten Wert (keine Spanne)
    const float rv = (float)(i32)(v + 0.5f);
    const bool integral = lo == hi && fabs_f(v - rv) < 0.001f && rv >= 10.0f;
    const i32 iv = (i32)rv;
    u32 n = 0;
    for (u32 k = 0; k < nObjs; k++) {
        const u64 obj = objs[k];
        if (!canon8(obj)) continue;
        bool dup = false;
        for (u32 j = 0; j < k; j++) if (objs[j] == obj) dup = true;
        if (dup) continue;
        const u32 size = obj_size(c, obj);
        if (!plat::proc_read(obj, c->spanBuf, size)) continue;
        const u64 vt = rd64(c->spanBuf);
        const u64 outer = rd64(c->spanBuf + 0x20);
        const u64 ovt = canon8(outer) ? qptr(outer) : 0;
        const u64 cls = rd64(c->spanBuf + 0x10);
        char cn[60];
        class_name(c, cls, cn, sizeof(cn));
        for (u32 off = 0x28; off + 4 <= size; off += 4) {
            const u64 a = obj + off;
            bool ex = false;
            for (u32 e = 0; e < nEx && !ex; e++) ex = exclude[e] == a;
            if (ex) continue;
            const u32 w = rd32(c->spanBuf + off);
            const float fw = bits_f32(w);
            const bool fm = f32_finite(fw) && fw >= lo - tol && fw <= hi + tol;
            const bool im = integral && (i32)w == iv;
            if (!fm && !im) continue;
            if (n >= maxOut) return n;
            UECopy& o = out[n++];
            mem_zero(&o, sizeof(o));
            o.addr = a;
            o.owner = obj;
            o.vtable = vt;
            o.outerVtable = ovt;
            o.type = fm ? VT_F32 : VT_I32;
            char pn[60];
            Fmt f;
            f_init(f);
            f_s(f, cn);
            f_s(f, "+");
            f_x(f, off);
            if (prop_name_at(c, cls, off, pn, sizeof(pn))) { f_s(f, " ("); f_s(f, pn); f_s(f, ")"); }
            if (!fm) f_s(f, " [int]");
            str_copy(o.desc, f.b, sizeof(o.desc));
        }
    }
    return n;
}

// ---------------------------------------------------------------- Aenderungs-Journal (nur Diagnose)

static const u32 JOURNAL_BUDGET = 600;

static void journal_free(UEContext* c) {
    for (u32 i = 0; i < c->jCount; i++) {
        plat::mem_free(c->jobj[i].prev);
        plat::mem_free(c->jobj[i].last);
        plat::mem_free(c->jobj[i].streak);
        plat::mem_free(c->jobj[i].down);
        plat::mem_free(c->jobj[i].mute);
        plat::mem_free(c->jobj[i].lastLog);
        plat::mem_free(c->jobj[i].names);
    }
    mem_zero(c->jobj, JMAX * sizeof(JObj));
    c->jCount = 0;
}

struct JNameCtx { UEContext* c; JObj* j; u32 cap; };
static bool jname_cb(UEContext* c, void* ctx, const PropInfo& p) {
    JNameCtx* x = (JNameCtx*)ctx;
    if (x->j->nNames >= x->cap || p.offset < 0x28) return x->j->nNames < x->cap;
    const bool fl = eq(p.type, "FloatProperty"), in = eq(p.type, "IntProperty");
    if (!fl && !in) return true;
    JNames& n = x->j->names[x->j->nNames++];
    n.off = (u32)p.offset;
    n.isInt = in ? 1 : 0;
    str_copy(n.name, p.name, sizeof(n.name));
    (void)c;
    return true;
}

void ue_journal_start(UEContext* c, const u64* objs, u32 n) {
    if (!c) return;
    journal_free(c);
    c->jLines = 0;
    if (!ue_ready(c)) return;
    for (u32 k = 0; k < n && c->jCount < JMAX; k++) {
        const u64 obj = objs[k];
        if (!canon8(obj)) continue;
        bool dup = false;
        for (u32 j = 0; j < c->jCount; j++) if (c->jobj[j].obj == obj) dup = true;
        if (dup) continue;
        JObj& j = c->jobj[c->jCount];
        mem_zero(&j, sizeof(j));
        j.obj = obj;
        j.size = obj_size(c, obj);
        j.prev = (u8*)plat::mem_alloc(j.size);
        j.last = (u8*)plat::mem_alloc(j.size);
        j.streak = (u8*)plat::mem_alloc(j.size / 4);
        j.down = (u8*)plat::mem_alloc(j.size / 4);
        j.mute = (u8*)plat::mem_alloc(j.size / 4);
        j.lastLog = (u64*)plat::mem_alloc((u64)(j.size / 4) * 8);
        j.names = (JNames*)plat::mem_alloc(256 * sizeof(JNames));
        if (!j.prev || !j.last || !j.streak || !j.down || !j.mute || !j.lastLog || !j.names ||
            !plat::proc_read(obj, j.prev, j.size)) {
            plat::mem_free(j.prev); plat::mem_free(j.last); plat::mem_free(j.streak); plat::mem_free(j.down);
            plat::mem_free(j.mute); plat::mem_free(j.lastLog); plat::mem_free(j.names);
            mem_zero(&j, sizeof(j));
            continue;
        }
        mem_copy(j.last, j.prev, j.size);
        mem_zero(j.streak, j.size / 4);
        mem_zero(j.down, j.size / 4);
        mem_zero(j.mute, j.size / 4);
        mem_zero(j.lastLog, (u64)(j.size / 4) * 8);
        const u64 cls = rd64(j.prev + 0x10);
        class_name(c, cls, j.cls, sizeof(j.cls));
        JNameCtx nc = { c, &j, 256 };
        for_each_prop(c, cls, true, jname_cb, &nc);
        c->jCount++;
        Fmt f;
        f_init(f);
        f_s(f, "UE-Journal: beobachte ");
        f_s(f, j.cls);
        f_s(f, " @");
        f_x(f, obj);
        f_s(f, " (");
        f_x(f, j.size);
        f_s(f, " Bytes)");
        diag(c, f);
    }
}

void ue_journal_stop(UEContext* c) { if (c) journal_free(c); }

void ue_journal_step(UEContext* c) {
    if (!c || !c->jCount || c->jLines >= JOURNAL_BUDGET) return;
    const u64 now = plat::now_ms();
    for (u32 k = 0; k < c->jCount; k++) {
        JObj& j = c->jobj[k];
        if (j.gone) continue;
        if (!plat::proc_read(j.obj, c->jTmp, j.size) || rd64(c->jTmp) != rd64(j.prev)) {
            j.gone = true;
            Fmt f;
            f_init(f);
            f_s(f, "UE-Journal: ");
            f_s(f, j.cls);
            f_s(f, " nicht mehr vorhanden");
            diag(c, f);
            continue;
        }
        for (u32 off = 0x28; off + 4 <= j.size; off += 4) {
            const u32 slot = off / 4;
            // laufend wechselnde Felder (Timer, Positionen) erkennen und ausblenden
            const u32 ls = rd32(j.last + off), cs = rd32(c->jTmp + off);
            if (ls != cs) {
                if (j.streak[slot] < 255) j.streak[slot]++;
                const float fl = bits_f32(ls), fc = bits_f32(cs);
                if (f32_finite(fl) && f32_finite(fc) && fc < fl) j.down[slot] = 1;
                if (j.streak[slot] >= 8 && j.down[slot] && j.mute[slot] < 40) {
                    j.mute[slot] = 40;
                    Fmt f;
                    f_init(f);
                    f_s(f, "UE-Journal: ");
                    f_s(f, j.cls);
                    f_s(f, "+");
                    f_x(f, off);
                    f_s(f, " aendert sich laufend - ausgeblendet");
                    diag(c, f);
                    if (++c->jLines >= JOURNAL_BUDGET) { diags(c, "Journal-Limit erreicht"); return; }
                }
            } else {
                j.streak[slot] = 0;
                j.down[slot] = 0;
            }
            const u32 a = rd32(j.prev + off), b = cs;
            if (a == b) continue;
            if (j.mute[slot] >= 40) continue;
            const JNames* nm = nullptr;
            for (u32 i = 0; i < j.nNames; i++) if (j.names[i].off == off) { nm = &j.names[i]; break; }
            const bool isInt = nm && nm->isInt;
            float va, vb;
            if (isInt) {
                va = (float)(i32)a;
                vb = (float)(i32)b;
            } else {
                va = bits_f32(a);
                vb = bits_f32(b);
                if (!f32_finite(va) || !f32_finite(vb) || fabs_f(va) > 1e7f || fabs_f(vb) > 1e7f) continue;
                if ((va != 0.0f && fabs_f(va) < 1e-3f) || (vb != 0.0f && fabs_f(vb) < 1e-3f)) continue;
            }
            if (fabs_f(vb - va) < (isInt ? 1.0f : 0.5f)) continue;
            const bool down = vb < va;
            if (!down && now - j.lastLog[slot] < 1000) continue;   // Anstiege hoechstens einmal pro Sekunde
            j.lastLog[slot] = now;
            j.mute[slot]++;
            mem_copy(j.prev + off, c->jTmp + off, 4);
            Fmt f;
            f_init(f);
            f_s(f, down ? "UE-Journal: v " : "UE-Journal: ^ ");
            f_s(f, j.cls);
            f_s(f, "+");
            f_x(f, off);
            if (nm) { f_s(f, " ("); f_s(f, nm->name); f_s(f, ")"); }
            f_s(f, ": ");
            if (isInt) { f_i(f, (i32)a); f_s(f, " -> "); f_i(f, (i32)b); }
            else { f_f(f, va); f_s(f, " -> "); f_f(f, vb); }
            if (j.mute[slot] >= 40) f_s(f, "  (ab jetzt ausgeblendet)");
            diag(c, f);
            if (++c->jLines >= JOURNAL_BUDGET) { diags(c, "Journal-Limit erreicht"); return; }
        }
        mem_copy(j.last, c->jTmp, j.size);
    }
}
