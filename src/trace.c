// Call tracer, for finding game state that is only shown as pictures (the heavy bag's lit area, the combo dummy).
// Only active when fn2-access-trace.txt is next to FightNight2.exe. It hooks every exported guest function (or only
// those in the hex ranges listed in that file, one "lo hi" pair per line), counts their calls, and every 250 ms
// writes one log line:
//   +XXXXXX*n(a1,a2,a3|ecx)  a function that was idle for a second or more was called n times (last call's args)
//   -XXXXXX                  a function that ran in every interval for a second or more stopped
// so per-frame code stays quiet while events, and things that start or stop with what is on screen, show up next to
// the Ctrl+Shift+M markers.
#include "fn2access.h"
#include <tlhelp32.h>

extern int g_hook_quiet;

#define MAX_FUNCS 24000
#define STREAK 4  // intervals (of 250 ms) idle or busy before a call or a stop is worth a line

typedef struct {
    uint32_t va;
    uint8_t idle, busy;  // consecutive intervals without / with calls (capped)
    uint32_t last;       // count at the previous interval
} FnInfo;

static GuestFn* g_tr_orig;
static volatile uint32_t* g_tr_count;
static uint32_t (*g_tr_args)[4];
static FnInfo* g_tr_info;
static int g_tr_n;
static uint32_t g_ranges[64][2];
static int g_nranges;

static void TraceCommon(X86Regs* ctx, uint8_t* base, uint64_t idx) {
    g_tr_count[idx]++;
    uint32_t* a = g_tr_args[idx];
    const uint32_t* st = (const uint32_t*)(base + ctx->esp);
    a[0] = st[1];
    a[1] = st[2];
    a[2] = st[3];
    a[3] = ctx->ecx;
    g_tr_orig[idx](ctx, base);
}

static uint32_t ParseHex(const char** pp) {
    const char* p = *pp;
    while (*p == ' ' || *p == '\t' || *p == ',') p++;
    if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) p += 2;
    uint32_t v = 0;
    for (;; p++) {
        char c = *p;
        if (c >= '0' && c <= '9') v = v * 16 + (c - '0');
        else if (c >= 'a' && c <= 'f') v = v * 16 + (c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') v = v * 16 + (c - 'A' + 10);
        else break;
    }
    *pp = p;
    return v;
}

static void ReadRanges(const WCHAR* path) {
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, 0, OPEN_EXISTING, 0, 0);
    if (f == INVALID_HANDLE_VALUE) return;
    char buf[4096];
    DWORD got = 0;
    ReadFile(f, buf, sizeof buf - 1, &got, 0);
    CloseHandle(f);
    buf[got] = 0;
    const char* p = buf;
    while (*p && g_nranges < 64) {
        const char* q = p;
        uint32_t lo = ParseHex(&q);
        uint32_t hi = ParseHex(&q);
        if (q != p && hi > lo) {
            g_ranges[g_nranges][0] = lo;
            g_ranges[g_nranges][1] = hi;
            g_nranges++;
        }
        while (*q && *q != '\n') q++;
        if (*q) q++;
        p = q;
    }
}

static int InRanges(uint32_t va) {
    if (!g_nranges) return 1;
    for (int i = 0; i < g_nranges; i++)
        if (va >= g_ranges[i][0] && va < g_ranges[i][1]) return 1;
    return 0;
}

// a small stub per hook: mov r8, idx; jmp TraceCommon (the guest functions only take rcx and rdx)
static uint8_t* MakeStub(uint8_t* at, uint32_t idx) {
    at[0] = 0x49;  // mov r8, imm64
    at[1] = 0xB8;
    *(uint64_t*)(at + 2) = idx;
    at[10] = 0xFF;  // jmp [rip+0]
    at[11] = 0x25;
    *(uint32_t*)(at + 12) = 0;
    *(uint64_t*)(at + 16) = (uint64_t)(void*)TraceCommon;
    return at;
}

// stops every other thread of the game while hooks go in; returns the count, ips gets where each one stood
static int SuspendOthers(HANDLE* th, int max, uint64_t* ips) {
    int n = 0;
    DWORD me = GetCurrentThreadId(), pid = GetCurrentProcessId();
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snap == INVALID_HANDLE_VALUE) return 0;
    THREADENTRY32 te;
    te.dwSize = sizeof te;
    for (BOOL ok = Thread32First(snap, &te); ok && n < max; ok = Thread32Next(snap, &te)) {
        if (te.th32OwnerProcessID != pid || te.th32ThreadID == me) continue;
        HANDLE h = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT, FALSE, te.th32ThreadID);
        if (!h) continue;
        if (SuspendThread(h) == (DWORD)-1) {
            CloseHandle(h);
            continue;
        }
        CONTEXT c;
        c.ContextFlags = CONTEXT_CONTROL;
        ips[n] = GetThreadContext(h, &c) ? c.Rip : 0;
        th[n++] = h;
    }
    CloseHandle(snap);
    return n;
}

static void Flush(char* line, int* len) {
    if (*len) {
        line[*len] = 0;
        LogRaw(line);
        *len = 0;
    }
}

static DWORD WINAPI TraceLogger(void* unused) {
    (void)unused;
    static char line[1100];
    int len = 0;
    for (;;) {
        Sleep(250);
        for (int i = 0; i < g_tr_n; i++) {
            FnInfo* f = &g_tr_info[i];
            uint32_t c = g_tr_count[i], d = c - f->last;
            f->last = c;
            char item[96];
            int k = 0;
            if (d) {
                if (f->idle >= STREAK) {
                    uint32_t* a = g_tr_args[i];
                    k = wsprintfA(item, " +%06X*%u(%X,%X,%X|%X)", f->va, d, a[0], a[1], a[2], a[3]);
                }
                f->idle = 0;
                if (f->busy < 255) f->busy++;
            } else {
                if (f->busy >= STREAK) k = wsprintfA(item, " -%06X", f->va);
                f->busy = 0;
                if (f->idle < 255) f->idle++;
            }
            if (k) {
                if (len + k > 1000) Flush(line, &len);
                if (!len) len = wsprintfA(line, "T");
                CopyBytes(line + len, item, k);
                len += k;
            }
        }
        Flush(line, &len);
    }
}

void TraceInstall(HMODULE game, const WCHAR* cfg) {
    ReadRanges(cfg);
    uint8_t* img = (uint8_t*)game;
    IMAGE_NT_HEADERS64* nt = (IMAGE_NT_HEADERS64*)(img + ((IMAGE_DOS_HEADER*)img)->e_lfanew);
    IMAGE_DATA_DIRECTORY* dd = &nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
    if (!dd->VirtualAddress) {
        LogF("trace: no export table");
        return;
    }
    IMAGE_EXPORT_DIRECTORY* ed = (IMAGE_EXPORT_DIRECTORY*)(img + dd->VirtualAddress);
    uint32_t* names = (uint32_t*)(img + ed->AddressOfNames);
    uint16_t* ords = (uint16_t*)(img + ed->AddressOfNameOrdinals);
    uint32_t* funcs = (uint32_t*)(img + ed->AddressOfFunctions);

    size_t n = MAX_FUNCS;
    g_tr_orig = (GuestFn*)VirtualAlloc(0, n * sizeof(GuestFn), MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    g_tr_count = (volatile uint32_t*)VirtualAlloc(0, n * 4, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    g_tr_args = VirtualAlloc(0, n * 16, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    g_tr_info = (FnInfo*)VirtualAlloc(0, n * sizeof(FnInfo), MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    uint8_t* stubs = (uint8_t*)VirtualAlloc(0, n * 32, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE);
    if (!g_tr_orig || !g_tr_count || !g_tr_args || !g_tr_info || !stubs) {
        LogF("trace: out of memory");
        return;
    }

    static HANDLE th[512];
    static uint64_t ips[512];
    int nth = SuspendOthers(th, 512, ips);
    g_hook_quiet = 1;
    int tried = 0, skipped_busy = 0;
    for (DWORD i = 0; i < ed->NumberOfNames && g_tr_n < MAX_FUNCS; i++) {
        const char* nm = (const char*)(img + names[i]);
        if (lstrlenA(nm) != 19 || nm[0] != '_' || nm[7] != 's' || nm[8] != 'u' || nm[9] != 'b' || nm[10] != '_') continue;
        const char* hp = nm + 11;
        uint32_t va = ParseHex(&hp);
        if (!InRanges(va)) continue;
        uint8_t* fn = img + funcs[ords[i]];
        int busy = 0;
        for (int t = 0; t < nth; t++)
            if (ips[t] >= (uint64_t)fn && ips[t] < (uint64_t)fn + 24) busy = 1;
        if (busy) {
            skipped_busy++;
            continue;
        }
        tried++;
        int idx = g_tr_n;
        void* orig = HookInstall(fn, MakeStub(stubs + idx * 32, idx), "trace");
        if (!orig) continue;
        g_tr_orig[idx] = (GuestFn)orig;
        g_tr_info[idx].va = va;
        g_tr_info[idx].idle = STREAK;  // the first call of anything is logged
        g_tr_n++;
    }
    FlushInstructionCache(GetCurrentProcess(), 0, 0);
    g_hook_quiet = 0;
    for (int t = 0; t < nth; t++) {
        ResumeThread(th[t]);
        CloseHandle(th[t]);
    }
    LogF("trace: hooked %d of %d functions (%d ranges, %d threads paused, %d skipped as running)", g_tr_n, tried,
         g_nranges, nth, skipped_busy);
    HANDLE h = CreateThread(0, 0, TraceLogger, 0, 0, 0);
    if (h) CloseHandle(h);
}
