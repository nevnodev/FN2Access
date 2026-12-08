// Turns what the menus do into speech.
//
// What the logging runs showed (run1..run3.log, see README.md):
// - "FeInitScreen?screen_id=MAINMENU" reaches the APT command callback when a screen opens.
// - Each label is an APT text field whose text is a string ID ("$1000", "12 $622") that the text callback turns into
//   what is shown ("PLAY NOW", "12 ROUNDS"). A screen draws all its item labels when it opens, the first one being the
//   focused item.
// - A cursor move plays "PlayFeSfx?id=updown", then redraws the row it left and the row it reached, in screen order.
//   A plain menu row is one label; a settings row is its value then its label ("EASY", "DIFFICULTY").
// - Changing a value plays "leftright" (or "bbbleftright" for sliders) and redraws the value.
// - Popups (such as "SAVE SETTINGS NOW?" with YES and NO) draw their text without a screen change or a cursor sound.
#include "fn2access.h"

#define MAX_TEXT 200
#define MAX_LABELS 64
#define MAX_BATCH 64

enum { BATCH_NONE, BATCH_SCREEN, BATCH_MOVE, BATCH_CHANGE, BATCH_LOOSE };

static CRITICAL_SECTION g_lock;
static char g_title[MAX_TEXT];               // spoken name of the open screen
static char g_focus[MAX_TEXT];               // label of the row we last announced
static char g_labels[MAX_LABELS][MAX_TEXT];  // item labels the screen drew when it opened
static int g_labels_n;

// texts redrawn after one event, spoken together once they stop arriving
static int g_batch;
static char g_items[MAX_BATCH][MAX_TEXT];
static int g_items_n;
static ULONGLONG g_quiet_at;  // finish the batch at this time unless more text arrives
static ULONGLONG g_give_up;   // finish the batch at this time regardless
static int g_screen_spoken;
static char g_scr_info[MAX_TEXT * 2];  // header texts drawn before the screen's first row
// the career schedule's header: EARNINGS: and ACCOUNT labels, then their two amounts
static char g_sched_money[2][32];
static int g_sched_money_n, g_sched_acct;
// screens whose highlighted row only shows as its description (My Gym): description id -> row label id
static const struct {
    const char* screen;
    const char* desc;
    const char* label;
    int val;  // where the row's value is drawn: -1 just before its label, 1 just after, 0 no value
} kDescRows[] = {
    {"MYGYM", "$4818", "$4805", 0},  // weight lifting
    {"MYGYM", "$4819", "$4804", 0},  // heavy bag
    {"MYGYM", "$4820", "$4803", 0},  // combo dummy
    {"MYGYM", "$4821", "$4814", 0},  // sparring
    // the pre-fight focus training list redraws all its rows on every move: only the description tells the row
    {"FOCUSTRAINING", "$4809", "$4803", 0},  // combo dummy
    {"FOCUSTRAINING", "$4810", "$4804", 0},  // heavy bag
    {"FOCUSTRAINING", "$4811", "$4805", 0},  // weight lifting
    // create champ: a move redraws the description, then the row left and the row reached, in screen order
    {"CREATEBOXERINFO", "$1313", "$1303", 1},   // first name (the name is drawn after its label)
    {"CREATEBOXERINFO", "$1314", "$1304", 1},   // last name
    {"CREATEBOXERINFO", "$1315", "$1305", -1},  // nickname
    {"CREATEBOXERINFO", "$1316", "$1306", -1},  // hometown
    {"CREATEBOXERINFO", "$1317", "$1307", -1},  // weight class
    {"CREATEBOXERINFO", "$1318", "$1308", -1},  // stance
    {"CREATEBOXERPHYSIQUE", "$1410", "$1401", -1},  // style: balanced
    {"CREATEBOXERPHYSIQUE", "$1415", "$1401", -1},  // style: speed
    {"CREATEBOXERPHYSIQUE", "$1416", "$1401", -1},  // style: power
    {"CREATEBOXERPHYSIQUE", "$1411", "$1405", -1},  // skin tone
    {"CREATEBOXERPHYSIQUE", "$1412", "$1406", -1},  // height
    {"CREATEBOXERHAIR", "$1509", "$1502", -1},  // hair style
    {"CREATEBOXERHAIR", "$1510", "$1503", -1},  // hair color
    {"CREATEBOXERHAIR", "$1511", "$1525", -1},  // eye color
    {"CREATEBOXERHAIR", "$1512", "$1504", -1},  // eyebrow
    {"CREATEBOXERHAIR", "$1513", "$1505", -1},  // facial hair
    {"CREATEBOXERHAIR", "$1514", "$1506", -1},  // facial hair color
    // career schedule: turning pro shows its purse two columns after the label ("--", "$10,000")
    {"CMSCHEDULE", "$4652", "$4651", 2},
    {"CMSCHEDULE", "$4654", "$4622", 0},
    // ratings: the level is a bar; only the points left are text
    {"CREATEBOXERRATINGS", "$1801", "$1813", 0},
    {"CREATEBOXERRATINGS", "$1802", "$1814", 0},
    {"CREATEBOXERRATINGS", "$1803", "$1815", 0},
    {"CREATEBOXERRATINGS", "$1804", "$1816", 0},
    {"CREATEBOXERRATINGS", "$1805", "$1817", 0},
    {"CREATEBOXERRATINGS", "$1806", "$1818", 0},
    {"CREATEBOXERRATINGS", "$1807", "$1819", 0},
    {"CREATEBOXERRATINGS", "$1808", "$1820", 0},
};
static char g_screen_id[32];
static int g_trax;  // EA Trax: rows are (value, name) pairs and the song names have no string ID
static int g_desc_screen;  // the open screen is one of kDescRows': its first row waits for the description
#define MAX_SCR_IDS 128
static char g_scr_id[MAX_SCR_IDS][16], g_scr_text[MAX_SCR_IDS][MAX_TEXT];
static int g_scr_ids_n;
static void KeepScrId(const char* id, const char* text) {
    int i = 0;
    while (i < g_scr_ids_n && lstrcmpA(g_scr_id[i], id)) i++;
    // on a description screen a redrawn text moves to the end, so the newest draw order (value next to its label) is kept
    if (g_desc_screen && i == MAX_SCR_IDS) i = 0;  // full: the oldest text makes room
    if (g_desc_screen && i < g_scr_ids_n) {
        for (int k = i; k + 1 < g_scr_ids_n; k++) {
            lstrcpynA(g_scr_id[k], g_scr_id[k + 1], sizeof g_scr_id[0]);
            lstrcpynA(g_scr_text[k], g_scr_text[k + 1], sizeof g_scr_text[0]);
        }
        i = --g_scr_ids_n;
    }
    if (i == MAX_SCR_IDS) return;
    if (i == g_scr_ids_n) g_scr_ids_n++;
    lstrcpynA(g_scr_id[i], id, sizeof g_scr_id[0]);
    lstrcpynA(g_scr_text[i], text, sizeof g_scr_text[0]);
}

static const char* ScrText(const char* id) {
    for (int i = g_scr_ids_n - 1; i >= 0; i--)
        if (!lstrcmpA(g_scr_id[i], id)) return g_scr_text[i];
    return 0;
}

static const struct {
    const char* id;
    const char* name;
} kScreens[] = {
    {"MAINMENU", "Main menu"},
    {"PLAYNOW", "Play now"},
    {"GAMEMODES", "Game modes"},
    {"MYCORNER", "My corner"},
    {"EAEXTRAS", "EA Extras"},
    {"EATRAX", "EA Trax"},
    {"OPTIONS", "Options"},
    {"SETTINGS", "Settings"},
    {"CONTROLLERCONFIG", "Controller configuration"},
    {"CREDITS", "Credits"},
    {"REWARDS", "Rewards"},
    {"REWARDS2D", "Rewards"},
    {"PROFILEMGR", "Profile manager"},
    {"STORAGE", "Storage"},
    {"SELECTBOXER", "Select boxer"},
    {"SELECTCORNER", "Select corner"},
    {"SELECTVENUE", "Select venue"},
    {"CREATEBOXER", "Create champ"},
    {"CREATEBOXERINFO", "Create champ, info"},
    {"CREATEBOXERMANUALENTRY", "Create champ, name entry"},
    {"CREATEBOXERPHYSIQUE", "Create champ, physique"},
    {"CREATEBOXERBUILD", "Create champ, build"},
    {"CREATEBOXERHEAD", "Create champ, head"},
    {"CREATEBOXERSKIN", "Create champ, skin"},
    {"CREATEBOXERHAIR", "Create champ, hair"},
    {"CREATEBOXERACCESSORY", "Create champ, accessories"},
    {"CREATEBOXERACCCAREER", "Create champ, career accessories"},
    {"CREATEBOXERRATINGS", "Create champ, ratings"},
    {"TROPHYCASE", "Trophy case"},
    {"ECTROPHYCASE", "Trophy case"},
    {"MYGYM", "My gym"},
    {"QUICKTRAINING", "Quick training"},
    {"FOCUSTRAINING", "Focus training"},
    {"TRAININGSUMMARY", "Training summary"},
    {"CMTRAININGSUMMARY", "Training summary"},
    {"TRAINOPTS", "Training options"},
    {"CMCAREERCENTRAL", "Career central"},
    {"CMSCHEDULE", "Schedule"},
    {"CMMATCHUP", "Matchup"},
    {"RANKINGS", "Rankings"},
    {"CMSCOUTING", "Scouting"},
    {"CMFIGHTSTORE", "Fight store"},
    {"CMSELECTLEGEND", "Select legend"},
    {"CMENTRANCE", "Entrance"},
    {"CMSUMMARY", "Summary"},
    {"CAREERBOXERINFO", "Boxer info"},
    {"FSTRUNKS", "Trunks"},
    {"FSSHOES", "Shoes"},
    {"FSGEAR", "Gear"},
    {"FSSIGMOVES", "Signature moves"},
    {"FSTATTOOS", "Tattoos"},
};

// string IDs of the button hints along the bottom (help, back, select), never menu items
static int IsHintId(const char* id) {
    return !lstrcmpA(id, "$5") || !lstrcmpA(id, "$7") || !lstrcmpA(id, "$19") || !lstrcmpA(id, "$6") ||
           !lstrcmpA(id, "$22");  // CONTINUE
}

static void Copy(char* dst, const char* src) { lstrcpynA(dst, src, MAX_TEXT); }

static void Trim(char* s) {
    int n = lstrlenA(s);
    while (n && (s[n - 1] == ' ' || s[n - 1] == '\r' || s[n - 1] == '\n')) s[--n] = 0;
}

static int StartsWith(const char* s, const char* prefix) {
    while (*prefix)
        if (*s++ != *prefix++) return 0;
    return 1;
}

static int StrStrA_(const char* h, const char* n) {
    int ln = lstrlenA(n);
    for (const char* p = h; *p; p++) {
        int i = 0;
        while (i < ln && p[i] == n[i]) i++;
        if (i == ln) return 1;
    }
    return 0;
}

static int StrCmpNA_(const char* a, const char* b, int n) {
    for (int i = 0; i < n; i++)
        if (a[i] != b[i]) return 1;
    return 0;
}

static int HasDollar(const char* s) {
    for (; *s; s++)
        if (*s == '$') return 1;
    return 0;
}

// "$4903": one string from the table, not a text built from several
static int PlainId(const char* id) {
    if (id[0] != '$' || !id[1]) return 0;
    for (const char* p = id + 1; *p; p++)
        if (*p < '0' || *p > '9') return 0;
    return 1;
}

static int IsLabel(const char* text) {
    for (int i = 0; i < g_labels_n; i++)
        if (!lstrcmpA(g_labels[i], text)) return 1;
    return 0;
}

static void AddLabel(const char* text) {
    if (!IsLabel(text) && g_labels_n < MAX_LABELS) Copy(g_labels[g_labels_n++], text);
}

static void Append(char* say, int cap, const char* sep, const char* text) {
    int n = lstrlenA(say);
    if (n && (say[n - 1] == '?' || say[n - 1] == '!' || say[n - 1] == '.') && sep[0] == '.') sep = " ";
    if (n) lstrcpynA(say + n, sep, cap - n);
    lstrcpynA(say + lstrlenA(say), text, cap - lstrlenA(say));
}

static int g_popup, g_vdir;
// the two labels the previous move redrew: the row that was in both moves is the one the cursor left
static char g_move[2][MAX_TEXT];
static int g_move_n;

static int InMove(const char* t) {
    for (int i = 0; i < g_move_n; i++)
        if (!lstrcmpA(g_move[i], t)) return 1;
    return 0;
}

// the row a cursor move reached: the redrawn label that isn't the last announced one, with the value drawn before it
// a description line rather than a row: ends like a sentence and is longer than any row label
static int IsSentence(const char* t) {
    int n = lstrlenA(t);
    return n > 16 && (t[n - 1] == '.' || t[n - 1] == '!' || t[n - 1] == '?');
}

// on a screen in kDescRows: the kDescRows entry of the row a description belongs to, or -1
static int DescRow(const char* text) {
    for (int i = g_scr_ids_n - 1; i >= 0; i--) {
        if (lstrcmpA(g_scr_text[i], text)) continue;
        for (int k = 0; k < (int)(sizeof kDescRows / sizeof kDescRows[0]); k++)
            if (!lstrcmpA(kDescRows[k].screen, g_screen_id) && !lstrcmpA(kDescRows[k].desc, g_scr_id[i]) &&
                ScrText(kDescRows[k].label))
                return k;
    }
    return -1;
}

static int IsRowLabel(const char* text) {
    for (int k = 0; k < (int)(sizeof kDescRows / sizeof kDescRows[0]); k++)
        if (!lstrcmpA(kDescRows[k].screen, g_screen_id)) {
            const char* l = ScrText(kDescRows[k].label);
            if (l && !lstrcmpA(l, text)) return 1;
        }
    return 0;
}

// "LABEL, VALUE. DESCRIPTION", leaving out a description that starts with the label ("POWER:HOW HARD ...")
static void SayDescRow(char* say, int cap, const char* label, const char* value, const char* desc) {
    if (desc && StartsWith(desc, label)) {
        Append(say, cap, "", desc);
        return;
    }
    Append(say, cap, "", label);
    if (value && value[0]) Append(say, cap, ", ", value);
    if (desc) Append(say, cap, ". ", desc);
}

// "TIT 4 TAT?FABOLOUS FEAT. PHARRELL    (REAL TALK)": title, artist (album)
static void SongName(const char* t, char* out, int cap) {
    int n = 0;
    for (int i = 0; t[i] && n < cap - 3; i++) {
        if (t[i] == '?' && i > 0 && t[i + 1] && t[i + 1] != ' ') {
            out[n++] = ',', out[n++] = ' ';
            continue;
        }
        if (t[i] == ' ' && n && out[n - 1] == ' ') continue;
        out[n++] = t[i];
    }
    out[n] = 0;
}

static void FinishMove(char* say, int cap) {
    if (g_trax && g_items_n >= 4) {
        // two rows redrawn, each as value then name: the one reached is the one whose name isn't the last said
        int pick = -1;
        for (int r = 0; r + 1 < g_items_n && r < 4; r += 2)
            if (lstrcmpA(g_items[r + 1], g_focus)) pick = r;
        if (pick < 0) pick = 2;
        char name[MAX_TEXT];
        SongName(g_items[pick + 1], name, sizeof name);
        Copy(g_focus, g_items[pick + 1]);
        Append(say, cap, "", name);
        Append(say, cap, ", ", g_items[pick]);
        return;
    }
    if (g_desc_screen)
        for (int i = 0; i < g_items_n; i++) {
            if (!lstrcmpA(g_screen_id, "CMSCHEDULE") && StartsWith(g_items[i], "OPPONENT:")) {
                // a fight offer: its description says it all
                Copy(g_focus, g_items[i]);
                Append(say, cap, "", g_items[i]);
                return;
            }
            int k = DescRow(g_items[i]);
            if (k < 0) continue;
            const char* label = ScrText(kDescRows[k].label);
            const char* value = 0;
            for (int j = 0; j < g_items_n && kDescRows[k].val; j++)
                if (!lstrcmpA(g_items[j], label)) {
                    int v = j + kDescRows[k].val;
                    if (v >= 0 && v < g_items_n && !IsSentence(g_items[v]) && !IsRowLabel(g_items[v])) value = g_items[v];
                }
            Copy(g_focus, label);
            SayDescRow(say, cap, label, value, g_items[i]);
            return;
        }
    // popup buttons redraw top to bottom: up reaches the top one, down the bottom one
    if (g_popup && g_items_n == 2 && IsLabel(g_items[0]) && IsLabel(g_items[1]) && g_vdir) {
        const char* t = g_items[g_vdir < 0 ? 0 : 1];
        Copy(g_focus, t);
        Append(say, cap, "", t);
        return;
    }
    // settings rows redraw as value then label, so a move redraws the row left and the row reached: 4 texts
    if (g_items_n == 4 && IsLabel(g_items[1]) && IsLabel(g_items[3]) && lstrcmpA(g_items[1], g_items[3])) {
        const char* l[2] = {g_items[1], g_items[3]};
        int pick = -1;
        for (int k = 0; k < 2 && pick < 0; k++)
            if (InMove(l[1 - k]) && !InMove(l[k])) pick = k;
        for (int k = 0; k < 2 && pick < 0; k++)
            if (!lstrcmpA(l[1 - k], g_focus) && lstrcmpA(l[k], g_focus)) pick = k;
        Copy(g_move[0], l[0]);
        Copy(g_move[1], l[1]);
        g_move_n = 2;
        if (pick >= 0) {
            Copy(g_focus, l[pick]);
            Append(say, cap, "", l[pick]);
            Append(say, cap, ", ", g_items[pick * 2]);
            return;
        }
    } else {
        g_move_n = 0;
    }
    int pick = -1, any_label = 0, sentence = -1;
    for (int i = 0; i < g_items_n; i++) {
        if (IsSentence(g_items[i])) {
            if (sentence < 0) sentence = i;
        } else if (IsLabel(g_items[i])) {
            any_label = 1;
        }
    }
    // a row's description (a sentence, like My Gym's "PRACTICE YOUR INDIVIDUAL ARM LIFTS.") is never the row
    for (int i = 0; i < g_items_n && pick < 0; i++)
        if ((!any_label || IsLabel(g_items[i])) && !(any_label && IsSentence(g_items[i])) && lstrcmpA(g_items[i], g_focus))
            pick = i;
    if (pick < 0 && g_items_n) pick = g_items_n - 1;
    if (pick < 0) return;
    Copy(g_focus, g_items[pick]);
    Append(say, cap, "", g_items[pick]);
    if (any_label && sentence >= 0 && sentence != pick) Append(say, cap, ", ", g_items[sentence]);
    else if (any_label && pick > 0 && !IsLabel(g_items[pick - 1])) Append(say, cap, ", ", g_items[pick - 1]);
}

// a value changed: the redrawn texts that aren't labels
static int SeenBefore(int i) {
    for (int k = 0; k < i; k++)
        if (!lstrcmpA(g_items[k], g_items[i])) return 1;
    return 0;
}

static void FinishChange(char* say, int cap) {
    for (int i = 0; i < g_items_n; i++)
        if (!IsLabel(g_items[i]) && !SeenBefore(i)) Append(say, cap, ", ", g_items[i]);
    // a lone redraw is the new value even when the same text is drawn elsewhere on the screen (EA Trax's ON)
    if (!say[0] && g_items_n == 1) Append(say, cap, "", g_items[0]);
}

// text that came with no screen change or cursor sound: a popup, or the focused row being highlighted
static int g_popup_open;  // "helpin" played: the next texts are a popup (a question and its buttons) over the screen

static void FinishLooseRows(char* say, int cap);
static void FinishLoose(char* say, int cap) {
    if (g_popup_open) {
        // the question first, then the buttons; the button drawn again at the end is the highlighted one
        // the buttons are drawn first, then the question; a button drawn again after it is the highlighted one
        g_popup_open = 0;
        int q = -1;
        for (int i = 0; i < g_items_n && q < 0; i++) {
            int n = lstrlenA(g_items[i]);
            if (g_items[i][n - 1] == '?' || n > 16) q = i;
        }
        if (q < 0) {
            FinishLooseRows(say, cap);
            return;
        }
        for (int i = q; i < g_items_n; i++) {
            int n = lstrlenA(g_items[i]);
            if (g_items[i][n - 1] == '?' || n > 16) Append(say, cap, ". ", g_items[i]);
        }
        const char* sel = 0;
        for (int i = 0; i < q; i++) {
            int dup = 0;
            for (int k = 0; k < i; k++)
                if (!lstrcmpA(g_items[k], g_items[i])) dup = 1;
            if (dup) continue;
            Append(say, cap, ". ", g_items[i]);
            AddLabel(g_items[i]);
            for (int k = q + 1; k < g_items_n; k++)
                if (!lstrcmpA(g_items[k], g_items[i])) sel = g_items[i];
        }
        if (sel) {
            Copy(g_focus, sel);
            Append(say, cap, ". ", sel);
            Append(say, cap, " ", "selected");
        }
        g_popup = 1;
        return;
    }
    FinishLooseRows(say, cap);
}

static void FinishLooseRows(char* say, int cap) {
    int label = -1;
    for (int i = 0; i < g_items_n; i++)
        if (IsLabel(g_items[i])) label = i;
    if (label >= 0) {
        // a highlighted row: say it only when it's news
        if (!lstrcmpA(g_items[label], g_focus)) return;
        Copy(g_focus, g_items[label]);
        Append(say, cap, "", g_items[label]);
        if (label > 0 && !IsLabel(g_items[label - 1])) Append(say, cap, ", ", g_items[label - 1]);
        return;
    }
    // many unknown texts at once are a screen being built before it opens (its FeInitScreen comes later): skip
    int distinct = 0;
    for (int i = 0; i < g_items_n; i++) {
        int dup = 0;
        for (int k = 0; k < i; k++)
            if (!lstrcmpA(g_items[k], g_items[i])) dup = 1;
        distinct += !dup;
    }
    if (distinct > 4) return;
    // a popup: questions and long text first, then the short ones (buttons), which become rows to move between
    for (int pass = 0; pass < 2; pass++)
        for (int i = 0; i < g_items_n; i++) {
            int dup = 0;
            for (int k = 0; k < i; k++)
                if (!lstrcmpA(g_items[k], g_items[i])) dup = 1;
            int n = lstrlenA(g_items[i]);
            int lead = g_items[i][n - 1] == '?' || n > 16;
            if (!dup && lead == (pass == 0)) Append(say, cap, ". ", g_items[i]);
            if (!dup && !lead) AddLabel(g_items[i]);
        }
    g_popup = 1;
}

// g_popup: the last loose text was a popup, its buttons listed top to bottom; g_vdir: the last up/down arrow the
// movie drew (-1 up 38, 1 down 40), which it redraws only when it changes
static char g_last_loose[MAX_TEXT * 3];
// the last two texts of a screen's first draw: a label drawn a second time at the end is the highlighted row
static char g_scr_last[MAX_TEXT], g_scr_prev[MAX_TEXT];
static int g_scr_last_rep, g_scr_last_new, g_scr_prev_new;  // a screen that keeps redrawing the same text is only read once

// ---- picker screens (boxer, venue, corner): the whole screen redraws on every change, and names have no string ID,
// so what is new compared with the previous redraw is what changed ----
enum { PICK_NONE, PICK_LIST, PICK_CORNER };
static int g_picker;
static char g_prev[MAX_BATCH][MAX_TEXT];
static int g_prev_n;
static int g_corner_pos;  // -1 blue (left), 0 not playing (middle), 1 red (right)
static int g_corner_dir;  // last arrow the movie drew: -1 left (37), 1 right (39); it only redraws when it changes
static int g_corner_cfg;  // the controller config text was drawn since the last move: the pad sits in a corner
static char g_corner_config[MAX_TEXT];
// the game names the boxer or venue it switched to by number ("UpdateBoxer?inboxer=37&side=0"); what was said for
// each number is kept, because going back to one only redraws names already seen
#define MAX_KEYS 128
static int g_pick_key = -1;
static int g_keys[MAX_KEYS];
static char g_key_text[MAX_KEYS][MAX_TEXT];
static int g_keys_n;

static const char* KeyText(int key) {
    for (int i = 0; i < g_keys_n; i++)
        if (g_keys[i] == key) return g_key_text[i];
    return 0;
}

static void KeepKeyText(int key, const char* text) {
    int i = 0;
    while (i < g_keys_n && g_keys[i] != key) i++;
    if (i == MAX_KEYS) return;
    if (i == g_keys_n) g_keys[g_keys_n++] = key;
    Copy(g_key_text[i], text);
}

static int ParseInt(const char* s) {
    int v = 0;
    while (*s >= '0' && *s <= '9') v = v * 10 + (*s++ - '0');
    return v;
}

static int InPrev(const char* t) {
    for (int i = 0; i < g_prev_n; i++)
        if (!lstrcmpA(g_prev[i], t)) return 1;
    return 0;
}

// a full redraw (3 or more different texts) replaces what we compare against; a partial one (the boxer screen's
// up/down redraws only the weight class and name) is added to it
static void KeepAsPrev(void) {
    int distinct = 0;
    for (int i = 0; i < g_items_n; i++) distinct += !SeenBefore(i);
    if (distinct >= 3) g_prev_n = 0;
    for (int i = 0; i < g_items_n && g_prev_n < MAX_BATCH; i++)
        if (!InPrev(g_items[i])) Copy(g_prev[g_prev_n++], g_items[i]);
}

static void FinishPicker(char* say, int cap) {
    if (g_picker == PICK_CORNER) {
        static const char* kSide[3] = {"Blue corner", "Not playing", "Red corner"};
        // a move into a corner is always toward it, and the middle shows no config text
        g_corner_pos = g_corner_cfg ? g_corner_dir : 0;
        Append(say, cap, "", kSide[g_corner_pos + 1]);
        if (g_corner_pos && g_corner_config[0]) Append(say, cap, ", ", g_corner_config);
        return;
    }
    for (int i = 0; i < g_items_n; i++)
        if (!InPrev(g_items[i]) && !SeenBefore(i)) Append(say, cap, ". ", g_items[i]);
    // nothing new after up/down: another row with the same content, so read what was redrawn
    if (!say[0] && g_batch == BATCH_MOVE)
        for (int i = 0; i < g_items_n; i++)
            if (!SeenBefore(i)) Append(say, cap, ". ", g_items[i]);
    if (g_pick_key >= 0 && g_batch == BATCH_CHANGE) {
        const char* known = KeyText(g_pick_key);
        if (say[0])
            KeepKeyText(g_pick_key, say);
        else if (known)
            Append(say, cap, "", known);
    }
    g_pick_key = -1;
    KeepAsPrev();
}

static void FinishBatch(char* say, int cap) {
    if (g_picker && g_batch != BATCH_SCREEN) {
        // redraws with no key press on these screens (the corner screen redraws every frame) say nothing
        if (g_batch == BATCH_MOVE || g_batch == BATCH_CHANGE) FinishPicker(say, cap);
        else if (g_picker == PICK_LIST) KeepAsPrev();
        g_batch = BATCH_NONE;
        g_items_n = 0;
        return;
    }
    if (g_batch == BATCH_SCREEN && g_picker) {
        if (!g_screen_spoken) Copy(say, g_title);
        g_batch = BATCH_NONE;
        g_items_n = 0;
        return;
    }
    if (g_batch == BATCH_LOOSE) {
        FinishLoose(say, cap);
        if (!lstrcmpA(say, g_last_loose))
            say[0] = 0;
        else if (say[0])
            lstrcpynA(g_last_loose, say, sizeof(g_last_loose));
        g_batch = BATCH_NONE;
        g_items_n = 0;
        return;
    }
    switch (g_batch) {
        case BATCH_SCREEN:
            if (g_trax) {
                // the song rotation row, drawn as value then label, is highlighted when the screen opens
                for (int i = 1; i < g_scr_ids_n; i++)
                    if (!lstrcmpA(g_scr_id[i], "$9800")) {
                        Copy(say, g_title);
                        Append(say, cap, ". ", g_scr_text[i]);
                        Append(say, cap, ", ", g_scr_text[i - 1]);
                        Copy(g_focus, g_scr_text[i]);
                        break;
                    }
                if (!say[0] && !g_screen_spoken) Copy(say, g_title);
                g_screen_spoken = 1;
            } else if (!lstrcmpA(g_screen_id, "CMSCHEDULE")) {
                // money first, then the highlighted fight offer
                Copy(say, g_title);
                if (g_sched_money_n == 2) {
                    Append(say, cap, ". Account ", g_sched_money[1]);
                    Append(say, cap, ", earnings ", g_sched_money[0]);
                }
                for (int i = g_scr_ids_n - 1; i >= 0; i--)
                    if (StartsWith(g_scr_text[i], "OPPONENT:")) {
                        Append(say, cap, ". ", g_scr_text[i]);
                        Copy(g_focus, g_scr_text[i]);
                        break;
                    }
                g_screen_spoken = 1;
            } else if (g_desc_screen) {
                // the last description drawn is the highlighted row's
                const char *label = 0, *desc = 0, *value = 0;
                for (int i = g_scr_ids_n - 1; i >= 0 && !label; i--)
                    for (int k = 0; k < (int)(sizeof kDescRows / sizeof kDescRows[0]) && !label; k++)
                        if (!lstrcmpA(kDescRows[k].screen, g_screen_id) && !lstrcmpA(kDescRows[k].desc, g_scr_id[i]) &&
                            ScrText(kDescRows[k].label)) {
                            label = ScrText(kDescRows[k].label);
                            desc = g_scr_text[i];
                            // the value drawn next to the label's latest draw
                            for (int j = g_scr_ids_n - 1; j >= 0 && kDescRows[k].val; j--)
                                if (!lstrcmpA(g_scr_id[j], kDescRows[k].label)) {
                                    int v = j + kDescRows[k].val;
                                    if (v >= 0 && v < g_scr_ids_n) value = g_scr_text[v];
                                    break;
                                }
                        }
                Copy(say, g_title);
                if (label) {
                    Append(say, cap, ". ", "");
                    SayDescRow(say, cap, label, value, desc);
                    Copy(g_focus, label);
                }
                g_screen_spoken = 1;
            } else if (!g_screen_spoken) {
                Copy(say, g_title);
                if (g_scr_info[0]) Append(say, cap, ". ", g_scr_info);
            } else if (g_scr_last_rep && lstrcmpA(g_scr_last, g_focus)) {
                // the first row was announced, but the game highlights another one (settings start on DIFFICULTY)
                Copy(g_focus, g_scr_last);
                Append(say, cap, "", g_scr_last);
                if (g_scr_prev[0] && g_scr_prev_new) Append(say, cap, ", ", g_scr_prev);  // its value
            }
            break;
        case BATCH_MOVE: FinishMove(say, cap); break;
        case BATCH_CHANGE: FinishChange(say, cap); break;
        case BATCH_LOOSE: FinishLoose(say, cap); break;
    }
    g_batch = BATCH_NONE;
    g_items_n = 0;
}

static void StartBatch(int kind, ULONGLONG wait, char* say, int cap) {
    if (g_batch != BATCH_NONE) FinishBatch(say, cap);
    g_batch = kind;
    g_items_n = 0;
    g_give_up = GetTickCount64() + wait;
    g_quiet_at = 0;
}

void MenuInit(void) { InitializeCriticalSection(&g_lock); }

// ---- the on-screen keyboard (profile and boxer names): a move plays "keyboardnav", then redraws the key left and
// the key reached; the name being typed is drawn with a cursor, "PROFILE_" ----
static ULONGLONG g_kb_at;
// the help popup (the help button held): every text drawn after FE_InvokeHelp, read in full each time it opens
static ULONGLONG g_help_at;
static char g_help_say[MAX_TEXT * 3];  // a move's redraws are being collected until then
static char g_kb_focus[MAX_TEXT], g_kb_new[MAX_TEXT], g_kb_field[MAX_TEXT];
// the keyboard just opened (its SHIFT key drawn): the name field's first draw is announced as an edit field, in place of
// the keys the opening draws
static int g_kb_opening;
static char g_kb_edit[MAX_TEXT * 2];

static void KeyName(const char* t, char* out, int cap) {
    static const struct {
        const char* c;
        const char* name;
    } kSym[] = {{"%", "percent"}, {"^", "caret"}, {"&", "and"}, {"*", "star"}, {"(", "left paren"}, {")", "right paren"},
                {"_", "underscore"}, {"+", "plus"}, {"\\", "backslash"}, {"{", "left brace"}, {"}", "right brace"},
                {":", "colon"}, {"\"", "quote"}, {"‹", "less than"}, {"›", "greater than"},
                {"?", "question"}, {"!", "bang"}, {"@", "at"}, {"#", "number"}, {"$", "dollar"}, {"-", "dash"}, {"=", "equals"},
                {"'", "apostrophe"}, {".", "dot"}, {",", "comma"}, {"/", "slash"}, {";", "semicolon"}, {"<", "less than"},
                {">", "greater than"}, {"[", "left bracket"}, {"]", "right bracket"}, {"|", "bar"}, {"~", "tilde"},
                {"`", "grave"}, {" ", "space"}};
    for (int i = 0; i < (int)(sizeof kSym / sizeof kSym[0]); i++)
        if (!lstrcmpA(t, kSym[i].c)) {
            lstrcpynA(out, kSym[i].name, cap);
            return;
        }
    lstrcpynA(out, t, cap);
}

// the typed name redrawn: say what was added or removed
static void KeyboardField(const char* text, char* say, int cap) {
    char cur[MAX_TEXT];
    Copy(cur, text);
    int n = lstrlenA(cur);
    if (n && cur[n - 1] == '_') cur[--n] = 0;
    int m = lstrlenA(g_kb_field);
    char k[32];
    if (g_kb_field[0] || n) {
        if (n == m + 1 && !StrCmpNA_(cur, g_kb_field, m)) {
            char c[2] = {cur[n - 1], 0};
            KeyName(c, k, sizeof k);
            lstrcpynA(say, k, cap);
        } else if (n + 1 == m && !StrCmpNA_(cur, g_kb_field, n)) {
            char c[2] = {g_kb_field[m - 1], 0};
            KeyName(c, k, sizeof k);
            wsprintfA(say, "deleted %s", k);
        }
    }
    Copy(g_kb_field, cur);
}

// a command a menu script sent to the game, such as "FeInitScreen?screen_id=MAINMENU" or "PlayFeSfx?id=updown"
void MenuOnCommand(const char* cmd) {
    if (StartsWith(cmd, "FE_InvokeHelp")) {
        EnterCriticalSection(&g_lock);
        g_help_at = GetTickCount64() + 400;
        g_help_say[0] = 0;
        LeaveCriticalSection(&g_lock);
        return;
    }
    if (!lstrcmpA(cmd, "PlayFeSfx?id=keyboardnav")) {
        EnterCriticalSection(&g_lock);
        g_kb_at = GetTickCount64() + 250;
        g_kb_new[0] = 0;
        LeaveCriticalSection(&g_lock);
        return;
    }
    char say[MAX_TEXT * 3];
    say[0] = 0;
    EnterCriticalSection(&g_lock);
    if (StartsWith(cmd, "FeInitScreen?screen_id=")) {
        const char* id = cmd + 23;
        const char* name = 0;
        for (int i = 0; i < (int)(sizeof(kScreens) / sizeof(kScreens[0])); i++)
            if (!lstrcmpA(kScreens[i].id, id)) name = kScreens[i].name;
        g_batch = BATCH_NONE;  // whatever was pending belongs to the old screen
        StartBatch(BATCH_SCREEN, 6000, say, sizeof(say));  // ends 400 ms after the last label
        Copy(g_title, name ? name : id);
        g_focus[0] = 0;
        lstrcpynA(g_screen_id, id, sizeof g_screen_id);
        g_desc_screen = 0;
        g_trax = !lstrcmpA(id, "EATRAX");
        for (int k = 0; k < (int)(sizeof kDescRows / sizeof kDescRows[0]); k++)
            if (!lstrcmpA(kDescRows[k].screen, id)) g_desc_screen = 1;
        g_scr_ids_n = 0;
        g_labels_n = 0;
        g_screen_spoken = 0;
        g_scr_info[0] = 0;
        g_sched_money_n = g_sched_acct = 0;
        g_last_loose[0] = 0;
        g_picker = !lstrcmpA(id, "SELECTCORNER")                                  ? PICK_CORNER
                   : (!lstrcmpA(id, "SELECTBOXER") || !lstrcmpA(id, "SELECTVENUE")) ? PICK_LIST
                                                                                    : PICK_NONE;
        g_prev_n = 0;
        g_move_n = 0;
        g_popup = 0;
        g_scr_last[0] = g_scr_prev[0] = 0;
        g_scr_last_rep = 0;
        g_corner_pos = 0;
        g_corner_dir = 0;
        g_corner_cfg = 0;
        g_corner_config[0] = 0;
    } else if (!lstrcmpA(cmd, "PlayFeSfx?id=helpin")) {
        StartBatch(BATCH_LOOSE, 1500, say, sizeof(say));
        g_popup_open = 1;
    } else if (!lstrcmpA(cmd, "PlayFeSfx?id=confirm") || !lstrcmpA(cmd, "PlayFeSfx?id=cancel")) {
        g_popup = 0;  // a popup closes when its button is pressed
    } else if (!lstrcmpA(cmd, "PlayFeSfx?id=updown")) {
        StartBatch(BATCH_MOVE, 900, say, sizeof(say));
    } else if (!lstrcmpA(cmd, "PlayFeSfx?id=leftright") || !lstrcmpA(cmd, "PlayFeSfx?id=bbbleftright")) {
        StartBatch(BATCH_CHANGE, 600, say, sizeof(say));
        g_corner_cfg = 0;
        g_pick_key = -1;
    } else if (StartsWith(cmd, "UpdateBoxer?inboxer=") && g_batch == BATCH_CHANGE) {
        g_pick_key = ParseInt(cmd + 20);
    } else if (StartsWith(cmd, "GetVenuePFilename?venue=") && g_batch == BATCH_CHANGE) {
        g_pick_key = 1000 + ParseInt(cmd + 24);
    }
    LeaveCriticalSection(&g_lock);
    if (say[0]) Speak(say);
}

// a text field got its text: id is what the movie set ("$1000"), text what it shows after lookup ("PLAY NOW")
void MenuOnText(const char* id, const char* text_in) {
    char text[MAX_TEXT];
    Copy(text, text_in);
    // names use a control character between first and last name; "OPPONENT: X<ctl>TIME TO FIGHT: ..." between lines
    int has_colon = 0;
    for (char* p = text; *p; p++) has_colon |= *p == ':';
    {
        char lines[MAX_TEXT];
        int n = 0;
        for (const char* p = text; *p && n < MAX_TEXT - 3; p++) {
            if ((uint8_t)*p >= 0x20) lines[n++] = *p;
            else if (has_colon && n && p[1]) lines[n++] = '.', lines[n++] = ' ';
            else lines[n++] = ' ';
        }
        lines[n] = 0;
        Copy(text, lines);
    }
    Trim(text);
    int digits = text[0] != 0;
    for (const char* p = text; *p; p++)
        if (*p < '0' || *p > '9') digits = 0;
    EnterCriticalSection(&g_lock);
    if (digits && !lstrcmpA(text, "38")) g_vdir = -1;
    if (digits && !lstrcmpA(text, "40")) g_vdir = 1;
    int picker = g_picker;
    if (picker == PICK_CORNER && digits) {
        // the movie draws the arrow key's code: 37 left, 39 right
        if (!lstrcmpA(text, "37")) g_corner_dir = -1;
        if (!lstrcmpA(text, "39")) g_corner_dir = 1;
    }
    if (picker == PICK_CORNER && StartsWith(id, "$814")) {
        Copy(g_corner_config, text);
        g_corner_cfg = 1;
    }
    ULONGLONG kb_now = GetTickCount64();
    if (g_help_at && kb_now < g_help_at && !digits && text[0] && HasDollar(id)) {
        if (!lstrcmpA(id, "$5300")) {
            // the popup's title goes first
            char t[MAX_TEXT * 3];
            lstrcpynA(t, g_help_say, sizeof t);
            lstrcpynA(g_help_say, text, sizeof g_help_say);
            if (t[0]) Append(g_help_say, sizeof g_help_say, ". ", t);
        } else if (!StrStrA_(g_help_say, text)) {
            Append(g_help_say, sizeof g_help_say, ". ", text);
        }
        g_help_at = kb_now + 300;
        LeaveCriticalSection(&g_lock);
        return;
    }
    // the on-screen keyboard: a key's redraw after a move, or the typed name (with its cursor)
    if (g_kb_at && kb_now < g_kb_at && !digits && text[0] && !IsHintId(id)) {
        if (lstrcmpA(text_in, g_kb_focus)) Copy(g_kb_new, text_in);
        LeaveCriticalSection(&g_lock);
        return;
    }
    if (!lstrcmpA(id, "$2015")) {
        g_kb_opening = 1;
        g_kb_field[0] = 0;
    }
    int n_in = lstrlenA(text_in);
    if (g_kb_opening && !HasDollar(id) && n_in > 0 && text_in[n_in - 1] == '_') {
        char cur[MAX_TEXT];
        Copy(cur, text_in);
        cur[lstrlenA(cur) - 1] = 0;
        Trim(cur);
        Copy(g_kb_field, cur);
        wsprintfA(g_kb_edit, "Edit, %s. Type with the keyboard, or pick letters with the d-pad and A", cur[0] ? cur : "blank");
        g_kb_opening = 0;
        LeaveCriticalSection(&g_lock);
        return;
    }
    if (!HasDollar(id) && n_in > 0 && text_in[n_in - 1] == '_' && lstrcmpA(text_in, "_")) {
        char say_kb[64];
        say_kb[0] = 0;
        KeyboardField(text_in, say_kb, sizeof say_kb);
        LeaveCriticalSection(&g_lock);
        // the runtime already said a character typed on the PC keyboard (only letters picked with the d-pad are ours);
        // deletions are always ours, since the add-on is what sees the field
        int deleted = StartsWith(say_kb, "deleted");
        if (say_kb[0] && (deleted || GetTickCount64() - g_ext_speak_at > 600)) Speak(say_kb);
        return;
    }
    LeaveCriticalSection(&g_lock);
    // create champ ratings: a change redraws the points left (the rating itself is a bar)
    if (digits && g_batch == BATCH_CHANGE && !lstrcmpA(g_screen_id, "CREATEBOXERRATINGS") && lstrcmpA(text, "37") &&
        lstrcmpA(text, "39")) {
        EnterCriticalSection(&g_lock);
        if (g_batch == BATCH_CHANGE && g_items_n < MAX_BATCH) {
            wsprintfA(g_items[g_items_n++], lstrcmpA(text, "1") ? "%s points left" : "%s point left", text);
            g_quiet_at = GetTickCount64() + 200;
        }
        LeaveCriticalSection(&g_lock);
        return;
    }
    if (IsHintId(id) || !text[0] || digits) return;
    // the corner pad's "CONFIG" label, drawn on many screens (My Gym, loading) without a number: not an item
    if (picker != PICK_CORNER && !lstrcmpA(id, "$814")) return;
    // values without a string ID (a typed name, "177 cm") count on create champ's description screens
    int plain_value = g_desc_screen && g_batch != BATCH_NONE && g_batch != BATCH_LOOSE;
    int tn = lstrlenA(text);
    // a popup's question can be built from a name ("FIGHT ERIC COLLINS?"); a reward is told in plain sentences
    if (g_popup_open && tn && text[tn - 1] == '?') plain_value = 1;
    // (at least five words, so a song title like "MANHOOD FEAT. O.G.B." is not one)
    int words = 1;
    for (const char* p = text; *p; p++) words += *p == ' ' && p[1] && p[1] != ' ';
    if ((!lstrcmpA(g_screen_id, "REWARDS") || !lstrcmpA(g_screen_id, "REWARDS2D")) && IsSentence(text) && words >= 5)
        plain_value = 1;
    if (!HasDollar(id) && !picker && !(g_trax && g_batch == BATCH_MOVE) && !plain_value) return;
    char say[MAX_TEXT * 3];
    say[0] = 0;
    EnterCriticalSection(&g_lock);
    ULONGLONG now = GetTickCount64();
    if (g_batch == BATCH_NONE) StartBatch(BATCH_LOOSE, 1500, say, sizeof(say));
    if (g_batch == BATCH_SCREEN && !lstrcmpA(g_screen_id, "CMSCHEDULE")) {
        if (!lstrcmpA(text, "ACCOUNT")) g_sched_acct = 1;
        else if (g_sched_acct && text[0] == '$' && g_sched_money_n < 2) lstrcpynA(g_sched_money[g_sched_money_n++], text, 32);
    }
    if (g_batch == BATCH_SCREEN) {
        if (g_picker && g_prev_n < MAX_BATCH && !InPrev(text)) Copy(g_prev[g_prev_n++], text);
        if (!HasDollar(id)) {
            // a name on a picker screen: part of the first announcement only
            if (g_desc_screen) KeepScrId(id, text);
            LeaveCriticalSection(&g_lock);
            return;
        }
        g_scr_prev_new = g_scr_last_new;
        g_scr_last_new = !IsLabel(text);
        g_scr_last_rep = IsLabel(text) && lstrcmpA(text, g_scr_last);
        Copy(g_scr_prev, g_scr_last);
        Copy(g_scr_last, text);
        AddLabel(text);
        KeepScrId(id, text);
        // the first item is the focused one: say it with the title right away (skipping a header that repeats it).
        // A text built from several pieces ("1995 - $4614 1 $1414 20") is a header, read after that row
        if (!g_screen_spoken && !g_desc_screen && !PlainId(id)) {
            if (lstrlenA(g_scr_info) < (int)sizeof(g_scr_info) - MAX_TEXT) Append(g_scr_info, sizeof g_scr_info, ". ", text);
        } else if (!g_screen_spoken && !g_desc_screen && lstrcmpiA(text, g_title)) {
            wsprintfA(say, "%s. %s", g_title, text);
            if (g_scr_info[0]) Append(say, sizeof say, ". ", g_scr_info);
            Copy(g_focus, text);
            g_screen_spoken = 1;
        }
        g_quiet_at = now + 400;
    } else if (g_items_n < MAX_BATCH) {
        if (g_desc_screen && HasDollar(id)) KeepScrId(id, text);  // descriptions first drawn on a move
        Copy(g_items[g_items_n++], text);
        g_quiet_at = now + (g_batch == BATCH_LOOSE ? 300 : 200);
    }
    LeaveCriticalSection(&g_lock);
    if (say[0]) Speak(say);
}

// ---- in-fight menus (pause, end of fight): built by the game, not by the menu scripts. Each item is its own object
// whose label comes from the game's string table; the items of one menu are built together ----
static char g_game_title[MAX_TEXT];
static char g_game_say[MAX_TEXT * 3];
static ULONGLONG g_game_at;

void MenuOnGameTitle(const char* text) {
    EnterCriticalSection(&g_lock);
    Copy(g_game_title, text);
    LeaveCriticalSection(&g_lock);
}

void MenuOnGameItem(const char* text) {
    EnterCriticalSection(&g_lock);
    if (!g_game_at) {
        g_game_say[0] = 0;
        if (g_game_title[0]) Append(g_game_say, sizeof(g_game_say), "", g_game_title);
        g_game_title[0] = 0;
    }
    Append(g_game_say, sizeof(g_game_say), ". ", text);
    g_game_at = GetTickCount64() + 300;
    LeaveCriticalSection(&g_lock);
}

// called every 30 ms: finishes a batch once its texts have stopped arriving
void MenuTick(void) {
    char say[MAX_TEXT * 3];
    say[0] = 0;
    EnterCriticalSection(&g_lock);
    ULONGLONG now = GetTickCount64();
    if (g_help_at && now >= g_help_at) {
        g_help_at = 0;
        if (g_help_say[0]) {
            lstrcpynA(say, g_help_say, sizeof say);
            LeaveCriticalSection(&g_lock);
            Speak(say);
            return;
        }
    }
    if (g_kb_at && now >= g_kb_at) {
        g_kb_at = 0;
        if (g_kb_new[0]) {
            Copy(g_kb_focus, g_kb_new);
            KeyName(g_kb_new, say, sizeof say);
            g_kb_new[0] = 0;
            LeaveCriticalSection(&g_lock);
            Speak(say);
            return;
        }
    }
    if (g_game_at && now >= g_game_at) {
        lstrcpynA(say, g_game_say, sizeof(say));
        g_game_at = 0;
        LeaveCriticalSection(&g_lock);
        Speak(say);
        return;
    }
    if (g_batch != BATCH_NONE && ((g_quiet_at && now >= g_quiet_at) || now >= g_give_up))
        FinishBatch(say, sizeof(say));
    if (g_kb_edit[0] && g_batch == BATCH_NONE) {
        lstrcpynA(say, g_kb_edit, sizeof say);  // said in place of the keys the keyboard drew when it opened
        g_kb_edit[0] = 0;
    }
    LeaveCriticalSection(&g_lock);
    if (say[0]) Speak(say);
}
