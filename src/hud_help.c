#include "hud_help.h"
#include "raylib.h"
#include "theme.h"
#include <math.h>
#include <stddef.h>

// a NULL key is a section header, keys are the raylib key codes that open the description
// ('<' and '>' are the arrows, '\t' is Tab), also holds other words a search finds the row by
typedef struct { const char *key; const char *action; unsigned needs, mods; const char *keys; const char *detail; const char *also; } shortcut_entry_t;

#define SH HELP_SHIFT
#define CT HELP_CTRL
#define AL HELP_ALT

static const shortcut_entry_t col1[] = {
    {NULL,           "CAMERA"},
    {"C",            "Camera (Follow/Chase/FPV/Free)", 0, 0, "C",
     "*Follow* orbits the vehicle at a set distance.\n*FPV* looks out from the nose.\n*Free* flies on its own with WASDQE.\n*Chase* stays behind the vehicle and turns\nand rolls with it.", .also = "view mode perspective first person pov third person orbit switch cam"},
    {"Drag",         "Orbit / look", .also = "mouse rotate turn spin look around"},
    {"Scroll",       "Distance / field of view", .also = "zoom in out wheel fov closer farther"},
    {"WASDQE",       "Fly (free cam)", HELP_FREE_CAM, 0, "WASDQE",
     "*W* and *S* fly forward and back, *A* and *D* left\nand right, *Q* and *E* down and up.\nThe camera stops tracking the vehicle.", .also = "move navigate strafe up down walk pan"},
    {"Sh+WASDQE",    "Fly faster (free cam)", HELP_FREE_CAM, SH, "WASDQE",
     "Flies at three times the speed.", .also = "move boost sprint speed quick"},
    {NULL,           "ORTHO VIEWS"},
    {"O",            "Ortho panel (tactical: radar, insets)", 0, 0, "O",
     "*Console HUD:* shows or hides the side panel\nof top, front and side views.\n*Tactical HUD:* radar, radar with ortho insets,\nthen neither.", .also = "orthographic side top front views map minimap 2d"},
    {"Alt+1-7",      "Fullscreen ortho (1 = perspective)", 0, AL, "1234567",
     "*1* perspective, *2* top, *3* front, *4* left,\n*5* right, *6* bottom, *7* back.", .also = "orthographic top front left right bottom back side view full screen 2d plan map"},
    {"Drag",         "Pan (fullscreen ortho)", HELP_ORTHO, .also = "move mouse slide"},
    {"Scroll",       "Span (fullscreen ortho)", HELP_ORTHO, .also = "zoom wheel scale"},
    {"Alt+Scroll",   "Span, fullscreen and panel", 0, AL, .also = "zoom wheel scale ortho"},
    {NULL,           "TRAILS"},
    {"T",            "Trails off / direction / speed / ID", 0, 0, "T",
     "*Direction* colors the trail by heading and\nclimb or descent.\n*Speed* colors it by ground speed.\n*ID* gives each vehicle its own color, with\ntwo or more vehicles.", .also = "path track line tail history color colour heading velocity"},
    {"Sh+T",         "Correlation line / curtain / formation", HELP_MULTI, SH, "T",
     "Compares the selected vehicle with the\npinned ones.\n*Line* joins them where they are now.\n*Curtain* fills the space between their trails.\n*Formation* joins three or more into a shape.", .also = "compare distance separation between link ribbon wall shape pinned"},
    {NULL,           "VEHICLES", HELP_MULTI},
    {"Tab",          "Next vehicle", HELP_MULTI, 0, "\t",
     "Selects the next vehicle and clears the pins.", .also = "switch cycle select drone change other"},
    {"[ / ]",        "Prev / next vehicle (live)", HELP_MULTI | HELP_LIVE, 0, "[]",
     "Steps through the vehicles on a live link.\nIn a replay these keys jump between markers.", .also = "switch cycle select drone previous back"},
    {"0-9",          "Select by number (number pad too)", HELP_MULTI, 0, "0123456789",
     "Type the vehicle number. With ten or more\nvehicles, type the digits one after another.", .also = "pick choose drone vehicle numpad digit id switch"},
    {"Sh+0-9",       "Pin / unpin to HUD", HELP_MULTI, SH, "0123456789",
     "A pinned vehicle stays on the HUD next to\nthe selected one, and the correlation views\ncompare against it.", .also = "compare lock keep watch multiple second drone vehicle"},
};
static const shortcut_entry_t col2[] = {
    {NULL,           "DISPLAY"},
    {"V",            "Next theme", 0, 0, "V",
     "Steps through the built in themes and any\n.mvt theme files that were dropped in.", .also = "color colour scheme skin style palette dark light appearance"},
    {"Drop .mvt",    "Load a theme", .also = "color colour scheme skin custom file import drag"},
    {"F",            "Ground texture", 0, 0, "F",
     "Shows or hides the texture on the ground.", .also = "floor grid terrain surface checker tiles"},
    {"G",            "Ground track", 0, 0, "G",
     "Draws the flight path projected straight\ndown onto the ground.", .also = "shadow projection path floor footprint"},
    {"K",            "Arm colors", 0, 0, "K",
     "Switches the arms to the *classic* jMAVSim\ncolors and back. A custom theme can set its\nown colors for both, so K works as a second\narm palette.", .also = "classic jmavsim palette alternate colours propeller motor legs front back"},
    {"Z",            "Axis gizmo", 0, 0, "Z",
     "Shows or hides the world axes.", .also = "axes xyz orientation north widget"},
    {"M",            "Next model in its group", 0, 0, "M",
     "Changes the selected vehicle's model to the\nnext one of the same type.", .also = "drone aircraft mesh shape quad plane vehicle type swap change"},
    {"Sh+M",         "Next model, all groups", 0, SH, "M",
     "Changes the selected vehicle's model to the\nnext one of any type.", .also = "drone aircraft mesh shape quad plane vehicle type swap change any"},
    {"I",            "Interpolation", 0, 0, "I",
     "Smooths motion between position samples.\n*Off* shows each sample as it arrived.", .also = "smooth smoothing jitter stutter choppy lerp"},
    {NULL,           "HUD"},
    {"H",            "HUD console / tactical / off", 0, 0, "H",
     "*Console* is the telemetry bar along the\nbottom.\n*Tactical* is the head up view with radar.\n*Off* leaves only the scene.", .also = "overlay telemetry display hide show interface ui instruments readout radar clean screenshot"},
    {"Sh+H",         "Attitude overlay (tactical)", HELP_TACTICAL, SH, "H",
     "Draws the attitude ladder and a compass\ntape at the center of the tactical HUD.", .also = "horizon pitch roll ladder compass artificial"},
    {"Ctrl+L",       "Edge indicators and labels", 0, CT, "L",
     "Shows or hides the markers at the screen\nedge for vehicles out of view, and the\ncorrelation labels.", .also = "offscreen off screen arrows tags names pointers"},
    {"Y",            "Heading / yaw readout (replay)", HELP_REPLAY, 0, "Y",
     "*Heading* reads 0 to 360.\n*Yaw* reads plus or minus 180.", .also = "compass bearing degrees direction"},
    {"N",            "Notifications (replay)", HELP_REPLAY, 0, "N",
     "Shows or hides the vehicle's own messages\nfrom the log.", .also = "messages alerts warnings statustext toasts log"},
    {"Ctrl+D",       "Debug panel", 0, CT, "D",
     "Shows or hides frame rate and timing.", .also = "fps frame rate performance stats timing"},
    {NULL,           "HELP"},
    {"?",            "This help", 0, SH, .also = "shortcuts keys keybinds bindings menu commands"},
    {"Esc",          "Close help", .also = "exit back dismiss hide escape"},
    {"/",            "Search (arrows, Enter, Esc clears)", .also = "find filter look up"},
    {"Hold a mod",   "Only its rows stay lit", 0, SH | CT | AL, .also = "shift ctrl control alt option modifier filter"},
    {"Hold a key",   "Its description opens below it", .also = "explain info details what does"},
};
static const shortcut_entry_t col3[] = {
    {NULL,           "REPLAY", HELP_REPLAY},
    {"Space",        "Pause / resume", HELP_REPLAY, 0, " ",
     "Pauses or resumes every log together.", .also = "play stop start freeze spacebar"},
    {"= / -",        "Playback speed", HELP_REPLAY, 0, "=-",
     "*=* plays faster and *-* plays slower.", .also = "faster slower rate fast forward slow motion time plus minus"},
    {"<- / ->",      "Seek 5 s", HELP_REPLAY, 0, "<>",
     "Jumps five seconds back or forward.", .also = "skip jump scrub rewind forward back arrow time"},
    {"Sh+<- / ->",   "Frame step", HELP_REPLAY, SH, "<>",
     "Steps 20 ms back or forward and pauses.", .also = "single by tick nudge fine scrub arrow"},
    {"Ctrl+Sh+<->",  "Seek 1 s", HELP_REPLAY, SH | CT, "<>",
     "Jumps one second back or forward.", .also = "skip jump scrub rewind forward back arrow time second"},
    {"R",            "Restart", HELP_REPLAY, 0, "R",
     "Plays again from the start.", .also = "reset rewind beginning start over again"},
    {"Sh+L",         "Loop", HELP_REPLAY, SH, "L",
     "Starts over when the replay reaches the end.", .also = "repeat cycle again continuous"},
    {"P then 1-3",   "Replay layout (2+ logs)", HELP_MULTI_FILE, 0, "P",
     "Opens the layout choice.\n*Formation* keeps each log where it flew.\n*Ghost* overlays the logs on one start point.\n*Grid offset* spreads them apart.", .also = "ghost grid overlay offset deconflict position spread arrange stack compare"},
    {"Sh+A",         "Auto align (2+ logs)", HELP_MULTI_FILE, SH, "A",
     "Shifts each log so that every vehicle takes\noff at the same moment.", .also = "sync synchronize takeoff time line up match together"},
    {NULL,           "MARKERS", HELP_REPLAY},
    {"B",            "Drop marker", HELP_REPLAY, 0, "B",
     "Marks the selected vehicle's position at\nthis moment.\nPress *L* right after to type a label.", .also = "bookmark flag point note add place mark"},
    {"B then L",     "Drop and label (Enter / Esc)", HELP_REPLAY, .also = "bookmark name text note annotate marker"},
    {"Sh+B",         "Delete current marker", HELP_REPLAY, SH, "B",
     "Removes the marker the replay is on.", .also = "remove erase clear bookmark"},
    {"L",            "Marker labels", HELP_REPLAY, 0, "L",
     "Shows or hides the labels on markers.", .also = "names text tags hide show bookmark"},
    {"[ / ]",        "Prev / next marker", HELP_REPLAY, 0, "[]",
     "Jumps the replay to the previous or next\nmarker of the selected vehicle.", .also = "jump bookmark previous back skip go to"},
    {"Sh+[ / ]",     "Track from marker", HELP_REPLAY, SH, "[]",
     "Jumps to the marker and frames the vehicle\nfrom there.", .also = "jump follow camera bookmark go to"},
    {"Ctrl+[ / ]",   "Prev / next marker, all drones", HELP_REPLAY | HELP_MULTI, CT, "[]",
     "Jumps to the previous or next marker of any\nvehicle and selects that vehicle.", .also = "jump bookmark any every fleet vehicle"},
};

static const shortcut_entry_t *const cols[3] = { col1, col2, col3 };
static const int counts[3] = {
    sizeof(col1) / sizeof(col1[0]), sizeof(col2) / sizeof(col2[0]), sizeof(col3) / sizeof(col3[0]),
};

#define HELP_OPTIONS_MAX 8

static bool help_row_matches(const shortcut_entry_t *e, const char *text) {
    return e->key && help_words_match(e->key, e->action, e->also, text);
}

// the rows a search lists under its line, matches on the key or action ahead of matches on other
// words. Returns how many, out[] gets their rows
static int help_options(const char *text, const shortcut_entry_t *out[HELP_OPTIONS_MAX]) {
    int n = 0;
    if (!text[0]) return 0;
    for (int pass = 0; pass < 2; pass++)
        for (int c = 0; c < 3; c++)
            for (int i = 0; i < counts[c] && n < HELP_OPTIONS_MAX; i++) {
                const shortcut_entry_t *e = &cols[c][i];
                bool direct = e->key && (help_text_match(e->key, text) || help_text_match(e->action, text));
                if (help_row_matches(e, text) && direct == (pass == 0)) out[n++] = e;
            }
    return n;
}

// Draws or measures text where *word* is bold and \n starts a line. Bold is the same font drawn
// twice a fraction of a pixel apart. Returns the size.
static Vector2 help_rich_text(Font font, const char *text, Vector2 pos, float fs, Color color, bool draw) {
    float x = 0, y = 0, w = 0, step = fs * 1.3f, fat = fs / 22.0f;
    bool bold = false;
    char seg[96];
    while (*text) {
        int n = 0;
        while (text[n] && text[n] != '*' && text[n] != '\n' && n < (int)sizeof(seg) - 1) n++;
        if (n) {
            TextCopy(seg, TextSubtext(text, 0, n));
            if (draw) {
                DrawTextEx(font, seg, (Vector2){pos.x + x, pos.y + y}, fs, 0.5f, color);
                if (bold) DrawTextEx(font, seg, (Vector2){pos.x + x + fat, pos.y + y}, fs, 0.5f, color);
            }
            x += MeasureTextEx(font, seg, fs, 0.5f).x + 0.5f + (bold ? fat : 0);
            if (x > w) w = x;
        }
        text += n;
        if (*text == '*') { bold = !bold; text++; }
        else if (*text == '\n') { x = 0; y += step; text++; }
    }
    return (Vector2){ w, y + fs };
}

// true while one of the row's keys is held
static bool help_keys_down(const char *keys) {
    for (; keys && *keys; keys++) {
        int k = *keys == '<' ? KEY_LEFT : *keys == '>' ? KEY_RIGHT : *keys == '\t' ? KEY_TAB : *keys;
        if (IsKeyDown(k)) return true;
    }
    return false;
}

// why a section is dim, from the first need it is missing
static const char *help_missing(unsigned missing) {
    if (missing & HELP_REPLAY)     return "replay only";
    if (missing & HELP_LIVE)       return "live only";
    if (missing & HELP_MULTI_FILE) return "needs 2+ logs";
    if (missing & HELP_MULTI)      return "needs 2+ vehicles";
    return "";
}

bool hud_help_update(help_search_t *hs, bool *open) {
    bool shift = IsKeyDown(KEY_LEFT_SHIFT) || IsKeyDown(KEY_RIGHT_SHIFT);
    if (!hs->typing && IsKeyPressed(KEY_SLASH) && shift) {
        *open = !*open;
        *hs = (help_search_t){0};
        return true;
    }
    if (!*open) return false;
    if (!hs->typing) {
        // Esc clears a kept search first, then closes help
        if (IsKeyPressed(KEY_ESCAPE)) {
            if (hs->len) *hs = (help_search_t){0};
            else *open = false;
        } else if (IsKeyPressed(KEY_SLASH)) {
            *hs = (help_search_t){ .typing = true };
        }
        return true;
    }
    int ch;
    bool ch_typed = false;
    while ((ch = GetCharPressed()) != 0) {
        // the / that started the search can arrive a frame late
        if (ch == '/' && hs->len == 0) continue;
        if (hs->len < (int)sizeof(hs->text) - 1 && ch >= 32 && ch < 127) { hs->text[hs->len++] = (char)ch; ch_typed = true; }
    }
    int len_before = hs->len;
    if (IsKeyPressed(KEY_BACKSPACE) && hs->len > 0) hs->len--;
    hs->text[hs->len] = '\0';
    const shortcut_entry_t *opts[HELP_OPTIONS_MAX];
    int n = help_options(hs->text, opts);
    if (hs->len != len_before || ch_typed) hs->sel = 0;
    if (IsKeyPressed(KEY_DOWN) && hs->sel < n - 1) hs->sel++;
    if (IsKeyPressed(KEY_UP) && hs->sel > 0) hs->sel--;
    // Enter keeps the matches lit and opens the chosen row's description, Esc clears the search
    if (IsKeyPressed(KEY_ENTER)) {
        hs->typing = false;
        hs->picked = n ? opts[hs->sel] : NULL;
    }
    if (IsKeyPressed(KEY_ESCAPE)) *hs = (help_search_t){0};
    return true;
}

void hud_draw_help(Font font_value, Font font_label,
                   int screen_w, int screen_h, const theme_t *theme, unsigned state,
                   const help_search_t *search) {
    Color accent = theme->hud_accent;
    Color border = theme->hud_border;
    Color value_color = theme->hud_value;
    Color dim_color = theme->hud_dim;
    Color off_color = Fade(dim_color, 0.5f);
    unsigned held = (IsKeyDown(KEY_LEFT_SHIFT) || IsKeyDown(KEY_RIGHT_SHIFT) ? HELP_SHIFT : 0)
                  | (IsKeyDown(KEY_LEFT_CONTROL) || IsKeyDown(KEY_RIGHT_CONTROL) ? HELP_CTRL : 0)
                  | (IsKeyDown(KEY_LEFT_ALT) || IsKeyDown(KEY_RIGHT_ALT) ? HELP_ALT : 0);

    float s = powf(screen_h / 720.0f, 0.7f);
    if (s < 1.0f) s = 1.0f;

    DrawRectangle(0, 0, screen_w, screen_h, theme->prompt_scrim);

    // the tallest column sets the panel height, a gap sits between its sections
    int max_rows = 0;
    int max_headers = 0;
    for (int c = 0; c < 3; c++) {
        int gaps = -1;
        for (int i = 0; i < counts[c]; i++) if (!cols[c][i].key) gaps++;
        if (counts[c] * 20 + gaps * 24 > max_rows * 20 + max_headers * 24) { max_rows = counts[c]; max_headers = gaps; }
    }

    // Scale font to fit screen height
    float base_fs = 14 * s;
    float base_line_h = 20 * s;
    float base_group_pad = 24 * s;
    float title_h = 46 * s;
    float margin = 20 * s;
    float needed_h = title_h + max_rows * base_line_h + max_headers * base_group_pad + margin;
    float scale_down = 1.0f;
    if (needed_h > screen_h * 0.95f) {
        scale_down = (screen_h * 0.95f) / needed_h;
        if (scale_down < 0.6f) scale_down = 0.6f;
    }

    float help_fs_title = 20 * s * scale_down;
    float help_fs = base_fs * scale_down;
    float help_fs_group = 12 * s * scale_down;
    float line_h = base_line_h * scale_down;
    float group_top_pad = base_group_pad * scale_down;
    float col_gap = 16 * s * scale_down;

    // Measure max key width across all columns
    float max_key_w = 0;
    for (int c = 0; c < 3; c++) {
        for (int i = 0; i < counts[c]; i++) {
            if (!cols[c][i].key) continue;
            Vector2 kw = MeasureTextEx(font_value, cols[c][i].key, help_fs, 0.5f);
            if (kw.x > max_key_w) max_key_w = kw.x;
        }
    }

    // Measure max action text width across all columns
    float max_action_w = 0;
    for (int c = 0; c < 3; c++) {
        for (int i = 0; i < counts[c]; i++) {
            if (!cols[c][i].key) continue;
            Vector2 aw = MeasureTextEx(font_label, cols[c][i].action, help_fs, 0.5f);
            if (aw.x > max_action_w) max_action_w = aw.x;
        }
    }

    float col_w = max_key_w + col_gap + max_action_w;
    float mid_gap = 24 * s * scale_down;
    float panel_w = col_w * 3 + mid_gap * 2 + margin * 2;
    // Clamp panel width to screen
    if (panel_w > screen_w * 0.98f) panel_w = screen_w * 0.98f;
    float panel_h = title_h * scale_down + max_rows * line_h + max_headers * group_top_pad + margin;
    float panel_x = (screen_w - panel_w) / 2.0f;
    float panel_y = (screen_h - panel_h) / 2.0f;
    if (panel_y < 4) panel_y = 4;

    // Panel background
    DrawRectangleRounded(
        (Rectangle){panel_x, panel_y, panel_w, panel_h},
        0.02f, 8, theme->prompt_box_bg);
    // Negative thickness keeps the border outside the rect (raylib 6 draws it inside).
    DrawRectangleRoundedLinesEx(
        (Rectangle){panel_x, panel_y, panel_w, panel_h},
        0.02f, 8, -1.0f, border);

    // Title
    const char *title = "Keyboard Shortcuts";
    Vector2 tw = MeasureTextEx(font_label, title, help_fs_title, 0.5f);
    DrawTextEx(font_label, title,
               (Vector2){panel_x + (panel_w - tw.x) / 2, panel_y + 10 * s * scale_down},
               help_fs_title, 0.5f, accent);

    if (search->typing || search->len)
        DrawTextEx(font_label, search->typing ? TextFormat("/ %s_", search->text) : TextFormat("/ %s", search->text),
                   (Vector2){panel_x + margin, panel_y + 14 * s * scale_down}, help_fs_group, 0.5f, accent);

    // Draw 3 columns
    float ey_start = panel_y + title_h * scale_down;
    // Recompute col_w to distribute evenly within actual panel
    float usable_w = panel_w - margin * 2 - mid_gap * 2;
    float actual_col_w = usable_w / 3.0f;

    int section = 0;
    const shortcut_entry_t *shown[4];
    Vector2 shown_at[4];
    int shown_n = 0;
    float box_pad = 8 * s * scale_down;
    for (int c = 0; c < 3; c++) {
        float key_x = panel_x + margin + c * (actual_col_w + mid_gap);
        float action_x = key_x + max_key_w + col_gap;
        float ey = ey_start;
        for (int i = 0; i < counts[c]; i++) {
            const shortcut_entry_t *e = &cols[c][i];
            if (!e->key) {
                if (i > 0) ey += group_top_pad;
                unsigned missing = e->needs & ~state;
                DrawTextEx(font_label, missing ? TextFormat("%s  (%s)", e->action, help_missing(missing)) : e->action,
                           (Vector2){key_x - box_pad, ey - box_pad * 0.5f}, help_fs_group, 0.5f, dim_color);
                // a hairline in the section's own color from the vehicle palette sits over its rows
                DrawRectangleRec((Rectangle){key_x - box_pad, ey + line_h - box_pad, actual_col_w + 2 * box_pad,
                                             1.0f / GetWindowScaleDPI().x},
                                 theme->drone_palette[section++ % THEME_DRONE_PALETTE_SIZE]);
            } else {
                bool works = help_row_lit(e->needs, 0, state, 0);
                bool match = help_row_lit(0, e->mods, state, held)
                    && help_row_matches(e, search->text);
                // under a filter, a match whose key does nothing right now keeps its key lit
                bool filtered = held || search->len;
                Color kc = !match ? off_color : works || filtered ? accent : off_color;
                Color ac = !match ? off_color : works ? value_color : filtered ? dim_color : off_color;
                DrawTextEx(font_value, e->key, (Vector2){key_x, ey}, help_fs, 0.5f, kc);
                if (!search->typing && shown_n < 4
                    && (e == search->picked || (e->detail && e->mods == held && help_keys_down(e->keys)))) {
                    shown[shown_n] = e;
                    shown_at[shown_n++] = (Vector2){key_x, ey};
                }
                DrawTextEx(font_label, e->action, (Vector2){action_x, ey}, help_fs, 0.5f, ac);
            }
            ey += line_h;
        }
    }

    // the description of a held key opens under its row, or over it at the foot of the panel
    for (int i = 0; i < shown_n; i++) {
        const char *text = shown[i]->detail ? shown[i]->detail : shown[i]->action;
        Vector2 ts = help_rich_text(font_label, text, (Vector2){0}, help_fs, value_color, false);
        Rectangle box = { shown_at[i].x - box_pad, shown_at[i].y + line_h, actual_col_w + 2 * box_pad, ts.y + 2 * box_pad };
        if (box.y + box.height > panel_y + panel_h) box.y = shown_at[i].y - box.height - box_pad * 0.5f;
        DrawRectangleRec(box, ColorAlpha(theme->prompt_box_bg, 1.0f));
        DrawRectangleLinesEx(box, 1.0f, accent);
        help_rich_text(font_label, text, (Vector2){box.x + box_pad, box.y + box_pad}, help_fs, value_color, true);
    }

    // while typing, the matches list under the search line and the arrows move through them
    const shortcut_entry_t *opts[HELP_OPTIONS_MAX];
    int n = search->typing ? help_options(search->text, opts) : 0;
    if (n) {
        float ox = panel_x + margin - box_pad;
        float oy = panel_y + 14 * s * scale_down + help_fs_group + box_pad;
        Rectangle box = { ox, oy, actual_col_w + 2 * box_pad, n * line_h + box_pad };
        DrawRectangleRec(box, ColorAlpha(theme->prompt_box_bg, 1.0f));
        for (int i = 0; i < n; i++) {
            float y = oy + box_pad * 0.5f + i * line_h;
            if (i == search->sel)
                DrawRectangleRec((Rectangle){ox, y - box_pad * 0.25f, box.width, line_h}, Fade(accent, 0.2f));
            bool works = help_row_lit(opts[i]->needs, 0, state, 0);
            DrawTextEx(font_value, opts[i]->key, (Vector2){ox + box_pad, y}, help_fs, 0.5f, accent);
            DrawTextEx(font_label, opts[i]->action, (Vector2){ox + box_pad + max_key_w + col_gap, y}, help_fs, 0.5f,
                       works ? value_color : dim_color);
        }
        DrawRectangleLinesEx(box, 1.0f, accent);
    }
}
