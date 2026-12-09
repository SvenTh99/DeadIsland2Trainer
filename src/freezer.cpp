#include "freezer.h"
#include "platform.h"

void freezer_init(Freezer* f, u32 intervalMs) {
    mem_zero(f, sizeof(*f));
    f->intervalMs = intervalMs ? intervalMs : 2;
}

static void deactivate(Freezer* f, FreezeItem* it) {
    it->active = 0;
    __atomic_add_fetch(&f->stale, 1, __ATOMIC_SEQ_CST);
}

static void freeze_one(Freezer* f, FreezeItem* it) {
    if (!it->active) return;
    const VType t = (VType)it->type;

    // Gehoert die Adresse noch zum selben Objekt? (Nach Ladebildschirm/Tod wird die
    // Spielfigur neu erzeugt - dann darf an die alte Adresse nichts mehr geschrieben werden.)
    if (it->owner) {
        u8 hdr[0x28];
        if (!plat::proc_read(it->owner, hdr, sizeof(hdr)) || rd64(hdr) != it->vtable) { deactivate(f, it); return; }
        if (it->outerVtable) {
            const u64 outer = rd64(hdr + 0x20);
            u64 ovt = 0;
            if (!outer || !plat::proc_read(outer, &ovt, 8) || ovt != it->outerVtable) { deactivate(f, it); return; }
        }
    }

    if (it->kind == FZ_BITCLEAR) {
        u8 b = 0;
        if (!plat::proc_read(it->addr, &b, 1)) { deactivate(f, it); return; }
        const u8 mask = (u8)it->target;
        if (!(b & mask)) return;
        const u8 nb = (u8)(b & ~mask);
        if (plat::proc_write(it->addr, &nb, 1)) {
            __atomic_add_fetch(&it->corrections, 1, __ATOMIC_RELAXED);
            __atomic_add_fetch(&f->writes, 1, __ATOMIC_RELAXED);
        } else {
            __atomic_store_n(&it->lastErr, plat::last_error(), __ATOMIC_RELAXED);
            __atomic_add_fetch(&it->fails, 1, __ATOMIC_RELAXED);
        }
        return;
    }

    u32 cur = 0;
    if (!plat::proc_read(it->addr, &cur, 4) || !value_plausible(t, cur)) { deactivate(f, it); return; }
    if (cur == it->target) return;

    if (value_greater(t, cur, it->target)) {
        // Mehr als unser Ziel (z. B. hoeheres Maximum nach Level-Up): moderate Steigerung uebernehmen.
        bool accept;
        if (t == VT_F32) accept = bits_f32(cur) <= bits_f32(it->target) * 8.0f + 1.0f;
        else             accept = (i64)(i32)cur <= (i64)(i32)it->target * 8 + 1;
        if (accept) it->target = cur;
        return;
    }
    // Wert liegt unter dem Ziel (Treffer): merken und korrigieren
    if (!__atomic_load_n(&it->corrections, __ATOMIC_RELAXED) || value_greater(t, it->minSeen, cur)) it->minSeen = cur;
    __atomic_store_n(&it->lastDip, cur, __ATOMIC_RELAXED);
    if (plat::proc_write(it->addr, &it->target, 4)) {
        __atomic_add_fetch(&it->corrections, 1, __ATOMIC_RELEASE);
        __atomic_add_fetch(&f->writes, 1, __ATOMIC_RELAXED);
    } else {
        __atomic_store_n(&it->lastErr, plat::last_error(), __ATOMIC_RELAXED);
        __atomic_add_fetch(&it->fails, 1, __ATOMIC_RELEASE);
    }
}

void freezer_tick(Freezer* f) {
    for (u32 i = 0; i < f->count; i++) freeze_one(f, &f->items[i]);
}

static void freeze_thread(void* arg) {
    Freezer* f = (Freezer*)arg;
    while (!__atomic_load_n(&f->quit, __ATOMIC_SEQ_CST)) {
        if (__atomic_load_n(&f->enabled, __ATOMIC_SEQ_CST)) {
            __atomic_store_n(&f->busy, 1, __ATOMIC_SEQ_CST);
            if (__atomic_load_n(&f->enabled, __ATOMIC_SEQ_CST)) freezer_tick(f);
            __atomic_store_n(&f->busy, 0, __ATOMIC_SEQ_CST);
        }
        plat::sleep_ms(f->intervalMs);
    }
}

bool freezer_start(Freezer* f) { return plat::thread_start(freeze_thread, f); }

void freezer_disable(Freezer* f) {
    __atomic_store_n(&f->enabled, 0, __ATOMIC_SEQ_CST);
    while (__atomic_load_n(&f->busy, __ATOMIC_SEQ_CST)) plat::sleep_ms(1);
}

void freezer_enable(Freezer* f, const FreezeItem* items, u32 n) {
    freezer_disable(f);
    if (n > FREEZE_MAX) n = FREEZE_MAX;
    for (u32 i = 0; i < n; i++) {
        f->items[i] = items[i];
        f->items[i].active = 1;
    }
    f->count = n;
    __atomic_store_n(&f->stale, 0, __ATOMIC_SEQ_CST);
    __atomic_store_n(&f->writes, 0, __ATOMIC_SEQ_CST);
    if (n) __atomic_store_n(&f->enabled, 1, __ATOMIC_SEQ_CST);
}

u32 freezer_add(Freezer* f, const FreezeItem* items, u32 n) {
    const bool was = freezer_is_enabled(f);
    freezer_disable(f);
    u32 k = 0;
    while (k < n && f->count < FREEZE_MAX) {
        f->items[f->count] = items[k];
        f->items[f->count].active = 1;
        f->count++;
        k++;
    }
    if (was || f->count) __atomic_store_n(&f->enabled, 1, __ATOMIC_SEQ_CST);
    return k;
}

bool freezer_is_enabled(const Freezer* f) { return __atomic_load_n(&f->enabled, __ATOMIC_SEQ_CST) != 0; }

u32 freezer_active(const Freezer* f) {
    u32 c = 0;
    for (u32 i = 0; i < f->count; i++)
        if (f->items[i].active) c++;
    return c;
}
