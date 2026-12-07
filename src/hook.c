// Minimal inline detours for the recompiled game functions in FightNight2.dll.
//
// Every guest function is a clang-built x64 function with a short, plain prologue (push, sub rsp, mov, lea), so a
// tiny length decoder is enough: it copies whole instructions until 5 bytes are covered and refuses anything it does
// not know (RIP-relative operands, branches other than a leading jmp rel32). A refused hook is logged and skipped;
// the game then runs that function untouched.
#include "fn2access.h"

typedef struct {
    uint8_t* target;
    void* detour;
    uint8_t* tramp;  // copied prologue + jmp back; call this as the original
    uint8_t* relay;  // near jmp to the detour, the target's rel32 lands here
} Hook;

static uint8_t* g_block;  // executable memory within +-2 GB of the game DLL
static size_t g_used, g_size;
int g_hook_quiet;  // set by the tracer: no log line per refused prologue (and no logging while threads are suspended)

static uint8_t* AllocNear(uint8_t* near_addr, size_t size) {
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    uintptr_t gran = si.dwAllocationGranularity;
    uintptr_t lo = (uintptr_t)near_addr > 0x70000000u ? (uintptr_t)near_addr - 0x70000000u : gran;
    uintptr_t hi = (uintptr_t)near_addr + 0x70000000u;
    // look below first, then above
    for (uintptr_t a = ((uintptr_t)near_addr & ~(gran - 1)) - gran; a > lo; a -= gran) {
        void* p = VirtualAlloc((void*)a, size, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE);
        if (p) return (uint8_t*)p;
    }
    for (uintptr_t a = ((uintptr_t)near_addr & ~(gran - 1)) + gran; a < hi; a += gran) {
        void* p = VirtualAlloc((void*)a, size, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE);
        if (p) return (uint8_t*)p;
    }
    return 0;
}

// length of a ModRM operand (modrm byte + sib + displacement); -1 when RIP-relative
static int ModRmLen(const uint8_t* p) {
    uint8_t m = p[0], mod = m >> 6, rm = m & 7;
    int len = 1;
    if (mod == 3) return len;
    if (rm == 4) {
        len++;
        if (mod == 0 && (p[1] & 7) == 5) len += 4;
    } else if (mod == 0 && rm == 5) {
        return -1;
    }
    if (mod == 1) len += 1;
    if (mod == 2) len += 4;
    return len;
}

// length of one instruction we know how to relocate, 0 when unknown
static int InsnLen(const uint8_t* p) {
    int n = 0;
    if ((p[0] & 0xF0) == 0x40) n = 1;  // REX
    uint8_t op = p[n];
    if (op >= 0x50 && op <= 0x5F) return n + 1;  // push/pop reg
    int m;
    switch (op) {
        case 0x89:
        case 0x8B:
        case 0x8D:
        case 0x31:
        case 0x33:
        case 0x85:
            m = ModRmLen(p + n + 1);
            return m < 0 ? 0 : n + 1 + m;
        case 0x83:
            m = ModRmLen(p + n + 1);
            return m < 0 ? 0 : n + 1 + m + 1;
        case 0x81:
        case 0xC7:
            m = ModRmLen(p + n + 1);
            return m < 0 ? 0 : n + 1 + m + 4;
        default:
            return 0;
    }
}

static void WriteAbsJmp(uint8_t* at, const void* to) {
    at[0] = 0xFF;
    at[1] = 0x25;
    *(uint32_t*)(at + 2) = 0;
    *(uint64_t*)(at + 6) = (uint64_t)to;
}

// installs one detour; returns the original to call, or 0 when the prologue is not one we can move
void* HookInstall(void* target_v, void* detour, const char* label) {
    uint8_t* target = (uint8_t*)target_v;
    if (!g_block) {
        g_size = 4 * 1024 * 1024;  // room for the tracer's thousands of hooks
        g_block = AllocNear(target, g_size);
        if (!g_block) {
            LogF("hook: no executable memory near the game code, nothing hooked");
            return 0;
        }
    }
    if (g_used + 64 > g_size) {
        if (!g_hook_quiet) LogF("hook: out of trampoline space at %s", label);
        return 0;
    }
    uint8_t* tramp = g_block + g_used;
    uint8_t* relay = tramp + 40;

    int stolen = 0;
    if (target[0] == 0xE9) {
        // the function is a jmp rel32 to its body: the original is that body
        int32_t rel = *(int32_t*)(target + 1);
        WriteAbsJmp(tramp, target + 5 + rel);
        stolen = 5;
    } else {
        while (stolen < 5) {
            int len = InsnLen(target + stolen);
            if (!len) {
                if (!g_hook_quiet) LogF("hook: %s not hooked, unknown prologue byte %02X at +%d", label, target[stolen], stolen);
                return 0;
            }
            stolen += len;
        }
        if (stolen > 24) {
            if (!g_hook_quiet) LogF("hook: %s not hooked, prologue too long", label);
            return 0;
        }
        CopyBytes(tramp, target, stolen);
        WriteAbsJmp(tramp + stolen, target + stolen);
    }
    WriteAbsJmp(relay, detour);
    g_used += 64;

    // patch the first 8 bytes in one aligned store when possible, so no thread sees half a jmp
    DWORD old;
    if (!VirtualProtect(target, 16, PAGE_EXECUTE_READWRITE, &old)) {
        if (!g_hook_quiet) LogF("hook: %s VirtualProtect failed", label);
        return 0;
    }
    uint8_t patch[8];
    CopyBytes(patch, target, 8);
    patch[0] = 0xE9;
    *(int32_t*)(patch + 1) = (int32_t)(relay - (target + 5));
    if (((uintptr_t)target & 7) == 0) {
        InterlockedExchange64((volatile LONG64*)target, *(LONG64*)patch);
    } else {
        CopyBytes(target, patch, 5);
    }
    VirtualProtect(target, 16, old, &old);
    FlushInstructionCache(GetCurrentProcess(), target, 16);
    return tramp;
}
