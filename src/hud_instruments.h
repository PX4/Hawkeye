#ifndef HUD_INSTRUMENTS_H
#define HUD_INSTRUMENTS_H

#include "raylib.h"
#include "theme.h"

void hud_draw_compass(float cx, float cy, float radius,
                      float heading_deg, const theme_t *theme, Font font_value);

// acc_fwd and acc_lat place the hover symbol's acceleration cue, in m/s^2 along and across heading.
// fw_mix fades between the hover symbol at 0 and the flight path marker at 1.
// flash turns the lines toward the theme's highlight color, 1 at full
void hud_draw_attitude(float cx, float cy, float radius, float roll_deg, float pitch_deg,
                       float fwd, float lat, float vert, float acc_fwd, float acc_lat,
                       bool overlay, float fw_mix, float flash, const theme_t *theme, Font font);

// horizontal compass tape with a boxed heading readout, top edge at y
void hud_draw_heading_tape(float cx, float y, float half_w, float heading_deg, float fs,
                           const theme_t *theme, Font font);

#endif
