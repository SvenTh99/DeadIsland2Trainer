#pragma once
#include "platform.h"

static const u64 MU_PAGE  = 4096;
static const u64 MU_CHUNK = 4ull << 20;  // 4 MB

// Liest [addr, addr+n) aus dem Spiel. Nicht lesbare Seiten werden mit 0 gefuellt
// und in pageOk[] mit 0 markiert. Gibt true zurueck, wenn mindestens eine Seite lesbar war.
// n muss ein Vielfaches von MU_PAGE sein, pageOk braucht n / MU_PAGE Eintraege.
bool read_tolerant(u64 addr, u8* buf, u64 n, u8* pageOk);
