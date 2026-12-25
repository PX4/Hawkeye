/*
 * ui_logic.h -- Pure math/logic helpers extracted for unit testing.
 *
 * These functions have zero Raylib dependency and can be compiled standalone
 * with only <math.h>, <stdbool.h>, <string.h>.
 */
#ifndef UI_LOGIC_H
#define UI_LOGIC_H

#include <math.h>
#include <stdbool.h>
#include <string.h>

#ifndef HUD_MAX_PINNED
#define HUD_MAX_PINNED 15
#endif

/* ── Vehicle selection / pin logic ────────────────────────────────────────── */

/*
 * Apply a vehicle select or pin action on the HUD.
 *
 *   pinned[]      – array of HUD_MAX_PINNED ints, -1 = empty slot
 *   pinned_count  – pointer to current count of pinned vehicles
 *   idx           – vehicle index to select or pin
 *   pin           – false = select (clears pins), true = toggle pin
 *   selected      – pointer to the currently selected vehicle index
 *   vehicle_count – total number of vehicles (limits max pins)
 */
static inline void apply_vehicle_selection(int pinned[HUD_MAX_PINNED],
                                           int *pinned_count,
                                           int idx, bool pin,
                                           int *selected, int vehicle_count)
{
    if (pin) {
        if (idx != *selected) {
            int found = -1;
            for (int p = 0; p < *pinned_count; p++)
                if (pinned[p] == idx) { found = p; break; }
            if (found >= 0) {
                for (int p = found; p < *pinned_count - 1; p++)
                    pinned[p] = pinned[p + 1];
                (*pinned_count)--;
                pinned[*pinned_count] = -1;
            } else if (*pinned_count < HUD_MAX_PINNED &&
                       *pinned_count < vehicle_count - 1) {
                pinned[(*pinned_count)++] = idx;
            }
        }
    } else {
        *selected = idx;
        *pinned_count = 0;
        memset(pinned, -1, sizeof(int) * HUD_MAX_PINNED);
    }
}

/* ── Edge-indicator behind-camera direction math ─────────────────────────── */

typedef struct { float x, y, z; } ui_vec3_t;

/*
 * Compute the 2-D screen-space direction from camera to a drone when the
 * drone is behind (or beside) the camera and the regular screen-projection
 * is unreliable.
 *
 * Inputs:
 *   drone_pos – world position of the drone
 *   cam_pos   – world position of the camera
 *   cam_fwd   – unit forward vector of the camera
 *
 * Outputs:
 *   out_dx, out_dy – normalised screen-space direction (right / down)
 *
 * The caller is responsible for scaling/clamping the result.
 */
static inline void compute_screen_direction(ui_vec3_t drone_pos,
                                            ui_vec3_t cam_pos,
                                            ui_vec3_t cam_fwd,
                                            float *out_dx, float *out_dy)
{
    /* to_drone vector */
    float tx = drone_pos.x - cam_pos.x;
    float ty = drone_pos.y - cam_pos.y;
    float tz = drone_pos.z - cam_pos.z;

    /* cam_right = normalize(cam_fwd x world_up)  where world_up = {0,1,0}
     * cross = {fwd.y*0 - fwd.z*1, fwd.z*0 - fwd.x*0, fwd.x*1 - fwd.y*0}
     *       = {-fwd.z, 0, fwd.x} */
    float rx = -cam_fwd.z;
    float ry = 0.0f;
    float rz = cam_fwd.x;
    float rlen = sqrtf(rx * rx + ry * ry + rz * rz);
    if (rlen > 1e-6f) { rx /= rlen; ry /= rlen; rz /= rlen; }

    /* cam_up_approx = cam_right x cam_fwd */
    float ux = ry * cam_fwd.z - rz * cam_fwd.y;
    float uy = rz * cam_fwd.x - rx * cam_fwd.z;
    float uz = rx * cam_fwd.y - ry * cam_fwd.x;

    /* Project to_drone onto cam_right and cam_up_approx */
    float dx = tx * rx + ty * ry + tz * rz;           /* dot(to_drone, cam_right) */
    float dy = -(tx * ux + ty * uy + tz * uz);        /* -dot(to_drone, cam_up)   */

    float len = sqrtf(dx * dx + dy * dy);
    if (len > 0.01f) { dx /= len; dy /= len; }

    *out_dx = dx;
    *out_dy = dy;
}

/* O key. Console toggles the ortho panel.
 * Tactical steps through radar, radar with the ortho insets, and nothing. */
static inline void cycle_ortho_views(bool tactical, bool *visible, bool *radar_hidden)
{
    if (!tactical) { *visible = !*visible; return; }
    if (*radar_hidden) {
        *radar_hidden = false;
    } else if (*visible) {
        *visible = false;
        *radar_hidden = true;
    } else {
        *visible = true;
    }
}

/* Floors a view size at fit and keeps the size the user set in *base.
 * cur is the live value, *last is what the previous call returned. */
static inline float fit_floor(float cur, float *base, float *last, float fit)
{
    /* a zoom in against the floor leaves the user's size alone */
    if (cur != *last && !(cur < *last && *base < *last)) *base = cur;
    *last = *base > fit ? *base : fit;
    return *last;
}

/* Camera distance at which every member of a group is on screen, inside width_px by height_px.
 * Each member is a sphere of radius r at off from the point the camera orbits (x east, y up,
 * z south). yaw and pitch are the camera's orbit angles. aim_up is how far above the orbit
 * point the camera aims, as a share of the distance. */
static inline float group_fit_distance(const float (*off)[3], const float *r, int n,
                                       float yaw, float pitch, float px_per_m,
                                       float width_px, float height_px, float aim_up)
{
    if (width_px <= 0.0f || height_px <= 0.0f) return 0.0f;
    float sy = sinf(yaw), cy = cosf(yaw), sp = sinf(pitch), cp = cosf(pitch);
    float kw = 2.0f * px_per_m / width_px, kh = 2.0f * px_per_m / height_px;
    float depth = 0.0f;
    for (int i = 0; i < n; i++) {
        float x = off[i][0] * cy - off[i][2] * sy;   /* to the camera's right */
        float z = off[i][0] * sy + off[i][2] * cy;   /* toward the camera, level */
        float y = off[i][1];
        float side = (fabsf(x) + r[i]) * kw, tall = (fabsf(y * cp - z * sp) + r[i]) * kh;
        float need = y * sp + z * cp + r[i] + (side > tall ? side : tall);
        if (need > depth) depth = need;
    }
    return depth / (1.0f + aim_up * sp);
}

/* ── Launch groups ────────────────────────────────────────────────────────── */

/*
 * Read group sizes such as "4,4,8" into group_of[], one entry per vehicle in
 * list order. Groups count from 1, and the vehicles past the last size form
 * one more group.
 */
static inline void parse_groups(const char *s, int *group_of, int max)
{
    int v = 0, g = 1;
    for (; *s >= '0' && *s <= '9'; g++) {
        int n = 0;
        while (*s >= '0' && *s <= '9') { n = n < max ? n * 10 + (*s - '0') : max; s++; }
        for (; n > 0 && v < max; n--) group_of[v++] = g;
        if (*s == ',') s++;
    }
    while (v > 0 && v < max) group_of[v++] = g;
}

/* palette slot of vehicle i, its group's slot when groups are set */
static inline int group_palette_slot(const int *group_of, int i, int slots)
{
    return (group_of[i] ? group_of[i] - 1 : i) % slots;
}

/* ── Typing a drone number ────────────────────────────────────────────────── */

#define CHORD_PENDING (-1)  /* another digit could still follow */
#define CHORD_NONE    (-2)  /* no drone has this number, the digits are dropped */

/*
 * Add one typed digit to chord_val, the number so far, 0 for none. Returns the
 * vehicle index as soon as no further digit could name a drone, so with nine
 * vehicles one digit selects at once and with 256 the digits 2, 5, 6 reach
 * drone 256. Otherwise returns CHORD_PENDING or CHORD_NONE.
 */
static inline int chord_feed_digit(int *chord_val, int digit, int vehicle_count)
{
    if (*chord_val == 0 && digit < 1) return CHORD_NONE;
    *chord_val = *chord_val * 10 + digit;
    if (*chord_val > vehicle_count) { *chord_val = 0; return CHORD_NONE; }
    if (*chord_val * 10 > vehicle_count) {
        int idx = *chord_val - 1;
        *chord_val = 0;
        return idx;
    }
    return CHORD_PENDING;
}

/* ── Help overlay ─────────────────────────────────────────────────────────── */

// what a help row needs before its key does anything
enum {
    HELP_REPLAY     = 1 << 0,
    HELP_LIVE       = 1 << 1,
    HELP_MULTI      = 1 << 2,  // two or more vehicles
    HELP_MULTI_FILE = 1 << 3,  // a replay of two or more logs
    HELP_TACTICAL   = 1 << 4,
    HELP_FREE_CAM   = 1 << 5,
    HELP_ORTHO      = 1 << 6,  // a fullscreen ortho view
};
enum { HELP_SHIFT = 1, HELP_CTRL = 2, HELP_ALT = 4 };

static inline unsigned help_state(bool replay, int files, int vehicles,
                                  bool tactical, bool free_cam, bool ortho) {
    return (replay ? HELP_REPLAY : HELP_LIVE) | (vehicles > 1 ? HELP_MULTI : 0)
         | (replay && files > 1 ? HELP_MULTI_FILE : 0) | (tactical ? HELP_TACTICAL : 0)
         | (free_cam ? HELP_FREE_CAM : 0) | (ortho ? HELP_ORTHO : 0);
}

// true when needle is empty or appears in hay, ignoring case
static inline bool help_text_match(const char *hay, const char *needle) {
    size_t n = strlen(needle);
    for (; n && *hay; hay++) {
        size_t i = 0;
        while (i < n && hay[i] && (hay[i] | 32) == (needle[i] | 32)) i++;
        if (i == n) return true;
    }
    return n == 0;
}

// true when every word of text is found in the key, the action or the row's other words
static inline bool help_words_match(const char *key, const char *action, const char *also, const char *text) {
    char word[32];
    while (*text) {
        size_t n = 0;
        while (*text == ' ') text++;
        while (*text && *text != ' ') { if (n < sizeof(word) - 1) word[n++] = *text; text++; }
        word[n] = '\0';
        if (n && !help_text_match(key, word) && !help_text_match(action, word)
            && !(also && help_text_match(also, word))) return false;
    }
    return true;
}

// a row is lit when its key works right now and it uses every modifier being held
static inline bool help_row_lit(unsigned needs, unsigned mods, unsigned state, unsigned held) {
    return (needs & state) == needs && (mods & held) == held;
}

#endif /* UI_LOGIC_H */
