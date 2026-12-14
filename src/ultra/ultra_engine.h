#ifndef DXBALL_ULTRA_ENGINE_H
#define DXBALL_ULTRA_ENGINE_H

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Runtime settings toggled by hotkeys or CLI args */
extern int ultra_smooth_240hz;   /* F9:  1 = 240Hz sub-pixel GPU interpolation, 0 = classic 60Hz stepped */
extern int ultra_vsync_enabled;  /* F10: 1 = Hardware DXGI VSync, 0 = unlocked tearing */
extern int ultra_show_hud;       /* F11: 1 = show compact FPS/Hz/mode HUD, 0 = hidden */
extern int ultra_linear_filter;  /* F8:  0 = crisp nearest-neighbor, 1 = smooth bilinear */
extern int ultra_fullscreen;     /* Alt+Enter: 1 = borderless fullscreen, 0 = resizable window */
extern int ultra_in_transition;  /* Non-zero during blocking palette fades / wait_frames */

/* High-frequency (240Hz+) logical game cursor position in [0..640, 0..480] */
extern float ultra_mouse_x_f;
extern float ultra_mouse_y_f;

/* Active Win32 window and 4:3 viewport in client pixels */
extern HWND ultra_window_hwnd;
extern int ultra_viewport_x;
extern int ultra_viewport_y;
extern int ultra_viewport_w;
extern int ultra_viewport_h;
extern int ultra_client_w;
extern int ultra_client_h;

/* Telemetry updated every frame */
extern double ultra_measured_fps;
extern double ultra_measured_frame_ms;
extern int ultra_monitor_hz;

/* Window / coordinate helpers (implemented in ultra_windows_adapter.c) */
void ultra_bind_windows(void);
void ultra_toggle_fullscreen(void);
void ultra_update_mouse_from_cursor(void);
void ultra_client_to_game(int cx, int cy, float *gx, float *gy);
void ultra_game_to_screen(int gx, int gy, int *sx, int *sy);
int ultra_detect_monitor_hz(HWND hwnd);
int ultra_pump_messages_nonblocking(int *quit_requested);
void ultra_apply_latched_clicks(void);

/* D3D11 renderer lifecycle (implemented in ultra_d3d11.cpp) */
int ultra_d3d11_init(HWND hwnd);
void ultra_d3d11_resize(int width, int height);
void ultra_d3d11_shutdown(void);
void ultra_d3d11_notify_palette_dirty(void);
void ultra_d3d11_release_surface_gpu(void *gpu_handle);

/* Present one frame at native display refresh (implemented in ultra_d3d11.cpp + ultra_sim_interp.cpp) */
void ultra_render_and_present(double alpha, int allow_gameplay_interp);

/* Interpolation snapshot & frame pacing (implemented in ultra_sim_interp.cpp) */
void ultra_snapshot_pre_tick(void);
void ultra_notify_game_flip(void);
void ultra_wait_frames_paced(int frames);

/* High-resolution 64-bit QPC timer in seconds */
double ultra_time_seconds(void);

#ifdef __cplusplus
}
#endif

#endif /* DXBALL_ULTRA_ENGINE_H */
