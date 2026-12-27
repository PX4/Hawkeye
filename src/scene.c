#include "scene.h"
#include "theme.h"
#include "vehicle.h"
#include "asset_path.h"
#include "raymath.h"
#include "rlgl.h"
#include <stdlib.h>
#include <stdio.h>
#include <math.h>

#define GROUND_SIZE 5000.0f   // half-size in meters (10km total)

// Grid shared settings
#define GRID_EXTENT      500.0f
#define GRID_SPACING     10.0f
#define GRID_MAJOR_EVERY 5

// ── Grammar-based terrain texture: packed dirt atlas ─────────────────────────
// 224 tiles at 16×16 in a 256×224 atlas (16 cols × 14 rows).
// 7 edge profiles × 32 gradient-reach variants per profile.
// Torus-mapped noise with dual windowing: noise_win (fixed sin², kills
// seed-dependent noise at edges) and grad_win (variable exponent, controls
// brightness gradient reach). Shared base noise ensures seamless tiling.
// Double domain-warped FBM + Voronoi pebbles + warm color variation.

static float gtex_hash(int x, int y) {
    unsigned int h = (unsigned int)(x * 12979 + y * 87811 + 52967);
    h ^= h >> 13; h *= 0x5bd1e995; h ^= h >> 15;
    return (float)(h & 0xFFFF) / 65535.0f;
}

static void gtex_hash2(int x, int y, float *ox, float *oy) {
    unsigned int h1 = (unsigned int)(x * 12979 + y * 87811 + 52967);
    h1 ^= h1 >> 13; h1 *= 0x5bd1e995; h1 ^= h1 >> 15;
    unsigned int h2 = (unsigned int)(x * 73939 + y * 14197 + 81239);
    h2 ^= h2 >> 13; h2 *= 0x5bd1e995; h2 ^= h2 >> 15;
    *ox = (float)(h1 & 0xFFFF) / 65535.0f;
    *oy = (float)(h2 & 0xFFFF) / 65535.0f;
}

// 4D value noise for torus mapping
static float gtex_hash4(int x, int y, int z, int w) {
    unsigned int h = (unsigned int)(x * 12979 + y * 87811 + z * 45053 + w * 67867 + 52967);
    h ^= h >> 13; h *= 0x5bd1e995; h ^= h >> 15;
    return (float)(h & 0xFFFF) / 65535.0f;
}

static float gtex_vnoise4d(float x, float y, float z, float w) {
    int ix = (int)floorf(x), iy = (int)floorf(y);
    int iz = (int)floorf(z), iw = (int)floorf(w);
    float fx = x - ix, fy = y - iy, fz = z - iz, fw = w - iw;
    fx = fx*fx*(3-2*fx); fy = fy*fy*(3-2*fy);
    fz = fz*fz*(3-2*fz); fw = fw*fw*(3-2*fw);

    float result = 0;
    for (int dw = 0; dw <= 1; dw++) {
        for (int dz = 0; dz <= 1; dz++) {
            for (int dy = 0; dy <= 1; dy++) {
                for (int dx = 0; dx <= 1; dx++) {
                    float val = gtex_hash4(ix+dx, iy+dy, iz+dz, iw+dw);
                    float wx2 = dx ? fx : (1-fx);
                    float wy2 = dy ? fy : (1-fy);
                    float wz2 = dz ? fz : (1-fz);
                    float ww2 = dw ? fw : (1-fw);
                    result += val * wx2 * wy2 * wz2 * ww2;
                }
            }
        }
    }
    return result;
}

// Tileable noise via torus mapping: (u,v) -> 4D point on torus surface
static float gtex_tnoise(float u, float v, float freq) {
    float a = u * 2.0f * 3.14159265f;
    float b = v * 2.0f * 3.14159265f;
    return gtex_vnoise4d(
        cosf(a) * freq, sinf(a) * freq,
        cosf(b) * freq, sinf(b) * freq);
}

static float gtex_fbm(float u, float v) {
    return gtex_tnoise(u, v, 1.0f) * 0.50f
         + gtex_tnoise(u, v, 2.0f) * 0.30f
         + gtex_tnoise(u, v, 4.0f) * 0.20f;
}

// Tileable Voronoi via torus: wrap cell indices at period
static float gtex_voronoi_f1(float u, float v, int cells) {
    float x = u * cells, y = v * cells;
    int ix = (int)floorf(x), iy = (int)floorf(y);
    float fx = x - ix, fy = y - iy;
    float f1 = 99.0f;
    for (int j = -1; j <= 1; j++) {
        for (int i = -1; i <= 1; i++) {
            int cx = ((ix + i) % cells + cells) % cells;
            int cy = ((iy + j) % cells + cells) % cells;
            float ox, oy;
            gtex_hash2(cx, cy, &ox, &oy);
            float dx = (float)i + ox - fx, dy = (float)j + oy - fy;
            float d = sqrtf(dx*dx + dy*dy);
            if (d < f1) f1 = d;
        }
    }
    return f1;
}

static float clampf(float v, float lo, float hi) {
    return v < lo ? lo : (v > hi ? hi : v);
}

#define GTEX_TILE      16     // individual tile size
#define GTEX_GROUPS    16     // edge combo groups (2^4: L/D on each of 4 edges)
#define GTEX_PER_GROUP 14     // tiles per group
#define GTEX_VARIANTS  (GTEX_GROUPS * GTEX_PER_GROUP)  // 224
#define GTEX_ATLAS_W   (GTEX_PER_GROUP * GTEX_TILE)    // 224
#define GTEX_ATLAS_H   (GTEX_GROUPS * GTEX_TILE)       // 256

// Edge brightness levels (±10% from midpoint)
#define GTEX_BRIGHT_L 35.2f
#define GTEX_BRIGHT_D 28.8f

static Texture2D gen_ground_texture(void) {
    unsigned char *pixels = RL_CALLOC(GTEX_ATLAS_W * GTEX_ATLAS_H * 4, 1);
    float tile_inv = 1.0f / (float)GTEX_TILE;

    // 16 groups: each group encodes (top, right, bottom, left) as L/D bits.
    // Group index = top*8 + right*4 + bottom*2 + left (0=L, 1=D).
    // Atlas row = group, column = variant within group.
    for (int group = 0; group < GTEX_GROUPS; group++) {
        float eb_t = (group & 8) ? GTEX_BRIGHT_D : GTEX_BRIGHT_L;
        float eb_r = (group & 4) ? GTEX_BRIGHT_D : GTEX_BRIGHT_L;
        float eb_b = (group & 2) ? GTEX_BRIGHT_D : GTEX_BRIGHT_L;
        float eb_l = (group & 1) ? GTEX_BRIGHT_D : GTEX_BRIGHT_L;
        float center_b = (GTEX_BRIGHT_L + GTEX_BRIGHT_D) * 0.5f;

        for (int vi = 0; vi < GTEX_PER_GROUP; vi++) {
            int tile = group * GTEX_PER_GROUP + vi;
            int tile_ox = vi * GTEX_TILE;        // column = variant
            int tile_oy = group * GTEX_TILE;     // row = group

            // Unique seed per tile
            float sox = gtex_hash(tile * 7 + 31, tile * 13 + 97) * 100.0f;
            float soy = gtex_hash(tile * 19 + 53, tile * 29 + 71) * 100.0f;

            // Gradient reach varies: narrow → wide across variants
            float t = (GTEX_PER_GROUP > 1)
                ? (float)vi / (float)(GTEX_PER_GROUP - 1) : 0.5f;
            float exponent = 3.0f * (1.0f - t) + 0.5f * t;

            for (int ty = 0; ty < GTEX_TILE; ty++) {
                for (int tx = 0; tx < GTEX_TILE; tx++) {
                    float u = (float)tx * tile_inv;
                    float v = (float)ty * tile_inv;

                    // Noise window (fixed sin², zeros at all edges)
                    float wu = sinf(u * 3.14159265f);
                    float wv = sinf(v * 3.14159265f);
                    float noise_win = wu * wu * wv * wv;
                    float grad_win = powf(noise_win, exponent);

                    // Per-edge brightness blending: weighted by proximity
                    float wt = (1.0f - v) * (1.0f - fabsf(u - 0.5f) * 2.0f);
                    float wr = u * (1.0f - fabsf(v - 0.5f) * 2.0f);
                    float wb = v * (1.0f - fabsf(u - 0.5f) * 2.0f);
                    float wl = (1.0f - u) * (1.0f - fabsf(v - 0.5f) * 2.0f);
                    float wsum = wt + wr + wb + wl;
                    float edge_b;
                    if (wsum > 0.001f)
                        edge_b = (eb_t*wt + eb_r*wr + eb_b*wb + eb_l*wl) / wsum;
                    else
                        edge_b = center_b;

                    // Base noise (seed-independent)
                    float qx = gtex_fbm(u, v);
                    float qy = gtex_fbm(u + 0.52f, v + 0.13f);
                    float base_warped = gtex_fbm(u + 0.15f*qx, v + 0.15f*qy);

                    // Detail noise (seed-dependent, windowed)
                    float dx = gtex_fbm(u + sox, v + soy);
                    float dy = gtex_fbm(u + sox + 0.52f, v + soy + 0.13f);
                    float detail_warped = gtex_fbm(
                        u + 0.4f*dx + sox, v + 0.4f*dy + soy);
                    float detail = (detail_warped - 0.5f) * noise_win;
                    float warped = base_warped + detail * 1.2f;

                    // Voronoi pebbles
                    float f1_base = gtex_voronoi_f1(u, v, 18);
                    float f1_detail = gtex_voronoi_f1(u + sox, v + soy, 14);
                    float f1 = f1_base * (1.0f - noise_win * 0.8f)
                             + f1_detail * noise_win * 0.8f;
                    float pebble = powf(clampf(1.0f - f1*2.5f, 0, 1), 4.0f)
                                 * 0.5f;

                    // Grit (windowed)
                    float grit = (gtex_tnoise(u + sox, v + soy, 8.0f) - 0.5f)
                               * noise_win;

                    float noise_bright = (warped - 0.5f) * 16.0f
                                       + pebble * 12.0f + grit * 3.0f;

                    // Brightness: edge → center via gradient window
                    float brightness = edge_b + grad_win * (center_b - edge_b);
                    brightness += noise_bright * 0.5f;
                    brightness = clampf(brightness, 20.0f, 46.0f);

                    float warm = (qx + detail * 0.6f - 0.5f) * 0.12f;
                    float r = brightness * (1.0f + warm) + 2.0f;
                    float g = brightness + 1.0f;
                    float b = brightness * (1.0f - warm);

                    int px = tile_ox + tx;
                    int py = tile_oy + ty;
                    int idx = (py * GTEX_ATLAS_W + px) * 4;
                    pixels[idx + 0] = (unsigned char)clampf(r, 0, 255);
                    pixels[idx + 1] = (unsigned char)clampf(g, 0, 255);
                    pixels[idx + 2] = (unsigned char)clampf(b, 0, 255);
                    pixels[idx + 3] = 255;
                }
            }
        }
    }

    Image img = {
        .data = pixels,
        .width = GTEX_ATLAS_W,
        .height = GTEX_ATLAS_H,
        .mipmaps = 1,
        .format = PIXELFORMAT_UNCOMPRESSED_R8G8B8A8,
    };
    Texture2D tex = LoadTextureFromImage(img);
    GenTextureMipmaps(&tex);
    SetTextureFilter(tex, TEXTURE_FILTER_TRILINEAR);
    SetTextureWrap(tex, TEXTURE_WRAP_CLAMP);
    UnloadImage(img);
    return tex;
}

#define CHASE_DIST_MIN 0.3f
#define CHASE_DIST_MAX 30.0f

float scene_px_per_m(const scene_t *s) {
    // an ortho view keeps its span in camera.fovy, the lens angle is in the held perspective camera
    float fovy = s->in_ortho ? s->persp_camera.fovy : s->camera.fovy;
    return GetScreenHeight() / (2.0f * tanf(fovy * DEG2RAD * 0.5f));
}

void scene_init(scene_t *s) {
    // raylib 6 moved the default clip planes to 0.05 / 4000 m. Keep the 0.01 / 1000 m
    // the scene was tuned for: the grid fades out by 1200 m and the 10 km ground and
    // trail LOD assume nothing past 1 km is drawn. Every entry point calls scene_init
    // right after InitWindow.
    rlSetClipPlanes(0.01, 1000.0);

    s->cam_mode = CAM_MODE_FOLLOW;
    theme_registry_init(&s->theme_reg);
    s->theme_index = 0;
    s->theme_1988_active = false;
    s->theme = s->theme_reg.themes[0];
    s->ortho_mode = ORTHO_NONE;
    s->in_ortho = false;
    s->ortho_span = 60.0f;
    s->ortho_pan = (Vector3){0};
    s->chase_distance = 3.0f;
    s->chase_yaw = 0.0f;
    s->chase_pitch = 0.4f;  // ~23° above horizontal
    s->chase_time_scale = 1.0f;
    s->chase_group_max = 0.0f;
    s->chase_lock_heading = false;
    s->chase_heading = 0.0f;
    s->chase_have_prev = false;
    s->fpv_yaw = 0.0f;
    s->fpv_pitch = 0.0f;

    // Camera
    s->camera = (Camera3D){
        .position = (Vector3){0.0f, 5.0f, 10.0f},
        .target   = (Vector3){0.0f, 0.0f, 0.0f},
        .up       = (Vector3){0.0f, 1.0f, 0.0f},
        .fovy     = 60.0f,
        .projection = CAMERA_PERSPECTIVE,
    };

    // Grid shader and plane (100x100 subdivisions for fwidth() precision)
    char vs_path[512], fs_path[512];
    asset_path("shaders/grid.vs", vs_path, sizeof(vs_path));
    asset_path("shaders/grid.fs", fs_path, sizeof(fs_path));
    s->grid_shader = LoadShader(vs_path, fs_path);
    s->loc_colGround  = GetShaderLocation(s->grid_shader, "colGround");
    s->loc_colMinor   = GetShaderLocation(s->grid_shader, "colMinor");
    s->loc_colMajor   = GetShaderLocation(s->grid_shader, "colMajor");
    s->loc_colAxisX   = GetShaderLocation(s->grid_shader, "colAxisX");
    s->loc_colAxisZ   = GetShaderLocation(s->grid_shader, "colAxisZ");
    s->loc_spacing    = GetShaderLocation(s->grid_shader, "spacing");
    s->loc_majorEvery = GetShaderLocation(s->grid_shader, "majorEvery");
    s->loc_axisWidth  = GetShaderLocation(s->grid_shader, "axisWidth");
    s->loc_matModel   = GetShaderLocation(s->grid_shader, "matModel");

    s->loc_texEnabled = GetShaderLocation(s->grid_shader, "texEnabled");
    s->loc_groundTex  = GetShaderLocation(s->grid_shader, "groundTex");
    s->loc_colTint    = GetShaderLocation(s->grid_shader, "colTint");
    s->loc_camPos     = GetShaderLocation(s->grid_shader, "camPos");

    // Load terrain texture from pre-baked PNG
    double t0 = GetTime();
    char terrain_path[512];
    asset_path_optional("textures/terrain.png", terrain_path, sizeof(terrain_path));
    Image terrain_img = LoadImage(terrain_path);
    if (terrain_img.data == NULL) {
        // Fallback: generate procedurally and export to user data dir
        printf("Generating terrain texture...\n");
        s->ground_tex = gen_ground_texture();
        Image export_img = LoadImageFromTexture(s->ground_tex);
        char terrain_write[512];
        asset_write_path("textures/terrain.png", terrain_write, sizeof(terrain_write));
        ExportImage(export_img, terrain_write);
        UnloadImage(export_img);
        printf("Terrain texture: %dx%d (%d tiles) exported to textures/terrain.png\n",
               GTEX_ATLAS_W, GTEX_ATLAS_H, GTEX_VARIANTS);
    } else {
        s->ground_tex = LoadTextureFromImage(terrain_img);
        GenTextureMipmaps(&s->ground_tex);
        SetTextureFilter(s->ground_tex, TEXTURE_FILTER_TRILINEAR);
        SetTextureWrap(s->ground_tex, TEXTURE_WRAP_CLAMP);
        UnloadImage(terrain_img);
    }
    printf("Terrain texture: %dx%d loaded in %.1fms\n",
           s->ground_tex.width, s->ground_tex.height, (GetTime() - t0) * 1000.0);
    s->ground_tex_on = false;

    Mesh grid_mesh = GenMeshPlane(GROUND_SIZE * 2, GROUND_SIZE * 2, 100, 100);
    s->grid_plane = LoadModelFromMesh(grid_mesh);
    s->grid_plane.materials[0].shader = s->grid_shader;

    // Vehicle lighting shader — single directional light
    asset_path("shaders/lighting.vs", vs_path, sizeof(vs_path));
    asset_path("shaders/lighting.fs", fs_path, sizeof(fs_path));
    s->lighting_shader = LoadShader(vs_path, fs_path);
    s->loc_lightDir  = GetShaderLocation(s->lighting_shader, "lightDir");
    s->loc_ambient   = GetShaderLocation(s->lighting_shader, "ambient");
    s->loc_matNormal = GetShaderLocation(s->lighting_shader, "matNormal");

    // Sun from upper-left-front
    Vector3 sun = Vector3Normalize((Vector3){ -0.4f, 0.8f, -0.3f });
    SetShaderValue(s->lighting_shader, s->loc_lightDir, &sun, SHADER_UNIFORM_VEC3);
    float ambient = 0.35f;
    SetShaderValue(s->lighting_shader, s->loc_ambient, &ambient, SHADER_UNIFORM_FLOAT);

    asset_path("shaders/lighting_inst.vs", vs_path, sizeof(vs_path));
    asset_path("shaders/lighting_inst.fs", fs_path, sizeof(fs_path));
    s->instance_shader = LoadShader(vs_path, fs_path);
#if RAYLIB_VERSION_MAJOR < 6
    s->instance_shader.locs[SHADER_LOC_MATRIX_MODEL] = GetShaderLocationAttrib(s->instance_shader, "instanceTransform");
#else
    s->instance_shader.locs[SHADER_LOC_VERTEX_INSTANCETRANSFORM] = GetShaderLocationAttrib(s->instance_shader, "instanceTransform");
#endif
    SetShaderValue(s->instance_shader, GetShaderLocation(s->instance_shader, "lightDir"), &sun, SHADER_UNIFORM_VEC3);
    SetShaderValue(s->instance_shader, GetShaderLocation(s->instance_shader, "ambient"), &ambient, SHADER_UNIFORM_FLOAT);
    vehicle_set_instance_shader(s->instance_shader);

    // Default ghostAlpha to 1.0 — vehicle draw overrides per-vehicle
    int loc_ghost = GetShaderLocation(s->lighting_shader, "ghostAlpha");
    float ghost_default = 1.0f;
    SetShaderValue(s->lighting_shader, loc_ghost, &ghost_default, SHADER_UNIFORM_FLOAT);
}

// hand tuned feel constants for the Chase camera
#define CHASE_VEL_TAU   0.23f   // s, velocity low pass
#define CHASE_BLEND_LO  1.0f    // m/s, below this the nose leads
#define CHASE_BLEND_HI  4.0f    // m/s, above this the line of travel leads
#define CHASE_YAW_OMEGA 5.6f    // rad/s, heading spring
#define CHASE_POS_RATE  5.5f    // 1/s, position correction on top of the velocity ride
#define CHASE_LAG_TAU   0.15f   // s, low pass on the slide
#define CHASE_MAX_LAG   0.25f    // of chase distance
#define CHASE_PITCH_LO  30.0f   // deg nose up, the pull back starts here
#define CHASE_PITCH_OUT 0.60f   // of chase distance, pull back with the nose straight up
#define CHASE_PITCH_TAU 0.25f   // s, ease on the pull back
#define CHASE_ROLL_RATE 360.0f  // deg/s, the fastest the view rolls
#define CHASE_ROLL_ACC  1800.0f // deg/s^2, how fast the roll speeds up and slows down
#define CHASE_ROLL_HOLD 6.0f    // s, a second flip within this turns the same way as the first

const char *scene_camera_name(const scene_t *s) {
    static const char *names[CAM_MODE_COUNT] = {"Follow", "FPV", "Free", "Chase"};
    return names[s->cam_mode];
}

static float wrap_pi(float a) {
    while (a > PI) a -= 2.0f * PI;
    while (a < -PI) a += 2.0f * PI;
    return a;
}

static void update_chase_camera(scene_t *s, Vector3 pos, Quaternion rot) {
    float dist = s->chase_distance;

    // Follow orbits at a world angle. In Chase the orbit turns with the vehicle,
    // so chase_yaw is the angle behind it the user set.
    float yaw = s->chase_yaw;
    Vector3 anchor = pos;
    if (s->chase_lock_heading) {
        // flight time, so the view is the same at every playback speed and holds on a pause
        float dt = fminf(GetFrameTime() * s->chase_time_scale, 0.4f);
        Vector3 from = s->chase_prev_pos;
        Vector3 d = Vector3Subtract(pos, from);
        Vector3 fwd = Vector3RotateByQuaternion((Vector3){0, 0, -1}, rot);
        float nose = atan2f(-fwd.x, -fwd.z);
        // first frame of Chase or a seek, snap rather than swing
        if (!s->chase_have_prev || Vector3Length(d) > 20.0f) {
            s->chase_have_prev = true;
            s->chase_vel = (Vector3){0};
            s->chase_heading = nose;
            s->chase_heading_vel = 0.0f;
            s->chase_follow = pos;
            s->chase_lag = (Vector3){0};
            s->chase_pull = 0.0f;
            s->chase_roll = 0.0f;
            s->chase_roll_dir = 0.0f;
            s->chase_roll_vel = 0.0f;
            s->chase_roll_hold = 0.0f;
            from = pos;
            d = (Vector3){0};
        }
        s->chase_prev_pos = pos;

        // steps of at most 0.05 s keep the springs stable at fast playback
        int steps = (int)ceilf(dt / 0.05f);
        float h = steps ? dt / steps : 0.0f;
        for (int i = 1; i <= steps && h > 1e-5f; i++) {
            Vector3 p = Vector3Add(from, Vector3Scale(d, (float)i / steps));
            // low passed velocity, the course comes from it
            float a = 1.0f - expf(-h / CHASE_VEL_TAU);
            s->chase_vel = Vector3Lerp(s->chase_vel, Vector3Scale(d, 1.0f / dt), a);
            float speed = sqrtf(s->chase_vel.x * s->chase_vel.x + s->chase_vel.z * s->chase_vel.z);
            float course = atan2f(-s->chase_vel.x, -s->chase_vel.z);
            // the line of travel, on the side the camera is already on, so a reversal does not swing the view around
            if (cosf(course - s->chase_heading) < 0.0f) course += PI;

            // nose at a hover, line of travel at speed, blended between
            float w = Clamp((speed - CHASE_BLEND_LO) / (CHASE_BLEND_HI - CHASE_BLEND_LO), 0.0f, 1.0f);
            float target = nose + wrap_pi(course - nose) * w;

            // critically damped springs on the heading and on the point the camera hangs from
            float k = CHASE_YAW_OMEGA;
            float acc = k * k * wrap_pi(target - s->chase_heading) - 2.0f * k * s->chase_heading_vel;
            s->chase_heading_vel += acc * h;
            s->chase_heading += s->chase_heading_vel * h;
            // ride the smoothed velocity and correct slowly, so sample to sample jitter does not reach the view
            s->chase_follow = Vector3Add(s->chase_follow, Vector3Scale(s->chase_vel, h));
            s->chase_follow = Vector3Lerp(s->chase_follow, p, 1.0f - expf(-h * CHASE_POS_RATE));
            Vector3 lag = Vector3Subtract(p, s->chase_follow);
            float max_lag = dist * CHASE_MAX_LAG;
            if (Vector3Length(lag) > max_lag)
                s->chase_follow = Vector3Subtract(p, Vector3Scale(Vector3Normalize(lag), max_lag));
            // the slide is the low passed lag, so a jump in the drawn position moves camera and drone together
            s->chase_lag = Vector3Lerp(s->chase_lag, Vector3Subtract(p, s->chase_follow), 1.0f - expf(-h / CHASE_LAG_TAU));
        }
        anchor = Vector3Subtract(pos, s->chase_lag);
        yaw = s->chase_heading + s->chase_yaw;

        // ease back as the nose climbs past CHASE_PITCH_LO
        float up = (asinf(Clamp(fwd.y, -1.0f, 1.0f)) * RAD2DEG - CHASE_PITCH_LO) / (90.0f - CHASE_PITCH_LO);
        s->chase_pull += (Clamp(up, 0.0f, 1.0f) - s->chase_pull) * (1.0f - expf(-dt / CHASE_PITCH_TAU));
        dist *= 1.0f + CHASE_PITCH_OUT * s->chase_pull;

        // the view rolls with the bank
        Vector3 right = Vector3RotateByQuaternion((Vector3){1, 0, 0}, rot);
        Vector3 top = Vector3RotateByQuaternion((Vector3){0, 1, 0}, rot);
        float err = wrap_pi(atan2f(-right.y, top.y) - s->chase_roll);
        // A nose over flip reads as a half turn of bank, twice in a loop. The view keeps turning
        // the way the last one went, so it goes around once and does not roll back.
        s->chase_roll_hold = fmaxf(s->chase_roll_hold - dt, 0.0f);
        if (s->chase_roll_hold <= 0.0f) s->chase_roll_dir = 0.0f;
        if (fabsf(err) > 150.0f * DEG2RAD) {
            if (s->chase_roll_dir != 0.0f && err * s->chase_roll_dir < 0.0f) err += 2.0f * PI * s->chase_roll_dir;
            else s->chase_roll_dir = err < 0.0f ? -1.0f : 1.0f;
            s->chase_roll_hold = CHASE_ROLL_HOLD;
        }
        // speed and acceleration limits, so a flip eases in and out
        float lim = fminf(CHASE_ROLL_RATE * DEG2RAD, sqrtf(CHASE_ROLL_ACC * DEG2RAD * fabsf(err)));
        float want = dt > 1e-5f ? Clamp(err / dt, -lim, lim) : s->chase_roll_vel;
        float dv = CHASE_ROLL_ACC * DEG2RAD * dt;
        s->chase_roll_vel += Clamp(want - s->chase_roll_vel, -dv, dv);
        s->chase_roll = wrap_pi(s->chase_roll + s->chase_roll_vel * dt);
    }

    // Spherical coordinates around the anchor
    float cam_x = anchor.x + dist * cosf(s->chase_pitch) * sinf(yaw);
    float cam_y = anchor.y + dist * sinf(s->chase_pitch);
    float cam_z = anchor.z + dist * cosf(s->chase_pitch) * cosf(yaw);

    s->camera.target = anchor;
    s->camera.position = (Vector3){cam_x, cam_y, cam_z};
    s->camera.up = (Vector3){0, 1, 0};
    // full roll from behind, none from the side, mirrored from the front
    if (s->chase_lock_heading)
        s->camera.up = Vector3RotateByAxisAngle(s->camera.up, Vector3Subtract(anchor, s->camera.position),
                                                s->chase_roll * cosf(s->chase_yaw));
}

static void update_fpv_camera(scene_t *s, Vector3 pos, Quaternion rot) {
    s->camera.position = pos;

    // Start with vehicle forward and up
    Vector3 forward = Vector3RotateByQuaternion((Vector3){0, 0, -1}, rot);
    Vector3 up = Vector3RotateByQuaternion((Vector3){0, 1, 0}, rot);
    Vector3 right = Vector3CrossProduct(forward, up);

    // Apply gimbal pitch offset (rotate around vehicle's right axis)
    if (s->fpv_pitch != 0.0f) {
        Quaternion pitch_q = QuaternionFromAxisAngle(right, s->fpv_pitch);
        forward = Vector3RotateByQuaternion(forward, pitch_q);
        up = Vector3RotateByQuaternion(up, pitch_q);
    }

    // Apply gimbal yaw offset (rotate around world up axis)
    if (s->fpv_yaw != 0.0f) {
        Quaternion yaw_q = QuaternionFromAxisAngle((Vector3){0, 1, 0}, -s->fpv_yaw);
        forward = Vector3RotateByQuaternion(forward, yaw_q);
        up = Vector3RotateByQuaternion(up, yaw_q);
    }

    s->camera.target = Vector3Add(pos, forward);
    s->camera.up = up;
}

// Pointer motion for a held-button drag this frame. A touch has no hover, so on the
// frame a finger comes down the cursor jumps from wherever it last was to the finger,
// and that jump is not drag motion. raylib's desktop backend never reports touch points,
// so mouse drags are unchanged; Android reports them but drives its camera from its own
// touch handlers and never reaches this code. A browser that delivers several fingers in
// one touchstart still jumps on the first move: raylib moves the cursor only for a single
// touch, and Emscripten's GLFW layer waits for the finger to move. Chrome sends one
// touchstart per finger.
static Vector2 drag_delta(void) {
    bool touch_down = GetTouchPointCount() > 0 &&
                      (IsMouseButtonPressed(MOUSE_BUTTON_LEFT) ||
                       IsMouseButtonPressed(MOUSE_BUTTON_RIGHT));
    return touch_down ? (Vector2){ 0.0f, 0.0f } : GetMouseDelta();
}

static void update_ortho_camera(scene_t *s, Vector3 pos) {
    float span = s->ortho_span;
    s->camera.projection = CAMERA_ORTHOGRAPHIC;
    s->camera.fovy = span;

    // Apply pan offset
    Vector3 p = { pos.x + s->ortho_pan.x, pos.y + s->ortho_pan.y, pos.z + s->ortho_pan.z };

    switch (s->ortho_mode) {
        case ORTHO_TOP:
            s->camera.position = (Vector3){ p.x, p.y + 100.0f, p.z };
            s->camera.target = p;
            s->camera.up = (Vector3){ 0, 0, -1 };
            break;
        case ORTHO_BOTTOM:
            s->camera.position = (Vector3){ p.x, p.y - 100.0f, p.z };
            s->camera.target = p;
            s->camera.up = (Vector3){ 0, 0, 1 };
            break;
        case ORTHO_FRONT:
            s->camera.position = (Vector3){ p.x, p.y, p.z - 100.0f };
            s->camera.target = p;
            s->camera.up = (Vector3){ 0, 1, 0 };
            break;
        case ORTHO_BACK:
            s->camera.position = (Vector3){ p.x, p.y, p.z + 100.0f };
            s->camera.target = p;
            s->camera.up = (Vector3){ 0, 1, 0 };
            break;
        case ORTHO_LEFT:
            s->camera.position = (Vector3){ p.x - 100.0f, p.y, p.z };
            s->camera.target = p;
            s->camera.up = (Vector3){ 0, 1, 0 };
            break;
        case ORTHO_RIGHT:
            s->camera.position = (Vector3){ p.x + 100.0f, p.y, p.z };
            s->camera.target = p;
            s->camera.up = (Vector3){ 0, 1, 0 };
            break;
        default:
            break;
    }
}

void scene_update_camera(scene_t *s, Vector3 vehicle_pos, Quaternion vehicle_rot) {
    if (s->ortho_mode != ORTHO_NONE) {
        if (!s->in_ortho) { s->persp_camera = s->camera; s->in_ortho = true; }
        update_ortho_camera(s, vehicle_pos);
        return;
    }
    // the ortho view reuses fovy as its span and sets its own up vector
    if (s->in_ortho) { s->camera = s->persp_camera; s->in_ortho = false; }

    s->camera.projection = CAMERA_PERSPECTIVE;
    switch (s->cam_mode) {
        case CAM_MODE_FOLLOW:
        case CAM_MODE_CHASE: {
            bool lock = s->cam_mode == CAM_MODE_CHASE;
            // Chase starts from straight behind
            if (lock && !s->chase_lock_heading) { s->chase_have_prev = false; s->chase_yaw = 0.0f; }
            s->chase_lock_heading = lock;
            update_chase_camera(s, vehicle_pos, vehicle_rot);
            break;
        }
        case CAM_MODE_FPV:
            update_fpv_camera(s, vehicle_pos, vehicle_rot);
            break;
        case CAM_MODE_FREE: {
            float dt = GetFrameTime();
            float speed = 20.0f * dt;

            // WASDQE breaks tracking
            bool move = IsKeyDown(KEY_W) || IsKeyDown(KEY_S) || IsKeyDown(KEY_A) ||
                        IsKeyDown(KEY_D) || IsKeyDown(KEY_Q) || IsKeyDown(KEY_E);
            if (move) s->free_track = false;

            if (s->free_track) {
                // Track mode: camera looks at vehicle, scroll zooms in/out
                s->camera.target = vehicle_pos;
                float wheel = GetMouseWheelMove();
                if (wheel != 0.0f) {
                    Vector3 dir = Vector3Subtract(s->camera.position, vehicle_pos);
                    float dist = Vector3Length(dir);
                    dist -= wheel * 2.0f;
                    if (dist < 2.0f) dist = 2.0f;
                    s->camera.position = Vector3Add(vehicle_pos, Vector3Scale(Vector3Normalize(dir), dist));
                }
                // Mouse: orbit around vehicle
                if (IsMouseButtonDown(MOUSE_BUTTON_LEFT) || IsMouseButtonDown(MOUSE_BUTTON_RIGHT)) {
                    Vector2 delta = drag_delta();
                    float sensitivity = 0.003f;
                    Vector3 offset = Vector3Subtract(s->camera.position, vehicle_pos);
                    Vector3 right = Vector3Normalize(Vector3CrossProduct(
                        Vector3Normalize(Vector3Subtract(vehicle_pos, s->camera.position)), s->camera.up));
                    Matrix yaw_m = MatrixRotate((Vector3){0,1,0}, -delta.x * sensitivity);
                    Matrix pitch_m = MatrixRotate(right, -delta.y * sensitivity);
                    offset = Vector3Transform(offset, yaw_m);
                    offset = Vector3Transform(offset, pitch_m);
                    s->camera.position = Vector3Add(vehicle_pos, offset);
                }
            } else {
                // Free-fly mode
                Vector3 forward = Vector3Normalize(Vector3Subtract(s->camera.target, s->camera.position));
                Vector3 right = Vector3Normalize(Vector3CrossProduct(forward, s->camera.up));

                // Shift = boost (must be before movement to take effect)
                if (IsKeyDown(KEY_LEFT_SHIFT) || IsKeyDown(KEY_RIGHT_SHIFT))
                    speed *= 3.0f;

                if (IsKeyDown(KEY_W)) { s->camera.position = Vector3Add(s->camera.position, Vector3Scale(forward, speed)); s->camera.target = Vector3Add(s->camera.target, Vector3Scale(forward, speed)); }
                if (IsKeyDown(KEY_S)) { s->camera.position = Vector3Add(s->camera.position, Vector3Scale(forward, -speed)); s->camera.target = Vector3Add(s->camera.target, Vector3Scale(forward, -speed)); }
                if (IsKeyDown(KEY_D)) { s->camera.position = Vector3Add(s->camera.position, Vector3Scale(right, speed)); s->camera.target = Vector3Add(s->camera.target, Vector3Scale(right, speed)); }
                if (IsKeyDown(KEY_A)) { s->camera.position = Vector3Add(s->camera.position, Vector3Scale(right, -speed)); s->camera.target = Vector3Add(s->camera.target, Vector3Scale(right, -speed)); }
                if (IsKeyDown(KEY_E)) { s->camera.position.y += speed; s->camera.target.y += speed; }
                if (IsKeyDown(KEY_Q)) { s->camera.position.y -= speed; s->camera.target.y -= speed; }

                // Mouse look (any click held)
                if (IsMouseButtonDown(MOUSE_BUTTON_LEFT) || IsMouseButtonDown(MOUSE_BUTTON_RIGHT)) {
                    Vector2 delta = drag_delta();
                    float sensitivity = 0.003f;
                    Matrix yaw = MatrixRotate((Vector3){0,1,0}, -delta.x * sensitivity);
                    Matrix pitch = MatrixRotate(right, -delta.y * sensitivity);
                    Vector3 dir = Vector3Subtract(s->camera.target, s->camera.position);
                    dir = Vector3Transform(dir, yaw);
                    dir = Vector3Transform(dir, pitch);
                    s->camera.target = Vector3Add(s->camera.position, dir);
                }
            }
            break;
        }
        default:
            break;
    }
}

void scene_handle_input(scene_t *s) {
    // Alt+number: fullscreen ortho views
    if (IsKeyDown(KEY_LEFT_ALT) || IsKeyDown(KEY_RIGHT_ALT)) {
        static const int keys[] = { KEY_ONE, KEY_TWO, KEY_THREE, KEY_FOUR, KEY_FIVE, KEY_SIX, KEY_SEVEN };
        static const ortho_mode_t modes[] = { ORTHO_NONE, ORTHO_TOP, ORTHO_FRONT, ORTHO_LEFT, ORTHO_RIGHT, ORTHO_BOTTOM, ORTHO_BACK };
        static const char *names[] = { "Perspective", "Top", "Front", "Left", "Right", "Bottom", "Back" };
        for (int i = 0; i < 7; i++) {
            if (IsKeyPressed(keys[i])) {
                s->ortho_mode = modes[i];
                s->ortho_pan = (Vector3){0};
                printf("View: %s\n", names[i]);
                break;
            }
        }
        // Alt+scroll to zoom ortho span
        float wheel = GetMouseWheelMove();
        if (wheel != 0.0f && s->ortho_mode != ORTHO_NONE) {
            s->ortho_span -= wheel * 10.0f;
            if (s->ortho_span < 10.0f) s->ortho_span = 10.0f;
            if (s->ortho_span > 500.0f) s->ortho_span = 500.0f;
        }
    }

    if (IsKeyPressed(KEY_C)) {
        s->ortho_mode = ORTHO_NONE;  // return to perspective on camera toggle
        s->free_track = false;
        s->ortho_pan = (Vector3){0};
        // Follow, Chase, FPV, Free
        static const camera_mode_t next[CAM_MODE_COUNT] = { CAM_MODE_CHASE, CAM_MODE_FREE, CAM_MODE_FOLLOW, CAM_MODE_FPV };
        s->cam_mode = next[s->cam_mode];
        printf("Camera: %s\n", scene_camera_name(s));

        s->camera.up = (Vector3){0, 1, 0};
        s->fpv_yaw = 0.0f;
        s->fpv_pitch = 0.0f;
    }

    if (IsKeyPressed(KEY_F)) {
        s->ground_tex_on = !s->ground_tex_on;
        printf("Terrain: %s\n", s->ground_tex_on ? "ON" : "OFF");
    }

    if (IsKeyPressed(KEY_V)) {
        if (s->theme_1988_active) {
            s->theme_1988_active = false;
        } else {
            s->theme_index = (s->theme_index + 1) % s->theme_reg.cyclable;
        }
        s->theme = s->theme_reg.themes[s->theme_index];
        printf("View: %s\n", s->theme->name);
    }

    // Ctrl+1988 sequence detection for hidden mode
    if (IsKeyDown(KEY_LEFT_CONTROL)) {
        int expected[] = { KEY_ONE, KEY_NINE, KEY_EIGHT, KEY_EIGHT };
        if (s->seq_1988 < 4 && IsKeyPressed(expected[s->seq_1988])) {
            s->seq_1988++;
            if (s->seq_1988 == 4) {
                s->theme_1988_active = !s->theme_1988_active;
                s->theme = s->theme_1988_active ? &theme_1988 : s->theme_reg.themes[s->theme_index];
                s->seq_1988 = 0;
            }
        } else if (IsKeyPressed(KEY_ONE) || IsKeyPressed(KEY_TWO) || IsKeyPressed(KEY_THREE) ||
                   IsKeyPressed(KEY_FOUR) || IsKeyPressed(KEY_FIVE) || IsKeyPressed(KEY_SIX) ||
                   IsKeyPressed(KEY_SEVEN) || IsKeyPressed(KEY_EIGHT) || IsKeyPressed(KEY_NINE) ||
                   IsKeyPressed(KEY_ZERO)) {
            s->seq_1988 = IsKeyPressed(KEY_ONE) ? 1 : 0;
        }
    } else {
        s->seq_1988 = 0;
    }

    // Mouse drag to orbit/look (left button, perspective only)
    if (s->ortho_mode == ORTHO_NONE && IsMouseButtonDown(MOUSE_BUTTON_LEFT)) {
        Vector2 delta = drag_delta();
        if (CAM_ORBITS(s->cam_mode)) {
            s->chase_yaw   -= delta.x * 0.005f;
            s->chase_pitch += delta.y * 0.005f;
            if (s->chase_pitch < -1.2f) s->chase_pitch = -1.2f;
            if (s->chase_pitch > 1.4f) s->chase_pitch = 1.4f;
        } else if (s->cam_mode == CAM_MODE_FPV) {
            s->fpv_yaw   -= delta.x * 0.005f;
            s->fpv_pitch -= delta.y * 0.005f;
            // Full yaw, pitch only downward (0 = forward, -PI/2 = straight down)
            if (s->fpv_pitch < -1.57f) s->fpv_pitch = -1.57f;
            if (s->fpv_pitch > 0.0f) s->fpv_pitch = 0.0f;
        }
    }

    // Click drag to pan in ortho mode (left or right button)
    if (s->ortho_mode != ORTHO_NONE &&
        (IsMouseButtonDown(MOUSE_BUTTON_LEFT) || IsMouseButtonDown(MOUSE_BUTTON_RIGHT))) {
        Vector2 delta = drag_delta();
        // Convert pixel delta to world units based on ortho span and screen size
        int screen_h = GetScreenHeight();
        float scale = s->ortho_span / (float)screen_h;
        switch (s->ortho_mode) {
            case ORTHO_TOP:
            case ORTHO_BOTTOM:
                s->ortho_pan.x -= delta.x * scale;
                s->ortho_pan.z -= delta.y * scale * (s->ortho_mode == ORTHO_BOTTOM ? -1.0f : 1.0f);
                break;
            case ORTHO_FRONT:
                s->ortho_pan.x -= delta.x * scale;
                s->ortho_pan.y += delta.y * scale;
                break;
            case ORTHO_BACK:
                s->ortho_pan.x += delta.x * scale;
                s->ortho_pan.y += delta.y * scale;
                break;
            case ORTHO_LEFT:
                s->ortho_pan.z += delta.x * scale;
                s->ortho_pan.y += delta.y * scale;
                break;
            case ORTHO_RIGHT:
                s->ortho_pan.z -= delta.x * scale;
                s->ortho_pan.y += delta.y * scale;
                break;
            default: break;
        }
    }

    // Scroll wheel zoom (only in perspective mode, not when Alt held)
    if (!IsKeyDown(KEY_LEFT_ALT) && !IsKeyDown(KEY_RIGHT_ALT) && s->ortho_mode == ORTHO_NONE) {
        float wheel = GetMouseWheelMove();
        if (wheel != 0.0f) {
            if (CAM_ORBITS(s->cam_mode)) {
                // Follow and Chase zoom by distance and FOV together for a natural feel
                // finer steps up close, where small models sit in the tactical HUD
                float before = s->chase_distance;
                // past the normal range, where a framed group can put the camera, the step grows with distance
                float step = before > CHASE_DIST_MAX ? before * 0.05f : fminf(0.5f, before * 0.15f);
                float far = fmaxf(CHASE_DIST_MAX, s->chase_group_max);
                s->chase_distance -= wheel * step;
                if (s->chase_distance < CHASE_DIST_MIN) s->chase_distance = CHASE_DIST_MIN;
                if (s->chase_distance > far) s->chase_distance = far;
                // FOV widens as distance increases, narrows as it decreases, 40° over the range
                // both ends held to the zoom range, so a distance set from outside it does not swing the lens
                float t0 = Clamp(before - 1.5f, 0.0f, CHASE_DIST_MAX - 1.5f);
                float t1 = Clamp(s->chase_distance - 1.5f, 0.0f, CHASE_DIST_MAX - 1.5f);
                s->camera.fovy += (t1 - t0) / (CHASE_DIST_MAX - 1.5f) * 40.0f;
                s->camera.fovy = Clamp(s->camera.fovy, 10.0f, 120.0f);
            } else {
                s->camera.fovy -= wheel * 5.0f;
                if (s->camera.fovy < 10.0f) s->camera.fovy = 10.0f;
                if (s->camera.fovy > 120.0f) s->camera.fovy = 120.0f;
            }
        }
    }
    // Scroll wheel ortho span zoom (fullscreen ortho, no Alt needed)
    if (s->ortho_mode != ORTHO_NONE && !IsKeyDown(KEY_LEFT_ALT) && !IsKeyDown(KEY_RIGHT_ALT)) {
        float wheel = GetMouseWheelMove();
        if (wheel != 0.0f) {
            s->ortho_span -= wheel * 10.0f;
            if (s->ortho_span < 10.0f) s->ortho_span = 10.0f;
            if (s->ortho_span > 500.0f) s->ortho_span = 500.0f;
        }
    }
}

static void color_to_vec4(Color c, float out[4]) {
    out[0] = c.r / 255.0f;
    out[1] = c.g / 255.0f;
    out[2] = c.b / 255.0f;
    out[3] = c.a / 255.0f;
}

static void draw_shader_grid(const scene_t *s,
    Color ground, Color minor, Color major, Color axis_x, Color axis_z,
    Color tint)
{
    float v[4];
    color_to_vec4(ground, v); SetShaderValue(s->grid_shader, s->loc_colGround, v, SHADER_UNIFORM_VEC4);
    color_to_vec4(minor, v);  SetShaderValue(s->grid_shader, s->loc_colMinor, v, SHADER_UNIFORM_VEC4);
    color_to_vec4(major, v);  SetShaderValue(s->grid_shader, s->loc_colMajor, v, SHADER_UNIFORM_VEC4);
    color_to_vec4(axis_x, v); SetShaderValue(s->grid_shader, s->loc_colAxisX, v, SHADER_UNIFORM_VEC4);
    color_to_vec4(axis_z, v); SetShaderValue(s->grid_shader, s->loc_colAxisZ, v, SHADER_UNIFORM_VEC4);
    color_to_vec4(tint, v);   SetShaderValue(s->grid_shader, s->loc_colTint, v, SHADER_UNIFORM_VEC4);

    float spacing = GRID_SPACING;
    float majorEvery = (float)GRID_MAJOR_EVERY;
    float axisWidth = 1.5f;
    SetShaderValue(s->grid_shader, s->loc_spacing, &spacing, SHADER_UNIFORM_FLOAT);
    SetShaderValue(s->grid_shader, s->loc_majorEvery, &majorEvery, SHADER_UNIFORM_FLOAT);
    SetShaderValue(s->grid_shader, s->loc_axisWidth, &axisWidth, SHADER_UNIFORM_FLOAT);
    // Terrain texture toggle
    int texOn = s->ground_tex_on ? 1 : 0;
    SetShaderValue(s->grid_shader, s->loc_texEnabled, &texOn, SHADER_UNIFORM_INT);
    if (texOn) {
        rlActiveTextureSlot(1);
        rlEnableTexture(s->ground_tex.id);
        SetShaderValue(s->grid_shader, s->loc_groundTex, (int[]){1}, SHADER_UNIFORM_INT);
    }

    // Pass identity model matrix (plane is at origin)
    Matrix model = MatrixIdentity();
    SetShaderValueMatrix(s->grid_shader, s->loc_matModel, model);

    // Pass camera position for distance-based LOD
    float cp[3] = { s->camera.position.x, s->camera.position.y, s->camera.position.z };
    SetShaderValue(s->grid_shader, s->loc_camPos, cp, SHADER_UNIFORM_VEC3);

    DrawModel(s->grid_plane, (Vector3){0, 0, 0}, 1.0f, WHITE);

    if (texOn) {
        rlActiveTextureSlot(1);
        rlDisableTexture();
        rlActiveTextureSlot(0);
    }
}

void scene_draw(const scene_t *s) {
    const theme_t *t = s->theme;
    draw_shader_grid(s, t->ground, t->grid_minor, t->grid_major,
                     t->axis_x, t->axis_z, t->tint);

    // Fullscreen ortho: distance grid for side views (top/bottom use the shader ground grid)
    if (s->ortho_mode >= ORTHO_FRONT && s->ortho_mode <= ORTHO_RIGHT) {
        float ext = s->ortho_span * 2.0f;
        float spacing = 10.0f;
        if (s->ortho_span > 200.0f) spacing = 50.0f;
        else if (s->ortho_span > 80.0f) spacing = 20.0f;
        else if (s->ortho_span < 20.0f) spacing = 2.0f;

        Color grid_minor = t->ortho_grid_minor;
        Color grid_major = t->ortho_grid_major;
        Vector3 center = s->camera.target;

        // Grid lines anchored to world origin (multiples of spacing from 0)
        float start_h, start_v;  // horizontal and vertical axis start values
        if (s->ortho_mode == ORTHO_FRONT || s->ortho_mode == ORTHO_BACK) {
            float z = center.z;
            start_h = floorf((center.x - ext) / spacing) * spacing;
            start_v = floorf((center.y - ext) / spacing) * spacing;
            for (float x = start_h; x <= center.x + ext; x += spacing) {
                bool major = fabsf(fmodf(x, spacing * 5)) < 0.1f;
                DrawLine3D((Vector3){x, center.y - ext, z},
                           (Vector3){x, center.y + ext, z}, major ? grid_major : grid_minor);
            }
            for (float y = start_v; y <= center.y + ext; y += spacing) {
                bool major = fabsf(fmodf(y, spacing * 5)) < 0.1f;
                DrawLine3D((Vector3){center.x - ext, y, z},
                           (Vector3){center.x + ext, y, z}, major ? grid_major : grid_minor);
            }
        } else {
            // Left / Right: ZY grid
            float x = center.x;
            start_h = floorf((center.z - ext) / spacing) * spacing;
            start_v = floorf((center.y - ext) / spacing) * spacing;
            for (float z = start_h; z <= center.z + ext; z += spacing) {
                bool major = fabsf(fmodf(z, spacing * 5)) < 0.1f;
                DrawLine3D((Vector3){x, center.y - ext, z},
                           (Vector3){x, center.y + ext, z}, major ? grid_major : grid_minor);
            }
            for (float y = start_v; y <= center.y + ext; y += spacing) {
                bool major = fabsf(fmodf(y, spacing * 5)) < 0.1f;
                DrawLine3D((Vector3){x, y, center.z - ext},
                           (Vector3){x, y, center.z + ext}, major ? grid_major : grid_minor);
            }
        }

        // Ground line for side views (fill is drawn as 2D overlay after EndMode3D)
        if (s->ortho_mode >= ORTHO_FRONT && s->ortho_mode <= ORTHO_RIGHT) {
            Color gnd_line = { 120, 120, 150, 200 };
            DrawLine3D((Vector3){-ext, 0, -ext}, (Vector3){ ext, 0, -ext}, gnd_line);
            DrawLine3D((Vector3){-ext, 0,  ext}, (Vector3){ ext, 0,  ext}, gnd_line);
            DrawLine3D((Vector3){-ext, 0, -ext}, (Vector3){-ext, 0,  ext}, gnd_line);
            DrawLine3D((Vector3){ ext, 0, -ext}, (Vector3){ ext, 0,  ext}, gnd_line);
        }
    }
}

void scene_draw_ortho_ground(const scene_t *s, int screen_w, int screen_h) {
    // Only for side ortho views (front/back/left/right)
    if (s->ortho_mode < ORTHO_FRONT || s->ortho_mode > ORTHO_RIGHT) return;

    // Project Y=0 world position to screen Y
    Vector3 ground_pt = s->camera.target;
    ground_pt.y = 0.0f;
    Vector2 screen_pos = GetWorldToScreen(ground_pt, s->camera);
    int ground_y = (int)screen_pos.y;

    // Clamp to screen bounds
    if (ground_y < 0) ground_y = 0;
    if (ground_y > screen_h) ground_y = screen_h;

    // Dark fill from just below ground line to bottom
    int fill_h = screen_h - ground_y - 1;
    if (fill_h > 0) {
        DrawRectangle(0, ground_y + 1, screen_w, fill_h, (Color){ 2, 2, 6, 180 });
    }
}

void scene_draw_sky(const scene_t *s) {
    ClearBackground(s->theme->sky);
}

void scene_cleanup(scene_t *s) {
    UnloadTexture(s->ground_tex);
    UnloadModel(s->grid_plane);
    UnloadShader(s->grid_shader);
    UnloadShader(s->lighting_shader);
    UnloadShader(s->instance_shader);
}
