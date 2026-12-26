#ifndef VEHICLE_H
#define VEHICLE_H

#include "raylib.h"
#include "mavlink_receiver.h"
#include "scene.h"
#include "theme.h"

// Marker type — user (sphere) vs system (cube)
typedef enum {
    MARKER_USER,
    MARKER_SYSTEM,
} marker_type_t;

// Model group — determines which models M-key cycles through
typedef enum {
    GROUP_QUAD,
    GROUP_HEX,
    GROUP_FIXED_WING,
    GROUP_VTOL,
    GROUP_TAILSITTER,
    GROUP_ROVER,
    GROUP_ROV,
    GROUP_COUNT,
} model_group_t;

// Material role — semantic identity of a model material
typedef enum {
    MAT_ROLE_NONE = 0,
    MAT_ROLE_PORT,       // Port_Metal, Red_Metal — port/left arms
    MAT_ROLE_STARBOARD,  // Starboard_Metal, Green_Metal — starboard/right arms
    MAT_ROLE_FORE,       // Fore_Metal, Yellow_Metal — front arms
    MAT_ROLE_AFT,        // Aft_Metal, Purple_Metal, Back_Metal — rear arms
    MAT_ROLE_BODY,       // Wing_Body, Fuse, Body_Dark, Leg — fuselage dark
    MAT_ROLE_BODY_MID,   // Body_Mid — fuselage top/accent
    MAT_ROLE_PROP,       // Prop_Grey — propellers
    MAT_ROLE_MOTOR,      // Motor_Dark, Motror_Dark — motors
    MAT_ROLE_COUNT
} mat_role_t;

// Model descriptor — add new entries to vehicle_models[] in vehicle.c
typedef struct {
    const char *path;           // OBJ/GLB file path
    const char *name;           // display name
    float scale;
    float roll_offset_deg;     // roll correction (Z-axis, for Blender Z-up exports)
    float pitch_offset_deg;    // pitch correction (X-axis)
    float yaw_offset_deg;      // yaw correction (Y-axis)
    model_group_t group;       // which group this model belongs to
    int mirror_axes;           // 0=none, 1=mirror X, 2=mirror X+Z (quad cut)
    float width_m;             // vehicle wingspan/width in meters (0=unknown)
} vehicle_model_info_t;

extern const vehicle_model_info_t vehicle_models[];
extern const int vehicle_model_count;

// Default model indices (match vehicle_models[] order in vehicle.c)
#define MODEL_QUADROTOR   0
#define MODEL_FIXEDWING   1
#define MODEL_TAILSITTER  2
#define MODEL_FPV_QUAD    3
#define MODEL_HEXAROTOR   4
#define MODEL_FPV_HEX     5
#define MODEL_VTOL        6
#define MODEL_ROVER       7
#define MODEL_ROV         8

typedef struct {
    Model model;
    Vector3 position;        // Raylib coords (Y-up, right-handed)
    Vector3 grid_offset;     // spatial offset for deconfliction (meters, Raylib coords)
    Quaternion rotation;     // Raylib quaternion
    int model_idx;           // index into vehicle_models[]
    model_group_t model_group; // active group for M-key cycling
    bool origin_set;
    int origin_wait_count;   // HIL updates received while waiting for HOME_POSITION
    bool active;             // has received data
    double lat0;             // radians
    double lon0;             // radians
    double alt0;             // meters
    float model_scale;
    float roll_offset_deg;   // per-model roll correction
    float pitch_offset_deg;  // per-model pitch correction
    float yaw_offset_deg;    // per-model yaw correction
    float heading_deg;       // yaw 0-360
    float roll_deg;          // roll in degrees
    float pitch_deg;         // pitch in degrees
    float ground_speed;      // m/s
    float vertical_speed;    // m/s (positive = climbing)
    float forward_speed;     // m/s along heading (negative = flying backward)
    float lateral_speed;     // m/s across heading (positive = right)
    float yaw_rate_deg;      // deg/s, positive = turning right
    float yaw_rate_time;     // current_time at the last yaw-rate update
    bool  heading_valid;     // heading_deg is from a continuous stream, not a jump
    float airspeed;          // m/s
    float altitude_rel;      // meters above origin
    int red_material_idx;    // material index for port arms (-1 if not found)
    int green_material_idx;  // material index for starboard arms (-1 if not found)
    int fore_material_idx;   // material index for fore arms (-1 if not found)
    int aft_material_idx;    // material index for aft arms (-1 if not found)
    mat_role_t *material_roles; // role per material index (NULL until loaded)
    mat_role_t *mesh_roles;     // role per mesh (for mirrored meshes with swapped roles)
    int mesh_roles_count;
    uint8_t sysid;
    uint8_t vtol_state;      // MAV_VTOL_STATE, 0 when the vehicle is not a VTOL
    float fw_mix;            // 0 in multicopter flight, 1 in fixed wing flight, eased when the mode changes
    float mode_flash;        // 1 when the VTOL state changes, fading to 0
    float accel_fwd;         // m/s^2 along heading, measured against flight time and smoothed
    float accel_lat;         // m/s^2 across heading (positive = right)
    float accel_prev_fwd, accel_prev_lat;
    Color color;
    Vector3 *trail;
    float *trail_roll;           // roll angle at each trail sample
    float *trail_fwd;            // forward speed at each trail sample
    float *trail_lat;            // lateral speed at each trail sample
    float *trail_vert;           // vertical speed at each trail sample
    float *trail_turn;           // yaw rate at each trail sample
    float *trail_speed;          // 3D speed (m/s) at each trail sample
    float *trail_time;           // replay timestamp (seconds) at each trail sample
    float trail_speed_max;       // max speed seen so far (for adaptive ribbon)
    int trail_count;
    int trail_head;
    int trail_capacity;
    float trail_timer;
    // the trail as it sits on the graphics card, one quad per segment
    unsigned int trail_vao, trail_vbo;
    int trail_gpu_cap;           // samples the buffer holds
    int trail_gpu_head;          // trail_head at the last sync
    int trail_gpu_count;         // trail_count at the last sync
    float trail_gpu_seq;         // samples numbered so far
    Vector3 trail_gpu_last;      // position of the newest synced sample
    Vector3 trail_gpu_dir;       // direction into the newest synced sample, or its ribbon axis
    bool trail_gpu_ribbon;       // the buffer holds ribbon data
    const void *trail_gpu_theme; // theme the stored colors came from
    float current_time;          // set externally: current replay position (seconds)
    Vector3 trail_last_dir;  // direction of last recorded segment (for adaptive sampling)
    Shader lighting_shader;  // shared lighting shader (id=0 if none)
    int loc_matNormal;       // shader uniform for normal matrix
    float ghost_alpha;       // 1.0 = fully opaque, 0.35 = ghost
    bool  tint_by_id;        // the model is tinted toward color at full opacity
    bool  model_batched;     // the model is already drawn this frame by the instanced pass
    int   loc_ghost_alpha;   // shader uniform location for ghostAlpha
} vehicle_t;

// Initialize vehicle state and load the model at model_idx. shader is optional lighting shader (id=0 to skip).
void vehicle_init(vehicle_t *v, int model_idx, Shader lighting_shader);

// Initialize with custom trail capacity (for replay persistent trails).
void vehicle_init_ex(vehicle_t *v, int model_idx, Shader lighting_shader, int trail_capacity);

// Set ghost alpha for translucent rendering (1.0 = opaque, 0.35 = ghost).
void vehicle_set_ghost_alpha(vehicle_t *v, float alpha);

// Swap to a different model at runtime (unloads old, loads new).
void vehicle_load_model(vehicle_t *v, int model_idx);

// Cycle to the next model within the active group.
void vehicle_cycle_model(vehicle_t *v);

// Select model group and default model based on MAV_TYPE from heartbeat.
void vehicle_set_type(vehicle_t *v, uint8_t mav_type);

// Update position/rotation from HIL_STATE_QUATERNION data.
// home may be NULL; if valid, its altitude is used as ground reference.
void vehicle_update(vehicle_t *v, const hil_state_t *state, const home_position_t *home);

// trail_mode: 0=off, 1=normal trail, 2=speed ribbon
// classic_colors: false = modern (yellow/purple), true = classic (red/blue)
// Draw the models of opaque vehicles, one instanced call per mesh of each model type.
// vehicle_draw then skips the model of a vehicle drawn here.
void vehicle_draw_models_instanced(vehicle_t *vehicles, int count,
                                   const theme_t *theme, bool classic_colors);
void vehicle_set_instance_shader(Shader shader);
void vehicle_draw(vehicle_t *v, const theme_t *theme, bool selected,
                  int trail_mode, bool show_ground_track, Vector3 cam_pos,
                  bool classic_colors);

// Reset the path trail.
void vehicle_reset_trail(vehicle_t *v);

// Truncate trail to only include points at or before the given time.
void vehicle_truncate_trail(vehicle_t *v, float time_s);

// Draw marker shapes (spheres for MARKER_USER, cubes for MARKER_SYSTEM).
// Call inside BeginMode3D. drone_color used when trail_mode == 3 (ID trails).
void vehicle_draw_markers(Vector3 *positions, char labels[][48], int count,
                          int current_marker, Vector3 cam_pos, Camera3D camera,
                          float *m_roll, float *m_fwd, float *m_lat, float *m_vert, float *m_turn,
                          float *m_speed, float speed_max, const theme_t *theme,
                          int trail_mode, marker_type_t type, Color drone_color);

// Draw billboarded marker labels (call AFTER EndMode3D, in 2D pass).
void vehicle_draw_marker_labels(Vector3 *positions, char labels[][48], int count,
                                int current_marker, Vector3 cam_pos, Camera3D camera,
                                Font font_label, Font font_value,
                                float *m_roll, float *m_fwd, float *m_lat, float *m_vert, float *m_turn,
                                float *m_speed, float speed_max, const theme_t *theme,
                                int trail_mode, marker_type_t type, Color drone_color);

// Trail/marker color from snapshotted telemetry, alpha 255.
// drone_color used when trail_mode == 3 (ID trails).
Color vehicle_marker_color(float roll, float fwd, float lat, float vert, float turn, float speed,
                           float speed_max, const theme_t *theme, int trail_mode,
                           Color drone_color);

// distance from the model origin to its farthest vertex, in meters
float vehicle_model_radius(const vehicle_t *v);

// Camera distance at which the level model, seen from behind and above at pitch, is width_px
// wide on screen and reaches no more than top_px above its center. aim_up is how far above the
// vehicle the camera aims, as a share of the distance.
float vehicle_chase_fit_distance(const vehicle_t *v, float px_per_m, float pitch,
                                 float aim_up, float width_px, float top_px);

// Draw correlation curtain between two vehicles (cross-vehicle overlay).
void vehicle_draw_correlation_curtain(
    const vehicle_t *va, const vehicle_t *vb,
    const theme_t *theme, Vector3 cam_pos);

// The same curtain flattened top-down onto the screen, for the tactical radar.
void vehicle_draw_correlation_curtain_2d(
    const vehicle_t *va, const vehicle_t *vb, const theme_t *theme,
    Vector2 center, Vector3 origin, float scale);

// Curtain edges follow trail_mode. curtain_on holds speed ribbons at a fixed width.
void vehicle_set_curtain_mode(int trail_mode, bool curtain_on);

// Curtain columns start at trail time t. Default 0 draws the whole trail.
void vehicle_curtain_start(float t);

// Draw thick correlation line between two vehicles at current positions.
void vehicle_draw_correlation_line(
    const vehicle_t *va, const vehicle_t *vb);

#define FORMATION_MAX 16

// Indices of the selected and pinned vehicles, ordered around their center.
// Returns the count, or 0 when fewer than three are active.
int vehicle_formation_gather(const vehicle_t *vehicles, int vehicle_count, int selected,
                             const int *pinned, int pinned_count, int idx[FORMATION_MAX]);

// Filled fan from the center of the points to each neighboring pair, one color per point.
void vehicle_draw_formation_fill(const Vector3 *pts, const Color *cols, int n);

// Formation surface over the selected and pinned vehicles at their current positions.
void vehicle_draw_formation(const vehicle_t *vehicles, int vehicle_count, int selected,
                            const int *pinned, int pinned_count, const theme_t *theme);

// Formation corner color for a vehicle. Follows the trail mode, ID color when trails are off.
Color vehicle_formation_color(const vehicle_t *v, const theme_t *theme);

// a 2D line whose color runs from ca at a to cb at b
void vehicle_draw_fade_line_2d(Vector2 a, Vector2 b, float thick, Color ca, Color cb);

// formation corners in order with their edge colors, for a 2D outline. Returns 0 below three drones
int vehicle_formation_outline(const vehicle_t *vehicles, int vehicle_count, int selected,
                              const int *pinned, int pinned_count, const theme_t *theme,
                              Vector3 pts[FORMATION_MAX], Color cols[FORMATION_MAX]);

// Unload model resources.
void vehicle_cleanup(vehicle_t *v);

#endif
