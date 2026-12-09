// Minimale Win32-Deklarationen (kein Windows SDK noetig). Nur x64.
#pragma once
#include "types.h"

typedef void* HANDLE;
typedef int   BOOL;
typedef u32   DWORD;
typedef u16   WORD;

#ifdef TRAINER_WIN_EMU
#define WINIMP extern "C"            // Test-Build: Windows-API wird unter Linux emuliert (tests/win_emu.cpp)
#else
#define WINIMP extern "C" __declspec(dllimport)
#endif

static_assert(sizeof(wchar_t) == 2, "Windows-Ziel erwartet (UTF-16 wchar_t)");

struct MEMORY_BASIC_INFORMATION_W {
    u64   BaseAddress;
    u64   AllocationBase;
    DWORD AllocationProtect;
    WORD  PartitionId;
    WORD  pad0;
    u64   RegionSize;
    DWORD State;
    DWORD Protect;
    DWORD Type;
    DWORD pad1;
};
static_assert(sizeof(MEMORY_BASIC_INFORMATION_W) == 48, "MEMORY_BASIC_INFORMATION");
static_assert(__builtin_offsetof(MEMORY_BASIC_INFORMATION_W, RegionSize) == 24, "MBI.RegionSize");
static_assert(__builtin_offsetof(MEMORY_BASIC_INFORMATION_W, State) == 32, "MBI.State");
static_assert(__builtin_offsetof(MEMORY_BASIC_INFORMATION_W, Type) == 40, "MBI.Type");

struct PROCESSENTRY32W_ {
    DWORD   dwSize;
    DWORD   cntUsage;
    DWORD   th32ProcessID;
    u64     th32DefaultHeapID;
    DWORD   th32ModuleID;
    DWORD   cntThreads;
    DWORD   th32ParentProcessID;
    i32     pcPriClassBase;
    DWORD   dwFlags;
    wchar_t szExeFile[260];
};
static_assert(sizeof(PROCESSENTRY32W_) == 568, "PROCESSENTRY32W");
static_assert(__builtin_offsetof(PROCESSENTRY32W_, th32DefaultHeapID) == 16, "PE32.HeapID");
static_assert(__builtin_offsetof(PROCESSENTRY32W_, szExeFile) == 44, "PE32.szExeFile");

struct MODULEENTRY32W_ {
    DWORD   dwSize;
    DWORD   th32ModuleID;
    DWORD   th32ProcessID;
    DWORD   GlblcntUsage;
    DWORD   ProccntUsage;
    u64     modBaseAddr;
    DWORD   modBaseSize;
    u64     hModule;
    wchar_t szModule[256];
    wchar_t szExePath[260];
};
static_assert(sizeof(MODULEENTRY32W_) == 1080, "MODULEENTRY32W");
static_assert(__builtin_offsetof(MODULEENTRY32W_, modBaseAddr) == 24, "ME32.modBaseAddr");
static_assert(__builtin_offsetof(MODULEENTRY32W_, modBaseSize) == 32, "ME32.modBaseSize");
static_assert(__builtin_offsetof(MODULEENTRY32W_, szModule) == 48, "ME32.szModule");
static_assert(__builtin_offsetof(MODULEENTRY32W_, szExePath) == 560, "ME32.szExePath");

struct SYSTEMTIME_ { WORD wYear, wMonth, wDayOfWeek, wDay, wHour, wMinute, wSecond, wMilliseconds; };
static_assert(sizeof(SYSTEMTIME_) == 16, "SYSTEMTIME");

typedef DWORD (*THREAD_START_FN)(void* param);

// kernel32
WINIMP HANDLE OpenProcess(DWORD access, BOOL inherit, DWORD pid);
WINIMP BOOL   CloseHandle(HANDLE h);
WINIMP BOOL   ReadProcessMemory(HANDLE p, const void* addr, void* buf, usize size, usize* done);
WINIMP BOOL   WriteProcessMemory(HANDLE p, void* addr, const void* buf, usize size, usize* done);
WINIMP usize  VirtualQueryEx(HANDLE p, const void* addr, MEMORY_BASIC_INFORMATION_W* mbi, usize len);
WINIMP HANDLE CreateToolhelp32Snapshot(DWORD flags, DWORD pid);
WINIMP BOOL   Process32FirstW(HANDLE snap, PROCESSENTRY32W_* pe);
WINIMP BOOL   Process32NextW(HANDLE snap, PROCESSENTRY32W_* pe);
WINIMP BOOL   Module32FirstW(HANDLE snap, MODULEENTRY32W_* me);
WINIMP BOOL   Module32NextW(HANDLE snap, MODULEENTRY32W_* me);
WINIMP DWORD  GetLastError(void);
WINIMP void   Sleep(DWORD ms);
WINIMP u64    GetTickCount64(void);
WINIMP HANDLE CreateThread(void* attrs, usize stack, THREAD_START_FN fn, void* param, DWORD flags, DWORD* tid);
#ifdef TRAINER_WIN_EMU
extern "C" [[noreturn]] void ExitProcess(u32 code);
#else
extern "C" [[noreturn]] __declspec(dllimport) void ExitProcess(u32 code);
#endif
WINIMP HANDLE GetStdHandle(DWORD which);
WINIMP BOOL   WriteConsoleW(HANDLE h, const void* buf, DWORD chars, DWORD* written, void* reserved);
WINIMP BOOL   ReadConsoleW(HANDLE h, void* buf, DWORD chars, DWORD* read, void* control);
WINIMP BOOL   FlushConsoleInputBuffer(HANDLE h);
WINIMP BOOL   GetConsoleMode(HANDLE h, DWORD* mode);
WINIMP BOOL   SetConsoleMode(HANDLE h, DWORD mode);
WINIMP BOOL   SetConsoleTitleW(const wchar_t* title);
typedef BOOL (*CTRL_HANDLER_FN)(DWORD ctrlType);
WINIMP BOOL   SetConsoleCtrlHandler(CTRL_HANDLER_FN handler, BOOL add);
WINIMP BOOL   SetConsoleTextAttribute(HANDLE h, WORD attr);
WINIMP BOOL   Beep(DWORD freq, DWORD ms);
WINIMP HANDLE GetProcessHeap(void);
WINIMP void*  HeapAlloc(HANDLE heap, DWORD flags, usize bytes);
WINIMP void*  HeapReAlloc(HANDLE heap, DWORD flags, void* p, usize bytes);
WINIMP BOOL   HeapFree(HANDLE heap, DWORD flags, void* p);
WINIMP DWORD  GetTempPathW(DWORD len, wchar_t* buf);
WINIMP HANDLE CreateFileW(const wchar_t* name, DWORD access, DWORD share, void* sa, DWORD disposition, DWORD flags, HANDLE tmpl);
WINIMP BOOL   WriteFile(HANDLE h, const void* buf, DWORD n, DWORD* done, void* overlapped);
WINIMP BOOL   ReadFile(HANDLE h, void* buf, DWORD n, DWORD* done, void* overlapped);
WINIMP BOOL   SetFilePointerEx(HANDLE h, i64 distance, i64* newPos, DWORD method);
WINIMP BOOL   GetDiskFreeSpaceExW(const wchar_t* dir, u64* availToCaller, u64* total, u64* totalFree);
WINIMP DWORD  GetModuleFileNameW(void* module, wchar_t* buf, DWORD len);
WINIMP DWORD  GetEnvironmentVariableW(const wchar_t* name, wchar_t* buf, DWORD len);
WINIMP DWORD  WaitForSingleObject(HANDLE h, DWORD ms);
WINIMP void   GetLocalTime(SYSTEMTIME_* st);
// user32
WINIMP short  GetAsyncKeyState(int vk);
// winmm
WINIMP u32    timeBeginPeriod(u32 ms);

enum : u32 {
    W_PROCESS_VM_OPERATION      = 0x0008,
    W_PROCESS_VM_READ           = 0x0010,
    W_PROCESS_VM_WRITE          = 0x0020,
    W_PROCESS_QUERY_INFORMATION = 0x0400,
    W_SYNCHRONIZE               = 0x00100000,
    W_TH32CS_SNAPPROCESS        = 0x00000002,
    W_TH32CS_SNAPMODULE         = 0x00000008,
    W_TH32CS_SNAPMODULE32       = 0x00000010,
    W_MEM_COMMIT                = 0x1000,
    W_MEM_PRIVATE               = 0x20000,
    W_PAGE_READWRITE            = 0x04,
    W_GENERIC_READ              = 0x80000000u,
    W_GENERIC_WRITE             = 0x40000000u,
    W_CREATE_ALWAYS             = 2,
    W_OPEN_EXISTING             = 3,
    W_FILE_ATTRIBUTE_NORMAL     = 0x00000080,
    W_FILE_ATTRIBUTE_TEMPORARY  = 0x00000100,
    W_FILE_FLAG_DELETE_ON_CLOSE = 0x04000000,
    W_FILE_FLAG_SEQUENTIAL_SCAN = 0x08000000,
    W_FILE_BEGIN                = 0,
    W_WAIT_OBJECT_0             = 0,
    W_STD_INPUT_HANDLE          = 0xFFFFFFF6u,   // (DWORD)-10
    W_STD_OUTPUT_HANDLE         = 0xFFFFFFF5u,   // (DWORD)-11
    W_ENABLE_QUICK_EDIT_MODE    = 0x0040,
    W_ENABLE_EXTENDED_FLAGS     = 0x0080,
};

static inline bool handle_invalid(HANDLE h) { return h == nullptr || (i64)h == -1; }
