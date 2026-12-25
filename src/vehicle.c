#include "vehicle.h"
#include "theme.h"
#include "asset_path.h"
#include "raymath.h"
#include "rlgl.h"
#ifdef _MSC_VER
#define _USE_MATH_DEFINES
#endif
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#define FW_MIX_S 1.0f   // s to ease between multicopter and fixed wing flight
#define MODE_FLASH_S 1.5f   // s the attitude lines take to fade back after a VTOL state change
#define ACCEL_TAU_S 0.3f    // s of smoothing on the horizontal acceleration

static int s_curtain_mode = 3;
static bool s_curtain_on = false;
void vehicle_set_curtain_mode(int trail_mode, bool curtain_on) {
    s_curtain_mode = trail_mode;
    s_curtain_on = curtain_on;
}

#define EARTH_RADIUS 6371000.0
#define TRAIL_MAX 2700
#define TRAIL_INTERVAL 0.016f

/* Trail LOD distance thresholds (squared) and skip counts */
#define TRAIL_LOD_DIST_FAR_SQ  2250000.0f  /* 1500 m squared */
#define TRAIL_LOD_DIST_MED_SQ   160000.0f  /*  400 m squared */
#define TRAIL_LOD_SKIP_FAR  3
#define TRAIL_LOD_SKIP_MED  1

/* Return number of trail segments to skip based on midpoint distance to camera. */
static int trail_lod_skip(Vector3 a, Vector3 b, Vector3 cam)
{
    float dx = (a.x + b.x) * 0.5f - cam.x;
    float dy = (a.y + b.y) * 0.5f - cam.y;
    float dz = (a.z + b.z) * 0.5f - cam.z;
    float dist_sq = dx * dx + dy * dy + dz * dz;
    if (dist_sq > TRAIL_LOD_DIST_FAR_SQ) return TRAIL_LOD_SKIP_FAR;
    if (dist_sq > TRAIL_LOD_DIST_MED_SQ) return TRAIL_LOD_SKIP_MED;
    return 0;
}

#define TRAIL_SPEED_FULL 5.0f  // m/s on any translation axis for a full direction color
#define TRAIL_DIST_INTERVAL 0.01f  // meters between ribbon samples

/* Directional trail color for one sample. */
static Color trail_dir_color(const vehicle_t *v, int idx, float age, const theme_t *theme)
{
    Color c = vehicle_marker_color(v->trail_roll[idx], v->trail_fwd[idx], v->trail_lat[idx], v->trail_vert[idx],
                                   v->trail_turn[idx], v->trail_speed[idx], v->trail_speed_max,
                                   theme, 1, v->color);
    c.a = (unsigned char)(age * theme->trail_forward.a * v->ghost_alpha);
    return c;
}

/* ── Trails kept on the graphics card ──
 * one vertex per sample, a segment is one instance that reads two neighbors
 * dir holds the direction into the sample for a line and the cross-section axis for a ribbon */
typedef struct { Vector3 pos, dir; Color col; float seq, speed, accel; } trail_vert_t;
#define TRAIL_VERT_BYTES ((int)sizeof(trail_vert_t))
#define TRAIL_GPU_CAP_MIN 1024   // samples in a new buffer, doubled as the trail grows

static Shader trail_shader = {0};
static int trail_loc[14];
static int trail_corner_loc;
static unsigned int trail_corner_vbo;   // the six corners of a segment, shared by every trail
static bool trail_shader_tried = false;

static bool trail_shader_ready(void)
{
    if (!trail_shader_tried) {
        trail_shader_tried = true;
        char vs_path[512], fs_path[512];
        asset_path("shaders/trail.vs", vs_path, sizeof(vs_path));
        asset_path("shaders/trail.fs", fs_path, sizeof(fs_path));
        trail_shader = LoadShader(vs_path, fs_path);
        static const char *attr[8] = { "trailPosA", "trailDirA", "trailColorA", "trailDataA",
                                       "trailPosB", "trailDirB", "trailColorB", "trailDataB" };
        for (int i = 0; i < 8; i++) trail_loc[i] = rlGetLocationAttrib(trail_shader.id, attr[i]);
        trail_corner_loc = rlGetLocationAttrib(trail_shader.id, "vertexPosition");
        trail_loc[8] = GetShaderLocation(trail_shader, "mvp");
        trail_loc[9] = GetShaderLocation(trail_shader, "camPos");
        trail_loc[10] = GetShaderLocation(trail_shader, "flatColor");
        trail_loc[11] = GetShaderLocation(trail_shader, "fade");
        trail_loc[12] = GetShaderLocation(trail_shader, "ribbon");
        trail_loc[13] = GetShaderLocation(trail_shader, "thermal");
    }
    for (int i = 0; i < 8; i++) if (trail_loc[i] < 0) return false;
    return trail_corner_loc >= 0;
}

static void trail_gpu_free(vehicle_t *v)
{
    if (v->trail_vao) rlUnloadVertexArray(v->trail_vao);
    if (v->trail_vbo) rlUnloadVertexBuffer(v->trail_vbo);
    v->trail_vao = v->trail_vbo = 0;
    v->trail_gpu_cap = v->trail_gpu_count = 0;
}

// ribbon cross-section axis for travel along dir: across the wings, banked by roll
static Vector3 ribbon_axis(Vector3 dir, float roll_deg, Vector3 carried)
{
    Vector3 lat = Vector3CrossProduct(dir, (Vector3){0, 1, 0});
    float ll = Vector3Length(lat);
    if (ll > 0.05f) {
        lat = Vector3Scale(lat, 1.0f / ll);
        Vector3 vup = Vector3CrossProduct(lat, dir);
        float rr = roll_deg * DEG2RAD;
        Vector3 axis = Vector3Add(Vector3Scale(lat, cosf(rr)), Vector3Scale(vup, sinf(rr)));
        return Vector3DotProduct(axis, carried) < 0.0f ? Vector3Negate(axis) : axis;
    }
    // near-vertical flight carries the last axis
    Vector3 axis = Vector3Subtract(carried, Vector3Scale(dir, Vector3DotProduct(carried, dir)));
    if (Vector3Length(axis) < 0.001f) axis = Vector3CrossProduct(dir, (Vector3){0, 0, 1});
    return Vector3Length(axis) < 0.001f ? carried : Vector3Normalize(axis);
}

// speed change per second into sample idx, 0 at the oldest sample
static float trail_accel(const vehicle_t *v, int idx)
{
    int cap = v->trail_capacity;
    if (idx == ((v->trail_count < cap) ? 0 : v->trail_head)) return 0.0f;
    int prev = (idx - 1 + cap) % cap;
    float dt = v->trail_time[idx] - v->trail_time[prev];
    return dt > 0.0001f ? (v->trail_speed[idx] - v->trail_speed[prev]) / dt : 0.0f;
}

// the vertex of sample idx, numbered seq, first has no sample before it
static trail_vert_t trail_sample(vehicle_t *v, const theme_t *theme, int idx, float seq, bool first)
{
    Vector3 dir = v->trail_gpu_dir;
    if (!first) {
        Vector3 seg = Vector3Subtract(v->trail[idx], v->trail[(idx - 1 + v->trail_capacity) % v->trail_capacity]);
        float len = Vector3Length(seg);
        if (len > 0.001f) {
            dir = Vector3Scale(seg, 1.0f / len);
            if (v->trail_gpu_ribbon) dir = ribbon_axis(dir, v->trail_roll[idx], v->trail_gpu_dir);
        }
    }
    Color c = v->trail_gpu_ribbon ? (Color){0} : trail_dir_color(v, idx, 1.0f, theme);
    v->trail_gpu_dir = dir;
    return (trail_vert_t){ v->trail[idx], dir, c, seq, v->trail_speed[idx], trail_accel(v, idx) };
}

// slot 0 is repeated past the ring so the segment across the wrap has both ends
static void trail_put(vehicle_t *v, int slot, const trail_vert_t *vert, int n)
{
    rlUpdateVertexBuffer(v->trail_vbo, vert, n * TRAIL_VERT_BYTES, slot * TRAIL_VERT_BYTES);
    if (slot == 0 && n > 0) rlUpdateVertexBuffer(v->trail_vbo, vert, TRAIL_VERT_BYTES, v->trail_gpu_cap * TRAIL_VERT_BYTES);
}

// uploads the samples added since the last sync, or the whole trail after a seek, a theme change or a switch between line and ribbon
static void trail_gpu_sync(vehicle_t *v, const theme_t *theme, bool ribbon)
{
    int cap = v->trail_capacity, start = (v->trail_count < cap) ? 0 : v->trail_head;
    int added = (v->trail_head - v->trail_gpu_head + cap) % cap;
    int want = v->trail_gpu_count + added < cap ? v->trail_gpu_count + added : cap;
    bool rebuild = !v->trail_vbo || v->trail_gpu_theme != theme || v->trail_gpu_ribbon != ribbon || v->trail_count != want
                || v->trail_count > v->trail_gpu_cap
                || (v->trail_gpu_count > 0 && !Vector3Equals(v->trail_gpu_last, v->trail[(v->trail_gpu_head - 1 + cap) % cap]));

    if (rebuild) {
        int need = v->trail_gpu_cap > TRAIL_GPU_CAP_MIN ? v->trail_gpu_cap : TRAIL_GPU_CAP_MIN;
        while (need < v->trail_count) need *= 2;
        if (need > cap) need = cap;
        if (need != v->trail_gpu_cap || !v->trail_vbo) {
            trail_gpu_free(v);
            v->trail_vao = rlLoadVertexArray();
            rlEnableVertexArray(v->trail_vao);
            if (!trail_corner_vbo) {
                // end of the segment (0 or 1), side of the strip (-1 or 1)
                static const float corner[12] = { 0, 1,  0, -1,  1, 1,  0, -1,  1, -1,  1, 1 };
                trail_corner_vbo = rlLoadVertexBuffer(corner, sizeof(corner), false);
            }
            rlEnableVertexBuffer(trail_corner_vbo);
            rlSetVertexAttribute(trail_corner_loc, 2, RL_FLOAT, false, 0, 0);
            rlEnableVertexAttribute(trail_corner_loc);
            // the ring, the repeat of slot 0, and two vertices from the newest sample to the vehicle
            v->trail_vbo = rlLoadVertexBuffer(NULL, (need + 3) * TRAIL_VERT_BYTES, true);
            for (int i = 0; i < 8; i++) {
                rlEnableVertexAttribute(trail_loc[i]);
                rlSetVertexAttributeDivisor(trail_loc[i], 1);
            }
            rlDisableVertexBuffer();
            rlDisableVertexArray();
            v->trail_gpu_cap = need;
        }
        v->trail_gpu_dir = (Vector3){0};
        v->trail_gpu_ribbon = ribbon;
        trail_vert_t *all = (trail_vert_t *)malloc((size_t)(v->trail_count + 1) * TRAIL_VERT_BYTES);
        for (int i = 0; i < v->trail_count; i++) {
            int idx = (start + i) % cap;
            all[idx] = trail_sample(v, theme, idx, (float)i, i == 0);
        }
        trail_put(v, 0, all, v->trail_count);
        free(all);
        v->trail_gpu_seq = (float)v->trail_count;
        v->trail_gpu_theme = theme;
    } else {
        for (int k = 0; k < added; k++) {
            int idx = (v->trail_gpu_head + k) % cap;
            v->trail_gpu_seq += 1.0f;
            trail_vert_t s = trail_sample(v, theme, idx, v->trail_gpu_seq - 1.0f, v->trail_gpu_count + k == 0);
            trail_put(v, idx, &s, 1);
        }
    }
    v->trail_gpu_head = v->trail_head;
    if (v->trail_count > 0) v->trail_gpu_last = v->trail[(v->trail_head - 1 + cap) % cap];
    v->trail_gpu_count = v->trail_count;
}

// draws count segments, the first from slot to slot + 1
static void trail_draw_range(const vehicle_t *v, int slot, int count)
{
    int at = slot * TRAIL_VERT_BYTES;
    rlEnableVertexBuffer(v->trail_vbo);
    for (int e = 0; e < 2; e++, at += TRAIL_VERT_BYTES) {
        rlSetVertexAttribute(trail_loc[e*4 + 0], 3, RL_FLOAT, false, TRAIL_VERT_BYTES, at);
        rlSetVertexAttribute(trail_loc[e*4 + 1], 3, RL_FLOAT, false, TRAIL_VERT_BYTES, at + 12);
        rlSetVertexAttribute(trail_loc[e*4 + 2], 4, RL_UNSIGNED_BYTE, true, TRAIL_VERT_BYTES, at + 24);
        rlSetVertexAttribute(trail_loc[e*4 + 3], 3, RL_FLOAT, false, TRAIL_VERT_BYTES, at + 28);
    }
    rlDrawVertexArrayInstanced(0, 6, count);
}

static void draw_trail_buffered(vehicle_t *v, const theme_t *theme, Vector3 cam_pos, int trail_mode)
{
    bool ribbon = trail_mode == 2;
    trail_gpu_sync(v, theme, ribbon);
    int cap = v->trail_capacity, n = v->trail_count - 1;
    if (n < 1) return;
    int first = (v->trail_count < cap) ? 0 : v->trail_head;
    int run = first + n > cap ? cap - first : n;

    rlDrawRenderBatchActive();
    rlDisableBackfaceCulling();
    rlDisableDepthMask();
    rlEnableShader(trail_shader.id);
    rlSetUniformMatrix(trail_loc[8], MatrixMultiply(rlGetMatrixModelview(), rlGetMatrixProjection()));
    float cam[3] = { cam_pos.x, cam_pos.y, cam_pos.z };
    float flat[4] = { v->color.r / 255.0f, v->color.g / 255.0f, v->color.b / 255.0f, trail_mode == 1 ? 0.0f : 1.0f };
    float newest = (trail_mode == 1 ? theme->trail_forward.a : 200) / 255.0f * v->ghost_alpha;
    float fade[3] = { v->trail_gpu_seq - (float)v->trail_count, 1.0f / (float)v->trail_count, newest };
    // on, top speed, half width at rest, half width added at top speed
    float rib[4] = { ribbon ? 1.0f : 0.0f, v->trail_speed_max > 1.0f ? v->trail_speed_max : 1.0f,
                     s_curtain_on ? 0.04f : 0.02f, s_curtain_on ? 0.0f : v->model_scale * 0.25f };
    rlSetUniform(trail_loc[9], cam, RL_SHADER_UNIFORM_VEC3, 1);
    rlSetUniform(trail_loc[10], flat, RL_SHADER_UNIFORM_VEC4, 1);
    rlSetUniform(trail_loc[11], fade, RL_SHADER_UNIFORM_VEC3, 1);
    rlSetUniform(trail_loc[12], rib, RL_SHADER_UNIFORM_VEC4, 1);
    if (ribbon) {
        float ramp[21];
        for (int k = 0; k < 7; k++) {
            ramp[k*3 + 0] = theme->thermal[k].r / 255.0f;
            ramp[k*3 + 1] = theme->thermal[k].g / 255.0f;
            ramp[k*3 + 2] = theme->thermal[k].b / 255.0f;
        }
        rlSetUniform(trail_loc[13], ramp, RL_SHADER_UNIFORM_VEC3, 7);
    }
    // the segment past the ring runs from the newest sample to the vehicle
    int last = (v->trail_head - 1 + cap) % cap;
    Vector3 tip = Vector3Subtract(v->position, v->trail[last]);
    float tip_len = Vector3Length(tip);
    bool tip_on = tip_len > 0.001f && tip_len < 2.0f;
    if (tip_on) {
        Vector3 dir = ribbon ? v->trail_gpu_dir : Vector3Scale(tip, 1.0f / tip_len);
        trail_vert_t end[2] = { { v->trail[last], dir, trail_dir_color(v, last, 1.0f, theme), v->trail_gpu_seq - 1.0f,
                                  v->trail_speed[last], trail_accel(v, last) } };
        end[1] = end[0];
        end[1].pos = v->position;
        rlUpdateVertexBuffer(v->trail_vbo, end, 2 * TRAIL_VERT_BYTES, (v->trail_gpu_cap + 1) * TRAIL_VERT_BYTES);
    }
    rlEnableVertexArray(v->trail_vao);
    trail_draw_range(v, first, run);
    if (n - run > 0) trail_draw_range(v, 0, n - run);
    if (tip_on) trail_draw_range(v, v->trail_gpu_cap + 1, 1);
    rlDisableVertexBuffer();
    rlDisableVertexArray();
    rlDisableShader();
    rlEnableBackfaceCulling();
    rlEnableDepthMask();
}

// ── Model registry ──────────────────────────────────────────────────────────
// To add a new model: append an entry here and increment nothing else.
const vehicle_model_info_t vehicle_models[] = {
    //  path                         name          scale  roll  pitch  yaw    group              mirror  width
    { "models/quad_quarter.obj",   "Quadrotor",   1.0f, -90.0f, 0.0f, 0.0f, GROUP_QUAD,        2,     0.6f },
    { "models/px4_fixed_wing.obj", "Fixed-wing",  1.15f, 0.0f, 0.0f, 180.0f, GROUP_FIXED_WING,  0,     2.0f },
    { "models/tailsitter3.obj",    "Tailsitter",  1.0f, -90.0f, 0.0f, 0.0f, GROUP_TAILSITTER,  1,     1.2f },
    { "models/quadfpv9.obj",       "FPV Quad",    0.75f, -90.0f, 0.0f, 0.0f, GROUP_QUAD,        1,     0.3f },
    { "models/hex10.obj",          "Hexarotor",   0.9f, -90.0f, 0.0f,  0.0f, GROUP_HEX,         1,     1.0f },
    { "models/hexfpv4.obj",        "FPV Hex",     0.85f, -90.0f, 0.0f, 0.0f, GROUP_HEX,         1,     0.3f },
    { "models/vtol5.obj",          "VTOL",        1.5f, -90.0f, 0.0f, 0.0f, GROUP_VTOL,        1,     2.0f },
    { "models/rover8.obj",         "Rover",       1.0f, -90.0f, 0.0f,  0.0f, GROUP_ROVER,       2,     0.5f },
    { "models/rov5.obj",           "ROV",         1.0f, -90.0f, 0.0f, 0.0f, GROUP_ROV,         1,     0.75f },
};
const int vehicle_model_count = sizeof(vehicle_models) / sizeof(vehicle_models[0]);

// ── Material name classification ────────────────────────────────────────────
static mat_role_t classify_material_name(const char *name) {
    if (!name) return MAT_ROLE_NONE;
    if (strncmp(name, "Port", 4) == 0 || strncmp(name, "Red_", 4) == 0)
        return MAT_ROLE_PORT;
    if (strncmp(name, "Starboard", 9) == 0 || strncmp(name, "Green_", 6) == 0)
        return MAT_ROLE_STARBOARD;
    if (strncmp(name, "Fore", 4) == 0 || strncmp(name, "Yellow_", 7) == 0)
        return MAT_ROLE_FORE;
    if (strncmp(name, "Aft", 3) == 0 || strncmp(name, "Purple_", 7) == 0
        || strncmp(name, "Back_", 5) == 0)
        return MAT_ROLE_AFT;
    if (strncmp(name, "Body_Mid", 8) == 0)
        return MAT_ROLE_BODY_MID;
    if (strncmp(name, "Wing", 4) == 0 || strncmp(name, "Body", 4) == 0
        || strncmp(name, "Fuse", 4) == 0)
        return MAT_ROLE_BODY;
    if (strncmp(name, "Prop", 4) == 0)
        return MAT_ROLE_PROP;
    if (strncmp(name, "Motor", 5) == 0 || strncmp(name, "Motror", 6) == 0)
        return MAT_ROLE_MOTOR;
    return MAT_ROLE_NONE;
}

// ── MTL pre-parser ─────────────────────────────────────────────────────────
#define MTL_MAX_ENTRIES 32

typedef struct {
    char name[64];
    Color kd;
    mat_role_t role;
} mtl_entry_t;

static int parse_mtl_names(const char *obj_path, mtl_entry_t *entries, int max_entries) {
    // Derive MTL path from OBJ path (replace .obj with .mtl)
    char mtl_path[512];
    snprintf(mtl_path, sizeof(mtl_path), "%s", obj_path);
    int len = (int)strlen(mtl_path);
    if (len > 4 && strcmp(mtl_path + len - 4, ".obj") == 0) {
        mtl_path[len - 3] = 'm';
        mtl_path[len - 2] = 't';
        mtl_path[len - 1] = 'l';
    } else {
        return 0;
    }

    // LoadFileText routes through SetLoadFileTextCallback on Android (AAssetManager),
    // so this works both on desktop (direct file read) and inside an APK.
    char *text = LoadFileText(mtl_path);
    if (!text) return 0;

    int count = 0;
    char current_name[64] = {0};
    char line[256];
    const char *p = text;

    while (*p && count < max_entries) {
        // Collect one line
        int ll = 0;
        while (*p && *p != '\n' && ll < (int)sizeof(line) - 1)
            line[ll++] = *p++;
        if (*p == '\n') p++;
        while (ll > 0 && (line[ll-1] == '\r' || line[ll-1] == ' '))
            ll--;
        line[ll] = '\0';

        if (strncmp(line, "newmtl ", 7) == 0) {
            snprintf(current_name, sizeof(current_name), "%s", line + 7);
        } else if (strncmp(line, "Kd ", 3) == 0 && current_name[0]) {
            float r = 0, g = 0, b = 0;
            if (sscanf(line + 3, "%f %f %f", &r, &g, &b) == 3) {
                mtl_entry_t *e = &entries[count];
                snprintf(e->name, sizeof(e->name), "%s", current_name);
                e->kd = (Color){
                    (unsigned char)(r * 255.0f),
                    (unsigned char)(g * 255.0f),
                    (unsigned char)(b * 255.0f),
                    255
                };
                e->role = classify_material_name(current_name);
                count++;
            }
            current_name[0] = '\0';
        }
    }

    UnloadFileText(text);
    return count;
}

// ── Material remapping ──────────────────────────────────────────────────────
// Two-pass: name-based matching first, color heuristic fallback for legacy models.
static void remap_materials(vehicle_t *v) {
    v->red_material_idx = -1;
    v->green_material_idx = -1;
    v->fore_material_idx = -1;
    v->aft_material_idx = -1;

    // Build MTL path from model path
    char model_path[512];
    asset_path(vehicle_models[v->model_idx].path, model_path, sizeof(model_path));

    // Pass 1: name-based matching via MTL pre-parse
    mtl_entry_t mtl_entries[MTL_MAX_ENTRIES];
    int mtl_count = parse_mtl_names(model_path, mtl_entries, MTL_MAX_ENTRIES);
    bool name_matched = false;

    if (mtl_count > 0) {
        printf("  MTL parse: %d entries\n", mtl_count);
        for (int m = 0; m < mtl_count; m++)
            printf("    MTL[%d] '%s' kd=(%d,%d,%d) role=%d\n",
                   m, mtl_entries[m].name, mtl_entries[m].kd.r,
                   mtl_entries[m].kd.g, mtl_entries[m].kd.b, mtl_entries[m].role);
        for (int i = 0; i < v->model.materialCount; i++) {
            Color mc = v->model.materials[i].maps[MATERIAL_MAP_DIFFUSE].color;
            printf("  Raylib mat[%d] color=(%d,%d,%d)", i, mc.r, mc.g, mc.b);
            bool found = false;
            // Find MTL entry matching this material's diffuse color
            for (int m = 0; m < mtl_count; m++) {
                if (mc.r == mtl_entries[m].kd.r &&
                    mc.g == mtl_entries[m].kd.g &&
                    mc.b == mtl_entries[m].kd.b) {
                    mat_role_t role = mtl_entries[m].role;
                    if (v->material_roles) v->material_roles[i] = role;
                    switch (role) {
                        case MAT_ROLE_PORT:      v->red_material_idx = i; break;
                        case MAT_ROLE_STARBOARD: v->green_material_idx = i; break;
                        case MAT_ROLE_FORE:      v->fore_material_idx = i; break;
                        case MAT_ROLE_AFT:       v->aft_material_idx = i; break;
                        default: break;
                    }
                    name_matched = true;
                    found = true;
                    printf(" -> '%s' role=%d", mtl_entries[m].name, role);
                    break;
                }
            }
            if (!found) printf(" -> NO MATCH");
            printf("\n");
        }
    }

    // Pass 2: color heuristic fallback for legacy models
    if (!name_matched) {
        for (int i = 0; i < v->model.materialCount; i++) {
            Color *c = &v->model.materials[i].maps[MATERIAL_MAP_DIFFUSE].color;
            if (c->r > 200 && c->g > 100 && c->b < 100) {
                *c = (Color){ 255, 200, 50, 255 };
                v->fore_material_idx = i;
                if (v->material_roles) v->material_roles[i] = MAT_ROLE_FORE;
            } else if (c->b > 200 && c->r > 100 && c->g < 100) {
                *c = (Color){ 160, 60, 255, 255 };
                v->aft_material_idx = i;
                if (v->material_roles) v->material_roles[i] = MAT_ROLE_AFT;
            } else if (c->g > 200 && c->r < 100 && c->b < 100) {
                *c = (Color){ 41, 255, 79, 255 };
                v->green_material_idx = i;
                if (v->material_roles) v->material_roles[i] = MAT_ROLE_STARBOARD;
            } else if (c->r > 100 && c->g < 50 && c->b < 50) {
                *c = (Color){ 204, 33, 33, 255 };
                v->red_material_idx = i;
                if (v->material_roles) v->material_roles[i] = MAT_ROLE_PORT;
            } else if (c->b > 100 && c->r < 50) {
                *c = (Color){ 39, 47, 197, 255 };
                if (v->material_roles) v->material_roles[i] = MAT_ROLE_BODY;
            } else if (c->r > 60 && c->r < 140 && c->g > 60 && c->g < 140) {
                *c = (Color){ 80, 117, 162, 255 };
                if (v->material_roles) v->material_roles[i] = MAT_ROLE_PROP;
            } else if (c->r < 20 && c->g < 20 && c->b < 20) {
                *c = (Color){ 14, 31, 47, 255 };
                if (v->material_roles) v->material_roles[i] = MAT_ROLE_BODY;
            }
        }
    }

    // Assign lighting shader to all materials
    if (v->lighting_shader.id > 0) {
        for (int i = 0; i < v->model.materialCount; i++) {
            v->model.materials[i].shader = v->lighting_shader;
        }
    }
}

// ── Runtime mesh mirroring ──────────────────────────────────────────────────

// Duplicate a mesh with one axis negated, normals flipped, winding reversed.
static Mesh duplicate_mesh_mirrored(Mesh src, int axis) {
    // axis: 0=X, 2=Z
    Mesh dst = {0};
    dst.vertexCount = src.vertexCount;
    dst.triangleCount = src.triangleCount;

    // Vertices — negate the specified axis
    if (src.vertices) {
        dst.vertices = (float *)RL_MALLOC(src.vertexCount * 3 * sizeof(float));
        memcpy(dst.vertices, src.vertices, src.vertexCount * 3 * sizeof(float));
        for (int i = 0; i < src.vertexCount; i++)
            dst.vertices[i * 3 + axis] = -dst.vertices[i * 3 + axis];
    }

    // Normals — negate the same axis
    if (src.normals) {
        dst.normals = (float *)RL_MALLOC(src.vertexCount * 3 * sizeof(float));
        memcpy(dst.normals, src.normals, src.vertexCount * 3 * sizeof(float));
        for (int i = 0; i < src.vertexCount; i++)
            dst.normals[i * 3 + axis] = -dst.normals[i * 3 + axis];
    }

    // Texcoords — unchanged
    if (src.texcoords) {
        dst.texcoords = (float *)RL_MALLOC(src.vertexCount * 2 * sizeof(float));
        memcpy(dst.texcoords, src.texcoords, src.vertexCount * 2 * sizeof(float));
    }

    // Colors — unchanged
    if (src.colors) {
        dst.colors = (unsigned char *)RL_MALLOC(src.vertexCount * 4);
        memcpy(dst.colors, src.colors, src.vertexCount * 4);
    }

    // Indices — reverse winding
    if (src.indices) {
        dst.indices = (unsigned short *)RL_MALLOC(src.triangleCount * 3 * sizeof(unsigned short));
        for (int t = 0; t < src.triangleCount; t++) {
            dst.indices[t * 3 + 0] = src.indices[t * 3 + 0];
            dst.indices[t * 3 + 1] = src.indices[t * 3 + 2];
            dst.indices[t * 3 + 2] = src.indices[t * 3 + 1];
        }
    } else {
        // Non-indexed: swap vertices within each triangle triple
        for (int t = 0; t < src.triangleCount; t++) {
            int b = t * 3;
            for (int c = 0; c < 3; c++) {
                float tmp = dst.vertices[(b + 1) * 3 + c];
                dst.vertices[(b + 1) * 3 + c] = dst.vertices[(b + 2) * 3 + c];
                dst.vertices[(b + 2) * 3 + c] = tmp;
            }
            if (dst.normals) {
                for (int c = 0; c < 3; c++) {
                    float tmp = dst.normals[(b + 1) * 3 + c];
                    dst.normals[(b + 1) * 3 + c] = dst.normals[(b + 2) * 3 + c];
                    dst.normals[(b + 2) * 3 + c] = tmp;
                }
            }
            if (dst.texcoords) {
                for (int c = 0; c < 2; c++) {
                    float tmp = dst.texcoords[(b + 1) * 2 + c];
                    dst.texcoords[(b + 1) * 2 + c] = dst.texcoords[(b + 2) * 2 + c];
                    dst.texcoords[(b + 2) * 2 + c] = tmp;
                }
            }
        }
    }

    UploadMesh(&dst, false);
    return dst;
}

// Get the counterpart role for mirroring
static mat_role_t mirror_role_x(mat_role_t role) {
    if (role == MAT_ROLE_PORT) return MAT_ROLE_STARBOARD;
    if (role == MAT_ROLE_STARBOARD) return MAT_ROLE_PORT;
    return role;
}

static mat_role_t mirror_role_z(mat_role_t role) {
    if (role == MAT_ROLE_FORE) return MAT_ROLE_AFT;
    if (role == MAT_ROLE_AFT) return MAT_ROLE_FORE;
    return role;
}

// Mirror model along an axis. No new materials created — uses per-mesh role overrides.
static void mirror_model_axis(vehicle_t *v, int axis,
                               mat_role_t (*role_swap)(mat_role_t)) {
    Model *model = &v->model;
    int orig_count = model->meshCount;
    int new_count = orig_count * 2;

    // Expand mesh arrays
    model->meshes = (Mesh *)RL_REALLOC(model->meshes, new_count * sizeof(Mesh));
    model->meshMaterial = (int *)RL_REALLOC(model->meshMaterial, new_count * sizeof(int));

    // Expand mesh_roles
    v->mesh_roles = (mat_role_t *)realloc(v->mesh_roles, new_count * sizeof(mat_role_t));

    for (int i = 0; i < orig_count; i++) {
        model->meshes[orig_count + i] = duplicate_mesh_mirrored(model->meshes[i], axis);
        model->meshMaterial[orig_count + i] = model->meshMaterial[i]; // same material

        // Mirrored mesh gets swapped role
        int orig_mat = model->meshMaterial[i];
        mat_role_t orig_role = v->mesh_roles[i];
        v->mesh_roles[orig_count + i] = role_swap(orig_role);
    }

    model->meshCount = new_count;
    v->mesh_roles_count = new_count;
}

// ── Model loading ───────────────────────────────────────────────────────────
void vehicle_load_model(vehicle_t *v, int model_idx) {
    // Clamp to valid range
    if (model_idx < 0 || model_idx >= vehicle_model_count)
        model_idx = 0;

    // Unload previous model if loaded.
    // Reset material shaders to default first — UnloadModel calls UnloadMaterial
    // which destroys any non-default shader. Our shared lighting_shader would be
    // deleted, hanging the GPU on subsequent draws.
    if (v->model.meshCount > 0) {
        for (int i = 0; i < v->model.materialCount; i++)
            v->model.materials[i].shader.id = rlGetShaderIdDefault();
        UnloadModel(v->model);
    }

    // Free previous material_roles if reloading
    if (v->material_roles) {
        free(v->material_roles);
        v->material_roles = NULL;
    }

    const vehicle_model_info_t *info = &vehicle_models[model_idx];
    v->model_idx = model_idx;
    v->model_scale = info->scale;
    v->roll_offset_deg = info->roll_offset_deg;
    v->pitch_offset_deg = info->pitch_offset_deg;
    v->yaw_offset_deg = info->yaw_offset_deg;

    char model_path[512];
    asset_path(info->path, model_path, sizeof(model_path));
    v->model = LoadModel(model_path);
    if (v->model.meshCount == 0)
        printf("Warning: failed to load model %s\n", info->path);

    // Allocate material roles array
    v->material_roles = (mat_role_t *)calloc(v->model.materialCount, sizeof(mat_role_t));

    remap_materials(v);

    // Initialize per-mesh roles from material roles
    free(v->mesh_roles);
    v->mesh_roles = (mat_role_t *)calloc(v->model.meshCount, sizeof(mat_role_t));
    v->mesh_roles_count = v->model.meshCount;
    for (int i = 0; i < v->model.meshCount; i++) {
        int mat = v->model.meshMaterial[i];
        v->mesh_roles[i] = v->material_roles[mat];
    }

    // Runtime mirroring — no new materials, uses per-mesh role overrides
    if (info->mirror_axes >= 1)
        mirror_model_axis(v, 0, mirror_role_x);
    if (info->mirror_axes >= 2)
        mirror_model_axis(v, 2, mirror_role_z);

    // Debug prints removed
    printf("Model: %s\n", info->name);
}

void vehicle_cycle_model(vehicle_t *v) {
    model_group_t group = v->model_group;
    int start = v->model_idx;
    int next = start;
    do {
        next = (next + 1) % vehicle_model_count;
    } while (vehicle_models[next].group != group && next != start);
    if (next != start) {
        vehicle_load_model(v, next);
    }
}

void vehicle_set_type(vehicle_t *v, uint8_t mav_type) {
    model_group_t group;
    int default_model;

    switch (mav_type) {
        case 2:  // MAV_TYPE_QUADROTOR
            group = GROUP_QUAD;
            default_model = MODEL_QUADROTOR;
            break;
        case 13: // MAV_TYPE_HEXAROTOR
        case 14: // MAV_TYPE_OCTOROTOR
            group = GROUP_HEX;
            default_model = MODEL_HEXAROTOR;
            break;
        case 1:  // MAV_TYPE_FIXED_WING
            group = GROUP_FIXED_WING;
            default_model = MODEL_FIXEDWING;
            break;
        case 19: // MAV_TYPE_VTOL_TAILSITTER_DUOROTOR
        case 20: // MAV_TYPE_VTOL_TAILSITTER_QUADROTOR
        case 23: // MAV_TYPE_VTOL_TAILSITTER
            group = GROUP_TAILSITTER;
            default_model = MODEL_TAILSITTER;
            break;
        case 21: // MAV_TYPE_VTOL_TILTROTOR
        case 22: // MAV_TYPE_VTOL_FIXEDROTOR
            group = GROUP_VTOL;
            default_model = MODEL_VTOL;
            break;
        case 10: // MAV_TYPE_GROUND_ROVER
        case 11: // MAV_TYPE_SURFACE_BOAT
            group = GROUP_ROVER;
            default_model = MODEL_ROVER;
            break;
        case 12: // MAV_TYPE_SUBMARINE
            group = GROUP_ROV;
            default_model = MODEL_ROV;
            break;
        default:
            group = GROUP_QUAD;
            default_model = MODEL_QUADROTOR;
            break;
    }

    v->model_group = group;
    if (v->model_idx != default_model) {
        vehicle_load_model(v, default_model);
    }
}

// ── Thermal palette (per-theme) ─────────────────────────────────────────────
// heat_to_color removed — use theme_heat_color(theme, heat, alpha) instead

// ── Init / update / draw ────────────────────────────────────────────────────
static void vehicle_init_common(vehicle_t *v, int model_idx, Shader lighting_shader, int capacity) {
    memset(v, 0, sizeof(*v));
    v->position = (Vector3){0};
    v->rotation = QuaternionIdentity();
    v->model_idx = model_idx;
    v->model_group = vehicle_models[model_idx].group;
    v->red_material_idx = -1;
    v->green_material_idx = -1;
    v->fore_material_idx = -1;
    v->aft_material_idx = -1;
    v->color = WHITE;
    v->trail = (Vector3 *)calloc(capacity, sizeof(Vector3));
    v->trail_roll = (float *)calloc(capacity, sizeof(float));
    v->trail_fwd = (float *)calloc(capacity, sizeof(float));
    v->trail_lat = (float *)calloc(capacity, sizeof(float));
    v->trail_vert = (float *)calloc(capacity, sizeof(float));
    v->trail_turn = (float *)calloc(capacity, sizeof(float));
    v->trail_speed = (float *)calloc(capacity, sizeof(float));
    v->trail_time = (float *)calloc(capacity, sizeof(float));
    v->trail_capacity = capacity;
    v->trail_count = 0;
    v->trail_head = 0;
    v->trail_timer = 0.0f;
    v->trail_speed_max = 0.0f;

    v->lighting_shader = lighting_shader;
    v->loc_matNormal = -1;
    v->ghost_alpha = 1.0f;
    v->tint_by_id = false;
    v->loc_ghost_alpha = -1;
    if (lighting_shader.id > 0) {
        v->loc_matNormal = GetShaderLocation(lighting_shader, "matNormal");
        v->loc_ghost_alpha = GetShaderLocation(lighting_shader, "ghostAlpha");
        float one = 1.0f;
        SetShaderValue(lighting_shader, v->loc_ghost_alpha, &one, SHADER_UNIFORM_FLOAT);
    }

    vehicle_load_model(v, model_idx);
}

void vehicle_init(vehicle_t *v, int model_idx, Shader lighting_shader) {
    vehicle_init_common(v, model_idx, lighting_shader, TRAIL_MAX);
}

void vehicle_init_ex(vehicle_t *v, int model_idx, Shader lighting_shader, int trail_capacity) {
    vehicle_init_common(v, model_idx, lighting_shader, trail_capacity);
}

void vehicle_update(vehicle_t *v, const hil_state_t *state, const home_position_t *home) {
    if (!state->valid) { v->heading_valid = false; return; }
    // a position of exactly 0, 0 is a frame with no reference yet, not a place
    if (state->lat == 0 && state->lon == 0) return;

    double lat = state->lat * 1e-7 * (M_PI / 180.0);
    double lon = state->lon * 1e-7 * (M_PI / 180.0);
    double alt = state->alt * 1e-3;

    if (!v->origin_set) {
        // Wait for HOME_POSITION so we get the correct ground altitude.
        // Fall back to current altitude after ~1 second (20 HIL updates at 22Hz).
        v->origin_wait_count++;
        if (home && home->valid && (lat != 0.0 || lon != 0.0)) {
            // Latch the origin to HOME (the takeoff/ground point), not the current
            // sample. Otherwise reconnecting to a live session mid-flight latches the
            // airborne position as the origin and the vehicle renders on the floor.
            v->lat0 = home->lat * 1e-7 * (M_PI / 180.0);
            v->lon0 = home->lon * 1e-7 * (M_PI / 180.0);
            v->alt0 = home->alt * 1e-3;
            v->origin_set = true;

        } else if (v->origin_wait_count > 20) {
            v->lat0 = lat;
            v->lon0 = lon;
            v->alt0 = alt;
            v->origin_set = true;

        } else {
            return;  // skip this update, wait for home
        }
    }

    v->active = true;

    // Local NED position relative to origin
    double jmav_x = EARTH_RADIUS * (lat - v->lat0);                // North
    double jmav_y = EARTH_RADIUS * (lon - v->lon0) * cos(v->lat0); // East
    // Prefer telemetry's "above home" altitude when present (GLOBAL_POSITION_INT). It is
    // correct regardless of the latched origin, so reconnecting mid-flight no longer renders
    // the vehicle on the floor. HIL (no relative_alt) falls back to MSL minus the origin.
    double jmav_z = state->relative_alt_valid
        ? state->relative_alt * 1e-3
        : alt - v->alt0;                                             // Up

    // NED frame → Raylib (X=right, Y=up, Z=back) + grid deconfliction offset
    v->position.x = (float)jmav_y + v->grid_offset.x;
    v->position.y = (float)jmav_z + v->grid_offset.y;
    if (v->position.y < 0.0f) v->position.y = 0.0f;
    v->position.z = (float)(-jmav_x) + v->grid_offset.z;

    // MAVLink quaternion: w,x,y,z in NED frame → Raylib
    float qw = state->quaternion[0];
    float qx = state->quaternion[1];
    float qy = state->quaternion[2];
    float qz = state->quaternion[3];

    v->rotation.w = qw;
    v->rotation.x = qy;
    v->rotation.y = -qz;
    v->rotation.z = -qx;

    // fixed wing flight is the reported VTOL mode, or the vehicle type when there is none
    bool fixed_wing = v->vtol_state ? v->vtol_state == 4 : v->model_group == GROUP_FIXED_WING;
    float mix_step = GetFrameTime() / FW_MIX_S;
    v->fw_mix = fixed_wing ? fminf(v->fw_mix + mix_step, 1.0f) : fmaxf(v->fw_mix - mix_step, 0.0f);
    v->mode_flash = fmaxf(v->mode_flash - GetFrameTime() / MODE_FLASH_S, 0.0f);

    // Derived telemetry from NED quaternion. A tailsitter's attitude is measured from its hover
    // stance, so in fixed wing flight the readouts turn 90 degrees of pitch to its cruise stance
    float nw = qw, nx = qx, ny = qy, nz = qz;
    if (v->model_group == GROUP_TAILSITTER && v->fw_mix > 0.0f) {
        float half = v->fw_mix * 45.0f * DEG2RAD, c = cosf(half), s = sinf(half);
        nw = qw * c - qy * s; nx = qx * c - qz * s; ny = qw * s + qy * c; nz = qx * s + qz * c;
    }
    if (nw < 0.0f) { nw = -nw; nx = -nx; ny = -ny; nz = -nz; }

    float prev_heading = v->heading_deg;
    float heading_rad = atan2f(2.0f * (nw * nz + nx * ny),
                               1.0f - 2.0f * (ny * ny + nz * nz));
    v->heading_deg = heading_rad * RAD2DEG;
    if (v->heading_deg < 0.0f) v->heading_deg += 360.0f;

    v->roll_deg = atan2f(2.0f * (nw * nx + ny * nz),
                         1.0f - 2.0f * (nx * nx + ny * ny)) * RAD2DEG;

    float sin_pitch = 2.0f * (nw * ny - nz * nx);
    if (sin_pitch > 1.0f) sin_pitch = 1.0f;
    if (sin_pitch < -1.0f) sin_pitch = -1.0f;
    v->pitch_deg = asinf(sin_pitch) * RAD2DEG;

    v->ground_speed = sqrtf((float)state->vx * state->vx +
                            (float)state->vy * state->vy) * 0.01f;
    v->vertical_speed = -state->vz * 0.01f;
    v->forward_speed = ((float)state->vx * cosf(heading_rad) +
                        (float)state->vy * sinf(heading_rad)) * 0.01f;
    v->lateral_speed = (-(float)state->vx * sinf(heading_rad) +
                        (float)state->vy * cosf(heading_rad)) * 0.01f;

    // Yaw rate from heading delta over replay time (frame time when live), low-passed.
    // A gap over a second is a seek, not motion.
    float dh = v->heading_deg - prev_heading;
    if (dh > 180.0f) dh -= 360.0f;
    if (dh < -180.0f) dh += 360.0f;
    bool has_clock = (v->current_time != 0.0f || v->yaw_rate_time != 0.0f);
    float dt = has_clock ? v->current_time - v->yaw_rate_time : GetFrameTime();
    v->yaw_rate_time = v->current_time;
    if (has_clock && dt == 0.0f) {
        // replay paused, hold the last rate
    } else if (!v->heading_valid || dt <= 0.0f || dt > 1.0f) {
        v->yaw_rate_deg = 0.0f;
    } else if (dt > 0.001f) {
        float k = dt / 0.3f;
        if (k > 1.0f) k = 1.0f;
        v->yaw_rate_deg += (dh / dt - v->yaw_rate_deg) * k;
    }
    // horizontal acceleration on the same clock, so it reads the same at any playback speed
    if (has_clock && dt == 0.0f) {
        // replay paused, hold the last value
    } else if (dt <= 0.0f || dt > 1.0f) {
        v->accel_fwd = v->accel_lat = 0.0f;
    } else if (dt > 0.001f) {
        float k = fminf(dt / ACCEL_TAU_S, 1.0f);
        v->accel_fwd += ((v->forward_speed - v->accel_prev_fwd) / dt - v->accel_fwd) * k;
        v->accel_lat += ((v->lateral_speed - v->accel_prev_lat) / dt - v->accel_lat) * k;
    }
    v->accel_prev_fwd = v->forward_speed; v->accel_prev_lat = v->lateral_speed;
    v->heading_valid = true;
    v->airspeed = state->ind_airspeed * 0.01f;
    v->altitude_rel = (float)(state->relative_alt_valid
        ? state->relative_alt * 1e-3
        : alt - v->alt0);

    // Adaptive trail sampling: record a point when direction changes (tight turns
    // get dense coverage) or after a max distance on straight runs (so they don't
    // go bare). Minimum distance gate prevents duplicate points when hovering.
    float dist_since = 0.0f;
    Vector3 cur_dir = {0};
    if (v->trail_count > 0) {
        int last = (v->trail_head - 1 + v->trail_capacity) % v->trail_capacity;
        float ddx = v->position.x - v->trail[last].x;
        float ddy = v->position.y - v->trail[last].y;
        float ddz = v->position.z - v->trail[last].z;
        dist_since = sqrtf(ddx*ddx + ddy*ddy + ddz*ddz);
        if (dist_since > 0.001f) {
            cur_dir = (Vector3){ ddx/dist_since, ddy/dist_since, ddz/dist_since };
        }
    }

    // Direction change: dot product < threshold means significant turn
    float dir_dot = 1.0f;
    if (v->trail_count > 1 && dist_since > 0.001f) {
        dir_dot = cur_dir.x * v->trail_last_dir.x +
                  cur_dir.y * v->trail_last_dir.y +
                  cur_dir.z * v->trail_last_dir.z;
    }

    // Sample triggers: dense on turns, sparse on straights. The timer runs on the replay clock, so a pause adds nothing.
    if (dt > 0.0f && dt <= 1.0f) v->trail_timer += dt;
    bool dir_trigger  = (dir_dot < 0.995f) && (dist_since >= TRAIL_DIST_INTERVAL);
    bool dist_trigger = (dist_since >= 0.5f);
    bool time_trigger = (v->trail_timer >= TRAIL_INTERVAL * 4.0f);

    if (dir_trigger || dist_trigger || time_trigger) {
        v->trail_timer = 0.0f;
        if (dist_since > 0.001f) v->trail_last_dir = cur_dir;
        v->trail[v->trail_head] = v->position;
        v->trail_roll[v->trail_head] = v->roll_deg;
        v->trail_fwd[v->trail_head] = v->forward_speed;
        v->trail_lat[v->trail_head] = v->lateral_speed;
        v->trail_vert[v->trail_head] = v->vertical_speed;
        v->trail_turn[v->trail_head] = v->yaw_rate_deg;
        v->trail_time[v->trail_head] = v->current_time;
        float spd = sqrtf(v->ground_speed * v->ground_speed +
                          v->vertical_speed * v->vertical_speed);
        v->trail_speed[v->trail_head] = spd;
        if (spd > v->trail_speed_max) v->trail_speed_max = spd;
        bool was_full = (v->trail_count >= v->trail_capacity);
        v->trail_head = (v->trail_head + 1) % v->trail_capacity;
        if (v->trail_count < v->trail_capacity) v->trail_count++;

        // Recompute max when buffer wraps (old peak may have scrolled out)
        if (was_full) {
            float mx = 0.0f;
            for (int i = 0; i < v->trail_count; i++)
                if (v->trail_speed[i] > mx) mx = v->trail_speed[i];
            v->trail_speed_max = mx;
        }
    }
}

// OBJ model: flat in XY, thin in Z (Z is model's up).
// Raylib: Y is up. Rotate +90° around X so model Z → Raylib Y,
// then apply per-model roll/pitch/yaw corrections.
static Matrix vehicle_base_rot(const vehicle_t *v) {
    return MatrixMultiply(
        MatrixMultiply(
            MatrixMultiply(
                MatrixRotateX(90.0f * DEG2RAD),
                MatrixRotateX(v->roll_offset_deg * DEG2RAD)),
            MatrixRotateZ(v->pitch_offset_deg * DEG2RAD)),
        MatrixRotateY(v->yaw_offset_deg * DEG2RAD));
}

float vehicle_model_radius(const vehicle_t *v) {
    float r2 = 0.0f;
    for (int i = 0; i < v->model.meshCount; i++) {
        const Mesh *mesh = &v->model.meshes[i];
        for (int j = 0; mesh->vertices && j < mesh->vertexCount; j++) {
            const float *p = &mesh->vertices[j * 3];
            float d = p[0] * p[0] + p[1] * p[1] + p[2] * p[2];
            if (d > r2) r2 = d;
        }
    }
    return sqrtf(r2) * v->model_scale;
}

float vehicle_chase_fit_distance(const vehicle_t *v, float px_per_m, float pitch,
                                 float aim_up, float width_px, float top_px) {
    if (width_px <= 0.0f) return 0.0f;
    Matrix m = MatrixMultiply(MatrixScale(v->model_scale, v->model_scale, v->model_scale),
                              vehicle_base_rot(v));
    float k = 2.0f * px_per_m / width_px, sp = sinf(pitch), cp = cosf(pitch);
    // each vertex needs the origin this deep to stay inside the width, which is how far it
    // sits toward the camera plus the depth its own sideways offset takes
    float depth = 0.0f, tall = 0.0f;
    for (int i = 0; i < v->model.meshCount; i++) {
        const Mesh *mesh = &v->model.meshes[i];
        for (int j = 0; mesh->vertices && j < mesh->vertexCount; j++) {
            const float *p = &mesh->vertices[j * 3];
            Vector3 c = Vector3Transform((Vector3){ p[0], p[1], p[2] }, m);
            float need = c.y * sp + c.z * cp + fabsf(c.x) * k;
            if (need > depth) depth = need;
            // the same for the height above screen center, top_px at most
            float rise = (c.y * cp - c.z * sp) * px_per_m + (c.y * sp + c.z * cp) * top_px;
            if (rise > tall) tall = rise;
        }
    }
    float by_width = depth / (1.0f + aim_up * sp);
    float by_height = top_px > 0.0f ? tall / (top_px * (1.0f + aim_up * sp) + aim_up * cp * px_per_m) : 0.0f;
    return fmaxf(by_width, by_height);
}

static void model_role_colors(const theme_t *theme, bool classic_colors, Color *role_colors) {
    if (classic_colors) {
        role_colors[MAT_ROLE_FORE] = theme->arm_classic_front;
        role_colors[MAT_ROLE_AFT]  = theme->arm_classic_back;
        role_colors[MAT_ROLE_PORT] = theme->arm_classic_side;
        role_colors[MAT_ROLE_STARBOARD] = theme->arm_classic_side;
    } else {
        role_colors[MAT_ROLE_FORE] = theme->arm_front;
        role_colors[MAT_ROLE_AFT]  = theme->arm_back;
        role_colors[MAT_ROLE_PORT] = theme->arm_port;
        role_colors[MAT_ROLE_STARBOARD] = theme->arm_starboard;
    }
    role_colors[MAT_ROLE_BODY]     = (Color){ 4, 4, 60, 255 };
    role_colors[MAT_ROLE_BODY_MID] = (Color){ 22, 22, 74, 255 };
    role_colors[MAT_ROLE_PROP]     = (Color){ 80, 117, 162, 255 };
    role_colors[MAT_ROLE_MOTOR]    = (Color){ 14, 20, 30, 255 };
}

static Matrix model_matrix(const vehicle_t *v, Matrix *rot_only) {
    Matrix scale = MatrixScale(v->model_scale, v->model_scale, v->model_scale);
    Matrix trans = MatrixTranslate(v->position.x, v->position.y, v->position.z);
    *rot_only = MatrixMultiply(vehicle_base_rot(v), QuaternionToMatrix(v->rotation));
    return MatrixMultiply(MatrixMultiply(scale, *rot_only), trans);
}

// ghosts and ID-tinted vehicles take a share of their assigned color
static Color model_tint_of(const vehicle_t *v) {
    Color c = WHITE;
    if (v->ghost_alpha < 1.0f || v->tint_by_id) {
        float t = v->tint_by_id ? 0.6f : 0.5f;
        c.r = (unsigned char)(255 * (1.0f - t) + v->color.r * t);
        c.g = (unsigned char)(255 * (1.0f - t) + v->color.g * t);
        c.b = (unsigned char)(255 * (1.0f - t) + v->color.b * t);
    }
    return c;
}

#define INSTANCE_MAX 256   // instances per model type in one call, the rest draw one at a time

static Shader instance_shader = {0};

void vehicle_set_instance_shader(Shader shader) { instance_shader = shader; }

void vehicle_draw_models_instanced(vehicle_t *vehicles, int count,
                                   const theme_t *theme, bool classic_colors) {
    Shader shader = instance_shader;
    static Matrix xf[INSTANCE_MAX];
    static Color tint[INSTANCE_MAX];
    static unsigned int tint_vbo = 0;
    int loc_tint = rlGetLocationAttrib(shader.id, "instanceTint");
    if (loc_tint < 0 || rlGetLocationAttrib(shader.id, "instanceTransform") < 0) return;
    Color role_colors[MAT_ROLE_COUNT] = {0};
    model_role_colors(theme, classic_colors, role_colors);

    bool any_ghost = false;
    for (int i = 0; i < count; i++)
        if (vehicles[i].active && vehicles[i].ghost_alpha < 1.0f) any_ghost = true;
    int min_n = any_ghost ? 1 : 2;

    // opaque vehicles first, then ghosts with depth writes off
    for (int pass = 0; pass < (any_ghost ? 2 : 1); pass++)
    for (int m = 0; m < vehicle_model_count; m++) {
        vehicle_t *first = NULL;
        int n = 0;
        for (int i = 0; i < count && n < INSTANCE_MAX; i++) {
            vehicle_t *v = &vehicles[i];
            if (!v->active || v->model_idx != m || (v->ghost_alpha < 1.0f) != (pass == 1)) continue;
            if (!first) first = v;
            Matrix rot_only;
            xf[n] = model_matrix(v, &rot_only);
            tint[n] = model_tint_of(v);
            tint[n++].a = (unsigned char)(255 * v->ghost_alpha);
            v->model_batched = true;
        }
        if (n < min_n) { if (first) first->model_batched = false; continue; }

        if (!tint_vbo) tint_vbo = rlLoadVertexBuffer(tint, sizeof(tint), true);
        else rlUpdateVertexBuffer(tint_vbo, tint, n * (int)sizeof(Color), 0);

        if (pass == 1) rlDisableDepthMask();
        // every vehicle of a type carries the same meshes, so the first one's stand for all
        for (int mi = 0; mi < first->model.meshCount; mi++) {
            Mesh mesh = first->model.meshes[mi];
            Material mat = first->model.materials[first->model.meshMaterial[mi]];
            mat.shader = shader;
            Color orig = mat.maps[MATERIAL_MAP_DIFFUSE].color;
            if (first->mesh_roles && mi < first->mesh_roles_count) {
                mat_role_t role = first->mesh_roles[mi];
                if (role > 0 && role < MAT_ROLE_COUNT) mat.maps[MATERIAL_MAP_DIFFUSE].color = role_colors[role];
            }
            rlEnableVertexArray(mesh.vaoId);
            rlEnableVertexBuffer(tint_vbo);
            rlSetVertexAttribute(loc_tint, 4, RL_UNSIGNED_BYTE, true, 0, 0);
            rlSetVertexAttributeDivisor(loc_tint, 1);
            rlEnableVertexAttribute(loc_tint);
            rlDisableVertexBuffer();
            rlDisableVertexArray();
            DrawMeshInstanced(mesh, mat, xf, n);
            mat.maps[MATERIAL_MAP_DIFFUSE].color = orig;
        }
        if (pass == 1) rlEnableDepthMask();
    }
}

void vehicle_draw(vehicle_t *v, const theme_t *theme, bool selected,
                  int trail_mode, bool show_ground_track, Vector3 cam_pos,
                  bool classic_colors) {
    // Per-mode arm recoloring: front/back arms match trail forward/backward colors
    // Compute role colors
    Color role_colors[MAT_ROLE_COUNT] = {0};
    model_role_colors(theme, classic_colors, role_colors);
    Matrix rot_only;
    v->model.transform = model_matrix(v, &rot_only);

    // Set normal matrix (rotation only, no scale/translation) before drawing
    if (v->loc_matNormal >= 0) {
        SetShaderValueMatrix(v->lighting_shader, v->loc_matNormal, rot_only);
    }

    // Set ghost alpha on shader
    if (v->loc_ghost_alpha >= 0) {
        SetShaderValue(v->lighting_shader, v->loc_ghost_alpha, &v->ghost_alpha, SHADER_UNIFORM_FLOAT);
    }

    if (v->ghost_alpha < 1.0f) rlDisableDepthMask();
    Color model_tint = model_tint_of(v);
    // Draw meshes individually with per-mesh role coloring
    bool batched = v->model_batched;
    v->model_batched = false;
    for (int mi = 0; !batched && mi < v->model.meshCount; mi++) {
        int mat_idx = v->model.meshMaterial[mi];
        Material mat = v->model.materials[mat_idx];

        // Apply tint
        Color orig = mat.maps[MATERIAL_MAP_DIFFUSE].color;
        mat.maps[MATERIAL_MAP_DIFFUSE].color = (Color){
            (unsigned char)(((int)orig.r * (int)model_tint.r) / 255),
            (unsigned char)(((int)orig.g * (int)model_tint.g) / 255),
            (unsigned char)(((int)orig.b * (int)model_tint.b) / 255),
            (unsigned char)(((int)orig.a * (int)model_tint.a) / 255),
        };

        // Override with role color if this mesh has a role
        if (v->mesh_roles && mi < v->mesh_roles_count) {
            mat_role_t role = v->mesh_roles[mi];
            if (role > 0 && role < MAT_ROLE_COUNT) {
                Color ac = role_colors[role];
                mat.maps[MATERIAL_MAP_DIFFUSE].color = (Color){
                    (unsigned char)(((int)ac.r * (int)model_tint.r) / 255),
                    (unsigned char)(((int)ac.g * (int)model_tint.g) / 255),
                    (unsigned char)(((int)ac.b * (int)model_tint.b) / 255),
                    (unsigned char)(((int)ac.a * (int)model_tint.a) / 255),
                };
            }
        }

        DrawMesh(v->model.meshes[mi], mat, v->model.transform);
    }
    if (v->ghost_alpha < 1.0f) rlEnableDepthMask();

    // Draw path trail (mode 1), speed ribbon (mode 2), or drone color (mode 3)
    if (trail_mode > 0 && v->trail_count > 1 && trail_shader_ready())
        draw_trail_buffered(v, theme, cam_pos, trail_mode);

    // Ground projection (shadow / ring) at Y=0
    if (show_ground_track && v->position.y > 0.1f) {

        Vector3 ground = { v->position.x, 0.02f, v->position.z };
        float radius = 1.0f + v->position.y * 0.1f;
        if (radius > 5.0f) radius = 5.0f;

        // Dotted vertical drop line
        float dash = 0.08f;
        float gap = 0.12f;
        Color drop;

        Color fill_col = theme->ground_track_fill;
        Color edge_col = theme->ground_track_edge;
        drop = theme->ground_track_shadow;

        // Filled disc: concentric rings when close, cylinder when far
        float dx = cam_pos.x - ground.x;
        float dy = cam_pos.y - ground.y;
        float dz = cam_pos.z - ground.z;
        float cam_dist = sqrtf(dx*dx + dy*dy + dz*dz);
        if (cam_dist < 40.0f) {
            for (float r = 0.05f; r <= radius; r += 0.05f) {
                DrawCircle3D(ground, r, (Vector3){1, 0, 0}, 90.0f, fill_col);
            }
        } else {
            Vector3 cyl_pos = { ground.x, 0.01f, ground.z };
            DrawCylinder(cyl_pos, radius, radius, 0.25f, 36, fill_col);
        }
        DrawCircle3D(ground, radius, (Vector3){1, 0, 0}, 90.0f, edge_col);

        // Targeting cross
        float cs = radius * 0.5f;
        DrawLine3D((Vector3){ ground.x - cs, ground.y, ground.z },
                   (Vector3){ ground.x + cs, ground.y, ground.z }, edge_col);
        DrawLine3D((Vector3){ ground.x, ground.y, ground.z - cs },
                   (Vector3){ ground.x, ground.y, ground.z + cs }, edge_col);

        float y_top = v->position.y;
        float y_bot = 0.02f;
        float y = y_top;
        rlSetLineWidth(2.5f);
        while (y > y_bot) {
            float y_end = y - dash;
            if (y_end < y_bot) y_end = y_bot;
            DrawLine3D((Vector3){ v->position.x, y, v->position.z },
                       (Vector3){ v->position.x, y_end, v->position.z }, drop);
            y -= dash + gap;
        }
    }

    // No restore needed — we drew with local Material copies, not modifying model.materials
}

void vehicle_reset_trail(vehicle_t *v) {
    v->trail_count = 0;
    v->trail_head = 0;
    v->trail_timer = 0.0f;
    v->trail_speed_max = 0.0f;
    v->yaw_rate_deg = 0.0f;
    v->heading_valid = false;
}

void vehicle_truncate_trail(vehicle_t *v, float time_s) {
    if (v->trail_count == 0) return;

    int keep = 0;
    if (v->trail_count <= v->trail_capacity) {
        int start = (v->trail_head - v->trail_count + v->trail_capacity) % v->trail_capacity;
        for (int i = 0; i < v->trail_count; i++) {
            int idx = (start + i) % v->trail_capacity;
            if (v->trail_time[idx] <= time_s + 0.001f)
                keep = i + 1;
            else
                break;
        }
    }

    if (keep < v->trail_count) {
        int start = (v->trail_head - v->trail_count + v->trail_capacity) % v->trail_capacity;
        v->trail_count = keep;
        v->trail_head = (start + keep) % v->trail_capacity;
        v->trail_timer = 0.0f;

        float mx = 0.0f;
        for (int i = 0; i < v->trail_count; i++) {
            int idx = (start + i) % v->trail_capacity;
            if (v->trail_speed[idx] > mx) mx = v->trail_speed[idx];
        }
        v->trail_speed_max = mx;
    }
}

Color vehicle_marker_color(float roll, float fwd, float lat, float vert, float turn, float speed,
                           float speed_max, const theme_t *theme, int trail_mode,
                           Color drone_color) {
    if (trail_mode == 3) {
        return drone_color;
    }
    if (trail_mode == 2) {
        float ms = speed_max > 1.0f ? speed_max : 1.0f;
        float heat = speed / ms;
        if (heat > 1.0f) heat = 1.0f;
        if (heat < 0.0f) heat = 0.0f;
        return theme_heat_color(theme, heat, 255);
    }

    // Base is the six direction slots mixed like light on a dark ground and like ink on a light one,
    // so a hover sits near white or near black per theme
    Color slots[6] = { theme->trail_forward, theme->trail_backward, theme->trail_climb,
                       theme->trail_descend, theme->trail_roll_pos, theme->trail_roll_neg };
    bool ink = theme->ground.r + theme->ground.g + theme->ground.b > 382;
    float br = 0.0f, bg = 0.0f, bb = 0.0f;
    for (int i = 0; i < 6; i++) {
        br += ink ? 255 - slots[i].r : slots[i].r;
        bg += ink ? 255 - slots[i].g : slots[i].g;
        bb += ink ? 255 - slots[i].b : slots[i].b;
    }
    if (br > 255.0f) br = 255.0f;
    if (bg > 255.0f) bg = 255.0f;
    if (bb > 255.0f) bb = 255.0f;
    if (ink) { br = 255.0f - br; bg = 255.0f - bg; bb = 255.0f - bb; }

    // Three translation axes on one scale, sign picks the slot, weights average
    float axis[3] = { fwd, lat, vert };
    Color pos[3]  = { theme->trail_forward,  theme->trail_roll_pos, theme->trail_climb };
    Color neg[3]  = { theme->trail_backward, theme->trail_roll_neg, theme->trail_descend };
    float cr = 0.0f, cg = 0.0f, cb = 0.0f, wsum = 0.0f;
    for (int i = 0; i < 3; i++) {
        float w = fabsf(axis[i]) / TRAIL_SPEED_FULL;
        if (w > 1.0f) w = 1.0f;
        Color c = axis[i] >= 0.0f ? pos[i] : neg[i];
        cr += w * c.r; cg += w * c.g; cb += w * c.b;
        wsum += w;
    }
    if (wsum < 1.0f) {
        cr += (1.0f - wsum) * br; cg += (1.0f - wsum) * bg; cb += (1.0f - wsum) * bb;
    } else {
        cr /= wsum; cg /= wsum; cb /= wsum;
    }

    // Bank and yaw rate share the port and starboard colors, 15 deg or 20 deg/s is full
    float roll_t = roll / 15.0f + turn / 20.0f;
    if (roll_t > 1.0f) roll_t = 1.0f;
    if (roll_t < -1.0f) roll_t = -1.0f;
    if (roll_t > 0.0f) {
        cr += (theme->trail_roll_pos.r - cr) * roll_t * 0.7f;
        cg += (theme->trail_roll_pos.g - cg) * roll_t * 0.7f;
        cb += (theme->trail_roll_pos.b - cb) * roll_t * 0.7f;
    } else if (roll_t < 0.0f) {
        float rt = -roll_t;
        cr += (theme->trail_roll_neg.r - cr) * rt * 0.7f;
        cg += (theme->trail_roll_neg.g - cg) * rt * 0.7f;
        cb += (theme->trail_roll_neg.b - cb) * rt * 0.7f;
    }

    return (Color){
        (unsigned char)(cr > 255 ? 255 : (cr < 0 ? 0 : cr)),
        (unsigned char)(cg > 255 ? 255 : (cg < 0 ? 0 : cg)),
        (unsigned char)(cb > 255 ? 255 : (cb < 0 ? 0 : cb)),
        255
    };
}

void vehicle_draw_markers(Vector3 *positions, char labels[][48], int count,
                          int current_marker, Vector3 cam_pos, Camera3D camera,
                          float *m_roll, float *m_fwd, float *m_lat, float *m_vert, float *m_turn,
                          float *m_speed, float speed_max, const theme_t *theme,
                          int trail_mode, marker_type_t type, Color drone_color) {
    (void)labels;
    bool is_system = (type == MARKER_SYSTEM);

    for (int i = 0; i < count; i++) {
        Vector3 p = positions[i];
        float dx = p.x - cam_pos.x, dy = p.y - cam_pos.y, dz = p.z - cam_pos.z;
        float dist = sqrtf(dx*dx + dy*dy + dz*dz);
        float base = 0.05f + dist * 0.001f;
        // System markers use larger cube size; user markers use sphere radius directly
        float size = is_system ? base * 2.0f * 0.9f : base;

        bool is_current = (i == current_marker);

        Color col = vehicle_marker_color(m_roll[i], m_fwd[i], m_lat[i], m_vert[i], m_turn[i], m_speed[i],
                                         speed_max, theme, trail_mode, drone_color);

        if (is_current) {
            if (theme->thick_trails) {
                col.r = (unsigned char)(col.r * 0.55f);
                col.g = (unsigned char)(col.g * 0.55f);
                col.b = (unsigned char)(col.b * 0.55f);
            } else {
                col.r = (unsigned char)(col.r + (230 - col.r) * 0.7f);
                col.g = (unsigned char)(col.g + (230 - col.g) * 0.7f);
                col.b = (unsigned char)(col.b + (230 - col.b) * 0.7f);
            }
        }
        col.a = is_current ? 240 : 210;

        if (is_system) {
            float cs = is_current ? size * 1.4f : size;
            DrawCube(p, cs, cs, cs, col);
            DrawLine3D(p, (Vector3){p.x, 0.0f, p.z}, (Color){col.r, col.g, col.b, 60});

            if (is_current) {
                Vector3 fwd = Vector3Normalize(Vector3Subtract(cam_pos, p));
                Vector3 up = {0, 1, 0};
                Vector3 right = Vector3Normalize(Vector3CrossProduct(up, fwd));
                Vector3 cam_up = Vector3CrossProduct(fwd, right);
                float sq = size * 2.5f;
                Color sq_col = {col.r, col.g, col.b, 200};

                Vector3 tl = {p.x + (-right.x + cam_up.x) * sq, p.y + (-right.y + cam_up.y) * sq, p.z + (-right.z + cam_up.z) * sq};
                Vector3 tr = {p.x + ( right.x + cam_up.x) * sq, p.y + ( right.y + cam_up.y) * sq, p.z + ( right.z + cam_up.z) * sq};
                Vector3 br = {p.x + ( right.x - cam_up.x) * sq, p.y + ( right.y - cam_up.y) * sq, p.z + ( right.z - cam_up.z) * sq};
                Vector3 bl = {p.x + (-right.x - cam_up.x) * sq, p.y + (-right.y - cam_up.y) * sq, p.z + (-right.z - cam_up.z) * sq};

                DrawLine3D(tl, tr, sq_col);
                DrawLine3D(tr, br, sq_col);
                DrawLine3D(br, bl, sq_col);
                DrawLine3D(bl, tl, sq_col);
            }
        } else {
            DrawSphere(p, is_current ? size * 1.4f : size, col);
            DrawLine3D(p, (Vector3){p.x, 0.0f, p.z}, (Color){col.r, col.g, col.b, 80});

            if (is_current) {
                float ring_r = size * 2.5f;
                Color ring_col = {col.r, col.g, col.b, 200};
                DrawCircle3D(p, ring_r, Vector3Subtract(cam_pos, p), 0.0f, ring_col);
            }
        }
    }
}

void vehicle_draw_marker_labels(Vector3 *positions, char labels[][48], int count,
                                int current_marker, Vector3 cam_pos, Camera3D camera,
                                Font font_label, Font font_value,
                                float *m_roll, float *m_fwd, float *m_lat, float *m_vert, float *m_turn,
                                float *m_speed, float speed_max, const theme_t *theme,
                                int trail_mode, marker_type_t type, Color drone_color) {
    bool is_system = (type == MARKER_SYSTEM);
    Vector3 cam_fwd = Vector3Normalize(Vector3Subtract(camera.target, camera.position));

    float sh = (float)GetScreenHeight();
    float sw = (float)GetScreenWidth();
    float s = powf(sh / 720.0f, 0.7f);

    for (int i = 0; i < count; i++) {
        Vector3 p = positions[i];
        float dx = p.x - cam_pos.x, dy = p.y - cam_pos.y, dz = p.z - cam_pos.z;
        float dist = sqrtf(dx*dx + dy*dy + dz*dz);
        float base = 0.05f + dist * 0.001f;
        float size = is_system ? base * 2.0f * 0.9f : base;

        Vector3 to_marker = {dx, dy, dz};
        float dot = to_marker.x * cam_fwd.x + to_marker.y * cam_fwd.y + to_marker.z * cam_fwd.z;
        if (dot < 0.0f) continue;

        bool is_current = (i == current_marker);

        char display[64];
        if (is_system) {
            if (labels[i][0] != '\0')
                snprintf(display, sizeof(display), "S: %s", labels[i]);
            else
                snprintf(display, sizeof(display), "S%d", i + 1);
        } else {
            if (labels[i][0] != '\0')
                snprintf(display, sizeof(display), "%d: %s", i + 1, labels[i]);
            else
                snprintf(display, sizeof(display), "%d", i + 1);
        }

        Vector2 screen = GetWorldToScreen(
            (Vector3){p.x, p.y + size * 3.0f, p.z}, camera);

        if (screen.x < -50 || screen.x > sw + 50 ||
            screen.y < -50 || screen.y > sh + 50) continue;

        float fs = (is_current ? 18 : 15) * s;
        Vector2 tw = MeasureTextEx(font_value, display, fs, 0.5f);
        float pad_x = 8 * s, pad_y = 5 * s;

        float rx = screen.x - tw.x / 2 - pad_x;
        float ry = screen.y - tw.y / 2 - pad_y;
        float rw = tw.x + pad_x * 2;
        float rh = tw.y + pad_y * 2;

        Color text_col = vehicle_marker_color(m_roll[i], m_fwd[i], m_lat[i], m_vert[i], m_turn[i],
                                              m_speed[i], speed_max, theme, trail_mode,
                                              drone_color);
        if (is_current) {
            if (theme->thick_trails) {
                text_col.r = (unsigned char)(text_col.r * 0.55f);
                text_col.g = (unsigned char)(text_col.g * 0.55f);
                text_col.b = (unsigned char)(text_col.b * 0.55f);
            } else {
                text_col.r = (unsigned char)(text_col.r + (230 - text_col.r) * 0.7f);
                text_col.g = (unsigned char)(text_col.g + (230 - text_col.g) * 0.7f);
                text_col.b = (unsigned char)(text_col.b + (230 - text_col.b) * 0.7f);
            }
        }
        text_col.a = 255;

        Color label_bg = theme->hud_bg;
        Color label_border = theme->hud_border;

        DrawRectangleRounded(
            (Rectangle){rx, ry, rw, rh},
            0.3f, 6, label_bg);
        // Negative thickness keeps the border outside the rect (raylib 6 draws it inside).
        DrawRectangleRoundedLinesEx(
            (Rectangle){rx, ry, rw, rh},
            0.3f, 6, -1.0f, label_border);
        DrawTextEx(font_value, display,
                   (Vector2){screen.x - tw.x / 2, screen.y - tw.y / 2},
                   fs, 0.5f, text_col);
    }
}

void vehicle_set_ghost_alpha(vehicle_t *v, float alpha) {
    v->ghost_alpha = alpha;
}

/* Lerped trail sample at time t; *walk is a monotonic cursor. */
static Vector3 trail_sample_at_time(const vehicle_t *v, int start, float t, int *walk)
{
    int n = v->trail_count;
    int i = *walk;
    while (i + 2 < n && v->trail_time[(start + i + 1) % v->trail_capacity] < t) i++;
    *walk = i;
    int i0 = (start + i) % v->trail_capacity;
    int i1 = (start + i + 1) % v->trail_capacity;
    float t0 = v->trail_time[i0], t1 = v->trail_time[i1];
    float f = (t1 > t0) ? (t - t0) / (t1 - t0) : 0.0f;
    if (f < 0.0f) f = 0.0f;
    if (f > 1.0f) f = 1.0f;
    Vector3 p0 = v->trail[i0], p1 = v->trail[i1];
    return (Vector3){ p0.x + (p1.x - p0.x) * f,
                    p0.y + (p1.y - p0.y) * f,
                    p0.z + (p1.z - p0.z) * f };
}

#define CURTAIN_SEEK_BACK_S 0.5f   // s past the replay clock before a curtain start counts as a seek back
#define CURTAIN_MAX_M 200.0f       // m of flight a curtain covers before its oldest columns drop
static float s_curtain_t0 = 0.0f;
void vehicle_curtain_start(float t) { s_curtain_t0 = t; }

static Color curtain_color(const vehicle_t *v, int start, int walk, float speed_max,
                           const theme_t *theme, int mode)
{
    int i = (start + walk) % v->trail_capacity;
    return vehicle_marker_color(v->trail_roll[i], v->trail_fwd[i], v->trail_lat[i], v->trail_vert[i],
                                v->trail_turn[i], v->trail_speed[i], speed_max,
                                theme, mode, v->color);
}

static void curtain_emit(const vehicle_t *va, const vehicle_t *vb,
                         int start_a, int start_b,
                         float t_lo, float t_hi, float t_now, float span,
                         float t_first, float dt, Vector3 cam_pos,
                         const theme_t *theme, int trail_mode, const float *xf)
{
    // xf maps world x and z to the screen for a flat top-down curtain: cx, cy, origin x, origin z, scale
#define CURTAIN_V(p) do { \
        if (xf) rlVertex2f(xf[0] + ((p).x - xf[2]) * xf[4], xf[1] + ((p).z - xf[3]) * xf[4]); \
        else rlVertex3f((p).x, (p).y, (p).z); } while (0)
    // Each edge takes its drone's color in the trail mode. Speed shares one scale.
    int cmode = (trail_mode == 1 || trail_mode == 2) ? trail_mode : 3;
    float smax = va->trail_speed_max > vb->trail_speed_max
               ? va->trail_speed_max : vb->trail_speed_max;
    int walk_a = 0, walk_b = 0;
    float last_f = 0.0f;
    Vector3 pa0 = trail_sample_at_time(va, start_a, t_lo, &walk_a);
    Vector3 pb0 = trail_sample_at_time(vb, start_b, t_lo, &walk_b);
    Color ca0 = curtain_color(va, start_a, walk_a, smax, theme, cmode);
    Color cb0 = curtain_color(vb, start_b, walk_b, smax, theme, cmode);
    // a curtain younger than the newest trail point starts between that point and the drone
    bool young = t_lo > t_hi;
    if (young) {
        float u = (t_lo - t_hi) / (t_now - t_hi);
        pa0 = Vector3Lerp(pa0, va->position, u);
        pb0 = Vector3Lerp(pb0, vb->position, u);
    }
    float t = t_first;
    bool tip = young;
    rlBegin(RL_TRIANGLES);
    while (1) {
        // the last column sits on the two drones, so the edge moves with them every frame
        float f = tip ? 1.0f : (t - t_lo) / span;
        Vector3 pa1 = tip ? va->position : trail_sample_at_time(va, start_a, t, &walk_a);
        Vector3 pb1 = tip ? vb->position : trail_sample_at_time(vb, start_b, t, &walk_b);
        Color ca1 = tip ? ca0 : curtain_color(va, start_a, walk_a, smax, theme, cmode);
        Color cb1 = tip ? cb0 : curtain_color(vb, start_b, walk_b, smax, theme, cmode);

        // Alpha per column, not per quad, so the age fade is a ramp
        unsigned char aa0 = (unsigned char)(last_f * 160 * va->ghost_alpha);
        unsigned char ab0 = (unsigned char)(last_f * 160 * vb->ghost_alpha);
        unsigned char aa1 = (unsigned char)(f * 160 * va->ghost_alpha);
        unsigned char ab1 = (unsigned char)(f * 160 * vb->ghost_alpha);

        rlColor4ub(ca0.r, ca0.g, ca0.b, aa0);
        CURTAIN_V(pa0);
        rlColor4ub(cb0.r, cb0.g, cb0.b, ab0);
        CURTAIN_V(pb0);
        rlColor4ub(ca1.r, ca1.g, ca1.b, aa1);
        CURTAIN_V(pa1);

        rlColor4ub(cb0.r, cb0.g, cb0.b, ab0);
        CURTAIN_V(pb0);
        rlColor4ub(cb1.r, cb1.g, cb1.b, ab1);
        CURTAIN_V(pb1);
        rlColor4ub(ca1.r, ca1.g, ca1.b, aa1);
        CURTAIN_V(pa1);

        pa0 = pa1; pb0 = pb1; ca0 = ca1; cb0 = cb1; last_f = f;

        if (tip) break;
        if (t >= t_hi) { tip = true; continue; }
        int skip = xf ? 0 : trail_lod_skip(pa1, pb1, cam_pos);
        t += dt * (float)(1 + skip);
        if (t > t_hi) t = t_hi;
    }
    rlEnd();
#undef CURTAIN_V
}

// trail time where the newest max_m of flight begin
static float trail_time_back(const vehicle_t *v, int start, float max_m)
{
    float d = 0.0f;
    for (int i = v->trail_count - 1; i > 0; i--) {
        int i1 = (start + i) % v->trail_capacity, i0 = (start + i - 1) % v->trail_capacity;
        d += Vector3Distance(v->trail[i1], v->trail[i0]);
        if (d >= max_m) return v->trail_time[i0];
    }
    return v->trail_time[start];
}

static void curtain_draw(const vehicle_t *va, const vehicle_t *vb,
                         const theme_t *theme, Vector3 cam_pos, const float *xf) {
    if (va->trail_count < 2 || vb->trail_count < 2) return;

    int start_a = (va->trail_count < va->trail_capacity) ? 0 : va->trail_head;
    int start_b = (vb->trail_count < vb->trail_capacity) ? 0 : vb->trail_head;

    // Curtain columns span the time window both trails cover, so every
    // column connects the two drones at the same instant.
    float a_lo = va->trail_time[start_a];
    float a_hi = va->trail_time[(start_a + va->trail_count - 1) % va->trail_capacity];
    float b_lo = vb->trail_time[start_b];
    float b_hi = vb->trail_time[(start_b + vb->trail_count - 1) % vb->trail_capacity];
    float t_lo = (a_lo > b_lo) ? a_lo : b_lo;
    float t_hi = (a_hi < b_hi) ? a_hi : b_hi;
    // a start this far past the replay clock is a seek back, restart at the trail start
    if (s_curtain_t0 > fmaxf(va->current_time, vb->current_time) + CURTAIN_SEEK_BACK_S) s_curtain_t0 = t_lo;
    if (s_curtain_t0 > t_lo) t_lo = s_curtain_t0;
    // the curtain covers the newest stretch of flight, measured on the vehicle that flew farther
    float t_len = fmaxf(trail_time_back(va, start_a, CURTAIN_MAX_M), trail_time_back(vb, start_b, CURTAIN_MAX_M));
    if (t_len > t_lo) t_lo = t_len;
    // the curtain runs on from the newest trail points to where the two drones are now
    float t_now = fminf(va->current_time, vb->current_time);
    if (t_now < t_hi) t_now = t_hi;
    float span = t_now - t_lo;
    if (span < 0.001f) return;

    // Absolute time grid: existing columns never move as points arrive.
    const float dt = 0.025f;
    float t_first = ceilf(t_lo / dt) * dt;
    if (t_first > t_hi) t_first = t_hi;

    rlDrawRenderBatchActive();
    rlDisableBackfaceCulling();   // one winding, visible from both sides
    rlDisableDepthMask();
    curtain_emit(va, vb, start_a, start_b, t_lo, t_hi, t_now, span, t_first, dt, cam_pos,
                 theme, s_curtain_mode, xf);
    rlDrawRenderBatchActive();
    rlEnableBackfaceCulling();
    rlEnableDepthMask();
}

void vehicle_draw_correlation_curtain(
    const vehicle_t *va, const vehicle_t *vb,
    const theme_t *theme, Vector3 cam_pos) {
    curtain_draw(va, vb, theme, cam_pos, NULL);
}

void vehicle_draw_correlation_curtain_2d(
    const vehicle_t *va, const vehicle_t *vb, const theme_t *theme,
    Vector2 center, Vector3 origin, float scale) {
    float xf[5] = { center.x, center.y, origin.x, origin.z, scale };
    curtain_draw(va, vb, theme, (Vector3){0}, xf);
}

static void draw_fade_line(const vehicle_t *va, const vehicle_t *vb, Color ca, Color cb);

void vehicle_draw_correlation_line(
    const vehicle_t *va, const vehicle_t *vb) {
    draw_fade_line(va, vb, va->color, vb->color);
}

Color vehicle_formation_color(const vehicle_t *v, const theme_t *theme) {
    // trails off draws ID colors
    return vehicle_marker_color(v->roll_deg, v->forward_speed, v->lateral_speed, v->vertical_speed,
                                v->yaw_rate_deg, sqrtf(v->ground_speed * v->ground_speed +
                                                       v->vertical_speed * v->vertical_speed),
                                v->trail_speed_max, theme, s_curtain_mode == 0 ? 3 : s_curtain_mode, v->color);
}

static void draw_fade_line(const vehicle_t *va, const vehicle_t *vb, Color ca, Color cb) {
    // Offset to model center of mass (model origin is at bottom)
    float off_a = va->model_scale * 0.15f;
    float off_b = vb->model_scale * 0.15f;
    Vector3 pa = { va->position.x, va->position.y + off_a, va->position.z };
    Vector3 pb = { vb->position.x, vb->position.y + off_b, vb->position.z };

    Vector3 seg = { pb.x - pa.x, pb.y - pa.y, pb.z - pa.z };
    float seg_len = sqrtf(seg.x*seg.x + seg.y*seg.y + seg.z*seg.z);
    if (seg_len < 0.001f) return;

    Vector3 dir = { seg.x/seg_len, seg.y/seg_len, seg.z/seg_len };

    // Build two perpendicular vectors to form the cylinder cross-section
    Vector3 perp1, perp2;
    if (fabsf(dir.y) < 0.9f) {
        Vector3 up = {0, 1, 0};
        perp1 = (Vector3){ dir.y*up.z - dir.z*up.y,
                           dir.z*up.x - dir.x*up.z,
                           dir.x*up.y - dir.y*up.x };
    } else {
        Vector3 right = {1, 0, 0};
        perp1 = (Vector3){ dir.y*right.z - dir.z*right.y,
                           dir.z*right.x - dir.x*right.z,
                           dir.x*right.y - dir.y*right.x };
    }
    float p1len = sqrtf(perp1.x*perp1.x + perp1.y*perp1.y + perp1.z*perp1.z);
    perp1.x /= p1len; perp1.y /= p1len; perp1.z /= p1len;
    perp2 = (Vector3){ dir.y*perp1.z - dir.z*perp1.y,
                       dir.z*perp1.x - dir.x*perp1.z,
                       dir.x*perp1.y - dir.y*perp1.x };

    unsigned char alpha_a = (unsigned char)(220 * va->ghost_alpha);
    unsigned char alpha_b = (unsigned char)(220 * vb->ghost_alpha);
    float radius = 0.04f;
    int slices = 8;
    int rings = 6;

    // Precompute sin/cos for the circle
    float sin_t[9], cos_t[9];  // slices + 1
    for (int s = 0; s <= slices; s++) {
        float a = (float)s / slices * 2.0f * M_PI;
        sin_t[s] = sinf(a);
        cos_t[s] = cosf(a);
    }

    rlBegin(RL_TRIANGLES);
    for (int r = 0; r < rings; r++) {
        float t0 = (float)r / rings;
        float t1 = (float)(r + 1) / rings;

        // Interpolated positions along axis
        Vector3 c0 = { pa.x + seg.x*t0, pa.y + seg.y*t0, pa.z + seg.z*t0 };
        Vector3 c1 = { pa.x + seg.x*t1, pa.y + seg.y*t1, pa.z + seg.z*t1 };

        // Interpolated colors
        unsigned char r0 = (unsigned char)(ca.r + (cb.r - ca.r) * t0);
        unsigned char g0 = (unsigned char)(ca.g + (cb.g - ca.g) * t0);
        unsigned char b0 = (unsigned char)(ca.b + (cb.b - ca.b) * t0);
        unsigned char a0 = (unsigned char)(alpha_a + (alpha_b - alpha_a) * t0);
        unsigned char r1 = (unsigned char)(ca.r + (cb.r - ca.r) * t1);
        unsigned char g1 = (unsigned char)(ca.g + (cb.g - ca.g) * t1);
        unsigned char b1 = (unsigned char)(ca.b + (cb.b - ca.b) * t1);
        unsigned char a1 = (unsigned char)(alpha_a + (alpha_b - alpha_a) * t1);

        for (int s = 0; s < slices; s++) {
            // Four corners of this quad on the cylinder surface
            float ox0 = radius * (perp1.x*cos_t[s]   + perp2.x*sin_t[s]);
            float oy0 = radius * (perp1.y*cos_t[s]   + perp2.y*sin_t[s]);
            float oz0 = radius * (perp1.z*cos_t[s]   + perp2.z*sin_t[s]);
            float ox1 = radius * (perp1.x*cos_t[s+1] + perp2.x*sin_t[s+1]);
            float oy1 = radius * (perp1.y*cos_t[s+1] + perp2.y*sin_t[s+1]);
            float oz1 = radius * (perp1.z*cos_t[s+1] + perp2.z*sin_t[s+1]);

            // Triangle 1
            rlColor4ub(r0, g0, b0, a0);
            rlVertex3f(c0.x+ox0, c0.y+oy0, c0.z+oz0);
            rlColor4ub(r1, g1, b1, a1);
            rlVertex3f(c1.x+ox0, c1.y+oy0, c1.z+oz0);
            rlColor4ub(r0, g0, b0, a0);
            rlVertex3f(c0.x+ox1, c0.y+oy1, c0.z+oz1);

            // Triangle 2
            rlColor4ub(r0, g0, b0, a0);
            rlVertex3f(c0.x+ox1, c0.y+oy1, c0.z+oz1);
            rlColor4ub(r1, g1, b1, a1);
            rlVertex3f(c1.x+ox0, c1.y+oy0, c1.z+oz0);
            rlVertex3f(c1.x+ox1, c1.y+oy1, c1.z+oz1);
        }
    }
    rlEnd();
}

#define FORMATION_SWAP_M 1.5f   // m a new ring has to be shorter by before it replaces the last one

int vehicle_formation_gather(const vehicle_t *vehicles, int vehicle_count, int selected,
                             const int *pinned, int pinned_count, int idx[FORMATION_MAX]) {
    int n = 0;
    idx[n++] = selected;
    for (int p = 0; p < pinned_count && n < FORMATION_MAX; p++) {
        int i = pinned[p];
        if (i >= 0 && i < vehicle_count && i != selected && vehicles[i].active) idx[n++] = i;
    }
    if (n < 3) return 0;

    // the ring runs through neighbors, as the shortest closed path found by reversing stretches
    // of it. It starts from the last ring and only changes when that shortens it by more than the margin
    static int last_idx[FORMATION_MAX], last_n = 0;
    bool same = last_n == n;
    for (int k = 0; same && k < n; k++) {
        bool found = false;
        for (int m = 0; m < n; m++) found |= last_idx[m] == idx[k];
        same = found;
    }
    float margin = FORMATION_SWAP_M;
    if (same) {
        memcpy(idx, last_idx, sizeof(int) * n);
    } else {
        // a new group starts from the selected drone and walks to the nearest one not yet used
        for (int k = 1; k < n; k++) {
            int best = k;
            for (int m = k + 1; m < n; m++)
                if (Vector3Distance(vehicles[idx[k - 1]].position, vehicles[idx[m]].position) <
                    Vector3Distance(vehicles[idx[k - 1]].position, vehicles[idx[best]].position)) best = m;
            int t = idx[k]; idx[k] = idx[best]; idx[best] = t;
        }
        margin = 0.0f;
    }
#define FORMATION_D(a, b) Vector3Distance(vehicles[idx[a]].position, vehicles[idx[b]].position)
    for (int pass = 0; pass < 20; pass++) {
        float gain = margin;
        int bi = -1, bj = -1;
        for (int a = 0; a < n - 1; a++) {
            for (int b = a + 2; b < n; b++) {
                if (a == 0 && b == n - 1) continue;
                float g = FORMATION_D(a, a + 1) + FORMATION_D(b, (b + 1) % n) - FORMATION_D(a, b) - FORMATION_D(a + 1, (b + 1) % n);
                if (g > gain) { gain = g; bi = a; bj = b; }
            }
        }
        if (bi < 0) break;
        for (int a = bi + 1, b = bj; a < b; a++, b--) { int t = idx[a]; idx[a] = idx[b]; idx[b] = t; }
    }
#undef FORMATION_D
    memcpy(last_idx, idx, sizeof(int) * n);
    last_n = n;
    return n;
}

void vehicle_draw_formation_fill(const Vector3 *pts, const Color *cols, int n) {
    Vector3 c = {0};
    float cr = 0, cg = 0, cb = 0, ca = 0;
    for (int k = 0; k < n; k++) {
        c = Vector3Add(c, Vector3Scale(pts[k], 1.0f / n));
        cr += cols[k].r; cg += cols[k].g; cb += cols[k].b; ca += cols[k].a;
    }
    Color cc = { (unsigned char)(cr / n), (unsigned char)(cg / n), (unsigned char)(cb / n), (unsigned char)(ca / n) };

    rlBegin(RL_TRIANGLES);
    for (int k = 0; k < n; k++) {
        int j = (k + 1) % n;
        // both windings, the surface shows from either side
        const Vector3 tri[6] = { c, pts[k], pts[j], c, pts[j], pts[k] };
        const Color col[6] = { cc, cols[k], cols[j], cc, cols[j], cols[k] };
        for (int v = 0; v < 6; v++) {
            rlColor4ub(col[v].r, col[v].g, col[v].b, col[v].a);
            rlVertex3f(tri[v].x, tri[v].y, tri[v].z);
        }
    }
    rlEnd();
}

void vehicle_draw_fade_line_2d(Vector2 a, Vector2 b, float thick, Color ca, Color cb) {
    Vector2 d = Vector2Subtract(b, a);
    float len = Vector2Length(d);
    if (len < 0.001f) return;
    Vector2 n = { -d.y / len * thick * 0.5f, d.x / len * thick * 0.5f };
    const Vector2 q[4] = { Vector2Add(a, n), Vector2Subtract(a, n), Vector2Subtract(b, n), Vector2Add(b, n) };
    const Color c[4] = { ca, ca, cb, cb };
    // both windings, so it shows whichever way the line runs
    static const int order[12] = { 0, 1, 2, 0, 2, 3, 0, 2, 1, 0, 3, 2 };
    rlBegin(RL_TRIANGLES);
    for (int i = 0; i < 12; i++) {
        rlColor4ub(c[order[i]].r, c[order[i]].g, c[order[i]].b, c[order[i]].a);
        rlVertex2f(q[order[i]].x, q[order[i]].y);
    }
    rlEnd();
}

int vehicle_formation_outline(const vehicle_t *vehicles, int vehicle_count, int selected,
                              const int *pinned, int pinned_count, const theme_t *theme,
                              Vector3 pts[FORMATION_MAX], Color cols[FORMATION_MAX]) {
    int idx[FORMATION_MAX];
    int n = vehicle_formation_gather(vehicles, vehicle_count, selected, pinned, pinned_count, idx);
    for (int k = 0; k < n; k++) {
        const vehicle_t *v = &vehicles[idx[k]];
        pts[k] = (Vector3){ v->position.x, v->position.y + v->model_scale * 0.15f, v->position.z };
        cols[k] = vehicle_formation_color(v, theme);
        cols[k].a = 200;
    }
    return n;
}

void vehicle_draw_formation(const vehicle_t *vehicles, int vehicle_count, int selected,
                            const int *pinned, int pinned_count, const theme_t *theme) {
    int idx[FORMATION_MAX];
    int n = vehicle_formation_gather(vehicles, vehicle_count, selected, pinned, pinned_count, idx);
    if (n == 0) return;

    Vector3 pts[FORMATION_MAX];
    Color cols[FORMATION_MAX], edge[FORMATION_MAX];
    for (int k = 0; k < n; k++) {
        const vehicle_t *v = &vehicles[idx[k]];
        pts[k] = (Vector3){ v->position.x, v->position.y + v->model_scale * 0.15f, v->position.z };
        edge[k] = cols[k] = vehicle_formation_color(v, theme);
        cols[k].a = (unsigned char)(90 * v->ghost_alpha);
    }
    vehicle_draw_formation_fill(pts, cols, n);
    for (int k = 0; k < n; k++)
        draw_fade_line(&vehicles[idx[k]], &vehicles[idx[(k + 1) % n]], edge[k], edge[(k + 1) % n]);
}

void vehicle_cleanup(vehicle_t *v) {
    for (int i = 0; i < v->model.materialCount; i++)
        v->model.materials[i].shader.id = rlGetShaderIdDefault();
    UnloadModel(v->model);
    trail_gpu_free(v);
    free(v->trail);
    free(v->trail_roll);
    free(v->trail_fwd);
    free(v->trail_lat);
    free(v->trail_vert);
    free(v->trail_turn);
    free(v->trail_speed);
    free(v->trail_time);
    free(v->material_roles);
    free(v->mesh_roles);
    v->trail = NULL;
    v->material_roles = NULL;
    v->mesh_roles = NULL;
    v->trail_roll = NULL;
    v->trail_fwd = NULL;
    v->trail_lat = NULL;
    v->trail_vert = NULL;
    v->trail_turn = NULL;
    v->trail_speed = NULL;
    v->trail_time = NULL;
}
