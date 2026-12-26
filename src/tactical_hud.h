#ifndef TACTICAL_HUD_H
#define TACTICAL_HUD_H

#include "hud.h"
#include "ortho_panel.h"

void tactical_hud_draw(const hud_t *h, const vehicle_t *vehicles,
                       const data_source_t *sources, int vehicle_count,
                       int selected, int screen_w, int screen_h,
                       const theme_t *theme, bool ghost_mode,
                       bool has_tier3, bool has_awaiting_gps,
                       const ortho_panel_t *ortho,
                       int trail_mode, int corr_mode,
                       const hud_marker_data_t *markers_all,
                       const hud_marker_data_t *sys_markers_all,
                       int marker_vehicle_count);

// the ground speed and altitude tags point at each other across this share of the screen width
#define TACTICAL_TAG_GAP 0.5f
// the camera aims this share of its distance above the vehicle
#define TACTICAL_AIM_UP  0.10f
// the notification and toast lines at the top end this far down the screen, as a share of its height
#define TACTICAL_NOTE_BOTTOM (80.0f / 1080.0f)

// Share of the gap a vehicle fills when tactical comes up, between half and all of it.
// Wings reach the tag points. The scroll wheel is free from there.
#define TACTICAL_FIT_WING  1.0f
#define TACTICAL_FIT_OTHER 0.61803f  // the golden ratio
static inline float tactical_entry_fit(const vehicle_t *v) {
    model_group_t g = vehicle_models[v->model_idx].group;
    return (g == GROUP_FIXED_WING || g == GROUP_VTOL || g == GROUP_TAILSITTER)
         ? TACTICAL_FIT_WING : TACTICAL_FIT_OTHER;
}

// camera distance at which the selected vehicle's width fills frac of the gap between the tags
// and its top stays below the notification lines
static inline float tactical_fit_distance(const scene_t *s, const vehicle_t *v, float frac) {
    return vehicle_chase_fit_distance(v, scene_px_per_m(s), s->chase_pitch, TACTICAL_AIM_UP,
                                      TACTICAL_TAG_GAP * GetScreenWidth() * frac,
                                      (0.5f - TACTICAL_NOTE_BOTTOM) * GetScreenHeight());
}

// keeps the user's zoom when the selected vehicle or the window shape changes
typedef struct { int selected, w, h; } tactical_fit_state_t;

static inline void tactical_refit(scene_t *s, const vehicle_t *vehicles, int selected, tactical_fit_state_t *st) {
    int w = GetScreenWidth(), h = GetScreenHeight();
    if (selected != st->selected) {
        float was = tactical_fit_distance(s, &vehicles[st->selected], tactical_entry_fit(&vehicles[st->selected]));
        float now = tactical_fit_distance(s, &vehicles[selected], tactical_entry_fit(&vehicles[selected]));
        if (was > 0.0f && now > 0.0f) s->chase_distance *= now / was;
        s->chase_have_prev = false;
    }
    // aspect ratio scaling, exact for a flat model, close enough for the rest
    if (st->w > 0 && st->h > 0 && (w != st->w || h != st->h))
        s->chase_distance *= ((float)h / w) / ((float)st->h / st->w);
    *st = (tactical_fit_state_t){ selected, w, h };
}

#endif
