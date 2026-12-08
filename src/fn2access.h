// fn2-access: accessibility add-on for the Fight Night Round 2 recomp, loaded as a version.dll proxy.
// Built without a C runtime: only kernel32 and user32.
#pragma once
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

typedef unsigned char uint8_t;
typedef unsigned short uint16_t;
typedef unsigned int uint32_t;
typedef int int32_t;
typedef unsigned long long uint64_t;

// the recompiled code's CPU state (compiler/include/cpu/x86_context.h); only the leading registers are used here
typedef struct {
    uint32_t eax, ecx, edx, ebx, esp, ebp, esi, edi;
} X86Regs;

// every guest function: void sub_XXXXXXXX(X86Context& ctx, uint8_t* base)
typedef void (*GuestFn)(X86Regs* ctx, uint8_t* base);

void CopyBytes(void* dst, const void* src, size_t n);
void LogOpen(void);
void LogF(const char* fmt, ...);
void LogRaw(const char* s);
void* HookInstall(void* target, void* detour, const char* label);
void LoggingHooksInstall(HMODULE game, int verbose);
void SoundHooksInstall(HMODULE game);  // sound.c
void SoundTick(void);
void TrainingScore(char* out, int cap);
void TraceInstall(HMODULE game, const WCHAR* cfg);  // trace.c

// speech.c
void SpeechInit(void);
void Speak(const char* utf8);
void SpeakRepeat(void);

// menu.c
void MenuInit(void);
void MenuOnCommand(const char* cmd);
void MenuOnText(const char* id, const char* text);
void MenuTick(void);
void MenuOnGameTitle(const char* text);
void MenuOnGameItem(const char* text);
// post-fight tables: reads a finished burst of numbers (called with MenuTick)
void PostTick(void);

// GetTickCount64 of the runtime's last fn2access_Speak call
extern volatile ULONGLONG g_ext_speak_at;
