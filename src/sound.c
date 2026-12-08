// Training minigames.
//
// Heavy bag: the game's light tone (sound id 0x2E6E) goes through the positional sound call 0x169CE0 (thiscall:
// id, position, volume, ...) from the bag's update at 0x1F3xx-0x1F7xx, with the bag object in esi. Just before it the
// bag stores its lit area at [bag+0x48]: 0 = head, 1 = body, 2 = not lit (rest). The scoring at 0x1FC5F compares
// that with the punch's target (0x16B40: target 0 = head, the same test that picks the combo dummy's head sound).
// So the tone is played muted (volume 0, as the game does for its own Fail sound) and replaced by a high tone for
// the head and a low one for the body.
//
// Combo dummy: its sounds go through 0x187530 instead (thiscall: id, ...); logged for now, to find its combo data.
//
// Training instructions: the popup text is put together by a swprintf-like call (0x198450: out, format, ...) from
// the training code around 0xFBF00; its result is read after the call.
#include "fn2access.h"
#include <mmsystem.h>

typedef struct {
    uint16_t id;
    const char* name;
} SoundName;

// the id is the high half of the second word of each (name, id) pair in the game's sound table at 0x353068
static const SoundName kNames[] = {
    {0x7D77, "Speedbag"},       {0x105E, "Treadmill"},     {0x0227, "Benchpress"},  {0x4C18, "HeavyBag_Head"},
    {0x1627, "HeavyBag_Body"},  {0x341F, "HeavyBag_Hay"},  {0x02A6, "Jumprope"},    {0x4BE6, "Chinup"},
    {0x6CCB, "Weights"},        {0x35EB, "Mitts"},         {0x1DDD, "ComboDummy_Body"}, {0x2205, "ComboDummy_Head"},
    {0x0CEB, "ComboDummy_Light"}, {0x2E6E, "HeavyBag_Light"}, {0x79D7, "ClockTimer"}, {0x6970, "Pass"},
    {0x42FC, "Fail"},           {0x4464, "GameStart"},     {0x0581, "GameEnd"},     {0x6E2E, "Bonus"},
    {0x07CE, "Breathing"},
    // the corner (cutman) minigame, being looked into
    {0x53AE, "CutToolSelect"},  {0x26F1, "CutToolUse"},    {0x0CAC, "SwellToolSelect"}, {0x045D, "TCCBeep"},
    {0x3F66, "GloveRub"},       {0x1454, "FaceWipe"},      {0x4A24, "Whistle"},     {0x7838, "NIS_Corner"},
    {0x0A1A, "MenuSlider"},     {0x2B0B, "FeSlider"},      {0x6243, "TrainingMeter"}, {0x597, "Chime"},
    {0x7BD4, "MenuPopup"},      {0x0D56, "MenuSelect"},
};
#define ID_BAG_LIGHT 0x2E6E

static const char* SoundName_(uint32_t id) {
    for (int i = 0; i < (int)(sizeof kNames / sizeof kNames[0]); i++)
        if (kNames[i].id == id) return kNames[i].name;
    return 0;
}

// ---- tones: two short sine beeps as in-memory WAV files, played with PlaySound ----
#define RATE 22050
#define TONE_MS 140
#define TONE_SAMPLES (RATE * TONE_MS / 1000)
typedef struct {
    char riff[4];
    uint32_t size;
    char wave[4], fmt[4];
    uint32_t fmt_size;
    uint16_t format, channels;
    uint32_t rate, bytes_per_sec;
    uint16_t align, bits;
    char data[4];
    uint32_t data_size;
    short samples[TONE_SAMPLES * 2];  // stereo
} Wav;
static Wav g_tone_head, g_tone_body, g_tone_rest;
static Wav g_dummy_tone[5];  // by combo dummy target 1-4

static float Cos(float x) {  // enough for small angles
    float x2 = x * x;
    return 1 - x2 / 2 + x2 * x2 / 24 - x2 * x2 * x2 / 720;
}

// pan: -1 left, 0 centre, 1 right
static void MakeTone(Wav* w, float hz, float volume, float pan) {
    CopyBytes(w->riff, "RIFF", 4);
    w->size = sizeof(Wav) - 8;
    CopyBytes(w->wave, "WAVE", 4);
    CopyBytes(w->fmt, "fmt ", 4);
    w->fmt_size = 16;
    w->format = 1;
    w->channels = 2;
    w->rate = RATE;
    w->bytes_per_sec = RATE * 4;
    w->align = 4;
    w->bits = 16;
    CopyBytes(w->data, "data", 4);
    w->data_size = TONE_SAMPLES * 4;
    float gl = pan > 0 ? 1 - 0.85f * pan : 1, gr = pan < 0 ? 1 + 0.85f * pan : 1;
    // y[n] = 2 cos(wT) y[n-1] - y[n-2]: a sine without sin()
    float k = 2 * Cos(2 * 3.14159265f * hz / RATE), y1 = 0, y2 = -1;
    // start values for amplitude 1: y[-1] = sin(-wT), y[-2] = sin(-2wT), approximated through the recurrence
    float s = 2 * 3.14159265f * hz / RATE;
    y1 = -s + s * s * s / 6;
    y2 = k * y1;  // sin(-2wT) = 2cos(wT) sin(-wT)
    int fade = RATE / 100;  // 10 ms in and out, no clicks
    for (int n = 0; n < TONE_SAMPLES; n++) {
        float y = k * y1 - y2;
        y2 = y1;
        y1 = y;
        float env = 1;
        if (n < fade) env = (float)n / fade;
        if (n > TONE_SAMPLES - fade) env = (float)(TONE_SAMPLES - n) / fade;
        float v = y * env * 14000 * volume;
        w->samples[2 * n] = (short)(v * gl);
        w->samples[2 * n + 1] = (short)(v * gr);
    }
}

static void PlayTone(Wav* w) {
    PlaySoundA((const char*)w, 0, SND_MEMORY | SND_ASYNC | SND_NODEFAULT);
}

// ---- the bag between lights: [bag+0x48] goes to 2 (rest) when the light goes out, polled from the main loop.
// [bag+0x04] is the score: the lit period's points ([bag+0x34]) are added to it when the light goes out ----
static uint8_t* volatile g_base;
static volatile uint32_t g_bag;          // the bag object, from the last light
static volatile ULONGLONG g_bag_seen;    // when the bag last lit up or went out
static volatile int g_bag_armed;         // lit: waiting for the light to go out

void SoundTick(void) {
    uint8_t* base = g_base;
    if (!base || !g_bag || !g_bag_armed) return;
    uint32_t area = *(volatile uint32_t*)(base + g_bag + 0x48);
    if (area == 2) {
        g_bag_armed = 0;
        g_bag_seen = GetTickCount64();
        PlayTone(&g_tone_rest);
        LogF("BAG rest, score %d", *(int*)(base + g_bag + 0x04));
    } else if (area > 2) {
        g_bag_armed = 0;  // not the bag any more
    }
}

// "Score 1234" for the end of a heavy bag session, empty when no bag was played lately
static volatile uint32_t g_dummy;  // the combo dummy object, from its last light
static volatile ULONGLONG g_dummy_at;

// "Score 1234" for the end of a heavy bag or combo dummy session (whichever was played last), else empty
void TrainingScore(char* out, int cap) {
    out[0] = 0;
    uint8_t* base = g_base;
    ULONGLONG now = GetTickCount64();
    uint32_t obj = 0;
    if (g_bag && now - g_bag_seen < 30000) obj = g_bag;
    if (g_dummy && now - g_dummy_at < 30000 && (!obj || g_dummy_at > g_bag_seen)) obj = g_dummy;
    if (!base || !obj || cap < 32) return;
    wsprintfA(out, "Score %d", *(int*)(base + obj + 0x04));
}

// ---- hooks ----
// Corner (cutman) minigame. 0x36980 reads the pad each frame for the corner object (ecx). Fields:
//   +0x17C..+0x188 smoothed sticks (left x, y, right x, y), +0x18C state (0 pick a tool, 1 left stick choosing an
//   area, 2 area chosen, 3/4 treating with the right stick, 5 a treatment ended), +0x198/+0x194 tool (0 swelling, A;
//   1 cut, B), +0x13C the area the left stick points at and +0x138 the chosen one (0 none; 1 down left, 2 down right,
//   3 up right, 4 up left; from 0x36F90).
// The boxer's damage is a float array at [[obj+8]+0x284]+0x2C, indexed like the face morph names at 0x350F60. The
// check at 0x38150 pairs areas 0-3 with cuts 8, 4, 2, 6 (eye cuts, over 50 still needs work) and swellings 0x24,
// 0x23, 0x21, 0x22 (right jaw, left jaw, left eye, right eye; 0.1 or more still needs work). Area n here is taken to
// be the game's area n+1 (unverified): seen from the cutman, so the boxer's left is to the right.
static const struct {
    const char* name;
    const char* stick;
    int cut, swell;
} kAreas[5] = {
    {"", "", -1, -1},
    {"right cheek", "down left", 8, 0x24},
    {"left cheek", "down right", 4, 0x23},
    {"left eye", "up right", 2, 0x21},
    {"right eye", "up left", 6, 0x22},
};

static int GuestOk(const uint8_t* p, int n) { return !IsBadReadPtr(p, n); }

static int AreaDamage(uint8_t* base, uint32_t o, int area, float* cut, float* swell) {
    *cut = *swell = 0;
    if (area < 1 || area > 4 || !GuestOk(base + o + 8, 4)) return 0;
    uint32_t b = *(uint32_t*)(base + o + 8);
    if (!b || !GuestOk(base + b + 0x284, 4)) return 0;
    uint32_t dmg = *(uint32_t*)(base + b + 0x284);
    if (!dmg || !GuestOk(base + dmg + 0x2C, 0x40 * 4)) return 0;
    const float* f = (const float*)(base + dmg + 0x2C);
    *cut = f[kAreas[area].cut];
    *swell = f[kAreas[area].swell];
    return 1;
}

// "left cheek, swelling" / "left eye, cut and swelling" / "left eye, fine"
static void AreaStatus(uint8_t* base, uint32_t o, int area, char* out, int cap) {
    float cut, swell;
    AreaDamage(base, o, area, &cut, &swell);
    int c = cut > 50, sw = swell >= 0.1f;
    wsprintfA(out, "%s, %s", kAreas[area].name, c && sw ? "cut and swelling" : c ? "cut" : sw ? "swelling" : "fine");
    (void)cap;
}

// every area that still needs work, with the left stick direction for it
static void CornerSummary(uint8_t* base, uint32_t o, char* out, int cap) {
    out[0] = 0;
    int n = 0;
    for (int a = 1; a <= 4; a++) {
        float cut, swell;
        if (!AreaDamage(base, o, a, &cut, &swell)) continue;
        int c = cut > 50, sw = swell >= 0.1f;
        if (!c && !sw) continue;
        char t[96];
        wsprintfA(t, "%s%s %s, %s", n ? ". " : "", c && sw ? "Cut and swelling" : c ? "Cut" : "Swelling", kAreas[a].name,
                  kAreas[a].stick);
        if (lstrlenA(out) + lstrlenA(t) < cap) lstrcatA(out, t);
        n++;
    }
    if (!n) lstrcpynA(out, "No cuts or swelling", cap);
}

static void CornerLogDamage(uint8_t* base, uint32_t o) {
    char line[256];
    int at = 0;
    at += wsprintfA(line, "CORNER damage");
    for (int a = 1; a <= 4; a++) {
        float cut, swell;
        AreaDamage(base, o, a, &cut, &swell);
        at += wsprintfA(line + at, " | %d cut %d swell %d", a, (int)(cut * 100), (int)(swell * 100));
    }
    LogRaw(line);
}

static GuestFn g_corner_orig;
static void CornerPadDetour(X86Regs* ctx, uint8_t* base) {
    uint32_t o = ctx->ecx;
    g_corner_orig(ctx, base);
    static uint32_t last_obj, last_state = 0xFFFFFFFF, last_tool = 0xFFFFFFFF, last_area;
    static ULONGLONG last_at, seen_at;
    ULONGLONG now = GetTickCount64();
    const uint8_t* p = base + o;
    if (!GuestOk(p + 0x13C, 0x60)) return;
    uint32_t state = *(const uint32_t*)(p + 0x18C), tool = *(const uint32_t*)(p + 0x194);
    uint32_t area = *(const uint32_t*)(p + 0x138);
    char say[400];
    say[0] = 0;
    if (o != last_obj || now - seen_at > 5000) {
        // a new corner session: what needs treatment
        char sum[300];
        CornerSummary(base, o, sum, sizeof sum);
        wsprintfA(say, "Corner. %s", sum);
        CornerLogDamage(base, o);
        last_area = area;
        last_tool = tool;
    } else if (tool != last_tool && (tool == 0 || tool == 1)) {
        lstrcpyA(say, tool == 0 ? "Swelling tool" : "Cut tool");
    } else if (state == 2 && area != last_area && area >= 1 && area <= 4) {
        AreaStatus(base, o, (int)area, say, sizeof say);
    } else if (state == 2 && last_state == 5) {
        // a treatment just ended: how that area is now, then what is left
        char sum[300];
        CornerSummary(base, o, sum, sizeof sum);
        if (area >= 1 && area <= 4) {
            AreaStatus(base, o, (int)area, say, sizeof say);
            lstrcatA(say, ". ");
        }
        lstrcatA(say, sum);
        CornerLogDamage(base, o);
    }
    if (state == 2) last_area = area;
    if (state == 0) last_area = 0;
    seen_at = now;
    if (say[0]) {
        LogF("CORNER say \"%s\"", say);
        Speak(say);
    }
    if (o != last_obj || state != last_state || tool != last_tool || now - last_at >= 500) {
        const float* f = (const float*)(p + 0x17C);
        LogF("CORNER obj=%X state=%d tool=%d area=%d/%d sticks %d %d %d %d", o, state, tool, area,
             *(const int*)(p + 0x13C), (int)(f[0] * 100), (int)(f[1] * 100), (int)(f[2] * 100), (int)(f[3] * 100));
        last_at = now;
    }
    last_obj = o, last_state = state, last_tool = tool;
}
static GuestFn g_play_orig, g_play2_orig, g_fmt_orig;

static void PlayDetour(X86Regs* ctx, uint8_t* base) {
    uint32_t* st = (uint32_t*)(base + ctx->esp);
    uint32_t id = st[1] & 0xFFFF, ret = st[0];
    const char* name = SoundName_(id);
    if (id == ID_BAG_LIGHT && ret >= 0x1F000 && ret < 0x20000) {
        uint32_t area = *(uint32_t*)(base + ctx->esi + 0x48);
        if (area <= 1) {
            st[3] = 0;  // the game's own tone, muted
            PlayTone(area == 0 ? &g_tone_head : &g_tone_body);
            g_base = base;
            g_bag = ctx->esi;
            g_bag_seen = GetTickCount64();
            g_bag_armed = 1;
        }
        LogF("BAG light %s", area == 0 ? "head" : area == 1 ? "body" : "?");
    } else if (name || (ret >= 0x30000 && ret < 0x3A000)) {
        if (!name) name = "?";
        float pos[3] = {0, 0, 0};
        if (st[2] && st[2] < 0x10000000) {
            const float* p = (const float*)(base + st[2]);
            pos[0] = p[0], pos[1] = p[1], pos[2] = p[2];
        }
        LogF("SFX %s id=%X vol=%X ret=%06X ecx=%X esi=%X pos=%d,%d,%d", name, id, st[3], ret, ctx->ecx, ctx->esi, (int)(pos[0] * 100),
             (int)(pos[1] * 100), (int)(pos[2] * 100));
    }
    g_play_orig(ctx, base);
}

// Combo dummy: 100 random targets 1-4 at [dummy+0x38], shown one by one through 0x1A5B0 (thiscall, target) when the
// combo is displayed. The hit check (0x1B0F0, called from 0x51460 with isHead = 0x16B40 and hand = 0x16B80 adjusted
// for stance) wants: 1 body + other hand, 2 body + hand 0, 3 head + other hand, 4 head + hand 0. Hand 0 is taken to be
// the left (unverified). The game's own light tone is muted in Play2Detour.
static GuestFn g_light_orig;

static void DummyLightDetour(X86Regs* ctx, uint8_t* base) {
    uint32_t target = *(uint32_t*)(base + ctx->esp + 4);
    if (target >= 1 && target <= 4) {
        PlayTone(&g_dummy_tone[target]);
        g_dummy_at = GetTickCount64();
        // the caller's esi is the dummy; like the bag it keeps its score at +0x04
        g_base = base;
        g_dummy = ctx->esi;
    }
    static const char* const kNamesT[] = {"?", "body right", "body left", "head right", "head left"};
    LogF("DUMMY light %u (%s) score %d, combo %d", target, kNamesT[target <= 4 ? target : 0],
         *(int*)(base + ctx->esi + 0x04), *(int*)(base + ctx->esi + 0x30));
    g_light_orig(ctx, base);
}

// the other sound call, used by the combo dummy: logs its training sounds
static void Play2Detour(X86Regs* ctx, uint8_t* base) {
    uint32_t* st = (uint32_t*)(base + ctx->esp);
    uint32_t id = st[1] & 0xFFFF;
    const char* name = SoundName_(id);
    if (id == 0x0CEB && g_light_orig) st[3] = 0;  // the dummy light: our tone for its target plays instead
    if (!name && st[0] >= 0x30000 && st[0] < 0x3A000) name = "?";
    if (name && id != ID_BAG_LIGHT) {
        LogF("SFX2 %s id=%X ret=%06X a=%X,%X,%X ecx=%X esi=%X edi=%X ebx=%X ebp=%X", name, id, st[0], st[2], st[3], st[4], ctx->ecx,
             ctx->esi, ctx->edi, ctx->ebx, ctx->ebp);
    }
    g_play2_orig(ctx, base);
}

// readable text from a game string: its "\n" (written as backslash n in the string table) and "\x2c" escapes
static void Clean(const WCHAR* w, char* out, int cap) {
    WCHAR t[1024];
    int n = 0;
    for (int i = 0; w[i] && n < 1000; i++) {
        WCHAR c = w[i];
        if (c == '\\' && w[i + 1] == 'n') {
            c = ' ';
            i++;
        } else if (c == '\\' && w[i + 1] == 'x' && w[i + 2] && w[i + 3]) {
            WCHAR h[2] = {w[i + 2], w[i + 3]};
            int v = 0;
            for (int j = 0; j < 2; j++) v = v * 16 + (h[j] <= '9' ? h[j] - '0' : (h[j] | 0x20) - 'a' + 10);
            c = (WCHAR)v;
            i += 3;
        }
        if (c == '\n' || c == '\r') c = ' ';
        if (c == ' ' && n && t[n - 1] == ' ') continue;
        t[n++] = c;
    }
    t[n] = 0;
    out[0] = 0;
    WideCharToMultiByte(CP_UTF8, 0, t, -1, out, cap, 0, 0);
}

static void FormatDetour(X86Regs* ctx, uint8_t* base) {
    const uint32_t* st = (const uint32_t*)(base + ctx->esp);
    uint32_t ret = st[0], out = st[1];
    g_fmt_orig(ctx, base);
    if (ret >= 0xF0000 && ret < 0x100000 && out) {
        static WCHAR w[1024];
        int n = 0;
        const uint16_t* p = (const uint16_t*)(base + out);
        while (n < 1023 && p[n]) w[n] = p[n], n++;
        w[n] = 0;
        static char text[2048];
        Clean(w, text, sizeof text);
        LogF("TRAINING TEXT (ret %06X) \"%s\"", ret, text);
        // the task counter ("/05", built at 0xFFAF9) is not part of the instructions
        if (text[0] && text[0] != '/') MenuOnGameItem(text);
    }
}

static GuestFn Hook(HMODULE game, const char* sym, void* detour, const char* label) {
    void* fn = (void*)GetProcAddress(game, sym);
    GuestFn orig = fn ? (GuestFn)HookInstall(fn, detour, label) : 0;
    LogF("training: %s %s", label, orig ? "hooked" : "not hooked");
    return orig;
}

void SoundHooksInstall(HMODULE game) {
    MakeTone(&g_tone_head, 1047, 1, 0);    // C6
    MakeTone(&g_tone_body, 523, 1, 0);     // C5
    MakeTone(&g_tone_rest, 262, 0.6f, 0);  // C4, softer: the light went out
    // combo dummy targets (see DummyLightDetour): head high, body low, on the side of the hand that throws it
    MakeTone(&g_dummy_tone[1], 523, 1, 1);    // body, right
    MakeTone(&g_dummy_tone[2], 523, 1, -1);   // body, left
    MakeTone(&g_dummy_tone[3], 1047, 1, 1);   // head, right
    MakeTone(&g_dummy_tone[4], 1047, 1, -1);  // head, left
    g_light_orig = Hook(game, "__imp__sub_0001A5B0", (void*)DummyLightDetour, "DummyLight");
    g_play_orig = Hook(game, "__imp__sub_00169CE0", (void*)PlayDetour, "PlaySound3D");
    g_play2_orig = Hook(game, "__imp__sub_00187530", (void*)Play2Detour, "PlaySound");
    g_fmt_orig = Hook(game, "__imp__sub_00198450", (void*)FormatDetour, "FormatText");
    g_corner_orig = Hook(game, "__imp__sub_00036980", (void*)CornerPadDetour, "CornerPad");
}
