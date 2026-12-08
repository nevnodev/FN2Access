// Speech output on its own thread, so the game never waits on it.
// NVDA through nvdaControllerClient64.dll when that DLL is next to the game and NVDA is running; Windows SAPI otherwise.
#define COBJMACROS
#include "fn2access.h"
#include <sapi.h>

typedef unsigned long(__stdcall* NvdaTestFn)(void);
typedef unsigned long(__stdcall* NvdaSpeakFn)(const wchar_t*);
typedef unsigned long(__stdcall* NvdaCancelFn)(void);

static NvdaTestFn nvda_test;
static NvdaSpeakFn nvda_speak;
static NvdaCancelFn nvda_cancel;
static ISpVoice* g_voice;

static CRITICAL_SECTION g_lock;
static HANDLE g_event;
static WCHAR g_pending[2048];
static int g_has_pending;
static WCHAR g_last[2048];  // for the repeat key

static void LoadNvdaClient(void) {
    WCHAR path[MAX_PATH];
    DWORD n = GetModuleFileNameW(0, path, MAX_PATH);
    while (n && path[n - 1] != L'\\') n--;
    path[n] = 0;
    lstrcatW(path, L"nvdaControllerClient64.dll");
    HMODULE m = LoadLibraryW(path);
    if (!m) {
        LogRaw("speech: nvdaControllerClient64.dll not found next to the game, using SAPI");
        return;
    }
    nvda_test = (NvdaTestFn)GetProcAddress(m, "nvdaController_testIfRunning");
    nvda_speak = (NvdaSpeakFn)GetProcAddress(m, "nvdaController_speakText");
    nvda_cancel = (NvdaCancelFn)GetProcAddress(m, "nvdaController_cancelSpeech");
    if (!nvda_test || !nvda_speak || !nvda_cancel) {
        nvda_test = 0;
        LogRaw("speech: nvdaControllerClient64.dll is missing functions, using SAPI");
    } else {
        LogRaw("speech: NVDA controller client loaded");
    }
}

static void Output(const WCHAR* text) {
    if (nvda_test && nvda_test() == 0) {
        nvda_cancel();
        nvda_speak(text);
        return;
    }
    if (!g_voice) {
        if (FAILED(CoCreateInstance(&CLSID_SpVoice, 0, CLSCTX_ALL, &IID_ISpVoice, (void**)&g_voice))) {
            g_voice = 0;
            LogRaw("speech: no NVDA and no SAPI voice, nothing spoken");
            return;
        }
    }
    ISpVoice_Speak(g_voice, text, SPF_ASYNC | SPF_PURGEBEFORESPEAK | SPF_IS_NOT_XML, 0);
}

static DWORD WINAPI SpeechThread(void* unused) {
    (void)unused;
    CoInitializeEx(0, COINIT_MULTITHREADED);
    LoadNvdaClient();
    WCHAR text[2048];
    for (;;) {
        WaitForSingleObject(g_event, INFINITE);
        EnterCriticalSection(&g_lock);
        int has = g_has_pending;
        if (has) lstrcpynW(text, g_pending, 2048);
        g_has_pending = 0;
        LeaveCriticalSection(&g_lock);
        if (has) Output(text);
    }
}

void SpeechInit(void) {
    InitializeCriticalSection(&g_lock);
    g_event = CreateEventW(0, FALSE, FALSE, 0);
    HANDLE t = CreateThread(0, 0, SpeechThread, 0, 0, 0);
    if (t) CloseHandle(t);
}

// speaks UTF-8 text, cutting off whatever is being said
void Speak(const char* utf8) {
    WCHAR w[2048];
    int n = MultiByteToWideChar(CP_UTF8, 0, utf8, -1, w, 2048);
    if (n <= 0) n = MultiByteToWideChar(1252, 0, utf8, -1, w, 2048);  // not UTF-8: Windows-1252
    if (n <= 0) return;
    w[2047] = 0;
    LogF("SAY: %s", utf8);
    EnterCriticalSection(&g_lock);
    lstrcpynW(g_pending, w, 2048);
    lstrcpynW(g_last, w, 2048);
    g_has_pending = 1;
    LeaveCriticalSection(&g_lock);
    SetEvent(g_event);
}

void SpeakRepeat(void) {
    EnterCriticalSection(&g_lock);
    lstrcpynW(g_pending, g_last, 2048);
    g_has_pending = g_last[0] != 0;
    LeaveCriticalSection(&g_lock);
    SetEvent(g_event);
}

// for the recomp's own windows (its F1 settings): the runtime finds this export in the version.dll next to the exe
// when the runtime last spoke through us (it echoes PC-typed characters itself)
volatile ULONGLONG g_ext_speak_at;

__declspec(dllexport) void fn2access_Speak(const char* utf8) {
    g_ext_speak_at = GetTickCount64();
    if (utf8 && utf8[0]) Speak(utf8);
}
