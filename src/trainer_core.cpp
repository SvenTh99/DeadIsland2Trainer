#include "trainer_core.h"
#include "memutil.h"

u32 core_build_freeze(const Scanner* s, const ModuleInfo* m, FreezeItem* out, u32 maxOut, u32* ownersFound) {
    u32 n = 0, owners = 0;
    for (u64 i = 0; i < s->count && n < maxOut; i++) {
        FreezeItem it;
        mem_zero(&it, sizeof(it));
        it.addr = s->addr[i];
        it.target = s->maxv[i];
        it.type = (u8)s->type;
        it.active = 1;
        OwnerInfo oi;
        if (m && find_owner(*m, it.addr, &oi)) {
            it.owner = oi.owner;
            it.vtable = oi.vtable;
            it.outerVtable = oi.outerVtable;
            owners++;
        }
        out[n++] = it;
    }
    if (ownersFound) *ownersFound = owners;
    return n;
}

u32 core_prefer_owned(FreezeItem* items, u32 n) {
    if (n <= 3) return n;
    u32 owned = 0;
    for (u32 i = 0; i < n; i++)
        if (items[i].owner) owned++;
    if (owned == 0 || owned == n) return n;
    u32 k = 0;
    for (u32 i = 0; i < n; i++)
        if (items[i].owner) items[k++] = items[i];
    return k;
}

bool core_build_profile(const FreezeItem* items, u32 n, const ModuleInfo* m, VType t, Profile* p) {
    mem_zero(p, sizeof(*p));
    p->magic = PROFILE_MAGIC;
    p->version = PROFILE_VERSION;
    p->exeTimestamp = m->timestamp;
    p->exeSizeOfImage = m->sizeOfImage;
    p->type = (u8)t;
    for (u32 i = 0; i < n && p->count < PROFILE_MAX_ENTRIES; i++) {
        const FreezeItem& it = items[i];
        if (!it.owner) continue;
        ProfileEntry e;
        mem_zero(&e, sizeof(e));
        e.vtableRva = it.vtable - m->base;
        e.outerVtableRva = it.outerVtable ? it.outerVtable - m->base : 0;
        e.offset = (u32)(it.addr - it.owner);
        bool dup = false;
        for (u32 k = 0; k < p->count; k++) {
            const ProfileEntry& o = p->entries[k];
            if (o.vtableRva == e.vtableRva && o.offset == e.offset && o.outerVtableRva == e.outerVtableRva) { dup = true; break; }
        }
        if (!dup) p->entries[p->count++] = e;
    }
    return p->count > 0;
}

// ---------------------------------------------------------------- Schnellsuche

struct QFCtx {
    const Profile* p;
    const ModuleInfo* m;
    QuickFindResult* r;
    u64 vt[PROFILE_MAX_ENTRIES];
    u64 ovt[PROFILE_MAX_ENTRIES];
    u64 vtMin, vtMax;
    u8* buf;
    u8* pageOk;
};

static void qf_check(QFCtx* q, u64 obj, u32 e) {
    u8 hdr[0x28];
    if (!plat::proc_read(obj, hdr, sizeof(hdr))) return;
    if (!uobject_header_ok(*q->m, hdr)) return;
    if (q->ovt[e]) {
        const u64 outer = rd64(hdr + 0x20);
        u64 ovt = 0;
        if (!outer || !plat::proc_read(outer, &ovt, 8) || ovt != q->ovt[e]) return;
    }
    const u64 a = obj + q->p->entries[e].offset;
    u32 v = 0;
    if (!plat::proc_read(a, &v, 4) || !value_plausible_old((VType)q->p->type, v)) return;
    QuickFindResult* r = q->r;
    for (u32 i = 0; i < r->n; i++)
        if (r->addr[i] == a) return;
    if (r->n >= QF_MAX) return;
    r->addr[r->n] = a;
    r->val[r->n] = v;
    r->entry[r->n] = (u8)e;
    r->n++;
    r->perEntry[e]++;
}

static bool qf_region(void* ctx, u64 base, u64 size) {
    QFCtx* q = (QFCtx*)ctx;
    for (u64 off = 0; off < size; off += MU_CHUNK) {
        const u64 n = min_u64(MU_CHUNK, size - off);
        if (!read_tolerant(base + off, q->buf, n, q->pageOk)) continue;
        const u8* B = q->buf;
        for (u64 i = 0; i + 8 <= n; i += 8) {
            const u64 v = rd64(B + i);
            if (v < q->vtMin || v > q->vtMax) continue;
            if (!q->pageOk[i / MU_PAGE]) continue;
            for (u32 e = 0; e < q->p->count; e++)
                if (v == q->vt[e]) qf_check(q, base + off + i, e);
            if (q->r->n >= QF_MAX) return false;
        }
    }
    return true;
}

void core_quick_find(const Profile* p, const ModuleInfo* m, QuickFindResult* r) {
    mem_zero(r, sizeof(*r));
    QFCtx q;
    mem_zero(&q, sizeof(q));
    q.p = p;
    q.m = m;
    q.r = r;
    q.vtMin = ~0ull;
    q.vtMax = 0;
    for (u32 e = 0; e < p->count; e++) {
        q.vt[e]  = m->base + p->entries[e].vtableRva;
        q.ovt[e] = p->entries[e].outerVtableRva ? m->base + p->entries[e].outerVtableRva : 0;
        if (q.vt[e] < q.vtMin) q.vtMin = q.vt[e];
        if (q.vt[e] > q.vtMax) q.vtMax = q.vt[e];
    }
    q.buf = (u8*)plat::mem_alloc(MU_CHUNK);
    q.pageOk = (u8*)plat::mem_alloc(MU_CHUNK / MU_PAGE);
    if (q.buf && q.pageOk && p->count) plat::proc_regions(qf_region, &q);
    plat::mem_free(q.buf);
    plat::mem_free(q.pageOk);
}

u32 core_quick_max_per_entry(const Profile* p, const QuickFindResult* r) {
    u32 mx = 0;
    for (u32 e = 0; e < p->count; e++)
        if (r->perEntry[e] > mx) mx = r->perEntry[e];
    return mx;
}

u32 core_quick_entries_found(const Profile* p, const QuickFindResult* r) {
    u32 c = 0;
    for (u32 e = 0; e < p->count; e++)
        if (r->perEntry[e]) c++;
    return c;
}

u32 core_items_from_quick(const QuickFindResult* r, const Profile* p, const ModuleInfo* m, FreezeItem* out, u32 maxOut) {
    u32 n = 0;
    for (u32 i = 0; i < r->n && n < maxOut; i++) {
        const ProfileEntry& e = p->entries[r->entry[i]];
        FreezeItem it;
        mem_zero(&it, sizeof(it));
        it.addr = r->addr[i];
        it.owner = r->addr[i] - e.offset;
        it.vtable = m->base + e.vtableRva;
        it.outerVtable = e.outerVtableRva ? m->base + e.outerVtableRva : 0;
        it.target = r->val[i];
        it.type = p->type;
        it.active = 1;
        out[n++] = it;
    }
    return n;
}

u32 core_items_from_ue(const UEHealth* h, u32 n, FreezeItem* out, u32 maxOut) {
    u32 k = 0;
    for (u32 i = 0; i < n && k < maxOut; i++) {
        FreezeItem it;
        mem_zero(&it, sizeof(it));
        it.addr = h[i].addr;
        it.owner = h[i].owner;
        it.vtable = h[i].vtable;
        it.outerVtable = h[i].outerVtable;
        it.target = h[i].target;
        it.type = h[i].type;
        it.active = 1;
        out[k++] = it;
    }
    return k;
}
