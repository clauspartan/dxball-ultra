#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <mmsystem.h>

#include "ultra_engine.h"

extern "C" {
#include "allocator.h"
#include "core.h"
#include "display.h"
#include "paddle.h"
#include "platform.h"
#include "runtime.h"
#include "startup.h"
#include "trig.h"
}

#include <cstdio>
#include <cstring>

typedef BOOL (WINAPI *PFN_SetProcessDpiAwarenessContext)(DPI_AWARENESS_CONTEXT);

static void enable_dpi_awareness(void)
{
    HMODULE user32 = GetModuleHandleA("user32.dll");
    if (user32 != NULL) {
        PFN_SetProcessDpiAwarenessContext fn =
            reinterpret_cast<PFN_SetProcessDpiAwarenessContext>(
                GetProcAddress(user32, "SetProcessDpiAwarenessContext"));
        if (fn != nullptr) {
            fn(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
            return;
        }
    }
    SetProcessDPIAware();
}

static void parse_cli_flags(const char *cmd)
{
    if (cmd == nullptr) return;
    if (std::strstr(cmd, "--windowed") != nullptr) ultra_fullscreen = 0;
    if (std::strstr(cmd, "--fullscreen") != nullptr) ultra_fullscreen = 1;
    if (std::strstr(cmd, "--classic") != nullptr) ultra_smooth_240hz = 0;
    if (std::strstr(cmd, "--no-vsync") != nullptr) ultra_vsync_enabled = 0;
    if (std::strstr(cmd, "--no-hud") != nullptr) ultra_show_hud = 0;
}

static void ensure_assets_directory(void)
{
    /* If running from build dir or repo root, check if ./game/ has mball2.sbk */
    if (GetFileAttributesA("mball2.sbk") != INVALID_FILE_ATTRIBUTES) {
        return;
    }
    if (GetFileAttributesA("game\\mball2.sbk") != INVALID_FILE_ATTRIBUTES) {
        SetCurrentDirectoryA("game");
        return;
    }
    /* Also check relative to executable directory */
    char exe_path[MAX_PATH];
    DWORD len = GetModuleFileNameA(NULL, exe_path, MAX_PATH);
    if (len > 0 && len < MAX_PATH) {
        char *slash = std::strrchr(exe_path, '\\');
        if (slash != nullptr) {
            *slash = '\0';
            char probe[MAX_PATH];
            std::snprintf(probe, sizeof(probe), "%s\\mball2.sbk", exe_path);
            if (GetFileAttributesA(probe) != INVALID_FILE_ATTRIBUTES) {
                SetCurrentDirectoryA(exe_path);
                return;
            }
            std::snprintf(probe, sizeof(probe), "%s\\game\\mball2.sbk", exe_path);
            if (GetFileAttributesA(probe) != INVALID_FILE_ATTRIBUTES) {
                char gdir[MAX_PATH];
                std::snprintf(gdir, sizeof(gdir), "%s\\game", exe_path);
                SetCurrentDirectoryA(gdir);
                return;
            }
        }
    }
}

int WINAPI WinMain(HINSTANCE instance, HINSTANCE previous, LPSTR command_line, int show)
{
    (void)previous;

    enable_dpi_awareness();
    parse_cli_flags(command_line);
    ensure_assets_directory();

    /* Request 1ms Windows timer precision for accurate audio/clock */
    timeBeginPeriod(1);

    ultra_bind_windows();
    if (dxball_runtime_heap == NULL) {
        dxball_initialize_runtime_heap();
    }

    if (dxball_claim_instance() == 0) {
        dxball_window_message_box(0, "DX-Ball is already running.", "DX-Ball Ultra", 0);
        timeEndPeriod(1);
        return 0;
    }

    if (dxball_initialize_fullscreen((DxBallHandle)instance, show) == 0) {
        dxball_close_instance();
        timeEndPeriod(1);
        return 1;
    }

    dxball_detect_clock();
    dxball_initialize_trig();
    dxball_application_active = 1;
    dxball_control_pressed = 0;
    dxball_shift_pressed = 0;
    ultra_update_mouse_from_cursor();
    dxball_mouse_action = 0;

    /* Initialize device state & splash mode immediately so we can enable full particles */
    dxball_initialize_device_state();
    /* Keep hardware-accelerated full-particle mode (startup calibration returns immediately) */
    dxball_wait_vertical_blank = 1;
    dxball_reduced_particles = 0;
    dxball_initialize_mode();
    dxball_device_reset_requested = 0;
    dxball_surface_restore_requested = 0;

    /* Fixed 60.000 Hz authentic simulation timestep + 240Hz VSync interpolated rendering! */
    const double SIM_DT = 1.0 / 60.0;
    double prev_time = ultra_time_seconds();
    double accumulator = 0.0;
    int quit_requested = 0;

    while (!quit_requested) {
        ultra_pump_messages_nonblocking(&quit_requested);
        if (quit_requested) break;

        if (dxball_application_active == 0) {
            /* Sleeping cleanly when minimized/unfocused */
            WaitMessage();
            prev_time = ultra_time_seconds();
            accumulator = 0.0;
            continue;
        }

        double now = ultra_time_seconds();
        double frame_dt = now - prev_time;
        prev_time = now;

        /* Clamp dt after pauses/mode transitions/drag so simulation never fast-forwards */
        if (frame_dt < 0.0) frame_dt = 0.0;
        if (frame_dt > 0.1) frame_dt = 0.1;

        accumulator += frame_dt;

        /* Read live 240Hz mouse position before simulation & render */
        ultra_update_mouse_from_cursor();

        int steps = 0;
        while (accumulator >= SIM_DT && steps < 4) {
            ultra_apply_latched_clicks();
            ultra_snapshot_pre_tick();
            dxball_dispatch_frame();
            accumulator -= SIM_DT;
            ++steps;

            /* If a blocking fade/mode transition occurred inside dispatch_frame, reset clock cleanly */
            double after_tick = ultra_time_seconds();
            if ((after_tick - now) > 0.05) {
                prev_time = after_tick;
                accumulator = 0.0;
                break;
            }
        }
        if (steps >= 4 && accumulator > SIM_DT) {
            accumulator = 0.0;
        }

        /* Re-sample live mouse right before presenting for lowest possible 240Hz paddle latency */
        ultra_update_mouse_from_cursor();

        double alpha = accumulator / SIM_DT;
        ultra_render_and_present(alpha, 1);
    }

    ultra_d3d11_shutdown();
    dxball_close_instance();
    timeEndPeriod(1);
    return 0;
}
