// Plattform-Schnittstelle. Implementiert von platform_win.cpp (der Trainer)
// und tests/platform_linux.cpp (automatische Tests gegen einen Dummy-Prozess).
#pragma once
#include "types.h"

namespace plat {
    void* mem_alloc(u64 bytes);               // nullptr bei Fehler, nicht genullt
    void* mem_realloc(void* p, u64 bytes);
    void  mem_free(void* p);

    u64  now_ms();
    void sleep_ms(u32 ms);

    typedef void (*ThreadFn)(void* arg);
    bool thread_start(ThreadFn fn, void* arg);

    // Zugriff auf den angehaengten Zielprozess (das Spiel).
    bool proc_read(u64 addr, void* buf, u64 size);         // true nur wenn ALLE Bytes gelesen wurden
    bool proc_write(u64 addr, const void* buf, u64 size);  // true nur wenn ALLE Bytes geschrieben wurden
    u32  last_error();                                     // Fehlercode des letzten fehlgeschlagenen Aufrufs
    typedef bool (*RegionCb)(void* ctx, u64 base, u64 size);  // false = Aufzaehlung abbrechen
    bool proc_regions(RegionCb cb, void* ctx);             // committed + privat + Lesen/Schreiben, aufsteigend

    // Temporaere Datei fuer das Speicherabbild.
    struct TempFile;
    TempFile* tmp_create(u64 bytesNeeded, int* err);       // err: 1 = zu wenig Platz, 2 = Anlegen fehlgeschlagen
    bool tmp_write(TempFile* f, const void* buf, u64 size);
    bool tmp_rewind(TempFile* f);
    bool tmp_read(TempFile* f, void* buf, u64 size);
    void tmp_close(TempFile* f);
}
