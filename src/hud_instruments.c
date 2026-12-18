#include "hud_instruments.h"
#include "raylib.h"
#include "raymath.h"
#include "theme.h"
#include <math.h>
#include <stdio.h>

// point at r from the center, deg clockwise from up
static Vector2 polar(float cx, float cy, float r, float deg) {
    return (Vector2){ cx + r * sinf(deg * DEG2RAD), cy - r * cosf(deg * DEG2RAD) };
}

// raylib culls clockwise triangles
static void tri(Vector2 a, Vector2 b, Vector2 c, Color col) {
    if ((b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x) > 0) { Vector2 t = b; b = c; c = t; }
    DrawTriangle(a, b, c, col);
}

void hud_draw_compass(float cx, float cy, float radius, float heading_deg, const theme_t *theme, Font font) {
    Color dim = theme->hud_accent_dim, hi = theme->hud_value;
    float u = radius / 48.0f;

    DrawCircleV((Vector2){cx, cy}, radius, theme->hud_bg);
    DrawCircleLines((int)cx, (int)cy, radius, theme->hud_border);

    // rotating card, the heading is under the caret
    for (int d = 0; d < 360; d += 10) {
        bool major = d % 90 == 0;
        DrawLineEx(polar(cx, cy, radius * (d % 30 ? 0.87f : 0.80f), d - heading_deg),
                   polar(cx, cy, radius * 0.95f, d - heading_deg), major ? 2 : 1, major ? hi : dim);
    }
    for (int d = 0; d < 360; d += 30) {
        bool major = d % 90 == 0;
        char b[4];
        if (major) snprintf(b, sizeof(b), "%c", "NESW"[d / 90]); else snprintf(b, sizeof(b), "%02d", d / 10);
        float fs = major ? fmaxf(13 * u, 10) : fmaxf(9 * u, 8);
        Vector2 m = MeasureTextEx(font, b, fs, 0.5f), p = polar(cx, cy, radius * 0.60f, d - heading_deg);
        DrawTextEx(font, b, (Vector2){p.x - m.x / 2, p.y - m.y / 2}, fs, 0.5f,
                   d == 0 ? theme->hud_warn : major ? hi : theme->hud_value);
    }
    tri((Vector2){cx, cy - radius + 4 * u}, (Vector2){cx - 5 * u, cy - radius - 5 * u},
        (Vector2){cx + 5 * u, cy - radius - 5 * u}, theme->hud_warn);

    // vehicle mark, nose up
    Vector2 nose = {cx, cy - 8 * u}, l = {cx - 6 * u, cy + 7 * u}, r = {cx + 6 * u, cy + 7 * u}, tail = {cx, cy + 3 * u};
    DrawLineEx(nose, l, 1.5f, theme->hud_accent);
    DrawLineEx(nose, r, 1.5f, theme->hud_accent);
    DrawLineEx(l, tail, 1.5f, theme->hud_accent);
    DrawLineEx(r, tail, 1.5f, theme->hud_accent);
}

#define HOVER_FULL_MPS 5.0f   // horizontal speed that draws the drift line at full length
#define HOVER_FULL_ACC 5.0f   // m/s^2 that puts the acceleration cue half the zone from the tip
#define MARKER_TAU_S 0.2f     // time constant of the flight path marker's damping
#define SMEAR_MIN_DEG 2.5f    // ladder travel in one frame, in degrees of pitch, where the smear starts
#define SMEAR_JUMP_DEG 60.0f  // travel in one frame treated as a seek, drawn without a smear
#define SMEAR_MAX 5           // most copies behind the ladder
#define SMEAR_ALPHA 0.3f      // opacity of the copy nearest the ladder

// attitude instrument proportions in pixels. The overlay is the dial with head-up display proportions
typedef struct {
    float u, zone, clip;                    // unit, fade radius, scissor half size
    float deg;                              // one degree of pitch
    float font, rung_in, rung_out;
    float horizon, horizon_w;               // half length, 0 fits it to the zone circle, and width
    bool fade_along;                        // fade along the ladder only, not in a circle
    float wing_in, wing_out, wing_w, dot;
    float marker, marker_arm, cue;
    float tick, tick_w;                     // bank tick length scale and width, 0 keeps the dial's two widths
    float ptr_tip, ptr_len, ptr_half;
    bool ptr_outline;
} attitude_look_t;

static attitude_look_t attitude_look(float radius, bool overlay) {
    float u = radius / 48.0f, zone = 40 * u;
    if (overlay) return (attitude_look_t){
        .u = u, .zone = zone, .clip = 1.5f * zone, .deg = 3 * u,
        .font = 3 * u, .rung_in = 10 * u, .rung_out = 34 * u,
        .horizon = 46 * u, .horizon_w = 1.5f, .fade_along = true,
        .wing_in = 3 * u, .wing_out = 8 * u, .wing_w = 1.5f, .dot = 2,
        .marker = 2 * u, .marker_arm = 2 * u, .cue = 2 * u,
        .tick = 0.4f, .tick_w = 1, .ptr_tip = 44 * u, .ptr_len = 2.5f * u, .ptr_half = 2.5f, .ptr_outline = true };
    return (attitude_look_t){
        .u = u, .zone = zone, .clip = zone, .deg = 1.5f * u,
        .font = fmaxf(9 * u, 8), .rung_in = 7 * u, .rung_out = 18 * u,
        .horizon = 0, .horizon_w = 2, .fade_along = false,
        .wing_in = 6 * u, .wing_out = 18 * u, .wing_w = fmaxf(3 * u, 2), .dot = fmaxf(2.5f * u, 2),
        .marker = fmaxf(4 * u, 3.5f), .marker_arm = 6 * u, .cue = fmaxf(3 * u, 3),
        .tick = 1, .tick_w = 0, .ptr_tip = 41 * u, .ptr_len = 7 * u, .ptr_half = 7, .ptr_outline = false };
}

// 1 inside the zone, falling to 0 at its edge
static float attitude_edge(const attitude_look_t *a, float lx, float ly) {
    float r = a->fade_along ? fabsf(ly) : sqrtf(lx * lx + ly * ly);
    return fminf(fmaxf((a->zone - r) / (0.3f * a->zone), 0), 1);
}

// pitch ladder, turns with the horizon and fades toward the edge of its zone
static void attitude_ladder(const attitude_look_t *a, float cx, float cy, float roll_deg, float pitch_deg,
                            float alpha, bool labels, Color accent, Color hi, Font font) {
    float u = a->u, th = -roll_deg * DEG2RAD, cs = cosf(th), sn = sinf(th), pk = pitch_deg * a->deg;
#define LP(lx, ly) ((Vector2){ cx + (lx) * cs - (ly) * sn, cy + (lx) * sn + (ly) * cs })
    if (fabsf(pk) < a->zone) {
        float hc = a->horizon > 0 ? a->horizon : sqrtf(a->zone * a->zone - pk * pk);
        DrawLineEx(LP(-hc, pk), LP(hc, pk), a->horizon_w, Fade(accent, alpha * (a->fade_along ? attitude_edge(a, 0, pk) : 1)));
    }
    for (int m = -90; m <= 90; m += 10) {
        if (!m) continue;
        float ly = pk - m * a->deg, x0 = a->rung_in, x1 = a->rung_out, cap = (m > 0 ? 3 : -3) * u;
        float edge = attitude_edge(a, x1, ly);
        if (edge <= 0) continue;
        Color bar = Fade(accent, edge * alpha);
        for (int side = -1; side <= 1; side += 2) {
            DrawLineEx(LP(side * x1, ly + cap), LP(side * x1, ly), 1.5f, bar);
            // solid above the horizon, dashed below
            if (m > 0) DrawLineEx(LP(side * x0, ly), LP(side * x1, ly), 1.5f, bar);
            else for (float x = x0; x < x1; x += 5 * u)
                DrawLineEx(LP(side * x, ly), LP(side * fminf(x + 3 * u, x1), ly), 1.5f, bar);
        }
        if (!labels) continue;
        char b[4];
        snprintf(b, sizeof(b), "%d", m < 0 ? -m : m);
        Vector2 ms = MeasureTextEx(font, b, a->font, 0.5f);
        Color txt = Fade(hi, attitude_edge(a, x1 + 7 * u, ly));
        DrawTextPro(font, b, LP(x1 + 2 * u, ly), (Vector2){0, ms.y / 2}, th * RAD2DEG, a->font, 0.5f, txt);
        DrawTextPro(font, b, LP(-x1 - 2 * u, ly), (Vector2){ms.x, ms.y / 2}, th * RAD2DEG, a->font, 0.5f, txt);
    }
#undef LP
}

// hover symbol, the drift over the ground seen from above with forward at the top
static void attitude_hover(const attitude_look_t *a, float cx, float cy, float fwd, float lat,
                           float ay, float ax, Color col) {
    float lim = 32 * a->u, hs = sqrtf(fwd * fwd + lat * lat);
    float sc = lim / HOVER_FULL_MPS * (hs > HOVER_FULL_MPS ? HOVER_FULL_MPS / hs : 1);
    Vector2 o = { cx, cy }, tip = { cx + lat * sc, cy - fwd * sc };
    // dashed past full scale
    if (hs > HOVER_FULL_MPS)
        for (float t = 0; t < 1; t += 0.2f)
            DrawLineEx(Vector2Lerp(o, tip, t), Vector2Lerp(o, tip, t + 0.12f), 1.5f, col);
    else DrawLineEx(o, tip, 1.5f, col);

    // acceleration cue, a circle that rests on the tip of the line at a steady drift
    float am = sqrtf(ax * ax + ay * ay);
    float as = 0.5f * lim / HOVER_FULL_ACC * (am > HOVER_FULL_ACC ? HOVER_FULL_ACC / am : 1);
    DrawRing((Vector2){ tip.x + ax * as, tip.y - ay * as }, a->cue - 0.75f, a->cue + 0.75f, 0, 360, 24, col);
}

// flight path marker, the direction of travel seen from the nose
static void attitude_marker(const attitude_look_t *a, float cx, float cy, float roll_deg, float pitch_deg,
                            float fwd, float lat, float vert, Color col) {
    if (sqrtf(fwd * fwd + lat * lat + vert * vert) < 1.0f) return;
    float pr = pitch_deg * DEG2RAD, rr = roll_deg * DEG2RAD, down = -vert;
    float bx = fwd * cosf(pr) - down * sinf(pr), z1 = fwd * sinf(pr) + down * cosf(pr);
    float by = lat * cosf(rr) + z1 * sinf(rr), bz = -lat * sinf(rr) + z1 * cosf(rr);
    float az = atan2f(by, bx) * RAD2DEG, el = atan2f(-bz, sqrtf(bx * bx + by * by)) * RAD2DEG;
    // damped, and snapped when the marker was not drawn in the last quarter second
    static float s_az, s_el;
    static double s_time;
    double now = GetTime();
    float k = now - s_time > 0.25 ? 1.0f : fminf(GetFrameTime() / MARKER_TAU_S, 1.0f);
    s_az += (az - s_az) * k; s_el += (el - s_el) * k; s_time = now;
    float fx = s_az * a->deg, fy = -s_el * a->deg;
    float d = sqrtf(fx * fx + fy * fy), lim = 32 * a->u;
    bool out = d > lim;
    if (out) { fx *= lim / d; fy *= lim / d; }
    Vector2 c = { cx + fx, cy + fy };
    float r = a->marker, arm = a->marker_arm;
    // broken outline when parked at the edge of the zone
    for (int s = 0; s < 6; s++) DrawRing(c, r - 0.75f, r + 0.75f, s * 60, s * 60 + (out ? 35 : 60), 6, col);
    DrawLineEx((Vector2){c.x - r - arm, c.y}, (Vector2){c.x - r, c.y}, 1.5f, col);
    DrawLineEx((Vector2){c.x + r, c.y}, (Vector2){c.x + r + arm, c.y}, 1.5f, col);
    DrawLineEx((Vector2){c.x, c.y - r}, (Vector2){c.x, c.y - r - arm * 0.67f}, 1.5f, col);
}

// bank scale on the lower rim, with the roll pointer
static void attitude_bank(const attitude_look_t *a, float cx, float cy, float roll_deg, Color accent, Color hi) {
    static const int marks[] = {-60, -45, -30, -20, -10, 0, 10, 20, 30, 45, 60};
    float u = a->u;
    for (int i = 0; i < 11; i++) {
        float len = (marks[i] % 30 ? 3 : 5) * a->tick * u;
        DrawLineEx(polar(cx, cy, 47 * u - len, 180 + marks[i]), polar(cx, cy, 47 * u, 180 + marks[i]),
                   a->tick_w > 0 ? a->tick_w : marks[i] ? 1.5f : 2, hi);
    }
    float base = a->ptr_tip - a->ptr_len;
    Vector2 p0 = polar(cx, cy, a->ptr_tip, 180 - roll_deg), p1 = polar(cx, cy, base, 180 - a->ptr_half - roll_deg),
            p2 = polar(cx, cy, base, 180 + a->ptr_half - roll_deg);
    if (a->ptr_outline) {
        DrawLineEx(p0, p1, 1.5f, accent); DrawLineEx(p1, p2, 1.5f, accent); DrawLineEx(p2, p0, 1.5f, accent);
    } else tri(p0, p1, p2, accent);
}

void hud_draw_attitude(float cx, float cy, float radius, float roll_deg, float pitch_deg,
                       float fwd, float lat, float vert, float acc_fwd, float acc_lat,
                       bool overlay, float fw_mix, float flash, const theme_t *theme, Font font) {
    attitude_look_t a = attitude_look(radius, overlay);
    Color accent = ColorLerp(theme->hud_accent, theme->hud_highlight, flash), hi = theme->hud_value;

    // a fast overlay ladder draws faint copies between the last frame's pose and this one
    static float last_roll, last_pitch;
    float d_roll = remainderf(roll_deg - last_roll, 360.0f), d_pitch = pitch_deg - last_pitch;
    float moved = fabsf(d_pitch) + fabsf(d_roll) * DEG2RAD * a.rung_out / a.deg;
    int smear = overlay && moved > SMEAR_MIN_DEG && moved < SMEAR_JUMP_DEG ? (int)fminf(moved / SMEAR_MIN_DEG, SMEAR_MAX) : 0;
    if (overlay) { last_roll = roll_deg; last_pitch = pitch_deg; }

    BeginScissorMode((int)(cx - a.clip), (int)(cy - a.clip), (int)(2 * a.clip), (int)(2 * a.clip));
    for (int g = smear; g >= 0; g--) {
        float back = (float)g / (smear + 1);
        attitude_ladder(&a, cx, cy, roll_deg - d_roll * back, pitch_deg - d_pitch * back,
                        g ? SMEAR_ALPHA * (1 - back) : 1, g == 0, accent, hi, font);
    }
    EndScissorMode();

    // fixed nose reference
    DrawLineEx((Vector2){cx - a.wing_out, cy}, (Vector2){cx - a.wing_in, cy}, a.wing_w, theme->adi_wing);
    DrawLineEx((Vector2){cx + a.wing_in, cy}, (Vector2){cx + a.wing_out, cy}, a.wing_w, theme->adi_wing);
    DrawCircleV((Vector2){cx, cy}, a.dot, theme->adi_wing);

    // the hover symbol and the flight path marker fade into each other with the flight mode
    if (fw_mix < 1.0f) attitude_hover(&a, cx, cy, fwd, lat, acc_fwd, acc_lat, Fade(hi, 1.0f - fw_mix));
    if (fw_mix > 0.0f) attitude_marker(&a, cx, cy, roll_deg, pitch_deg, fwd, lat, vert, Fade(hi, fw_mix));
    attitude_bank(&a, cx, cy, roll_deg, accent, hi);
}

void hud_draw_heading_tape(float cx, float y, float half_w, float heading_deg, float fs,
                           const theme_t *theme, Font font) {
    Color accent = theme->hud_accent, hi = theme->hud_value;
    float ppd = half_w / 45.0f, lfs = fs * 0.75f, box_h = fs * 1.3f, tick = fs * 0.4f;
    float ly = y + box_h + fs * 0.2f, ty = ly + lfs + fs * 0.15f;

    // 90 degrees of tape, fading toward both ends
    for (int d = (int)floorf((heading_deg - 45) / 5) * 5; d <= heading_deg + 45; d += 5) {
        float x = cx + (d - heading_deg) * ppd, a = fminf((half_w - fabsf(x - cx)) / (0.25f * half_w), 1);
        if (a <= 0) continue;
        int n = (d % 360 + 360) % 360;
        bool major = n % 10 == 0;
        DrawLineEx((Vector2){x, ty + (major ? 0 : tick / 2)}, (Vector2){x, ty + tick}, major ? 2 : 1.5f, Fade(accent, a));
        if (!major) continue;
        char b[4];
        if (n % 90 == 0) snprintf(b, sizeof(b), "%c", "NESW"[n / 90]); else snprintf(b, sizeof(b), "%02d", n / 10);
        Vector2 m = MeasureTextEx(font, b, lfs, 0.5f);
        DrawTextEx(font, b, (Vector2){x - m.x / 2, ly}, lfs, 0.5f, Fade(n == 0 ? theme->hud_warn : hi, a));
    }
    float cy = ty + tick + fs * 0.1f;
    tri((Vector2){cx, cy}, (Vector2){cx - tick * 0.6f, cy + tick}, (Vector2){cx + tick * 0.6f, cy + tick}, theme->hud_warn);

    // boxed heading readout over the center of the tape
    char b[8];
    snprintf(b, sizeof(b), "%03d", ((int)heading_deg % 360 + 360) % 360);
    Vector2 m = MeasureTextEx(font, b, fs, 0.5f);
    float bw = m.x + fs * 0.7f;
    DrawRectangleLinesEx((Rectangle){cx - bw / 2, y, bw, box_h}, 1.5f, accent);
    DrawTextEx(font, b, (Vector2){cx - m.x / 2, y + (box_h - m.y) / 2}, fs, 0.5f, hi);
}
