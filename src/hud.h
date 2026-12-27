#ifndef HUD_H
#define HUD_H

#include "vehicle.h"
#include "data_source.h"
#include "theme.h"
#include <stdbool.h>
#include "hud_annunciators.h"

#define HUD_MAX_PINNED 15
#define HUD_MARKER_LABEL_MAX 48

typedef enum {
    HUD_CONSOLE,
    HUD_TACTICAL,
    HUD_OFF,
    HUD_MODE_COUNT
} hud_mode_t;

typedef struct {
    const float *times;
    const char (*labels)[HUD_MARKER_LABEL_MAX];
    const float *roll;
    const float *fwd;
    const float *lat;
    const float *vert;
    const float *turn;
    const float *speed;
    float speed_max;
    int count;
    int current;
    bool selected;  // for sys markers: whether sys marker is selected
    Color color;    // drone palette color (for multi-drone timeline tinting)
} hud_marker_data_t;

typedef struct {
    hud_mode_t mode;
    float sim_time_s;
    int pinned[HUD_MAX_PINNED];   // indices of pinned vehicles (-1 = empty)
    int pinned_count;
    bool radar_hidden;            // tactical, O cycles radar / radar and insets / nothing
    bool show_help;
    bool is_replay;     // true when data source is ULog replay (affects layout)
    bool show_transport; // false hides the transport sub-bar (Android drives transport from a Compose overlay)
    bool show_yaw;      // Y key: swap HDG for YAW display
    bool show_attitude; // Shift+H: center attitude overlay and compass tape in the tactical HUD
    bool in_ortho;      // a fullscreen ortho view is up
    Font font_value;    // JetBrains Mono for telemetry numbers
    Font font_label;    // Inter for labels and status text

    // Extra multiplier on top of the screen-height-derived scale. 1.0 on
    // desktop/WASM; mobile bumps this so labels/values meet M3 readability
    // floors at typical phone hold distance.
    float scale_mul;

    // Toast notification (fades in/out above timeline)
    char toast_text[128];
    float toast_timer;  // seconds remaining (0 = hidden)
    float toast_total;  // total duration for fade calc
    Color toast_color;  // custom color (0,0,0,0 = use default)

    // STATUSTEXT ticker (severity-colored warning messages)
    #define HUD_TICKER_MAX 4
    struct {
        char text[128];
        uint8_t severity;
        float timer;
        float total;
        int drone_idx;
    } ticker[4];
    int ticker_count;
    int ticker_consumed[ANNUNC_MAX_VEHICLES];  // per-drone: last consumed ring head

    // STATUSTEXT notification toggle
    bool show_notifications;

    // Persistent startup error (e.g. missing assets); empty = none.
    // Unlike the toast it never times out or gets replaced.
    char error_title[128];
    char error_detail[384];

    // Annunciator animation state
    hud_annunciators_t annunciators;
} hud_t;

void hud_init(hud_t *h);
void hud_update(hud_t *h, uint64_t time_usec, bool connected, float dt);
void hud_draw(const hud_t *h, const vehicle_t *vehicles,
              const data_source_t *sources, int vehicle_count,
              int selected, int screen_w, int screen_h, const theme_t *theme,
              int trail_mode,
              const hud_marker_data_t *markers_all,
              const hud_marker_data_t *sys_markers_all,
              int marker_vehicle_count,
              bool ghost_mode, bool has_tier3, bool has_awaiting_gps);
void hud_cleanup(hud_t *h);
void hud_toast(hud_t *h, const char *text, float duration_s);
void hud_toast_color(hud_t *h, const char *text, float duration_s, Color color);

// Show a persistent error banner at the top of the screen until the app exits.
void hud_set_error(hud_t *h, const char *title, const char *detail);
void hud_draw_error(const hud_t *h, int screen_w, int screen_h);

// Feed STATUSTEXT messages from a drone's ring buffer into the ticker.
void hud_feed_statustext(hud_t *h, const struct statustext_ring *ring, int drone_idx);

// Returns the total height of the HUD bar in pixels (for layout by other panels).
int hud_bar_height(const hud_t *h, int screen_h);

#endif
