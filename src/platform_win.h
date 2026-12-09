// Windows-spezifische Helfer (Prozess finden/oeffnen), genutzt von main_win.cpp.
#pragma once
#include "types.h"
#include "uobject.h"

u32  win_find_process(const wchar_t* exeName);
bool win_open_process(u32 pid, u32* lastError);
void win_close_process();
bool win_process_alive();
bool win_main_module(u32 pid, const wchar_t* exeName, u64* base, u64* size);
bool win_module_info(u64 base, u64 size, ModuleInfo* mi);
