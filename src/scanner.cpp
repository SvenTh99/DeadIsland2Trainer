#include "scanner.h"
#include "memutil.h"

static const u64 WIN            = 1ull << 20;    // Lesefenster fuer Kandidaten (1 MB)
static const u64 MAX_CANDIDATES = 150000000ull;  // ~2,4 GB Kandidatenliste als Obergrenze
static const u64 TRACK_MAX      = 4000000ull;    // bis zu so vielen Kandidaten wird zwischen den Schritten beobachtet

// ---------------------------------------------------------------- Vergleich

static inline float eps_change(float ref) { float e = ref * 1e-6f; if (e < 0) e = -e; return e < 1e-3f ? 1e-3f : e; }

static inline bool is_less(VType t, u32 w, u32 ref) {          // w deutlich kleiner als ref
    if (t == VT_F32) return bits_f32(w) < bits_f32(ref) - eps_change(bits_f32(ref));
    return (i32)w < (i32)ref;
}
static inline bool is_greater(VType t, u32 w, u32 ref) {       // w deutlich groesser als ref
    if (t == VT_F32) return bits_f32(w) > bits_f32(ref) + eps_change(bits_f32(ref));
    return (i32)w > (i32)ref;
}
static inline bool is_same(VType t, u32 a, u32 b) {
    if (t == VT_F32) {
        float d = bits_f32(a) - bits_f32(b);
        if (d < 0) d = -d;
        float e = bits_f32(a) * 1e-7f;
        if (e < 0) e = -e;
        if (e < 1e-4f) e = 1e-4f;
        return d <= e;
    }
    return a == b;
}
static inline bool at_max(VType t, u32 maxv, u32 w) {          // w auf dem Hoechststand (= voll)
    if (t == VT_F32) {
        const float m = bits_f32(maxv);
        float tol = m * 0.005f;
        if (tol < 0.01f) tol = 0.01f;
        return bits_f32(w) >= m - tol;
    }
    return (i32)w >= (i32)maxv;
}

// ---------------------------------------------------------------- Verwaltung

void scanner_init(Scanner* s) {
    mem_zero(s, sizeof(*s));
    s->type = VT_F32;
}

static void drop_snapshot(Scanner* s) {
    if (s->snap) { plat::tmp_close(s->snap); s->snap = nullptr; }
    s->regionCount = 0;
    s->snapBytes = 0;
}

void scanner_reset(Scanner* s) {
    drop_snapshot(s);
    s->count = 0;
    s->haveCandidates = false;
    s->trackOn = false;
}

void scanner_free(Scanner* s) {
    scanner_reset(s);
    plat::mem_free(s->regions);
    plat::mem_free(s->addr);
    plat::mem_free(s->val);
    plat::mem_free(s->maxv);
    plat::mem_free(s->lo);
    plat::mem_free(s->hi);
    plat::mem_free(s->bufA);
    plat::mem_free(s->bufB);
    plat::mem_free(s->pageOk);
    const VType t = s->type;
    scanner_init(s);
    s->type = t;
}

static bool ensure_buffers(Scanner* s) {
    if (!s->bufA)   s->bufA   = (u8*)plat::mem_alloc(MU_CHUNK);
    if (!s->bufB)   s->bufB   = (u8*)plat::mem_alloc(MU_CHUNK);
    if (!s->pageOk) s->pageOk = (u8*)plat::mem_alloc(MU_CHUNK / MU_PAGE);
    return s->bufA && s->bufB && s->pageOk;
}

static bool push_cand(Scanner* s, u64 a, u32 v, u32 mx) {
    if (s->count == s->cap) {
        if (s->cap >= MAX_CANDIDATES) return false;
        u64 nc = s->cap ? s->cap * 2 : (1ull << 16);
        if (nc > MAX_CANDIDATES) nc = MAX_CANDIDATES;
        u64* na = (u64*)plat::mem_realloc(s->addr, nc * 8);
        if (!na) return false;
        s->addr = na;
        u32* nv = (u32*)plat::mem_realloc(s->val, nc * 4);
        if (!nv) return false;
        s->val = nv;
        u32* nm = (u32*)plat::mem_realloc(s->maxv, nc * 4);
        if (!nm) return false;
        s->maxv = nm;
        s->cap = nc;
    }
    s->addr[s->count] = a;
    s->val[s->count]  = v;
    s->maxv[s->count] = mx;
    s->count++;
    return true;
}

// Beobachtung neu beginnen: kleinster = groesster = aktueller Wert.
static void track_reset(Scanner* s) {
    s->trackOn = false;
    if (!s->haveCandidates || s->count == 0 || s->count > TRACK_MAX) return;
    if (s->trackCap < s->count) {
        u64 nc = s->count < 65536 ? 65536 : s->count;
        u32* l = (u32*)plat::mem_realloc(s->lo, nc * 4);
        if (!l) return;
        s->lo = l;
        u32* h = (u32*)plat::mem_realloc(s->hi, nc * 4);
        if (!h) return;
        s->hi = h;
        s->trackCap = nc;
    }
    mem_copy(s->lo, s->val, s->count * 4);
    mem_copy(s->hi, s->val, s->count * 4);
    s->trackOn = true;
}

static inline void report(ProgressFn pf, void* pctx, u64 done, u64 total, u32* last) {
    if (!pf || !total) return;
    const u32 pct = (u32)(done * 100 / total);
    if (pct != *last) { *last = pct; pf(pctx, pct); }
}

// ---------------------------------------------------------------- Schritt 1: Abbild

struct CollectCtx { Scanner* s; bool oom; };

static bool push_region(Scanner* s, u64 base, u64 size) {
    if (s->regionCount == s->regionCap) {
        const u64 nc = s->regionCap ? s->regionCap * 2 : 4096;
        void* p = plat::mem_realloc(s->regions, nc * sizeof(RegionEntry));
        if (!p) return false;
        s->regions = (RegionEntry*)p;
        s->regionCap = nc;
    }
    s->regions[s->regionCount].base = base;
    s->regions[s->regionCount].size = size;
    s->regionCount++;
    return true;
}

static bool collect_cb(void* ctx, u64 base, u64 size) {
    CollectCtx* cc = (CollectCtx*)ctx;
    if (!push_region(cc->s, base, size)) { cc->oom = true; return false; }
    return true;
}

static i32 snapshot_regions(Scanner* s, ProgressFn pf, void* pctx);

i32 scanner_snapshot(Scanner* s, ProgressFn pf, void* pctx) {
    scanner_reset(s);
    if (!ensure_buffers(s)) return SR_NO_MEMORY;

    CollectCtx cc = { s, false };
    const bool ran = plat::proc_regions(collect_cb, &cc);
    if (cc.oom) { s->regionCount = 0; return SR_NO_MEMORY; }
    if (!ran)   { s->regionCount = 0; return SR_IO; }
    if (s->regionCount == 0) return SR_NO_REGIONS;
    return snapshot_regions(s, pf, pctx);
}

i32 scanner_snapshot_ranges(Scanner* s, const u64* starts, const u64* ends, u64 n, ProgressFn pf, void* pctx) {
    scanner_reset(s);
    if (!ensure_buffers(s)) return SR_NO_MEMORY;
    for (u64 i = 0; i < n; i++) {
        const u64 rs = starts[i] & ~(MU_PAGE - 1);
        const u64 re = (ends[i] + MU_PAGE - 1) & ~(MU_PAGE - 1);
        if (re <= rs) continue;
        if (s->regionCount) {
            RegionEntry& last = s->regions[s->regionCount - 1];
            if (rs <= last.base + last.size + 0x10000) {   // kleine Luecken mitlesen statt neuen Bereich
                if (re > last.base + last.size) last.size = re - last.base;
                continue;
            }
        }
        if (!push_region(s, rs, re - rs)) { s->regionCount = 0; return SR_NO_MEMORY; }
    }
    if (s->regionCount == 0) return SR_NO_REGIONS;
    return snapshot_regions(s, pf, pctx);
}

static i32 snapshot_regions(Scanner* s, ProgressFn pf, void* pctx) {
    u64 total = 0;
    for (u64 i = 0; i < s->regionCount; i++) total += s->regions[i].size;

    int err = 0;
    s->snap = plat::tmp_create(total, &err);
    if (!s->snap) { s->regionCount = 0; return err == 1 ? SR_NO_DISK : SR_TEMPFILE; }

    u64 done = 0;
    u32 last = 0xFFFFFFFFu;
    for (u64 r = 0; r < s->regionCount; r++) {
        const u64 base = s->regions[r].base, size = s->regions[r].size;
        for (u64 off = 0; off < size; off += MU_CHUNK) {
            const u64 n = min_u64(MU_CHUNK, size - off);
            read_tolerant(base + off, s->bufA, n, s->pageOk);   // unlesbar -> 0 (wird nie Kandidat)
            if (!plat::tmp_write(s->snap, s->bufA, n)) { drop_snapshot(s); return SR_IO; }
            done += n;
            report(pf, pctx, done, total, &last);
        }
    }
    s->snapBytes = total;
    return SR_OK;
}

// ---------------------------------------------------------------- Schritt 2: Abbild vs. jetzt

static i32 filter_snapshot(Scanner* s, FilterKind k, ProgressFn pf, void* pctx) {
    if (k == FK_UNCHANGED) return SR_STATE;   // wuerde fast den ganzen Speicher behalten
    if (!plat::tmp_rewind(s->snap)) { drop_snapshot(s); return SR_IO; }

    const VType t = s->type;
    s->count = 0;
    u64 done = 0;
    const u64 total = s->snapBytes;
    u32 last = 0xFFFFFFFFu;

    for (u64 r = 0; r < s->regionCount; r++) {
        const u64 base = s->regions[r].base, size = s->regions[r].size;
        for (u64 off = 0; off < size; off += MU_CHUNK) {
            const u64 n = min_u64(MU_CHUNK, size - off);
            if (!plat::tmp_read(s->snap, s->bufA, n)) { drop_snapshot(s); s->count = 0; return SR_IO; }
            if (read_tolerant(base + off, s->bufB, n, s->pageOk)) {
                const u32* A = (const u32*)s->bufA;
                const u32* B = (const u32*)s->bufB;
                const u64 pages = (n + MU_PAGE - 1) / MU_PAGE;
                for (u64 p = 0; p < pages; p++) {
                    if (!s->pageOk[p]) continue;
                    const u64 i0 = p * (MU_PAGE / 4);
                    const u64 i1 = min_u64(i0 + MU_PAGE / 4, n / 4);
                    for (u64 i = i0; i < i1; i++) {
                        const u32 o = A[i], w = B[i];
                        if (o == w) continue;
                        if (!value_plausible_old(t, o) || !value_plausible(t, w)) continue;
                        if (k == FK_DECREASED ? !is_less(t, w, o) : !is_greater(t, w, o)) continue;
                        if (!push_cand(s, base + off + i * 4, w, value_max(t, o, w))) {
                            const bool tooMany = s->cap >= MAX_CANDIDATES;
                            drop_snapshot(s);
                            s->count = 0;
                            return tooMany ? SR_TOO_MANY : SR_NO_MEMORY;
                        }
                    }
                }
            }
            done += n;
            report(pf, pctx, done, total, &last);
        }
    }
    drop_snapshot(s);
    s->haveCandidates = true;
    track_reset(s);
    return SR_OK;
}

// ---------------------------------------------------------------- Kandidaten lesen

// Ruft f(q, w, ok) fuer jeden Kandidaten q mit seinem aktuellen Wert w auf (ok = lesbar).
// Alle Kandidaten im selben 1-MB-Fenster werden mit einem Lesezugriff geholt. f darf Eintraege
// an Positionen <= q ueberschreiben (Verdichten der Liste).
template <class F>
static void for_each_value(Scanner* s, ProgressFn pf, void* pctx, F&& f) {
    const u64 n = s->count;
    u64 i = 0;
    u32 last = 0xFFFFFFFFu;
    while (i < n) {
        const u64 a0 = s->addr[i];
        const u64 wEnd = (a0 & ~(WIN - 1)) + WIN;
        u64 j = i + 1;
        while (j < n && s->addr[j] + 4 <= wEnd) j++;
        const u64 spanLen = s->addr[j - 1] + 4 - a0;
        if (plat::proc_read(a0, s->bufB, spanLen)) {
            for (u64 q = i; q < j; q++) {
                u32 w;
                mem_copy(&w, s->bufB + (s->addr[q] - a0), 4);
                f(q, w, true);
            }
        } else {
            // seitenweise, unlesbare Seiten fallen weg
            u64 q = i;
            while (q < j) {
                const u64 pg = s->addr[q] & ~(MU_PAGE - 1);
                u64 m = q + 1;
                while (m < j && s->addr[m] < pg + MU_PAGE) m++;
                const u64 ss = s->addr[q];
                const u64 sl = s->addr[m - 1] + 4 - ss;
                const bool ok = plat::proc_read(ss, s->bufB, sl);
                for (u64 x = q; x < m; x++) {
                    u32 w = 0;
                    if (ok) mem_copy(&w, s->bufB + (s->addr[x] - ss), 4);
                    f(x, w, ok);
                }
                q = m;
            }
        }
        i = j;
        report(pf, pctx, i, n, &last);
    }
}

enum FilterMode : u8 { M_DEC, M_INC, M_SAME, M_RESAMPLE, M_SAME_ATMAX };

static void filter_candidates(Scanner* s, FilterMode m, ProgressFn pf, void* pctx) {
    const VType t = s->type;
    const bool tr = s->trackOn;
    u64 out = 0;
    for_each_value(s, pf, pctx, [&](u64 q, u32 w, bool ok) {
        if (!ok || !value_plausible(t, w)) return;
        bool keepIt;
        switch (m) {
            case M_DEC:      keepIt = is_less(t, w, tr ? s->hi[q] : s->val[q]); break;
            case M_INC:      keepIt = is_greater(t, w, tr ? s->lo[q] : s->val[q]); break;
            case M_SAME:     keepIt = is_same(t, s->val[q], w); break;
            case M_RESAMPLE: keepIt = true; break;
            default:         keepIt = is_same(t, s->val[q], w) && at_max(t, s->maxv[q], w); break;
        }
        if (!keepIt) return;
        const u32 mx = value_max(t, s->maxv[q], w);
        s->addr[out] = s->addr[q];
        s->maxv[out] = mx;
        s->val[out]  = w;
        out++;
    });
    s->count = out;
}

bool scanner_track(Scanner* s) {
    if (!s->trackOn || s->snap || !s->haveCandidates || s->count == 0) return false;
    if (!ensure_buffers(s)) return false;
    const VType t = s->type;
    for_each_value(s, nullptr, nullptr, [&](u64 q, u32 w, bool ok) {
        if (!ok || !value_plausible(t, w)) return;
        if (value_greater(t, w, s->hi[q])) s->hi[q] = w;
        if (value_greater(t, s->lo[q], w)) s->lo[q] = w;
    });
    return true;
}

i32 scanner_filter(Scanner* s, FilterKind k, ProgressFn pf, void* pctx) {
    if (!ensure_buffers(s)) return SR_NO_MEMORY;
    if (s->snap) return filter_snapshot(s, k, pf, pctx);
    if (!s->haveCandidates) return SR_STATE;
    if (k == FK_DECREASED) filter_candidates(s, M_DEC, pf, pctx);
    else if (k == FK_INCREASED) filter_candidates(s, M_INC, pf, pctx);
    else {
        // "Voll und unveraendert": aktuelle Werte holen, dann ~0,6 s beobachten - alles, was sich
        // bewegt oder unter seinem Hoechststand liegt, fliegt raus.
        filter_candidates(s, M_RESAMPLE, pf, pctx);
        for (int pass = 0; pass < 3 && s->count; pass++) {
            plat::sleep_ms(200);
            filter_candidates(s, pass < 2 ? M_SAME : M_SAME_ATMAX, pf, pctx);
        }
    }
    track_reset(s);
    return SR_OK;
}

i32 scanner_set_candidates(Scanner* s, const u64* addrs, const u32* vals, u64 n) {
    scanner_reset(s);
    for (u64 i = 0; i < n; i++) {
        // sortiert einfuegen (n ist klein), Duplikate ignorieren
        u64 pos = s->count;
        bool dup = false;
        for (u64 k = 0; k < s->count; k++) {
            if (s->addr[k] == addrs[i]) { dup = true; break; }
            if (s->addr[k] > addrs[i]) { pos = k; break; }
        }
        if (dup) continue;
        if (!push_cand(s, addrs[i], vals[i], vals[i])) { scanner_reset(s); return SR_NO_MEMORY; }
        for (u64 k = s->count - 1; k > pos; k--) {
            s->addr[k] = s->addr[k - 1];
            s->val[k]  = s->val[k - 1];
            s->maxv[k] = s->maxv[k - 1];
        }
        s->addr[pos] = addrs[i];
        s->val[pos]  = vals[i];
        s->maxv[pos] = vals[i];
    }
    s->haveCandidates = s->count > 0;
    track_reset(s);
    return SR_OK;
}

u64 scanner_keep_in_ranges(Scanner* s, const u64* starts, const u64* ends, u64 n, bool apply) {
    if (!s->haveCandidates || !n) return 0;
    u64 kept = 0, r = 0;
    for (u64 i = 0; i < s->count; i++) {
        const u64 a = s->addr[i];
        while (r < n && ends[r] <= a) r++;
        if (r < n && starts[r] <= a && a + 4 <= ends[r]) kept++;
    }
    if (!apply || kept == 0) return kept;
    u64 o = 0;
    r = 0;
    for (u64 i = 0; i < s->count; i++) {
        const u64 a = s->addr[i];
        while (r < n && ends[r] <= a) r++;
        if (r < n && starts[r] <= a && a + 4 <= ends[r]) {
            s->addr[o] = a;
            s->val[o] = s->val[i];
            s->maxv[o] = s->maxv[i];
            o++;
        }
    }
    s->count = o;
    track_reset(s);
    return kept;
}
