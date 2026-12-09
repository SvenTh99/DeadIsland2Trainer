#include "uobject.h"
#include "platform.h"
#include "memutil.h"

// UObjectBase (UE4, Shipping):
//   +0x00 vtable  +0x08 ObjectFlags  +0x0C InternalIndex  +0x10 ClassPrivate
//   +0x18 NamePrivate (FName)        +0x20 OuterPrivate
static const u64 UOBJ_HDR = 0x28;

static inline bool canon_ptr(u64 p) { return p >= 0x10000ull && p < 0x00007FFFFFFFFFFFull && (p & 7) == 0; }
static inline bool in_rdata(const ModuleInfo& m, u64 p) { return (p & 7) == 0 && p >= m.rdataBegin && p + 8 <= m.rdataEnd; }

bool pe_parse(PeReadFn rd, void* ctx, u64 imageBase, u64 imageSize, ModuleInfo* mi) {
    mem_zero(mi, sizeof(*mi));
    u8 dos[0x40];
    if (!rd(ctx, 0, dos, sizeof(dos)) || dos[0] != 'M' || dos[1] != 'Z') return false;
    const u32 lfanew = rd32(dos + 0x3C);
    if (lfanew < 0x40 || lfanew > 0x10000) return false;

    u8 nt[24 + 64];   // Signatur + IMAGE_FILE_HEADER + Anfang IMAGE_OPTIONAL_HEADER64
    if (!rd(ctx, lfanew, nt, sizeof(nt)) || rd32(nt) != 0x00004550u) return false;
    u32 nsec = rd16(nt + 6);
    const u32 stamp   = rd32(nt + 8);
    const u32 optSize = rd16(nt + 20);
    if (rd16(nt + 24) != 0x20B) return false;   // nur PE32+ (64 Bit)
    const u32 sizeOfImage = rd32(nt + 24 + 56);

    mi->base = imageBase;
    mi->size = imageSize ? imageSize : sizeOfImage;
    mi->timestamp = stamp;
    mi->sizeOfImage = sizeOfImage;
    mi->rdataBegin = imageBase;              // Rueckfall: ganzes Modul
    mi->rdataEnd = imageBase + mi->size;
    mi->hasRdata = false;

    mi->dataBegin = imageBase;               // Rueckfall: ganzes Modul
    mi->dataEnd = imageBase + mi->size;
    mi->hasData = false;

    const u64 sec = (u64)lfanew + 24 + optSize;
    if (nsec > 96) nsec = 96;
    for (u32 i = 0; i < nsec; i++) {
        u8 sh[40];
        if (!rd(ctx, sec + (u64)i * 40, sh, sizeof(sh))) break;
        const u32 vsz = rd32(sh + 8), va = rd32(sh + 12);
        if (!vsz || !va || (u64)va + vsz > mi->size) continue;
        if (!mi->hasRdata && mem_equal(sh, ".rdata\0\0", 8)) {
            mi->rdataBegin = imageBase + va;
            mi->rdataEnd   = imageBase + va + vsz;
            mi->hasRdata   = true;
        } else if (!mi->hasData && mem_equal(sh, ".data\0\0\0", 8)) {
            mi->dataBegin = imageBase + va;
            mi->dataEnd   = imageBase + va + vsz;
            mi->hasData   = true;
        }
    }
    return true;
}

bool uobject_header_ok(const ModuleInfo& m, const u8* h) {
    if (!in_rdata(m, rd64(h))) return false;
    const i32 index = (i32)rd32(h + 0x0C);
    if (index < 0 || index > 0x01000000) return false;
    const u64 cls = rd64(h + 0x10);
    if (!canon_ptr(cls)) return false;
    const u64 outer = rd64(h + 0x20);
    if (outer && !canon_ptr(outer)) return false;

    // Klassenkette: Objekt -> UClass -> ... muss bei der Metaklasse enden,
    // deren ClassPrivate auf sich selbst zeigt (UClass::StaticClass()).
    u64 c = cls;
    for (int depth = 0; depth < 4; depth++) {
        u8 ch[0x18];
        if (!plat::proc_read(c, ch, sizeof(ch))) return false;
        if (!in_rdata(m, rd64(ch))) return false;
        const u64 cc = rd64(ch + 0x10);
        if (!canon_ptr(cc)) return false;
        if (cc == c) return true;
        c = cc;
    }
    return false;
}

bool find_owner(const ModuleInfo& m, u64 addr, OwnerInfo* out) {
    const u64 WINDOW = 0x4000;   // bis 16 KB rueckwaerts nach dem Objektanfang suchen
    if (addr < WINDOW + MU_PAGE) return false;
    const u64 lo = (addr - WINDOW) & ~(MU_PAGE - 1);
    const u64 hi = (addr + 4 + MU_PAGE - 1) & ~(MU_PAGE - 1);
    const u64 n  = hi - lo;      // hoechstens 6 Seiten
    u8 pageOk[8];
    u8* buf = (u8*)plat::mem_alloc(n);
    if (!buf) return false;

    bool found = false;
    if (read_tolerant(lo, buf, n, pageOk)) {
        u64 p = (addr - UOBJ_HDR) & ~7ull;
        const u64 pMin = addr - WINDOW;
        while (p >= pMin && p >= lo) {
            const u64 rel = p - lo;
            if (pageOk[rel / MU_PAGE] && pageOk[(rel + UOBJ_HDR - 1) / MU_PAGE]) {
                const u8* h = buf + rel;
                if (in_rdata(m, rd64(h)) && uobject_header_ok(m, h)) {
                    // Groessenpruefung ueber UStruct::PropertiesSize (UE 4.25+: +0x58, MinAlignment +0x5C).
                    // Nur wenn das Layout plausibel aussieht - sonst wird die Pruefung uebersprungen.
                    const u64 cls = rd64(h + 0x10);
                    u8 sz[8];
                    bool inside = true;
                    if (plat::proc_read(cls + 0x58, sz, sizeof(sz))) {
                        const i32 props = (i32)rd32(sz), align = (i32)rd32(sz + 4);
                        const bool known = props >= 0x28 && props <= 0x100000 &&
                                           (align == 1 || align == 2 || align == 4 || align == 8 || align == 16);
                        if (known && addr + 4 > p + (u64)props) inside = false;
                    }
                    if (inside) {
                        out->owner = p;
                        out->offset = (u32)(addr - p);
                        out->vtable = rd64(h);
                        out->outerVtable = 0;
                        const u64 outer = rd64(h + 0x20);
                        u64 ovt = 0;
                        if (outer && plat::proc_read(outer, &ovt, 8) && in_rdata(m, ovt)) out->outerVtable = ovt;
                        found = true;
                    }
                    break;   // naechstes Objekt davor kann den Wert nicht enthalten
                }
            }
            if (p < 8) break;
            p -= 8;
        }
    }
    plat::mem_free(buf);
    return found;
}
