#include "hud_instruments.h"
#include "raylib.h"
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

void hud_draw_attitude(float cx, float cy, float radius, float roll_deg, float pitch_deg,
                       float fwd, float lat, float vert, const theme_t *theme, Font font) {
    Color accent = theme->hud_accent, hi = theme->hud_value;
    float u = radius / 48.0f, zr = 40 * u, k = 1.5f * u, fs = fmaxf(9 * u, 8);

    // pitch ladder, turns with the horizon and fades toward the edge of its zone
    float th = -roll_deg * DEG2RAD, cs = cosf(th), sn = sinf(th), pk = pitch_deg * k;
#define LP(lx, ly) ((Vector2){ cx + (lx) * cs - (ly) * sn, cy + (lx) * sn + (ly) * cs })
#define EDGE(lx, ly) fminf(fmaxf((zr - sqrtf((lx) * (lx) + (ly) * (ly))) / (0.3f * zr), 0), 1)
    BeginScissorMode((int)(cx - zr), (int)(cy - zr), (int)(2 * zr), (int)(2 * zr));
    if (fabsf(pk) < zr) {
        float hc = sqrtf(zr * zr - pk * pk);
        DrawLineEx(LP(-hc, pk), LP(hc, pk), 2, accent);
    }
    for (int m = -90; m <= 90; m += 10) {
        if (!m) continue;
        float ly = pk - m * k, x0 = 7 * u, x1 = 18 * u, cap = (m > 0 ? 3 : -3) * u;
        float a = EDGE(x1, ly);
        if (a <= 0) continue;
        Color bar = Fade(accent, a), txt = Fade(hi, EDGE(25 * u, ly));
        for (int side = -1; side <= 1; side += 2) {
            DrawLineEx(LP(side * x1, ly + cap), LP(side * x1, ly), 1.5f, bar);
            // solid above the horizon, dashed below
            if (m > 0) DrawLineEx(LP(side * x0, ly), LP(side * x1, ly), 1.5f, bar);
            else for (float x = x0; x < x1; x += 5 * u)
                DrawLineEx(LP(side * x, ly), LP(side * fminf(x + 3 * u, x1), ly), 1.5f, bar);
        }
        char b[4];
        snprintf(b, sizeof(b), "%d", m < 0 ? -m : m);
        Vector2 ms = MeasureTextEx(font, b, fs, 0.5f);
        DrawTextPro(font, b, LP(20 * u, ly), (Vector2){0, ms.y / 2}, th * RAD2DEG, fs, 0.5f, txt);
        DrawTextPro(font, b, LP(-20 * u, ly), (Vector2){ms.x, ms.y / 2}, th * RAD2DEG, fs, 0.5f, txt);
    }
    EndScissorMode();
#undef LP
#undef EDGE

    // fixed nose reference
    float wt = fmaxf(3 * u, 2);
    DrawLineEx((Vector2){cx - 18 * u, cy}, (Vector2){cx - 6 * u, cy}, wt, theme->adi_wing);
    DrawLineEx((Vector2){cx + 6 * u, cy}, (Vector2){cx + 18 * u, cy}, wt, theme->adi_wing);
    DrawCircleV((Vector2){cx, cy}, fmaxf(2.5f * u, 2), theme->adi_wing);

    // flight path marker, the direction of travel seen from the nose
    if (sqrtf(fwd * fwd + lat * lat + vert * vert) >= 1.0f) {
        float pr = pitch_deg * DEG2RAD, rr = roll_deg * DEG2RAD, down = -vert;
        float bx = fwd * cosf(pr) - down * sinf(pr), z1 = fwd * sinf(pr) + down * cosf(pr);
        float by = lat * cosf(rr) + z1 * sinf(rr), bz = -lat * sinf(rr) + z1 * cosf(rr);
        float fx = atan2f(by, bx) * RAD2DEG * k, fy = -atan2f(-bz, sqrtf(bx * bx + by * by)) * RAD2DEG * k;
        float d = sqrtf(fx * fx + fy * fy), lim = 32 * u;
        bool out = d > lim;
        if (out) { fx *= lim / d; fy *= lim / d; }
        Vector2 c = { cx + fx, cy + fy };
        float r = fmaxf(4 * u, 3.5f);
        // broken outline when parked at the edge of the zone
        for (int s = 0; s < 6; s++) DrawRing(c, r - 0.75f, r + 0.75f, s * 60, s * 60 + (out ? 35 : 60), 6, hi);
        DrawLineEx((Vector2){c.x - r - 6 * u, c.y}, (Vector2){c.x - r, c.y}, 1.5f, hi);
        DrawLineEx((Vector2){c.x + r, c.y}, (Vector2){c.x + r + 6 * u, c.y}, 1.5f, hi);
        DrawLineEx((Vector2){c.x, c.y - r}, (Vector2){c.x, c.y - r - 4 * u}, 1.5f, hi);
    }

    // bank scale on the lower rim
    static const int marks[] = {-60, -45, -30, -20, -10, 0, 10, 20, 30, 45, 60};
    for (int i = 0; i < 11; i++)
        DrawLineEx(polar(cx, cy, (marks[i] % 30 ? 44 : 42) * u, 180 + marks[i]), polar(cx, cy, 47 * u, 180 + marks[i]),
                   marks[i] ? 1.5f : 2, hi);
    tri(polar(cx, cy, 41 * u, 180 - roll_deg), polar(cx, cy, 34 * u, 173 - roll_deg), polar(cx, cy, 34 * u, 187 - roll_deg), accent);
}
