/*
 * Unit tests for pure math/logic functions extracted into ui_logic.h.
 * No Raylib dependency -- compiles standalone with only libc.
 */
#include "ui_logic.h"
#include <assert.h>
#include <stdio.h>

/* ── apply_vehicle_selection tests ────────────────────────────────────────── */

static void init_pins(int pinned[HUD_MAX_PINNED], int *pinned_count)
{
    *pinned_count = 0;
    memset(pinned, -1, sizeof(int) * HUD_MAX_PINNED);
}

static void test_select_updates_selected(void)
{
    int pinned[HUD_MAX_PINNED];
    int pinned_count;
    int selected = 0;
    init_pins(pinned, &pinned_count);

    apply_vehicle_selection(pinned, &pinned_count, 3, false, &selected, 8);
    assert(selected == 3);
    assert(pinned_count == 0);
    printf("  PASS select_updates_selected\n");
}

static void test_select_clears_pins(void)
{
    int pinned[HUD_MAX_PINNED];
    int pinned_count;
    int selected = 0;
    init_pins(pinned, &pinned_count);

    /* Pin vehicles 1 and 2 first */
    apply_vehicle_selection(pinned, &pinned_count, 1, true, &selected, 8);
    apply_vehicle_selection(pinned, &pinned_count, 2, true, &selected, 8);
    assert(pinned_count == 2);

    /* Now select vehicle 5 -- pins should be cleared */
    apply_vehicle_selection(pinned, &pinned_count, 5, false, &selected, 8);
    assert(selected == 5);
    assert(pinned_count == 0);
    for (int i = 0; i < HUD_MAX_PINNED; i++)
        assert(pinned[i] == -1);
    printf("  PASS select_clears_pins\n");
}

static void test_pin_adds_to_array(void)
{
    int pinned[HUD_MAX_PINNED];
    int pinned_count;
    int selected = 0;
    init_pins(pinned, &pinned_count);

    apply_vehicle_selection(pinned, &pinned_count, 2, true, &selected, 8);
    assert(pinned_count == 1);
    assert(pinned[0] == 2);

    apply_vehicle_selection(pinned, &pinned_count, 4, true, &selected, 8);
    assert(pinned_count == 2);
    assert(pinned[0] == 2);
    assert(pinned[1] == 4);
    printf("  PASS pin_adds_to_array\n");
}

static void test_unpin_already_pinned(void)
{
    int pinned[HUD_MAX_PINNED];
    int pinned_count;
    int selected = 0;
    init_pins(pinned, &pinned_count);

    /* Pin 1, 3, 5 */
    apply_vehicle_selection(pinned, &pinned_count, 1, true, &selected, 8);
    apply_vehicle_selection(pinned, &pinned_count, 3, true, &selected, 8);
    apply_vehicle_selection(pinned, &pinned_count, 5, true, &selected, 8);
    assert(pinned_count == 3);

    /* Unpin 3 (middle element) */
    apply_vehicle_selection(pinned, &pinned_count, 3, true, &selected, 8);
    assert(pinned_count == 2);
    assert(pinned[0] == 1);
    assert(pinned[1] == 5);
    assert(pinned[2] == -1);
    printf("  PASS unpin_already_pinned\n");
}

static void test_cannot_pin_selected(void)
{
    int pinned[HUD_MAX_PINNED];
    int pinned_count;
    int selected = 3;
    init_pins(pinned, &pinned_count);

    /* Try to pin the selected vehicle -- should be ignored */
    apply_vehicle_selection(pinned, &pinned_count, 3, true, &selected, 8);
    assert(pinned_count == 0);
    printf("  PASS cannot_pin_selected\n");
}

static void test_cannot_exceed_max_pinned(void)
{
    int pinned[HUD_MAX_PINNED];
    int pinned_count;
    int selected = 0;
    init_pins(pinned, &pinned_count);

    /* Fill all pin slots (vehicle_count must be large enough) */
    int total_vehicles = HUD_MAX_PINNED + 5;
    for (int i = 1; i <= HUD_MAX_PINNED; i++)
        apply_vehicle_selection(pinned, &pinned_count, i, true, &selected, total_vehicles);
    assert(pinned_count == HUD_MAX_PINNED);

    /* Try to pin one more -- should be rejected */
    apply_vehicle_selection(pinned, &pinned_count, HUD_MAX_PINNED + 1, true, &selected, total_vehicles);
    assert(pinned_count == HUD_MAX_PINNED);
    printf("  PASS cannot_exceed_max_pinned\n");
}

static void test_pin_limited_by_vehicle_count(void)
{
    int pinned[HUD_MAX_PINNED];
    int pinned_count;
    int selected = 0;
    init_pins(pinned, &pinned_count);

    /* With 3 vehicles (selected + 2 others), max pins = vehicle_count - 1 = 2 */
    apply_vehicle_selection(pinned, &pinned_count, 1, true, &selected, 3);
    apply_vehicle_selection(pinned, &pinned_count, 2, true, &selected, 3);
    assert(pinned_count == 2);

    /* Third pin exceeds vehicle_count - 1, should be rejected even though < HUD_MAX_PINNED */
    apply_vehicle_selection(pinned, &pinned_count, 3, true, &selected, 3);
    assert(pinned_count == 2);
    printf("  PASS pin_limited_by_vehicle_count\n");
}

/* ── compute_screen_direction tests ──────────────────────────────────────── */

static void test_drone_directly_right(void)
{
    /* Camera at origin looking along -Z (standard OpenGL), drone to the right (+X) and behind */
    ui_vec3_t cam   = {0, 0, 0};
    ui_vec3_t fwd   = {0, 0, -1};
    ui_vec3_t drone = {10, 0, 5};  /* behind and to the right */
    float dx, dy;
    compute_screen_direction(drone, cam, fwd, &dx, &dy);
    /* dx should be positive (right on screen), dy near zero */
    assert(dx > 0.5f);
    assert(fabsf(dy) < 0.3f);
    printf("  PASS drone_directly_right\n");
}

static void test_drone_directly_left(void)
{
    ui_vec3_t cam   = {0, 0, 0};
    ui_vec3_t fwd   = {0, 0, -1};
    ui_vec3_t drone = {-10, 0, 5};
    float dx, dy;
    compute_screen_direction(drone, cam, fwd, &dx, &dy);
    assert(dx < -0.5f);
    printf("  PASS drone_directly_left\n");
}

static void test_drone_above(void)
{
    /* Drone above and behind -- dy should be negative (up on screen in screen coords) */
    ui_vec3_t cam   = {0, 0, 0};
    ui_vec3_t fwd   = {0, 0, -1};
    ui_vec3_t drone = {0, 10, 5};
    float dx, dy;
    compute_screen_direction(drone, cam, fwd, &dx, &dy);
    assert(dy < -0.5f);
    assert(fabsf(dx) < 0.3f);
    printf("  PASS drone_above\n");
}

static void test_drone_below(void)
{
    ui_vec3_t cam   = {0, 0, 0};
    ui_vec3_t fwd   = {0, 0, -1};
    ui_vec3_t drone = {0, -10, 5};
    float dx, dy;
    compute_screen_direction(drone, cam, fwd, &dx, &dy);
    assert(dy > 0.5f);
    printf("  PASS drone_below\n");
}

static void test_direction_is_normalised(void)
{
    ui_vec3_t cam   = {0, 0, 0};
    ui_vec3_t fwd   = {0, 0, -1};
    ui_vec3_t drone = {100, 50, 200};
    float dx, dy;
    compute_screen_direction(drone, cam, fwd, &dx, &dy);
    float len = sqrtf(dx * dx + dy * dy);
    assert(fabsf(len - 1.0f) < 0.01f);
    printf("  PASS direction_is_normalised\n");
}

static void test_camera_looking_along_x(void)
{
    /* Camera looking along +X: drone behind at -X and to the right (+Z) */
    ui_vec3_t cam   = {0, 0, 0};
    ui_vec3_t fwd   = {1, 0, 0};
    ui_vec3_t drone = {-5, 0, -10};  /* behind and to the right (cam_right is -Z) */
    float dx, dy;
    compute_screen_direction(drone, cam, fwd, &dx, &dy);
    float len = sqrtf(dx * dx + dy * dy);
    assert(fabsf(len - 1.0f) < 0.01f);
    printf("  PASS camera_looking_along_x\n");
}

/* ── main ─────────────────────────────────────────────────────────────────── */

static void test_fit_floor(void)
{
    float base = 0, last = 0;
    assert(fit_floor(60, &base, &last, 0) == 60);    /* no group, the user's size */
    assert(fit_floor(60, &base, &last, 200) == 200); /* group raises it */
    assert(fit_floor(190, &base, &last, 200) == 200 && base == 60); /* zoom in is held at the fit */
    assert(fit_floor(250, &base, &last, 200) == 250); /* zoom out wins */
    assert(fit_floor(250, &base, &last, 0) == 250);
    base = 60; last = 200;
    assert(fit_floor(200, &base, &last, 0) == 60);   /* group gone, back to the user's size */
    printf("  PASS fit_floor\n");
}

static void test_group_fit_distance(void)
{
    /* 100 px per meter at one meter, a 1000 px wide and 500 px tall fit, level camera */
    float two[2][3] = { { -5, 0, 0 }, { 5, 0, 0 } }, r0[2] = { 0, 0 }, r1[2] = { 1, 1 };
    /* 10 m apart sideways fills 1000 px at 1 m of distance per 100 px, so 1 m */
    assert(fabsf(group_fit_distance(two, r0, 2, 0, 0, 100, 1000, 500, 0) - 1.0f) < 1e-4f);
    /* a 1 m radius adds 1 m each side and 1 m toward the camera */
    assert(fabsf(group_fit_distance(two, r1, 2, 0, 0, 100, 1000, 500, 0) - (6 * 0.2f + 1)) < 1e-4f);
    /* turned a quarter, the pair is in line with the camera and only the near one sets the distance */
    assert(fabsf(group_fit_distance(two, r0, 2, 1.5707963f, 0, 100, 1000, 500, 0) - 5.0f) < 1e-3f);
    /* stacked 10 m apart, the height binds */
    float tall[2][3] = { { 0, -5, 0 }, { 0, 5, 0 } };
    assert(fabsf(group_fit_distance(tall, r0, 2, 0, 0, 100, 1000, 500, 0) - 2.0f) < 1e-4f);
    printf("  PASS group_fit_distance\n");
}

static void test_parse_groups(void)
{
    int g[8] = {0};
    parse_groups("2,3", g, 8);
    /* the three left over form group 3 */
    int want[8] = { 1, 1, 2, 2, 2, 3, 3, 3 };
    assert(memcmp(g, want, sizeof(g)) == 0);
    /* a vehicle takes its group's slot, or its own when no groups are set */
    assert(group_palette_slot(g, 3, 16) == 1);
    assert(group_palette_slot(g, 6, 16) == 2);
    int none[8] = {0};
    parse_groups("", none, 8);
    assert(group_palette_slot(none, 6, 16) == 6);
    /* sizes past the vehicle count stop at the last vehicle */
    int h[3] = {0};
    parse_groups("2,99999999999,4", h, 3);
    assert(h[0] == 1 && h[1] == 1 && h[2] == 2);
    printf("  PASS parse_groups\n");
}

static void test_chord_feed_digit(void)
{
    int cv = 0;
    /* nine vehicles, one digit selects at once */
    assert(chord_feed_digit(&cv, 5, 9) == 4 && cv == 0);
    /* sixteen, 1 could be 10 to 16 and 7 could not be anything longer */
    assert(chord_feed_digit(&cv, 1, 16) == CHORD_PENDING);
    assert(chord_feed_digit(&cv, 6, 16) == 15 && cv == 0);
    assert(chord_feed_digit(&cv, 7, 16) == 6);
    /* 256, three digits reach the last drone and 99 stops at two */
    assert(chord_feed_digit(&cv, 2, 256) == CHORD_PENDING);
    assert(chord_feed_digit(&cv, 5, 256) == CHORD_PENDING);
    assert(chord_feed_digit(&cv, 6, 256) == 255);
    assert(chord_feed_digit(&cv, 9, 256) == CHORD_PENDING);
    assert(chord_feed_digit(&cv, 9, 256) == 98);
    /* no drone 0, and a number past the count drops the digits */
    assert(chord_feed_digit(&cv, 0, 28) == CHORD_NONE);
    assert(chord_feed_digit(&cv, 2, 28) == CHORD_PENDING);
    assert(chord_feed_digit(&cv, 9, 28) == CHORD_NONE && cv == 0);
    printf("  PASS chord_feed_digit\n");
}

static void test_help_row_lit(void)
{
    unsigned live1 = help_state(false, 0, 1, false, false, false);
    unsigned replay2 = help_state(true, 2, 2, true, false, false);
    assert(live1 == HELP_LIVE);
    assert(replay2 == (HELP_REPLAY | HELP_MULTI | HELP_MULTI_FILE | HELP_TACTICAL));
    assert(help_row_lit(0, 0, live1, 0));
    assert(!help_row_lit(HELP_REPLAY, 0, live1, 0));
    assert(help_row_lit(HELP_REPLAY | HELP_MULTI, 0, replay2, 0));
    assert(!help_row_lit(HELP_MULTI | HELP_LIVE, 0, replay2, 0));
    // holding Shift keeps Shift rows and Ctrl+Shift rows lit, and dims the rest
    assert(help_row_lit(0, HELP_SHIFT, live1, HELP_SHIFT));
    assert(help_row_lit(0, HELP_SHIFT | HELP_CTRL, live1, HELP_SHIFT));
    assert(!help_row_lit(0, 0, live1, HELP_SHIFT));
    assert(!help_row_lit(0, HELP_SHIFT, live1, HELP_SHIFT | HELP_CTRL));
    assert(help_text_match("Pause / resume", ""));
    assert(help_text_match("Pause / resume", "RESU"));
    assert(help_text_match("Sh+T", "sh+t"));
    assert(!help_text_match("Pause", "pauses"));
    assert(!help_text_match("", "a"));
    assert(help_words_match("Scroll", "Distance / field of view", "zoom in out", "zoom in"));
    assert(help_words_match("Sh+B", "Delete current marker", "remove bookmark", "remove marker"));
    assert(help_words_match("C", "Camera", NULL, ""));
    assert(!help_words_match("C", "Camera", NULL, "zoom"));
    assert(!help_words_match("Scroll", "Distance", "zoom", "zoom marker"));
    printf("  PASS help_row_lit\n");
}

int main(void)
{
    printf("apply_vehicle_selection:\n");
    test_select_updates_selected();
    test_select_clears_pins();
    test_pin_adds_to_array();
    test_unpin_already_pinned();
    test_cannot_pin_selected();
    test_cannot_exceed_max_pinned();
    test_pin_limited_by_vehicle_count();

    printf("compute_screen_direction:\n");
    test_drone_directly_right();
    test_drone_directly_left();
    test_drone_above();
    test_drone_below();
    test_direction_is_normalised();
    test_camera_looking_along_x();

    printf("fit_floor:\n");
    test_fit_floor();

    printf("group_fit_distance:\n");
    test_group_fit_distance();

    printf("parse_groups:\n");
    test_parse_groups();

    printf("chord_feed_digit:\n");
    test_chord_feed_digit();

    printf("help_row_lit:\n");
    test_help_row_lit();

    printf("All ui_logic tests passed.\n");
    return 0;
}
