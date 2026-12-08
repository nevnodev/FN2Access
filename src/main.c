// DLL entry, version.dll forwarding, the log file, and the watcher that hooks FightNight2.dll once it is loaded.
#include "fn2access.h"

// ---- no C runtime: the few helpers clang may ask for (built with -fno-builtin so these don't call themselves) ----
void* memcpy(void* d, const void* s, size_t n) {
    volatile uint8_t* dd = (volatile uint8_t*)d;
    const uint8_t* ss = (const uint8_t*)s;
    while (n--) *dd++ = *ss++;
    return d;
}
void* memset(void* d, int c, size_t n) {
    volatile uint8_t* dd = (volatile uint8_t*)d;
    while (n--) *dd++ = (uint8_t)c;
    return d;
}
int _fltused = 0;

void CopyBytes(void* dst, const void* src, size_t n) { memcpy(dst, src, n); }

// ---- version.dll forwarding: each export jumps to the system DLL's function ----
#define VERSION_EXPORTS(X)            \
    X(GetFileVersionInfoA)            \
    X(GetFileVersionInfoByHandle)     \
    X(GetFileVersionInfoExA)          \
    X(GetFileVersionInfoExW)          \
    X(GetFileVersionInfoSizeA)        \
    X(GetFileVersionInfoSizeExA)      \
    X(GetFileVersionInfoSizeExW)      \
    X(GetFileVersionInfoSizeW)        \
    X(GetFileVersionInfoW)            \
    X(VerFindFileA)                   \
    X(VerFindFileW)                   \
    X(VerInstallFileA)                \
    X(VerInstallFileW)                \
    X(VerLanguageNameA)               \
    X(VerLanguageNameW)               \
    X(VerQueryValueA)                 \
    X(VerQueryValueW)

#define DECLARE_PTR(n) void* p_##n;
VERSION_EXPORTS(DECLARE_PTR)
#define DECLARE_STUB(n) \
    __attribute__((naked)) void stub_##n(void) { __asm__ volatile("jmpq *p_" #n "(%rip)"); }
VERSION_EXPORTS(DECLARE_STUB)

static void LoadRealVersion(void) {
    WCHAR path[MAX_PATH];
    UINT len = GetSystemDirectoryW(path, MAX_PATH - 16);
    lstrcpyW(path + len, L"\\version.dll");
    HMODULE real = LoadLibraryW(path);
    if (!real) return;
#define RESOLVE(n) p_##n = (void*)GetProcAddress(real, #n);
    VERSION_EXPORTS(RESOLVE)
}

// ---- log file: <game folder>\logs\fn2-access.log ----
static HANDLE g_log = INVALID_HANDLE_VALUE;
static CRITICAL_SECTION g_log_lock;
static ULONGLONG g_t0;
static unsigned g_lines;
#define MAX_LINES 400000u

void LogOpen(void) {
    WCHAR path[MAX_PATH];
    DWORD n = GetModuleFileNameW(0, path, MAX_PATH);
    while (n && path[n - 1] != L'\\') n--;
    path[n] = 0;
    lstrcatW(path, L"logs");
    CreateDirectoryW(path, 0);
    lstrcatW(path, L"\\fn2-access.log");
    g_log = CreateFileW(path, GENERIC_WRITE, FILE_SHARE_READ, 0, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, 0);
    InitializeCriticalSection(&g_log_lock);
    g_t0 = GetTickCount64();
}

void LogRaw(const char* s) {
    if (g_log == INVALID_HANDLE_VALUE) return;
    EnterCriticalSection(&g_log_lock);
    if (g_lines < MAX_LINES) {
        char stamp[32];
        ULONGLONG ms = GetTickCount64() - g_t0;
        int k = wsprintfA(stamp, "[%6u.%03u] ", (unsigned)(ms / 1000), (unsigned)(ms % 1000));
        DWORD w;
        WriteFile(g_log, stamp, k, &w, 0);
        WriteFile(g_log, s, lstrlenA(s), &w, 0);
        WriteFile(g_log, "\r\n", 2, &w, 0);
        if (++g_lines == MAX_LINES) WriteFile(g_log, "log limit reached\r\n", 19, &w, 0);
    }
    LeaveCriticalSection(&g_log_lock);
}

void LogF(const char* fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    wvsprintfA(buf, fmt, ap);
    va_end(ap);
    LogRaw(buf);
}

// ---- watcher: waits for the game code DLL (the first start builds it, which takes minutes), then hooks it ----
static DWORD WINAPI Watcher(void* unused) {
    (void)unused;
    HMODULE game = 0;
    MenuInit();
    SpeechInit();
    while (!(game = GetModuleHandleW(L"FightNight2.dll"))) Sleep(2);
    LogF("FightNight2.dll loaded at %p", game);
    // full call logging only when fn2-access-debug.txt is next to the game; it slows the menus down a lot
    WCHAR flag[MAX_PATH];
    DWORD n = GetModuleFileNameW(0, flag, MAX_PATH);
    while (n && flag[n - 1] != L'\\') n--;
    flag[n] = 0;
    lstrcatW(flag, L"fn2-access-debug.txt");
    LoggingHooksInstall(game, GetFileAttributesW(flag) != INVALID_FILE_ATTRIBUTES);
    SoundHooksInstall(game);
    // the call tracer only when fn2-access-trace.txt is next to the game (see trace.c)
    flag[n] = 0;
    lstrcatW(flag, L"fn2-access-trace.txt");
    if (GetFileAttributesW(flag) != INVALID_FILE_ATTRIBUTES) TraceInstall(game, flag);

    // Ctrl+Shift+M drops a numbered marker in the log, to line up the log with what you did.
    // Ctrl+Shift+R says the last announcement again.
    unsigned mark = 0;
    BOOL m_down = FALSE, r_down = FALSE;
    for (;;) {
        BOOL cs = (GetAsyncKeyState(VK_CONTROL) & 0x8000) && (GetAsyncKeyState(VK_SHIFT) & 0x8000);
        BOOL m_now = cs && (GetAsyncKeyState('M') & 0x8000);
        BOOL r_now = cs && (GetAsyncKeyState('R') & 0x8000);
        if (m_now && !m_down) LogF("---------------- MARK %u ----------------", ++mark);
        if (r_now && !r_down) SpeakRepeat();
        m_down = m_now;
        r_down = r_now;
        MenuTick();
        PostTick();
        SoundTick();
        Sleep(30);
    }
}

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, void* reserved) {
    (void)reserved;
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(inst);
        LoadRealVersion();
        LogOpen();
        LogRaw("fn2-access started (menu speech + logging)");
        HANDLE t = CreateThread(0, 0, Watcher, 0, 0, 0);
        if (t) CloseHandle(t);
    }
    return TRUE;
}
