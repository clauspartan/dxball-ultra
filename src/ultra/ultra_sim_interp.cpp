#include "ultra_engine.h"
#include "ultra_d3d11.h"
#include "ultra_ddraw.h"

extern "C" {
#include "balls.h"
#include "bonuses.h"
#include "core.h"
#include "display.h"
#include "effects.h"
#include "paddle.h"
#include "particles.h"
#include "platform.h"
#include "resources.h"
#include "round.h"
#include "runtime.h"
}

#include <cmath>
#include <cstdlib>
#include <vector>

/* Globals shared with ultra_engine.h */
int ultra_smooth_240hz = 1;
int ultra_vsync_enabled = 1;
int ultra_show_hud = 1;
int ultra_linear_filter = 0;
int ultra_fullscreen = 1;
int ultra_in_transition = 0;

float ultra_mouse_x_f = 320.0f;
float ultra_mouse_y_f = 240.0f;

double ultra_measured_fps = 60.0;
double ultra_measured_frame_ms = 16.67;
int ultra_monitor_hz = 60;

/* Pre-tick position snapshots keyed by node pointer (zero changes to original structs!) */
struct EntityPosSnapshot {
    const void *ptr;
    float x;
    float y;
};

static std::vector<EntityPosSnapshot> g_prev_balls;
static std::vector<EntityPosSnapshot> g_prev_projectiles;
static std::vector<EntityPosSnapshot> g_prev_bonuses;
static std::vector<EntityPosSnapshot> g_prev_particles;
static int g_has_valid_snapshot = 0;

/* FPS telemetry rolling window */
static double g_last_present_time = 0.0;
static double g_fps_window_start = 0.0;
static int g_fps_frame_count = 0;

extern "C" double ultra_time_seconds(void)
{
    static LARGE_INTEGER freq = {};
    if (freq.QuadPart == 0) {
        QueryPerformanceFrequency(&freq);
    }
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    return (double)now.QuadPart / (double)freq.QuadPart;
}

static int find_snapshot(const std::vector<EntityPosSnapshot> &list, const void *ptr, float *ox, float *oy)
{
    for (size_t i = 0; i < list.size(); ++i) {
        if (list[i].ptr == ptr) {
            *ox = list[i].x;
            *oy = list[i].y;
            return 1;
        }
    }
    return 0;
}

extern "C" void ultra_snapshot_pre_tick(void)
{
    g_prev_balls.clear();
    g_prev_projectiles.clear();
    g_prev_bonuses.clear();
    g_prev_particles.clear();

    if (dxball_display_mode != 1 || dxball_paused != 0) {
        g_has_valid_snapshot = 0;
        return;
    }

    for (DxBallBallNode *b = dxball_balls.first; b != nullptr; b = b->next) {
        g_prev_balls.push_back({ b, (float)b->x, (float)b->y });
    }
    for (DxBallProjectileNode *p = dxball_projectiles.first; p != nullptr; p = p->next) {
        g_prev_projectiles.push_back({ p, (float)p->x, (float)p->y });
    }
    for (DxBallBonusNode *bn = dxball_bonuses.first; bn != nullptr; bn = bn->next) {
        g_prev_bonuses.push_back({ bn, (float)bn->x, (float)bn->y });
    }
    for (DxBallParticleNode *pt = dxball_particles.first; pt != nullptr; pt = pt->next) {
        g_prev_particles.push_back({ pt, (float)pt->x, (float)pt->y });
    }
    g_has_valid_snapshot = 1;
}

static void draw_sprite_bank_item(int bank, int slot, float x, float y, int color_key)
{
    if (bank < 0 || bank >= 3 || slot <= 0 || slot >= 255) return;
    DxBallSprite *sp = dxball_sprite_banks[bank].sprites[slot];
    if (sp == nullptr || sp->surface == nullptr) return;
    UltraSurface *us = ultra_as_surface(sp->surface);
    ultra_d3d11_draw_surface(us, x, y, (float)sp->width, (float)sp->height,
                             (float)sp->source_rect.left, (float)sp->source_rect.top,
                             (float)sp->source_rect.right, (float)sp->source_rect.bottom,
                             color_key);
}

static float compute_live_paddle_x(void)
{
    float half_w = (float)dxball_paddle_width * 0.5f;
    float min_x = half_w + 21.0f;
    float max_x = 618.0f - half_w;
    float px = ultra_mouse_x_f;
    if (px < min_x) px = min_x;
    if (px > max_x) px = max_x;
    return px;
}

static void render_gameplay_interpolated(float alpha)
{
    /* 1. Static board surface (background + bricks + score + lives + brick-crack overlays) */
    UltraSurface *board = ultra_as_surface(dxball_board_surface);
    if (board != nullptr) {
        ultra_d3d11_draw_surface(board, 0.0f, 0.0f, 640.0f, 480.0f,
                                 0.0f, 0.0f, (float)board->width, (float)board->height, 0);
    }

    /* 2. Active brick explosion animations (kind == 1) */
    for (DxBallBrickEffectNode *ef = dxball_brick_effects.first; ef != nullptr; ef = ef->next) {
        if (ef->kind == 1 && ef->frames > 0) {
            int sp = ef->sprite - 1;
            if (sp < 22) sp = 22;
            draw_sprite_bank_item(0, sp, (float)ef->x, (float)ef->y, 0);
        }
    }

    /* 3. Laser projectiles (sub-pixel interpolated!) */
    for (DxBallProjectileNode *p = dxball_projectiles.first; p != nullptr; p = p->next) {
        float px = (float)p->x;
        float py = (float)p->y;
        float prev_x, prev_y;
        if (g_has_valid_snapshot && find_snapshot(g_prev_projectiles, p, &prev_x, &prev_y)) {
            if (std::fabs(px - prev_x) < 40.0f && std::fabs(py - prev_y) < 40.0f) {
                px = prev_x + (px - prev_x) * alpha;
                py = prev_y + (py - prev_y) * alpha;
            }
        }
        draw_sprite_bank_item(0, 32, px, py, 1);
    }

    /* 4. Fireball explosion effects */
    for (DxBallFireEffectNode *fe = dxball_fire_effects.first; fe != nullptr; fe = fe->next) {
        int frame = fe->ticks - 1;
        if (frame >= 0 && frame < 22) {
            draw_sprite_bank_item(0, frame + 145, (float)fe->x, (float)fe->y, 1);
        }
    }

    /* 5. Paddle at LIVE 240Hz mouse X (sub-4ms latency!) */
    float live_paddle_x = compute_live_paddle_x();
    DxBallSprite *base_paddle = dxball_sprite_banks[0].sprites[dxball_paddle_sprite];
    if (base_paddle != nullptr && base_paddle->width > 0) {
        int factor = dxball_paddle_width / base_paddle->width;
        int sprite = factor * 4 + dxball_paddle_frame;
        int offset_y = 0;

        if (dxball_bonus_8_active == 1) {
            sprite += 104;
            offset_y = 15;
        } else if (dxball_attached_ball_cue == 1) {
            sprite += 84;
            if (sprite > 0 && sprite < 255 && dxball_sprite_banks[0].sprites[sprite] != nullptr) {
                offset_y = dxball_sprite_banks[0].sprites[sprite]->height - 14;
            }
        } else {
            sprite += 64;
            offset_y = 0;
        }

        if (dxball_attached_ball_cue == 1 &&
            dxball_paddle_overlay_sprite > 0 && dxball_paddle_overlay_sprite < 255 &&
            dxball_sprite_banks[0].sprites[dxball_paddle_overlay_sprite] != nullptr) {
            DxBallSprite *ov = dxball_sprite_banks[0].sprites[dxball_paddle_overlay_sprite];
            int margin = (dxball_bonus_8_active == 1)
                ? (int)((double)dxball_paddle_width * 0.075)
                : (int)((double)dxball_paddle_width * 0.03);
            float ov_x = live_paddle_x - (float)dxball_paddle_width * 0.5f + (float)margin;
            float ov_y = (float)dxball_paddle_y - 14.0f;
            float sl = (float)margin;
            float sr = (float)(dxball_paddle_width - margin);
            if (sr > (float)ov->width) sr = (float)ov->width;
            if (sr > sl) {
                ultra_d3d11_draw_surface(ultra_as_surface(ov->surface),
                                         ov_x, ov_y, sr - sl, (float)ov->height,
                                         sl, 0.0f, sr, (float)ov->height, 1);
            }
        }

        draw_sprite_bank_item(0, sprite,
                              live_paddle_x - (float)dxball_paddle_width * 0.5f,
                              (float)(dxball_paddle_y - offset_y), 1);
    }

    /* 6. Balls (attached balls glide locked to 240Hz paddle; free balls sub-pixel interpolate!) */
    for (DxBallBallNode *b = dxball_balls.first; b != nullptr; b = b->next) {
        if (b->sprite <= 0 || b->sprite >= 255) continue;
        DxBallSprite *sp = dxball_sprite_banks[0].sprites[b->sprite];
        if (sp == nullptr) continue;

        float bx, by;
        if (b->attached != 0) {
            bx = live_paddle_x + (float)b->attach_offset;
            by = (float)(dxball_paddle_y - sp->height);
        } else {
            bx = (float)b->x;
            by = (float)b->y;
            float prev_x, prev_y;
            if (g_has_valid_snapshot && find_snapshot(g_prev_balls, b, &prev_x, &prev_y)) {
                if (std::fabs(bx - prev_x) < 40.0f && std::fabs(by - prev_y) < 40.0f) {
                    bx = prev_x + (bx - prev_x) * alpha;
                    by = prev_y + (by - prev_y) * alpha;
                }
            }
        }
        draw_sprite_bank_item(0, b->sprite, bx, by, 1);
    }

    /* 7. Falling power-up bonuses (sub-pixel interpolated!) */
    for (DxBallBonusNode *bn = dxball_bonuses.first; bn != nullptr; bn = bn->next) {
        float bx = (float)bn->x;
        float by = (float)bn->y;
        float prev_x, prev_y;
        if (g_has_valid_snapshot && find_snapshot(g_prev_bonuses, bn, &prev_x, &prev_y)) {
            if (std::fabs(bx - prev_x) < 40.0f && std::fabs(by - prev_y) < 40.0f) {
                bx = prev_x + (bx - prev_x) * alpha;
                by = prev_y + (by - prev_y) * alpha;
            }
        }
        draw_sprite_bank_item(0, bn->sprite, bx, by, 0);
    }

    /* 8. Particles (2x2 palettized quads, sub-pixel interpolated!) */
    for (DxBallParticleNode *pt = dxball_particles.first; pt != nullptr; pt = pt->next) {
        float px = (float)pt->x;
        float py = (float)pt->y;
        float prev_x, prev_y;
        if (g_has_valid_snapshot && find_snapshot(g_prev_particles, pt, &prev_x, &prev_y)) {
            if (std::fabs(px - prev_x) < 40.0f && std::fabs(py - prev_y) < 40.0f) {
                px = prev_x + (px - prev_x) * alpha;
                py = prev_y + (py - prev_y) * alpha;
            }
        }
        ultra_d3d11_draw_pal_rect(px, py, 2.0f, 2.0f, (uint8_t)(pt->color & 0xFF));
    }

    /* 9. Last-brick lightning strike */
    if (dxball_lightning_frames > 0 && dxball_sprite_banks[2].sprites[1] != nullptr) {
        DxBallSprite *bolt = dxball_sprite_banks[2].sprites[1];
        float bw = (float)(dxball_lightning_rect.right - dxball_lightning_rect.left);
        float bh = (float)(dxball_lightning_rect.bottom - dxball_lightning_rect.top);
        if (bw > 0.0f && bh > 0.0f) {
            ultra_d3d11_draw_surface(ultra_as_surface(bolt->surface),
                                     (float)dxball_lightning_x, (float)dxball_lightning_y,
                                     bw, bh,
                                     (float)dxball_lightning_rect.left, (float)dxball_lightning_rect.top,
                                     (float)dxball_lightning_rect.right, (float)dxball_lightning_rect.bottom,
                                     1);
        }
    }
}

static void render_primary_framebuffer(void)
{
    UltraSurface *primary = ultra_as_surface(dxball_primary_surface);
    if (primary != nullptr) {
        ultra_d3d11_draw_surface(primary, 0.0f, 0.0f, 640.0f, 480.0f,
                                 0.0f, 0.0f, (float)primary->width, (float)primary->height, 0);
    }
}

extern "C" void ultra_render_and_present(double alpha, int allow_gameplay_interp)
{
    if (alpha < 0.0) alpha = 0.0;
    if (alpha > 1.0) alpha = 1.0;

    ultra_d3d11_begin_frame();

    int use_interp = (allow_gameplay_interp != 0 &&
                      ultra_smooth_240hz != 0 &&
                      ultra_in_transition == 0 &&
                      dxball_display_mode == 1 &&
                      dxball_paused == 0 &&
                      dxball_restart_requested == 0 &&
                      dxball_board_surface != nullptr &&
                      dxball_sprite_banks[0].sprites[dxball_paddle_sprite] != nullptr);

    if (use_interp) {
        render_gameplay_interpolated((float)alpha);
    } else {
        render_primary_framebuffer();
    }

    ultra_d3d11_draw_hud();
    ultra_d3d11_end_frame_and_present();

    /* Update rolling FPS & frame time telemetry */
    double now = ultra_time_seconds();
    if (g_last_present_time > 0.0) {
        double dt_ms = (now - g_last_present_time) * 1000.0;
        if (dt_ms > 0.0 && dt_ms < 250.0) {
            ultra_measured_frame_ms = ultra_measured_frame_ms * 0.9 + dt_ms * 0.1;
        }
    }
    g_last_present_time = now;

    if (g_fps_window_start == 0.0) {
        g_fps_window_start = now;
        g_fps_frame_count = 0;
    }
    ++g_fps_frame_count;
    double elapsed = now - g_fps_window_start;
    if (elapsed >= 0.25) {
        ultra_measured_fps = (double)g_fps_frame_count / elapsed;
        g_fps_window_start = now;
        g_fps_frame_count = 0;
    }
}

extern "C" void ultra_notify_game_flip(void)
{
    /* During normal loop, the main loop handles 240Hz VSync presentation.
       During blocking transitions (like intro setup), we still keep primary updated. */
}

extern "C" void ultra_wait_frames_paced(int frames)
{
    if (frames <= 0) return;

    /* Paced at exact original 60Hz timing while presenting smoothly at 240Hz VSync! */
    int prev_transition = ultra_in_transition;
    ultra_in_transition = 1;

    double target_duration = (double)frames / 60.0;
    double start = ultra_time_seconds();
    int quit = 0;

    do {
        ultra_pump_messages_nonblocking(&quit);
        if (quit) break;
        ultra_render_and_present(1.0, 0);
    } while ((ultra_time_seconds() - start) < target_duration);

    ultra_in_transition = prev_transition;
}
