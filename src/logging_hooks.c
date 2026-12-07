// Logging build: wraps the menu-related guest functions and writes each call, its arguments, any strings they point
// at, and the return value to the log. Nothing is spoken; this is to learn where screen names, focus and item text go.
#include "fn2access.h"

// guest addresses come from the generated code in compiler/work/FightNight2 (see the notes in README.md)
#define FLAG_OFF54 1  // also show the string at [arg1+0x54] (the APT text callback's text)
#define FLAG_SCAN 2   // list every string pointer in the first 0x100 bytes of arg1 and of the return value
#define FLAG_TEXT 4     // the APT text callback: feed the field's string ID and shown text to the menu reader
#define FLAG_COMMAND 8  // the APT command callback: feed "Name?arg=value" to the menu reader
// in-fight menus (pause, end of fight) are built by game code, not APT:
#define FLAG_GETSTR 16       // GetString(table, out, id, ...): a string from the game's string table (xloc_gm)
#define FLAG_SETTEXT 32      // TextWidget::SetText(this, const wchar_t*)
#define FLAG_ITEMCTOR 64     // the in-fight menu item constructor: one object per item, label set inside
#define FLAG_ITEMDTOR 128    // that item's destructor
#define FLAG_ITEMMETHOD 256  // the item's other virtual methods (from its vtable at 0x2F5A50): logged to find focus
#define FLAG_GAME (FLAG_GETSTR | FLAG_SETTEXT | FLAG_ITEMCTOR | FLAG_ITEMDTOR | FLAG_ITEMMETHOD)

typedef struct {
    uint32_t va;
    const char* name;
    int flags;
} Target;

static const Target kTargets[] = {
    // natives the menu scripts call (table built at 0x284xxx: name, argument function, handler)
    {0x098BF0, "SetSelectedFocus", 0},
    {0x09A880, "FeInitScreen", 0},
    {0x099AE0, "PlayFeSfx", 0},
    {0x098F10, "NextScreen", 0},
    {0x09F6E0, "FE_InvokeHelp", 0},
    {0x098F20, "FE_CloseHelp", 0},
    {0x09BC50, "FE_SetUpdateCallback", 0},
    {0x09B980, "FeResetHelp", 0},
    // game -> script calls by name, e.g. "gSM.changeMainScreen"
    {0x19EDF0, "CallScript", 0},
    // APT host callbacks the game installs at 0x394D40..0x394DA4 before APT starts
    {0x0CA940, "AptCb_CA940", 0},
    {0x0CA930, "AptCb_CA930", 0},
    {0x0CB900, "AptCb_CB900", 0},
    {0x0CCCE0, "AptCb_Text", FLAG_OFF54 | FLAG_SCAN | FLAG_TEXT},
    {0x0CA980, "AptCb_CA980", 0},
    {0x0CCB30, "AptCb_CCB30", 0},
    {0x0CCA00, "AptCb_Command", FLAG_COMMAND},
    {0x0CCCA0, "AptCb_CCCA0", 0},
    {0x0CC7E0, "AptCb_CC7E0", 0},
    {0x160710, "GetString", FLAG_GETSTR},
    {0x0E0100, "SetText", FLAG_SETTEXT},
    {0x0ED260, "ItemCtor", FLAG_ITEMCTOR},
    {0x0ED240, "ItemDtor", FLAG_ITEMDTOR},
    // popups built by game code (same menu base class, vtable 0x2F6248): the towel question, a training game's end
    // ("LEAVE GAME?" EXIT / PLAY AGAIN). Arguments: owner, title id, button ids, count, ...; highlighted row at +0x68
    {0x0F2860, "PopupCtor", FLAG_ITEMCTOR},
    {0x0F2940, "PopupCtor2", FLAG_ITEMCTOR},
    {0x0F20C0, "PopupDtor", FLAG_ITEMDTOR},
    {0x0ECCD0, "ItemButton", FLAG_ITEMMETHOD},
    {0x0ED160, "ItemNotify", FLAG_ITEMMETHOD},
    {0x100400, "Item04", FLAG_ITEMMETHOD},
    {0x0652D0, "Item08", FLAG_ITEMMETHOD},
    {0x0652E0, "Item0C", FLAG_ITEMMETHOD},
    {0x0CA760, "Item10", FLAG_ITEMMETHOD},
    {0x100460, "Item50", FLAG_ITEMMETHOD},
    {0x100C30, "Item64", FLAG_ITEMMETHOD},
    {0x100430, "Item68", FLAG_ITEMMETHOD},
    {0x100A50, "Item6C", FLAG_ITEMMETHOD},
    {0x100AD0, "Item70", FLAG_ITEMMETHOD},
    {0x100440, "Item74", FLAG_ITEMMETHOD},
    {0x100D60, "Item78", FLAG_ITEMMETHOD},
    {0x0DDAF0, "Item7C", FLAG_ITEMMETHOD},
    {0x100E30, "Item80", FLAG_ITEMMETHOD},
    {0x100E90, "Item84", FLAG_ITEMMETHOD},
    {0x100FE0, "Item8C", FLAG_ITEMMETHOD},
    {0x1012E0, "Item1012E0", FLAG_ITEMMETHOD},
};
#define NUM_TARGETS (sizeof(kTargets) / sizeof(kTargets[0]))

static GuestFn g_orig[NUM_TARGETS];
static uint32_t g_last_hash[NUM_TARGETS];
static uint32_t g_repeats[NUM_TARGETS];
static unsigned g_lines[NUM_TARGETS];

// ---- safe reads of guest memory ----
// VirtualQuery is slow, so each thread remembers the last readable region it saw
typedef struct {
    const uint8_t *lo, *hi;
} Region;
static DWORD g_tls = TLS_OUT_OF_INDEXES;

static int Readable(const void* p_v, size_t n) {
    const uint8_t* p = (const uint8_t*)p_v;
    Region* r = g_tls != TLS_OUT_OF_INDEXES ? (Region*)TlsGetValue(g_tls) : 0;
    if (r && p >= r->lo && p + n <= r->hi) return 1;
    MEMORY_BASIC_INFORMATION mbi;
    if (!VirtualQuery(p, &mbi, sizeof(mbi))) return 0;
    if (mbi.State != MEM_COMMIT) return 0;
    if (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) return 0;
    const uint8_t* lo = (const uint8_t*)mbi.BaseAddress;
    const uint8_t* hi = lo + mbi.RegionSize;
    if (g_tls != TLS_OUT_OF_INDEXES) {
        if (!r) {
            r = (Region*)HeapAlloc(GetProcessHeap(), 0, sizeof(Region));
            TlsSetValue(g_tls, r);
        }
        if (r) {
            r->lo = lo;
            r->hi = hi;
        }
    }
    return p + n <= hi;
}

// guest pointers include the 0x80000000+ kernel mirror, so only the null page is ruled out; Readable() does the rest
static int GuestAddrOk(uint32_t a) { return a >= 0x1000u; }

static int Rd32(uint8_t* base, uint32_t a, uint32_t* out) {
    if (!GuestAddrOk(a) || !Readable(base + a, 4)) return 0;
    *out = *(uint32_t*)(base + a);
    return 1;
}

// a printable ASCII or UTF-16 string of at least 2 characters at guest address a, quoted into out
static int GuestStr(uint8_t* base, uint32_t a, char* out, int cap) {
    if (!GuestAddrOk(a) || !Readable(base + a, 4)) return 0;
    const uint8_t* p = base + a;
    int n = 0;
    // ASCII / Latin-1
    while (n < 200 && Readable(p + n, 1) && p[n] >= 0x20 && p[n] != 0x7F) n++;
    if (n >= 2 && Readable(p + n, 1) && p[n] == 0) {
        int k = 0;
        out[k++] = '"';
        for (int i = 0; i < n && k < cap - 3; i++) out[k++] = (char)p[i];
        out[k++] = '"';
        out[k] = 0;
        return 1;
    }
    // UTF-16LE
    const uint16_t* w = (const uint16_t*)p;
    n = 0;
    while (n < 200 && Readable(w + n, 2) && w[n] >= 0x20 && w[n] != 0x7F) n++;
    if (n >= 2 && Readable(w + n, 2) && w[n] == 0) {
        int k = 0;
        out[k++] = 'L';
        out[k++] = '"';
        for (int i = 0; i < n && k < cap - 3; i++) out[k++] = w[i] < 0x80 ? (char)w[i] : '?';
        out[k++] = '"';
        out[k] = 0;
        return 1;
    }
    return 0;
}

static int Append(char* buf, int at, int cap, const char* s) {
    while (*s && at < cap - 1) buf[at++] = *s++;
    buf[at] = 0;
    return at;
}

// "XXXXXXXX" plus the string it points at, or the strings its first three fields point at
static int DescribeValue(char* buf, int at, int cap, uint8_t* base, uint32_t v) {
    char tmp[260];
    wsprintfA(tmp, "%08X", v);
    at = Append(buf, at, cap, tmp);
    if (GuestStr(base, v, tmp, sizeof(tmp))) {
        at = Append(buf, at, cap, "=");
        return Append(buf, at, cap, tmp);
    }
    for (uint32_t off = 0; off < 12; off += 4) {
        uint32_t d;
        if (Rd32(base, v + off, &d) && GuestStr(base, d, tmp, sizeof(tmp))) {
            char pre[24];
            wsprintfA(pre, " [+%u]=", off);
            at = Append(buf, at, cap, pre);
            at = Append(buf, at, cap, tmp);
        }
    }
    return at;
}

// every string a pointer field in the first 0x100 bytes of the object at guest address obj points at
static int ScanObject(char* buf, int at, int cap, uint8_t* base, const char* label, uint32_t obj) {
    char tmp[260];
    for (uint32_t off = 0; off < 0x100; off += 4) {
        uint32_t d;
        if (!Rd32(base, obj + off, &d)) break;
        if (GuestStr(base, obj + off, tmp, sizeof(tmp)) && off == 0) {
            at = Append(buf, at, cap, " ");
            at = Append(buf, at, cap, label);
            at = Append(buf, at, cap, "=");
            at = Append(buf, at, cap, tmp);
        }
        if (GuestStr(base, d, tmp, sizeof(tmp))) {
            char pre[40];
            wsprintfA(pre, " %s+%02X=", label, off);
            at = Append(buf, at, cap, pre);
            at = Append(buf, at, cap, tmp);
        }
    }
    return at;
}

// the raw bytes of a zero-terminated guest string (UTF-8 in this game), empty when unreadable
static void GuestRaw(uint8_t* base, uint32_t a, char* out, int cap) {
    int n = 0;
    if (GuestAddrOk(a))
        while (n < cap - 1 && Readable(base + a + n, 1) && base[a + n]) {  // Readable is a cached range check
            out[n] = (char)base[a + n];
            n++;
        }
    out[n] = 0;
}

static void FieldString(uint8_t* base, uint32_t obj, uint32_t off, char* out, int cap) {
    uint32_t p = 0;
    out[0] = 0;
    if (Rd32(base, obj + off, &p)) GuestRaw(base, p, out, cap);
}

static uint32_t Hash(const char* s) {
    uint32_t h = 2166136261u;
    while (*s) h = (h ^ (uint8_t)*s++) * 16777619u;
    return h;
}

static int g_verbose;

// cheap trace for the quiet mode: one line per command or text, consecutive repeats counted instead of written
static uint32_t g_trace_last;
static unsigned g_trace_repeats;
static void Trace(const char* kind, const char* a, const char* b) {
    char line[600];
    char clean[3][200];
    const char* src[3] = {kind, a, b ? b : ""};
    for (int k = 0; k < 3; k++) {
        int n = 0;
        for (const char* s = src[k]; *s && n < 199; s++) clean[k][n++] = ((uint8_t)*s < 0x20) ? '?' : *s;
        clean[k][n] = 0;
    }
    if (b)
        wsprintfA(line, "%s %s -> %s", clean[0], clean[1], clean[2]);
    else
        wsprintfA(line, "%s %s", clean[0], clean[1]);
    uint32_t h = Hash(line);
    if (h == g_trace_last) {
        g_trace_repeats++;
        return;
    }
    if (g_trace_repeats) LogF("  (repeated %u more times)", g_trace_repeats);
    g_trace_repeats = 0;
    g_trace_last = h;
    LogRaw(line);
}

// the normal (quiet) path: only what the menu reader needs
static void Quiet(int i, X86Regs* ctx, uint8_t* base) {
    uint32_t arg1 = 0;
    Rd32(base, ctx->esp + 4, &arg1);
    if (kTargets[i].flags & FLAG_COMMAND) {
        char cmd[256];
        GuestRaw(base, arg1, cmd, sizeof(cmd));
        Trace("CMD", cmd, 0);
        MenuOnCommand(cmd);
        g_orig[i](ctx, base);
    } else if (kTargets[i].flags & FLAG_TEXT) {
        char text_id[256], shown[256];
        FieldString(base, arg1, 0x54, text_id, sizeof(text_id));
        g_orig[i](ctx, base);
        FieldString(base, arg1, 0x54, shown, sizeof(shown));
        Trace("TXT", text_id, shown);
        MenuOnText(text_id, shown);
    } else {
        g_orig[i](ctx, base);
    }
}

// ---- in-fight menus ----
#define MAX_ITEMS 24
static uint32_t g_item_obj[MAX_ITEMS];
static char g_item_text[MAX_ITEMS][128];
// each in-fight menu object keeps its rows in the order it set them, and the highlighted row's index at +0x68
#define MAX_ROWS 12
static char g_rows[MAX_ITEMS][MAX_ROWS][64];
static int g_rows_n[MAX_ITEMS];
static uint32_t g_row_sel[MAX_ITEMS];
static char g_ctor_rows[MAX_ROWS][64];
static int g_ctor_rows_n;
static int g_ctor_depth;
static char g_ctor_text[128];
static char g_ctor_all[400];  // every text set while building, in case one build makes several rows
static CRITICAL_SECTION g_game_lock;

// a UTF-16 guest string as UTF-8
static void GuestWide(uint8_t* base, uint32_t a, char* out, int cap) {
    WCHAR w[128];
    int n = 0;
    if (GuestAddrOk(a))
        while (n < 127 && Readable(base + a + 2 * n, 2) && *(uint16_t*)(base + a + 2 * n)) {
            w[n] = *(uint16_t*)(base + a + 2 * n);
            n++;
        }
    w[n] = 0;
    out[0] = 0;
    if (n) WideCharToMultiByte(CP_UTF8, 0, w, -1, out, cap, 0, 0);
}

static int ItemIndex(uint32_t obj) {
    for (int k = 0; k < MAX_ITEMS; k++)
        if (g_item_obj[k] == obj && obj) return k;
    return -1;
}

static void GameLine(int i, const char* line) {
    // per hook: identical consecutive lines are counted, and no hook writes more than 400 lines
    uint32_t h = Hash(line);
    if (h == g_last_hash[i]) {
        g_repeats[i]++;
        return;
    }
    if (g_lines[i] >= 400) return;
    g_lines[i]++;
    if (g_repeats[i]) LogF("  (%s: previous line repeated %u more times)", kTargets[i].name, g_repeats[i]);
    g_repeats[i] = 0;
    g_last_hash[i] = h;
    LogRaw(line);
}

static void Game(int i, X86Regs* ctx, uint8_t* base) {
    int flags = kTargets[i].flags;
    uint32_t a1 = 0, a2 = 0, a3 = 0, this_ = ctx->ecx;
    Rd32(base, ctx->esp + 4, &a1);
    Rd32(base, ctx->esp + 8, &a2);
    Rd32(base, ctx->esp + 12, &a3);
    char line[400], text[128];
    if (flags & FLAG_ITEMCTOR) {
        EnterCriticalSection(&g_game_lock);
        if (!g_ctor_depth) g_ctor_text[0] = g_ctor_all[0] = 0, g_ctor_rows_n = 0;
        g_ctor_depth++;
        LeaveCriticalSection(&g_game_lock);
        g_orig[i](ctx, base);
        EnterCriticalSection(&g_game_lock);
        g_ctor_depth--;
        int k = ItemIndex(this_);
        for (int j = 0; k < 0 && j < MAX_ITEMS; j++)
            if (!g_item_obj[j]) k = j;
        if (k < 0) k = 0;
        g_item_obj[k] = this_;
        lstrcpynA(g_item_text[k], g_ctor_text, 128);
        for (int r = 0; r < g_ctor_rows_n; r++) lstrcpynA(g_rows[k][r], g_ctor_rows[r], 64);
        g_rows_n[k] = g_ctor_rows_n;
        g_row_sel[k] = 0;
        Rd32(base, this_ + 0x68, &g_row_sel[k]);
        // a menu with rows announces only the highlighted one
        if (g_rows_n[k] > 1 && g_row_sel[k] < (uint32_t)g_rows_n[k]) lstrcpynA(g_ctor_all, g_rows[k][g_row_sel[k]], sizeof(g_ctor_all));
        char all[400];
        lstrcpynA(all, g_ctor_all, sizeof(all));
        int outer = g_ctor_depth == 0;
        LeaveCriticalSection(&g_game_lock);
        wsprintfA(line, "ITEM new %08X a1=%08X a2=%08X \"%s\"", this_, a1, a2, all);
        LogRaw(line);
        if (outer && all[0]) MenuOnGameItem(all);
        return;
    }
    if (flags & FLAG_ITEMDTOR) {
        EnterCriticalSection(&g_game_lock);
        int k = ItemIndex(this_);
        if (k >= 0) {
            wsprintfA(line, "ITEM gone %08X \"%s\"", this_, g_item_text[k]);
            g_item_obj[k] = 0;
        }
        LeaveCriticalSection(&g_game_lock);
        if (k >= 0) LogRaw(line);
        g_orig[i](ctx, base);
        return;
    }
    if (flags & FLAG_SETTEXT) {
        GuestWide(base, a1, text, sizeof(text));
        EnterCriticalSection(&g_game_lock);
        int in_ctor = g_ctor_depth > 0;
        if (in_ctor && !g_ctor_text[0]) lstrcpynA(g_ctor_text, text, 128);
        if (in_ctor && text[0] && g_ctor_rows_n < MAX_ROWS) lstrcpynA(g_ctor_rows[g_ctor_rows_n++], text, 64);
        if (in_ctor && text[0]) {
            int n = lstrlenA(g_ctor_all);
            if (n && n < (int)sizeof(g_ctor_all) - 3) lstrcpynA(g_ctor_all + n, ". ", sizeof(g_ctor_all) - n), n += 2;
            lstrcpynA(g_ctor_all + n, text, sizeof(g_ctor_all) - n);
        }
        LeaveCriticalSection(&g_game_lock);
        g_orig[i](ctx, base);
        wsprintfA(line, "SETTEXT %08X \"%s\"%s", this_, text, in_ctor ? " (item)" : "");
        GameLine(i, line);
        return;
    }
    if (flags & FLAG_GETSTR) {
        g_orig[i](ctx, base);
        wsprintfA(line, "GETSTR id=%u (%X)", a3, a3);
        GameLine(i, line);
        if (a3 == 0x104) MenuOnGameTitle("Game paused");
        // popup questions (their buttons are rows of the popup object, see PopupCtor)
        if (a3 == 269) {
            char t[128], score[48];
            TrainingScore(score, sizeof score);
            wsprintfA(t, "%s%sLeave game?", score, score[0] ? ". " : "");
            MenuOnGameTitle(t);
        }
        if (a3 == 261) MenuOnGameTitle("Quit training? Ending this training session will lose all progress");
        return;
    }
    // an item method: only calls on a known item are of interest
    EnterCriticalSection(&g_game_lock);
    int k = ItemIndex(this_);
    if (k >= 0) lstrcpynA(text, g_item_text[k], sizeof(text));
    LeaveCriticalSection(&g_game_lock);
    if (k >= 0) {
        uint32_t f[8] = {0};
        for (int j = 0; j < 8; j++) Rd32(base, this_ + 0x60 + 4 * j, &f[j]);
        wsprintfA(line, "IM %s \"%s\" a1=%08X a2=%08X a3=%08X +60: %X %X %X %X %X %X %X %X", kTargets[i].name, text, a1, a2,
                  a3, f[0], f[1], f[2], f[3], f[4], f[5], f[6], f[7]);
        GameLine(i, line);
    }
    g_orig[i](ctx, base);
    if (k >= 0 && (flags & FLAG_ITEMMETHOD)) {
        wsprintfA(line, "IM %s \"%s\" -> %08X", kTargets[i].name, text, ctx->eax);
        GameLine(i, line);
        // the highlight moved: say the row it moved to
        uint32_t sel = 0;
        char row[64];
        row[0] = 0;
        EnterCriticalSection(&g_game_lock);
        if (g_item_obj[k] == this_ && Rd32(base, this_ + 0x68, &sel) && sel != g_row_sel[k]) {
            g_row_sel[k] = sel;
            if (sel < (uint32_t)g_rows_n[k]) lstrcpynA(row, g_rows[k][sel], sizeof(row));
        }
        LeaveCriticalSection(&g_game_lock);
        if (row[0]) {
            wsprintfA(line, "ROW %u \"%s\"", sel, row);
            LogRaw(line);
            Speak(row);
        }
    }
}

static void Common(int i, X86Regs* ctx, uint8_t* base) {
    if (kTargets[i].flags & FLAG_GAME) {
        Game(i, ctx, base);
        return;
    }
    if (!g_verbose) {
        Quiet(i, ctx, base);
        return;
    }
    char line[3000];
    int at = 0;
    uint32_t esp = ctx->esp, ret = 0, ecx = ctx->ecx;
    Rd32(base, esp, &ret);
    char tmp[64];
    wsprintfA(tmp, "%s(%06X) from %08X", kTargets[i].name, kTargets[i].va, ret);
    at = Append(line, at, sizeof(line), tmp);
    for (int k = 1; k <= 4; k++) {
        uint32_t a = 0;
        if (!Rd32(base, esp + 4 * k, &a)) break;
        wsprintfA(tmp, " a%d=", k);
        at = Append(line, at, sizeof(line), tmp);
        at = DescribeValue(line, at, sizeof(line), base, a);
    }
    at = Append(line, at, sizeof(line), " ecx=");
    at = DescribeValue(line, at, sizeof(line), base, ecx);
    if (kTargets[i].flags & FLAG_OFF54) {
        uint32_t a1 = 0, s = 0;
        char str[260];
        if (Rd32(base, esp + 4, &a1) && Rd32(base, a1 + 0x54, &s) && GuestStr(base, s, str, sizeof(str))) {
            at = Append(line, at, sizeof(line), " text=");
            at = Append(line, at, sizeof(line), str);
        }
    }

    uint32_t arg1 = 0;
    Rd32(base, esp + 4, &arg1);
    if (kTargets[i].flags & FLAG_SCAN) at = ScanObject(line, at, sizeof(line), base, "A1", arg1);
    char text_id[256] = "";
    if (kTargets[i].flags & FLAG_TEXT) FieldString(base, arg1, 0x54, text_id, sizeof(text_id));
    if (kTargets[i].flags & FLAG_COMMAND) {
        char cmd[256];
        GuestRaw(base, arg1, cmd, sizeof(cmd));
        Trace("CMD", cmd, 0);
        MenuOnCommand(cmd);
    }

    g_orig[i](ctx, base);

    if (kTargets[i].flags & FLAG_TEXT) {
        char shown[256];
        FieldString(base, arg1, 0x54, shown, sizeof(shown));
        Trace("TXT", text_id, shown);
        MenuOnText(text_id, shown);
    }

    at = Append(line, at, sizeof(line), " -> ");
    at = DescribeValue(line, at, sizeof(line), base, ctx->eax);
    if (kTargets[i].flags & FLAG_SCAN) {
        at = ScanObject(line, at, sizeof(line), base, "R", ctx->eax);
        at = ScanObject(line, at, sizeof(line), base, "A1after", arg1);
    }

    // identical consecutive calls (per frame callbacks) are counted, not repeated
    uint32_t h = Hash(line);
    if (h == g_last_hash[i]) {
        g_repeats[i]++;
        return;
    }
    if (g_repeats[i]) LogF("  (%s: previous line repeated %u more times)", kTargets[i].name, g_repeats[i]);
    g_repeats[i] = 0;
    g_last_hash[i] = h;
    LogRaw(line);
}

// one small detour per target, each passing its index to Common
#define DETOUR(n) \
    static void Detour##n(X86Regs* ctx, uint8_t* base) { Common(n, ctx, base); }
DETOUR(0) DETOUR(1) DETOUR(2) DETOUR(3) DETOUR(4) DETOUR(5) DETOUR(6) DETOUR(7) DETOUR(8) DETOUR(9)
DETOUR(10) DETOUR(11) DETOUR(12) DETOUR(13) DETOUR(14) DETOUR(15) DETOUR(16) DETOUR(17) DETOUR(18) DETOUR(19)
DETOUR(20) DETOUR(21) DETOUR(22) DETOUR(23) DETOUR(24) DETOUR(25) DETOUR(26) DETOUR(27) DETOUR(28) DETOUR(29)
DETOUR(30) DETOUR(31) DETOUR(32) DETOUR(33) DETOUR(34) DETOUR(35) DETOUR(36) DETOUR(37) DETOUR(38) DETOUR(39)
DETOUR(40) DETOUR(41) DETOUR(42) DETOUR(43) DETOUR(44) DETOUR(45) DETOUR(46) DETOUR(47)
static void* const kDetours[] = {
    Detour0,  Detour1,  Detour2,  Detour3,  Detour4,  Detour5,  Detour6,  Detour7,  Detour8,  Detour9,  Detour10, Detour11,
    Detour12, Detour13, Detour14, Detour15, Detour16, Detour17, Detour18, Detour19, Detour20, Detour21, Detour22, Detour23,
    Detour24, Detour25, Detour26, Detour27, Detour28, Detour29, Detour30, Detour31, Detour32, Detour33, Detour34, Detour35,
    Detour36, Detour37, Detour38, Detour39, Detour40, Detour41, Detour42, Detour43, Detour44, Detour45, Detour46, Detour47};
_Static_assert(NUM_TARGETS <= sizeof(kDetours) / sizeof(kDetours[0]), "add DETOUR slots");

void LoggingHooksInstall(HMODULE game, int verbose) {
    g_verbose = verbose;
    g_tls = TlsAlloc();
    InitializeCriticalSection(&g_game_lock);
    int ok = 0, wanted = 0;
    for (int i = 0; i < (int)NUM_TARGETS; i++) {
        // without the debug file only what the menu reader uses is hooked
        if (!verbose && !(kTargets[i].flags & (FLAG_TEXT | FLAG_COMMAND | FLAG_GAME))) continue;
        wanted++;
        char sym[32];
        wsprintfA(sym, "__imp__sub_%08X", kTargets[i].va);
        void* fn = (void*)GetProcAddress(game, sym);
        if (!fn) {
            LogF("hook: %s (%s) not exported", kTargets[i].name, sym);
            continue;
        }
        g_orig[i] = (GuestFn)HookInstall(fn, kDetours[i], kTargets[i].name);
        if (g_orig[i]) ok++;
    }
    LogF("hooked %d of %d functions (%s)", ok, wanted, verbose ? "debug logging on" : "quiet");
}
