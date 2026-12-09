// Automatischer Test des Trainer-Kerns gegen tests/dummy_game (Linux).
// Aufruf: test_runner <pfad/zu/dummy_game> [pfad/zu/DeadIsland2Trainer.exe]
#include "../src/scanner.h"
#include "../src/trainer_core.h"
#include "../src/ue.h"

#include <math.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

void linux_attach(pid_t pid);
bool linux_module_info(pid_t pid, ModuleInfo* mi);

static FILE* g_to;
static FILE* g_from;
static pid_t g_child;
static int g_fail = 0, g_ok = 0;
static bool g_verbose = false;

#define CHECK(cond, ...)                                              \
    do {                                                              \
        if (cond) { g_ok++; printf("  [OK]   "); }                    \
        else { g_fail++; printf("  [FEHLER] "); }                     \
        printf(__VA_ARGS__);                                          \
        printf("\n");                                                 \
    } while (0)

static void diag_print(void*, const char* line) { if (g_verbose) printf("         %s\n", line); }

static void spawn(const char* path, const char* arg = nullptr) {
    int in[2], out[2];
    if (pipe(in) || pipe(out)) { perror("pipe"); exit(2); }
    g_child = fork();
    if (g_child == 0) {
        dup2(in[0], 0);
        dup2(out[1], 1);
        close(in[1]);
        close(out[0]);
        if (arg) execl(path, path, arg, (char*)nullptr);
        else execl(path, path, (char*)nullptr);
        _exit(127);
    }
    close(in[0]);
    close(out[1]);
    g_to = fdopen(in[1], "w");
    g_from = fdopen(out[0], "r");
    setvbuf(g_to, nullptr, _IOLBF, 0);
}

static void cmd(const char* c, char* reply = nullptr, size_t n = 0) {
    char tmp[512];
    fprintf(g_to, "%s\n", c);
    fflush(g_to);
    if (!fgets(reply ? reply : tmp, reply ? (int)n : (int)sizeof tmp, g_from)) (reply ? reply : tmp)[0] = 0;
}

struct Info { unsigned long long health, comp, actor, ui, z0, gas, pc; float max; int pid; };
static Info info() {
    char r[512];
    cmd("info", r, sizeof r);
    Info i;
    memset(&i, 0, sizeof i);
    sscanf(r, "INFO pid=%d health=%llx comp=%llx actor=%llx ui=%llx max=%f z0=%llx gas=%llx pc=%llx",
           &i.pid, &i.health, &i.comp, &i.actor, &i.ui, &i.max, &i.z0, &i.gas, &i.pc);
    return i;
}
static float get_health() {
    char r[128];
    cmd("get", r, sizeof r);
    float h = -1;
    sscanf(r, "HEALTH %f", &h);
    return h;
}
static float get_gas() {
    char r[128];
    cmd("getgas", r, sizeof r);
    float h = -1;
    sscanf(r, "GAS %f", &h);
    return h;
}
static bool has(const Scanner& s, u64 a) {
    for (u64 i = 0; i < s.count; i++)
        if (s.addr[i] == a) return true;
    return false;
}
static int find_hit(const UEHealth* h, u32 n, u64 addr) {
    for (u32 i = 0; i < n; i++)
        if (h[i].addr == addr) return (int)i;
    return -1;
}
static u64 vt_of(u64 obj) { u64 v = 0; plat::proc_read(obj, &v, 8); return v; }
static void pause_ms(int ms) { usleep(ms * 1000); }

static bool file_read(const char* path, u8** data, u64* size) {
    FILE* f = fopen(path, "rb");
    if (!f) return false;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    *data = (u8*)malloc(n);
    *size = (u64)n;
    bool ok = fread(*data, 1, n, f) == (size_t)n;
    fclose(f);
    return ok;
}
struct FileBuf { u8* d; u64 n; };
static bool pe_read_file(void* ctx, u64 off, void* buf, u64 size) {
    FileBuf* fb = (FileBuf*)ctx;
    if (off + size > fb->n) return false;
    memcpy(buf, fb->d + off, size);
    return true;
}

// Wie im echten Spiel: Trainer haengt sich an, waehrend das Spiel noch startet. Die Namen der
// Eigenschaften entstehen erst danach in neuen Bloecken der Namen-Tabelle (Fehler in v2.0).
static void test_early_attach(const char* dummy) {
    printf("== 0a) Frueher Start: Trainer vor dem Spiel gestartet\n");
    spawn(dummy, "--staged");
    pause_ms(400);
    linux_attach(g_child);
    ModuleInfo mod;
    linux_module_info(g_child, &mod);
    UEContext* ue = ue_create(mod, diag_print, nullptr);
    bool ready = ue_init(ue);
    CHECK(!ready && ue_status(ue) == UES_WAITING, "Spielstart: Strukturen gefunden, Klassen noch nicht aufgebaut -> warten (Status %d)", ue_status(ue));
    char r[128];
    cmd("boot", r, sizeof r);
    ready = ue_init(ue);
    CHECK(ready && ue_status(ue) == UES_READY, "Nach dem Laden: Layout erkannt, obwohl die Namen in neuen Bloecken liegen (%s)", r);
    UEHealth hits[16];
    UEPlayer pl;
    u32 nh = ue_find_player_health(ue, hits, 16, &pl);
    CHECK(nh == 0 && pl.controller && pl.pawn && !pl.pawnIsCharacter,
          "Hauptmenue: PlayerController mit Kamera-Figur (kein Character), kein Leben (%u)", nh);
    UEPlayer menu = pl;
    cmd("play", r, sizeof r);
    CHECK(ue_player_changed(ue, &menu), "Spielstand geladen: Wechsel vom Menue ins Spiel bemerkt");
    Info inf = info();
    nh = ue_find_player_health(ue, hits, 16, &pl);
    CHECK(nh > 0 && find_hit(hits, nh, inf.health) >= 0 && pl.pawn == inf.actor && pl.pawnIsCharacter,
          "Im Spiel: Character-Spielfigur, Leben gefunden (%u Werte, Namen aus Block %s)", nh, r + 3);
    ue_destroy(ue);
    cmd("quit");
    int st = 0;
    waitpid(g_child, &st, 0);
    fclose(g_to);
    fclose(g_from);
}

// Reale Fehlbedienung aus dem Log: F3 waehrend das Leben noch waechst, F4 erst spaeter bei vollem Leben.
static void test_classic_timing(const u64* rs, const u64* re, u64 nr, u64 healthAddr) {
    printf("== 1b) Klassische Suche: Zeitpunkt der Tasten egal\n");
    cmd("heal");
    cmd("regen on");
    pause_ms(50);
    Scanner s;
    scanner_init(&s);
    scanner_snapshot_ranges(&s, rs, re, nr, nullptr, nullptr);
    cmd("damage 150");
    pause_ms(20);
    scanner_filter(&s, FK_DECREASED, nullptr, nullptr);
    pause_ms(300);                       // Leben waechst gerade nach
    scanner_filter(&s, FK_INCREASED, nullptr, nullptr);
    pause_ms(1000);                      // jetzt ganz voll
    scanner_filter(&s, FK_UNCHANGED, nullptr, nullptr);
    CHECK(has(s, healthAddr), "F3 waehrend der Regeneration, F4 erst bei vollem Leben: Leben bleibt (%llu Kandidaten) - v2.0 verlor es hier", s.count);

    // F2 nach weiterem Nachwachsen: Vergleich mit dem Hoechststand seit dem letzten Schritt
    Scanner s2;
    scanner_init(&s2);
    scanner_snapshot_ranges(&s2, rs, re, nr, nullptr, nullptr);
    cmd("damage 150");
    pause_ms(20);
    scanner_filter(&s, FK_DECREASED, nullptr, nullptr);
    scanner_filter(&s2, FK_DECREASED, nullptr, nullptr);
    pause_ms(300);
    scanner_filter(&s, FK_INCREASED, nullptr, nullptr);   // Wert bei F3 ca. 120, steigt weiter
    scanner_filter(&s2, FK_INCREASED, nullptr, nullptr);
    bool tracked = true;
    for (int k = 0; k < 16; k++) { tracked &= scanner_track(&s); pause_ms(50); }   // wie die Hauptschleife
    cmd("damage 60");                    // ca. 177: unter dem Hoechststand, aber ueber dem Wert bei F3
    pause_ms(20);
    scanner_filter(&s, FK_DECREASED, nullptr, nullptr);
    scanner_filter(&s2, FK_DECREASED, nullptr, nullptr);
    CHECK(tracked && has(s, healthAddr), "F2 nach weiterem Nachwachsen: Leben bleibt dank Beobachtung (%llu Kandidaten)", s.count);
    CHECK(!has(s2, healthAddr), "Gegenprobe ohne Beobachtung: Leben waere verloren");
    scanner_free(&s);
    scanner_free(&s2);
    pause_ms(1000);
}

int main(int argc, char** argv) {
    const char* dummy = argc > 1 ? argv[1] : "./dummy_game";
    g_verbose = getenv("DI2TEST_VERBOSE") != nullptr;
    test_early_attach(dummy);
    spawn(dummy);
    pause_ms(600);
    Info inf = info();
    linux_attach(g_child);
    ModuleInfo mod;
    printf("== Vorbereitung\n");
    CHECK(inf.pid == g_child && inf.health != 0, "Dummy laeuft (PID %d, Leben bei 0x%llx, Max %.1f)", inf.pid, inf.health, inf.max);
    CHECK(linux_module_info(g_child, &mod), "Modulbereich 0x%llx (+0x%llx), .data bis 0x%llx", mod.base, mod.size, mod.dataEnd);

    // ------------------------------------------------------------ 0) Unreal-Analyse
    printf("== 0) Automatische Suche ueber Unreal-Strukturen\n");
    UEContext* ue = ue_create(mod, diag_print, nullptr);
    u64 t0 = plat::now_ms();
    bool ready = ue_init(ue);
    CHECK(ready, "FNamePool + GUObjectArray gefunden, Layout kalibriert (%u Objekte, %llu ms)", ue_object_count(ue), plat::now_ms() - t0);
    char nm[64];
    ue_name(ue, 0, nm, sizeof nm);
    CHECK(strcmp(nm, "None") == 0, "Name 0 = '%s'", nm);

    cmd("regen off");
    cmd("damage 50");
    UEHealth hits[16];
    UEPlayer pl;
    t0 = plat::now_ms();
    u32 nh = ue_find_player_health(ue, hits, 16, &pl);
    int ic = find_hit(hits, nh, inf.health), ig = find_hit(hits, nh, inf.gas);
    bool foreign = false;
    for (u32 i = 0; i < nh; i++) {
        if (hits[i].owner != inf.comp && hits[i].addr != inf.gas && hits[i].addr != inf.gas - 4) foreign = true;
        printf("         %s @0x%llx = %.1f (Ziel %.1f)\n", hits[i].desc, hits[i].addr, bits_f32(hits[i].value), bits_f32(hits[i].target));
    }
    CHECK(ic >= 0 && ig >= 0 && !foreign, "Leben der Spielfigur gefunden (Komponente + GAS), kein Zombie/Koop-Gast/CDO (%u Treffer, %llu ms)", nh, plat::now_ms() - t0);
    CHECK(ic >= 0 && strcmp(hits[ic].desc, "DIHealthComponent.Health") == 0, "Beschreibung: %s", ic >= 0 ? hits[ic].desc : "-");
    CHECK(ic >= 0 && fabsf(bits_f32(hits[ic].value) - (inf.max - 50)) < 0.01f && fabsf(bits_f32(hits[ic].target) - inf.max) < 0.01f,
          "Wert %.1f, Ziel = MaxHealth %.1f", ic >= 0 ? bits_f32(hits[ic].value) : -1.f, ic >= 0 ? bits_f32(hits[ic].target) : -1.f);
    CHECK(ig >= 0 && fabsf(bits_f32(hits[ig].target) - inf.max) < 0.01f, "GAS: Ziel = MaxHealth.CurrentValue %.1f", ig >= 0 ? bits_f32(hits[ig].target) : -1.f);
    CHECK(pl.controller == inf.pc && pl.pawn == inf.actor && !ue_player_changed(ue, &pl), "Ueberwachung: lokaler PlayerController + Pawn erkannt");

    FreezeItem items[FREEZE_MAX];
    u32 n = core_items_from_ue(hits, nh, items, FREEZE_MAX);
    Freezer fz;
    freezer_init(&fz, 2);
    CHECK(freezer_start(&fz), "Freeze-Thread gestartet");
    freezer_enable(&fz, items, n);
    pause_ms(30);
    for (int k = 0; k < 3; k++) { cmd("damage 40"); pause_ms(25); }
    float h = get_health(), hg = get_gas();
    CHECK(fabsf(h - inf.max) < 0.01f && fabsf(hg - inf.max) < 0.01f, "Freeze: Komponente %.1f, GAS %.1f (voll)", h, hg);
    {
        u32 corr = 0;
        for (u32 i = 0; i < fz.count; i++) corr += __atomic_load_n(&fz.items[i].corrections, __ATOMIC_RELAXED);
        CHECK(corr >= 3 && fz.items[0].fails == 0, "Freeze-Statistik: %u Korrekturen, tiefster Wert %.1f, keine Schreibfehler",
              corr, bits_f32(fz.items[0].minSeen));
    }

    // v2.2: Unverwundbar-Schalter (AActor::bCanBeDamaged) als Bitfeld
    {
        u64 godAddr = 0;
        u8 godMask = 0;
        const bool gb = ue_find_bool(ue, inf.actor, "bCanBeDamaged", &godAddr, &godMask);
        CHECK(gb && godAddr == inf.actor + 0x5C && godMask == 0x80, "bCanBeDamaged gefunden: Byte +0x%llx, Maske 0x%02x",
              godAddr - inf.actor, godMask);
        FreezeItem gi;
        memset(&gi, 0, sizeof gi);
        gi.addr = godAddr;
        gi.owner = inf.actor;
        gi.vtable = vt_of(inf.actor);
        gi.target = godMask;
        gi.type = VT_I32;
        gi.kind = FZ_BITCLEAR;
        freezer_add(&fz, &gi, 1);
        pause_ms(20);
        char r[64];
        cmd("getbit", r, sizeof r);
        unsigned b = 0;
        sscanf(r, "BIT %u", &b);
        CHECK((b & 0x80) == 0 && (b & 0x07) == 0x07, "Freezer loescht nur dieses Bit (Byte 0x%02x)", b);
    }
    freezer_disable(&fz);
    // v2.2: echtes Leben unbenannt, "Health" ist nur eine Kopie -> Kopiensuche ueber den Wert
    {
        char r[64];
        cmd("regen off");
        cmd("hidden on");
        cmd("damage 30", r, sizeof r);
        const float v = inf.max - 30;
        const u64 objs[3] = { inf.comp, inf.actor, pl.playerState };
        const u64 ex[1] = { inf.health };
        UECopy cp[32];
        const u32 nc = ue_find_copies(ue, objs, 3, f32_bits(v), ex, 1, cp, 32);
        bool real = false;
        for (u32 i = 0; i < nc; i++) {
            if (cp[i].addr == inf.comp + 0x1C0) real = true;
            printf("         Kopie: %s\n", cp[i].desc);
        }
        CHECK(real && nc < 8, "Kopiensuche findet das unbenannte echte Leben bei +0x1C0 (%u Kandidaten)", nc);
        cmd("hidden off");
        cmd("heal");
        cmd("regen on");
    }
    // v2.2: Fehlgriff aus dem echten Spiel ausgeschlossen
    {
        bool revive = false;
        for (u32 i = 0; i < nh; i++) if (strstr(hits[i].desc, "Revive")) revive = true;
        CHECK(!revive, "HealthFractionOnRevive wird nicht mehr eingefroren");
    }

    cmd("respawn");
    CHECK(ue_player_changed(ue, &pl), "Respawn: Wechsel der Spielfigur bemerkt");
    Info inf2 = info();
    nh = ue_find_player_health(ue, hits, 16, &pl);
    CHECK(find_hit(hits, nh, inf2.health) >= 0 && find_hit(hits, nh, inf.health) < 0, "Neue Spielfigur per Name gefunden (0x%llx)", inf2.health);
    cmd("despawn");
    CHECK(ue_player_changed(ue, &pl), "Ladebildschirm: Spielfigur weg bemerkt");
    nh = ue_find_player_health(ue, hits, 16, &pl);
    bool onlyGas = nh > 0;
    for (u32 i = 0; i < nh; i++) if (hits[i].addr != inf.gas && hits[i].addr != inf.gas - 4) onlyGas = false;
    CHECK(onlyGas, "Ohne Spielfigur nur noch GAS-Werte im PlayerState (%u)", nh);
    cmd("spawn");
    Info inf3 = info();
    nh = ue_find_player_health(ue, hits, 16, &pl);
    CHECK(find_hit(hits, nh, inf3.health) >= 0, "Nach dem Laden wieder gefunden (0x%llx)", inf3.health);
    freezer_disable(&fz);

    const u64* rs = nullptr;
    const u64* re = nullptr;
    u64 nr = ue_object_ranges(ue, &rs, &re);
    bool inRange = false, sorted = true;
    for (u64 i = 0; i < nr; i++) {
        if (inf3.health >= rs[i] && inf3.health + 4 <= re[i]) inRange = true;
        if (i && rs[i] < rs[i - 1]) sorted = false;
    }
    CHECK(nr > 100 && inRange && sorted, "Objektbereiche: %llu, sortiert, Leben liegt in einem Objekt", nr);

    // ------------------------------------------------------------ 1) Klassische Suche mit Regeneration
    printf("== 1) Klassische Suche (Regeneration an, nur Objektspeicher)\n");
    cmd("heal");
    cmd("regen on");
    pause_ms(50);
    Scanner s;
    scanner_init(&s);
    t0 = plat::now_ms();
    i32 r = scanner_snapshot_ranges(&s, rs, re, nr, nullptr, nullptr);
    CHECK(r == SR_OK, "Abbild nur der Objekte: %.1f MB in %llu Bereichen (%llu ms)", s.snapBytes / 1048576.0, s.regionCount, plat::now_ms() - t0);
    cmd("damage 80");
    pause_ms(20);
    t0 = plat::now_ms();
    r = scanner_filter(&s, FK_DECREASED, nullptr, nullptr);
    const u64 before = s.count;
    scanner_keep_in_ranges(&s, rs, re, nr, true);
    CHECK(r == SR_OK && has(s, inf3.health), "F2 sofort nach dem Treffer: %llu Kandidaten, %llu in Objekten (%llu ms)", before, s.count, plat::now_ms() - t0);
    pause_ms(700);   // Leben regeneriert bis voll
    r = scanner_filter(&s, FK_INCREASED, nullptr, nullptr);
    CHECK(r == SR_OK && has(s, inf3.health), "F3 Leben gestiegen (Regeneration): %llu Kandidaten", s.count);
    r = scanner_filter(&s, FK_UNCHANGED, nullptr, nullptr);
    CHECK(r == SR_OK && has(s, inf3.health), "F4 bei vollem Leben: %llu Kandidaten", s.count);
    cmd("damage 60");
    pause_ms(20);
    r = scanner_filter(&s, FK_DECREASED, nullptr, nullptr);
    pause_ms(700);
    r |= scanner_filter(&s, FK_INCREASED, nullptr, nullptr);
    r |= scanner_filter(&s, FK_UNCHANGED, nullptr, nullptr);
    CHECK(r == SR_OK && has(s, inf3.health) && s.count <= 24, "Zweite Runde: %llu Kandidaten (<= 24, bereit fuer F5)", s.count);
    for (u64 i = 0; i < s.count && i < 8; i++)
        printf("         0x%llx = %.1f (max %.1f)%s\n", s.addr[i], bits_f32(s.val[i]), bits_f32(s.maxv[i]),
               s.addr[i] == inf3.health ? "  <- Leben" : s.addr[i] == inf3.ui ? "  <- UI-Kopie" : s.addr[i] == inf3.gas ? "  <- GAS" : "");

    // Gegenprobe: der alte Ablauf (F4 direkt nach dem Treffer) verliert das Leben
    Scanner s2;
    scanner_init(&s2);
    scanner_snapshot_ranges(&s2, rs, re, nr, nullptr, nullptr);
    cmd("damage 80");
    pause_ms(20);
    scanner_filter(&s2, FK_DECREASED, nullptr, nullptr);
    pause_ms(250);   // Regeneration laeuft gerade
    scanner_filter(&s2, FK_UNCHANGED, nullptr, nullptr);
    CHECK(!has(s2, inf3.health), "Gegenprobe: F4 waehrend der Regeneration verliert das Leben (v1-Problem nachgestellt)");
    scanner_free(&s2);
    pause_ms(700);
    test_classic_timing(rs, re, nr, inf3.health);

    // ------------------------------------------------------------ 2) Einfrieren (aus klassischer Suche)
    printf("== 2) Unendlich Leben (F5)\n");
    u32 owners = 0;
    n = core_build_freeze(&s, &mod, items, FREEZE_MAX, &owners);
    const FreezeItem* hi = nullptr;
    for (u32 i = 0; i < n; i++)
        if (items[i].addr == inf3.health) hi = &items[i];
    CHECK(hi && hi->owner == inf3.comp && hi->addr - hi->owner == 0x1A4,
          "Objekt erkannt: Komponente 0x%llx, Offset 0x%llx", hi ? hi->owner : 0, hi ? hi->addr - hi->owner : 0);
    CHECK(hi && hi->vtable == vt_of(inf3.comp) && hi->outerVtable == vt_of(inf3.actor), "vtable + Outer-vtable (Spielfigur) korrekt");
    FreezeItem sel[FREEZE_MAX];
    memcpy(sel, items, sizeof(FreezeItem) * n);
    FreezeItem fake = sel[0];
    fake.addr = 0x1000; fake.owner = 0;
    u32 ns = n;
    for (int k = 0; k < 4 && ns < FREEZE_MAX; k++) { fake.addr += 4; sel[ns++] = fake; }
    u32 kept = core_prefer_owned(sel, ns);
    bool healthKept = false, noiseKept = false;
    for (u32 i = 0; i < kept; i++) { if (sel[i].addr == inf3.health) healthKept = true; if (!sel[i].owner) noiseKept = true; }
    CHECK(healthKept && !noiseKept && kept == owners, "Auswahl: %u von %u Kandidaten (in Objekten) eingefroren", kept, ns);
    freezer_enable(&fz, items, n);
    for (int k = 0; k < 5; k++) { cmd("damage 50"); pause_ms(30); }
    h = get_health();
    CHECK(fabsf(h - inf3.max) < 0.01f, "5x 50 Schaden -> Leben bleibt bei %.1f (%d Korrekturen)", h, fz.writes);
    cmd("levelup");
    pause_ms(40);
    cmd("damage 60");
    pause_ms(40);
    h = get_health();
    CHECK(fabsf(h - (inf3.max + 50)) < 0.01f, "Nach Level-Up neues Maximum uebernommen: %.1f", h);

    // ------------------------------------------------------------ 3) Profil
    printf("== 3) Profil speichern/laden\n");
    Profile p;
    CHECK(core_build_profile(items, n, &mod, VT_F32, &p), "Profil erstellt: %u Eintraege", p.count);
    const char* ppath = "/tmp/di2trainer_test.profile";
    FILE* pf = fopen(ppath, "wb");
    fwrite(&p, sizeof p, 1, pf);
    fclose(pf);
    Profile p2;
    memset(&p2, 0, sizeof p2);
    pf = fopen(ppath, "rb");
    size_t got = fread(&p2, sizeof p2, 1, pf);
    fclose(pf);
    CHECK(got == 1 && memcmp(&p, &p2, sizeof p) == 0 && profile_matches(p2, mod), "Profil-Datei: %zu Bytes, passt zur Spielversion", sizeof p);
    ModuleInfo other = mod;
    other.timestamp ^= 1;
    CHECK(!profile_matches(p2, other), "Profil wird bei anderer Spielversion abgelehnt");
    freezer_disable(&fz);

    // ------------------------------------------------------------ 4) Schnellsuche nach Respawn
    printf("== 4) Schnellsuche ueber das Profil nach neuem Laden der Spielfigur\n");
    cmd("respawn");
    Info inf4 = info();
    static QuickFindResult qr;
    t0 = plat::now_ms();
    core_quick_find(&p, &mod, &qr);
    bool foundNew = false, zombie = false;
    for (u32 i = 0; i < qr.n; i++) {
        if (qr.addr[i] == inf4.health) foundNew = true;
        if (qr.addr[i] == inf4.z0) zombie = true;
    }
    // Der Koop-Gast hat dieselben Klassen (PlayerState/AttributeSet) -> darf als zweiter Treffer auftauchen,
    // der Trainer meldet dann "mehrdeutig, Schaden + F2".
    CHECK(foundNew && !zombie && qr.n <= 6,
          "Schnellsuche: %u Treffer, neue Adresse gefunden, keine Zombies (%llu ms)", qr.n, plat::now_ms() - t0);
    u32 m2 = core_items_from_quick(&qr, &p, &mod, items, FREEZE_MAX);
    freezer_enable(&fz, items, m2);
    cmd("damage 70");
    pause_ms(40);
    h = get_health();
    CHECK(fabsf(h - (inf3.max + 50)) < 0.01f, "Freeze nach Schnellsuche aktiv: Leben %.1f", h);

    // ------------------------------------------------------------ 5) Veraltete Adresse erkennen
    printf("== 5) Erkennung, wenn die Spielfigur waehrend des Freeze neu geladen wird\n");
    cmd("respawn");
    pause_ms(60);
    CHECK(fz.stale > 0 && freezer_active(&fz) < fz.count, "Altes Objekt erkannt, Schreiben dort gestoppt (stale=%d)", fz.stale);
    freezer_disable(&fz);

    // ------------------------------------------------------------ 6) Mehrdeutige Schnellsuche -> F2
    printf("== 6) Schnellsuche-Kandidaten mit F2 eingrenzen\n");
    Info inf6 = info();
    cmd("regen off");
    Profile pz = p;
    pz.count = 1;
    for (u32 e = 0; e < p.count; e++)
        if (p.entries[e].offset == 0x1A4) pz.entries[0] = p.entries[e];
    pz.entries[0].outerVtableRva = 0;
    core_quick_find(&pz, &mod, &qr);
    CHECK(qr.n > 10, "Ohne Outer-Pruefung %u Treffer (Spieler + Gast + Zombies)", qr.n);
    scanner_set_candidates(&s, qr.addr, qr.val, qr.n);
    cmd("damage 33");
    pause_ms(60);
    r = scanner_filter(&s, FK_DECREASED, nullptr, nullptr);
    CHECK(r == SR_OK && has(s, inf6.health), "Nach Schaden + F2: %llu Kandidaten, Spieler enthalten", s.count);
    cmd("heal");                          // Medkit: wieder voll
    pause_ms(30);
    r = scanner_filter(&s, FK_UNCHANGED, nullptr, nullptr);
    CHECK(r == SR_OK && has(s, inf6.health) && s.count <= 3, "Nach F4 (voll): %llu Kandidat(en), Spieler enthalten", s.count);

    // ------------------------------------------------------------ 7) Ganzzahl-Modus (F9)
    printf("== 7) Ganzzahl-Modus\n");
    char rep[256];
    cmd("ammo", rep, sizeof rep);
    unsigned long long ammoAddr = 0;
    int ammo = 0;
    sscanf(rep, "AMMO %d addr=%llx", &ammo, &ammoAddr);
    scanner_reset(&s);
    s.type = VT_I32;
    r = scanner_snapshot(&s, nullptr, nullptr);
    cmd("freebig");      // Speicher verschwindet zwischendurch
    cmd("shoot"); pause_ms(30);
    r |= scanner_filter(&s, FK_DECREASED, nullptr, nullptr);
    cmd("reload"); pause_ms(30);
    r |= scanner_filter(&s, FK_INCREASED, nullptr, nullptr);
    pause_ms(100);
    r |= scanner_filter(&s, FK_UNCHANGED, nullptr, nullptr);
    cmd("shoot"); pause_ms(30);
    r |= scanner_filter(&s, FK_DECREASED, nullptr, nullptr);
    CHECK(r == SR_OK && has(s, ammoAddr) && s.count <= 24, "Integer-Wert gefunden (volle Speichersuche): %llu Kandidat(en)", s.count);

    // ------------------------------------------------------------ 8) PE-Parser
    if (argc > 2) {
        printf("== 8) PE-Parser an %s\n", argv[2]);
        FileBuf fb;
        if (file_read(argv[2], &fb.d, &fb.n)) {
            ModuleInfo pm;
            bool ok = pe_parse(pe_read_file, &fb, 0x140000000ull, 0, &pm);
            CHECK(ok && pm.hasRdata && pm.hasData && pm.rdataEnd > pm.rdataBegin && pm.dataEnd > pm.dataBegin,
                  "PE erkannt: SizeOfImage 0x%x, .rdata 0x%llx-0x%llx, .data 0x%llx-0x%llx", pm.sizeOfImage,
                  pm.rdataBegin - 0x140000000ull, pm.rdataEnd - 0x140000000ull, pm.dataBegin - 0x140000000ull, pm.dataEnd - 0x140000000ull);
        } else {
            CHECK(false, "Datei nicht lesbar");
        }
    }

    ue_destroy(ue);
    cmd("quit");
    int st = 0;
    waitpid(g_child, &st, 0);
    printf("\nErgebnis: %d bestanden, %d fehlgeschlagen\n", g_ok, g_fail);
    return g_fail ? 1 : 0;
}
