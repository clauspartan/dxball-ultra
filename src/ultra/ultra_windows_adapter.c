#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <mmsystem.h>
#include <string.h>
#include <math.h>
#include "ultra_engine.h"
#include "windows_adapter.h"
#include "sound.h"
#include "file.h"
#include "memory.h"
#include "midi.h"
#include "paddle.h"
#include "raster_host.h"
#include "bitmap.h"
#include "allocator.h"
#include "clock_api.h"
#include "platform.h"
#include "core.h"
#include "runtime.h"

typedef char WindowsAdapterRequiresI686[(sizeof(void *) == 4) ? 1 : -1];
typedef char WindowsMessageLayout[(sizeof(MSG) == sizeof(DxBallMessage)) ? 1 : -1];
typedef char WindowsMidiLayout[(sizeof(MIDIHDR) == sizeof(DxBallMidiHeader)) ? 1 : -1];

HWND ultra_window_hwnd = NULL;
int ultra_viewport_x = 0;
int ultra_viewport_y = 0;
int ultra_viewport_w = 640;
int ultra_viewport_h = 480;
int ultra_client_w = 640;
int ultra_client_h = 480;

static DxBallWindowProc registered_procedure = NULL;
static DxBallMidiCallback stream_callback = NULL;
static WINDOWPLACEMENT g_saved_placement;
static int g_has_saved_placement = 0;
static int g_latched_left_click = 0;
static int g_latched_right_click = 0;

void ultra_apply_latched_clicks(void)
{
    if (g_latched_left_click) {
        dxball_mouse_action = 1;
        g_latched_left_click = 0;
    } else if (g_latched_right_click) {
        dxball_mouse_action = 2;
        g_latched_right_click = 0;
    }
}

void ultra_client_to_game(int cx, int cy, float *gx, float *gy)
{
    int vw = ultra_viewport_w > 0 ? ultra_viewport_w : 640;
    int vh = ultra_viewport_h > 0 ? ultra_viewport_h : 480;
    float fx = ((float)(cx - ultra_viewport_x) / (float)vw) * 640.0f;
    float fy = ((float)(cy - ultra_viewport_y) / (float)vh) * 480.0f;
    if (fx < 0.0f) fx = 0.0f;
    if (fx > 639.99f) fx = 639.99f;
    if (fy < 0.0f) fy = 0.0f;
    if (fy > 479.99f) fy = 479.99f;
    if (gx) *gx = fx;
    if (gy) *gy = fy;
}

void ultra_game_to_screen(int gx, int gy, int *sx, int *sy)
{
    POINT pt;
    int vw = ultra_viewport_w > 0 ? ultra_viewport_w : 640;
    int vh = ultra_viewport_h > 0 ? ultra_viewport_h : 480;
    pt.x = ultra_viewport_x + (int)lround(((double)gx + 0.5) * (double)vw / 640.0);
    pt.y = ultra_viewport_y + (int)lround(((double)gy + 0.5) * (double)vh / 480.0);
    if (ultra_window_hwnd != NULL) {
        ClientToScreen(ultra_window_hwnd, &pt);
    }
    if (sx) *sx = pt.x;
    if (sy) *sy = pt.y;
}

void ultra_update_mouse_from_cursor(void)
{
    POINT pt;
    if (ultra_window_hwnd == NULL) return;
    if (!GetCursorPos(&pt)) return;
    if (!ScreenToClient(ultra_window_hwnd, &pt)) return;
    ultra_client_to_game(pt.x, pt.y, &ultra_mouse_x_f, &ultra_mouse_y_f);
    dxball_mouse_x = (DxBallInt)lround((double)ultra_mouse_x_f);
    dxball_mouse_y = (DxBallInt)lround((double)ultra_mouse_y_f);
}

int ultra_detect_monitor_hz(HWND hwnd)
{
    HMONITOR mon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFOEXA mi;
    DEVMODEA dm;
    memset(&mi, 0, sizeof(mi));
    mi.cbSize = sizeof(mi);
    if (GetMonitorInfoA(mon, (LPMONITORINFO)&mi)) {
        memset(&dm, 0, sizeof(dm));
        dm.dmSize = sizeof(dm);
        if (EnumDisplaySettingsA(mi.szDevice, ENUM_CURRENT_SETTINGS, &dm) && dm.dmDisplayFrequency > 0) {
            return (int)dm.dmDisplayFrequency;
        }
    }
    return 60;
}

static void apply_window_mode(HWND hwnd, int fullscreen)
{
    DWORD style = (DWORD)GetWindowLongA(hwnd, GWL_STYLE);
    if (fullscreen) {
        MONITORINFO mi;
        memset(&mi, 0, sizeof(mi));
        mi.cbSize = sizeof(mi);
        memset(&g_saved_placement, 0, sizeof(g_saved_placement));
        g_saved_placement.length = sizeof(g_saved_placement);
        if (GetWindowPlacement(hwnd, &g_saved_placement)) {
            g_has_saved_placement = 1;
        }
        if (GetMonitorInfoA(MonitorFromWindow(hwnd, MONITOR_DEFAULTTOPRIMARY), &mi)) {
            SetWindowLongA(hwnd, GWL_STYLE, (LONG)((style & ~(DWORD)WS_OVERLAPPEDWINDOW) | WS_POPUP | WS_VISIBLE));
            SetWindowPos(hwnd, HWND_TOP,
                         mi.rcMonitor.left, mi.rcMonitor.top,
                         mi.rcMonitor.right - mi.rcMonitor.left,
                         mi.rcMonitor.bottom - mi.rcMonitor.top,
                         SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
        }
    } else {
        SetWindowLongA(hwnd, GWL_STYLE, (LONG)((style & ~(DWORD)WS_POPUP) | WS_OVERLAPPEDWINDOW | WS_VISIBLE));
        if (g_has_saved_placement) {
            SetWindowPlacement(hwnd, &g_saved_placement);
            SetWindowPos(hwnd, NULL, 0, 0, 0, 0,
                         SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
        } else {
            RECT r = { 0, 0, 1280, 960 };
            int sw = GetSystemMetrics(SM_CXSCREEN);
            int sh = GetSystemMetrics(SM_CYSCREEN);
            int w, h, x, y;
            AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
            w = r.right - r.left;
            h = r.bottom - r.top;
            if (w > sw - 80 || h > sh - 80) {
                RECT r2 = { 0, 0, 960, 720 };
                AdjustWindowRect(&r2, WS_OVERLAPPEDWINDOW, FALSE);
                w = r2.right - r2.left;
                h = r2.bottom - r2.top;
            }
            x = (sw - w) / 2;
            y = (sh - h) / 2;
            if (x < 0) x = 0;
            if (y < 0) y = 0;
            SetWindowPos(hwnd, HWND_TOP, x, y, w, h, SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
        }
    }
    ultra_monitor_hz = ultra_detect_monitor_hz(hwnd);
}

void ultra_toggle_fullscreen(void)
{
    if (ultra_window_hwnd == NULL) return;
    ultra_fullscreen = 1 - ultra_fullscreen;
    apply_window_mode(ultra_window_hwnd, ultra_fullscreen);
}

int ultra_pump_messages_nonblocking(int *quit_requested)
{
    MSG msg;
    int pumped = 0;
    while (PeekMessageA(&msg, NULL, 0, 0, PM_REMOVE)) {
        if (msg.message == WM_QUIT) {
            if (quit_requested) *quit_requested = 1;
            return pumped;
        }
        TranslateMessage(&msg);
        DispatchMessageA(&msg);
        ++pumped;
    }
    return pumped;
}

static LRESULT CALLBACK window_callback(HWND window, UINT message, WPARAM wparam, LPARAM lparam)
{
    switch (message) {
    case WM_SIZE:
        if (wparam != SIZE_MINIMIZED) {
            int nw = LOWORD(lparam);
            int nh = HIWORD(lparam);
            if (nw > 0 && nh > 0) {
                ultra_d3d11_resize(nw, nh);
            }
        }
        return 0;

    case WM_SYSKEYDOWN:
        if (wparam == VK_RETURN && ((lparam & (1 << 29)) != 0)) {
            ultra_toggle_fullscreen();
            return 0;
        }
        break;

    case WM_KEYDOWN:
        if (wparam == VK_F9) {
            ultra_smooth_240hz = 1 - ultra_smooth_240hz;
            return 0;
        }
        if (wparam == VK_F10) {
            ultra_vsync_enabled = 1 - ultra_vsync_enabled;
            return 0;
        }
        if (wparam == VK_F11) {
            ultra_show_hud = 1 - ultra_show_hud;
            return 0;
        }
        if (wparam == VK_F8) {
            ultra_linear_filter = 1 - ultra_linear_filter;
            if (ultra_client_w > 0 && ultra_client_h > 0) {
                ultra_d3d11_resize(ultra_client_w, ultra_client_h);
            }
            return 0;
        }
        break;

    case WM_SETCURSOR:
        if (LOWORD(lparam) == HTCLIENT) {
            SetCursor(NULL);
            return TRUE;
        }
        return DefWindowProcA(window, message, wparam, lparam);

    case WM_MOUSEMOVE: {
        int cx = (int)(short)LOWORD(lparam);
        int cy = (int)(short)HIWORD(lparam);
        ultra_client_to_game(cx, cy, &ultra_mouse_x_f, &ultra_mouse_y_f);
        dxball_mouse_x = (DxBallInt)lround((double)ultra_mouse_x_f);
        dxball_mouse_y = (DxBallInt)lround((double)ultra_mouse_y_f);
        return 0;
    }

    case WM_LBUTTONDOWN:
        g_latched_left_click = 1;
        break;

    case WM_RBUTTONDOWN:
        g_latched_right_click = 1;
        break;

    case WM_CLOSE:
        DestroyWindow(window);
        return 0;

    case WM_ERASEBKGND:
        return 1;
    }

    if (registered_procedure != NULL) {
        return (LRESULT)registered_procedure((DxBallHandle)window, message,
            (DxBallHandle)wparam, (DxBallWindowResult)lparam);
    }
    return DefWindowProcA(window, message, wparam, lparam);
}

static void CALLBACK midi_callback(HMIDIOUT stream, UINT message, DWORD instance,
                                  DWORD parameter1, DWORD parameter2)
{
    stream_callback((DxBallMidiHandle)stream, message, instance,
        (DxBallMidiHeader *)parameter1, parameter2);
}

static DxBallHandle DXBALL_DDCALL load_icon(DxBallHandle instance, DxBallHandle name)
{
    HICON ic = LoadIconA((HINSTANCE)instance, (LPCSTR)name);
    if (ic == NULL) ic = LoadIconA(NULL, IDI_APPLICATION);
    return (DxBallHandle)ic;
}
static DxBallHandle DXBALL_DDCALL load_cursor(DxBallHandle instance, DxBallHandle name)
{ return (DxBallHandle)LoadCursorA((HINSTANCE)instance, (LPCSTR)name); }
static DxBallHandle DXBALL_DDCALL stock_object(DxBallInt object)
{ return (DxBallHandle)GetStockObject(object); }
static DxBallUInt DXBALL_DDCALL register_class(const DxBallWindowClass *input)
{
    WNDCLASSA record;
    registered_procedure = input->procedure;
    record.style = input->style; record.lpfnWndProc = window_callback;
    record.cbClsExtra = input->class_extra; record.cbWndExtra = input->window_extra;
    record.hInstance = (HINSTANCE)input->instance; record.hIcon = (HICON)input->icon;
    record.hCursor = (HCURSOR)input->cursor; record.hbrBackground = (HBRUSH)GetStockObject(BLACK_BRUSH);
    record.lpszMenuName = NULL; record.lpszClassName = input->name;
    return RegisterClassA(&record);
}
static DxBallHandle DXBALL_DDCALL create_window(DxBallUInt extended, const char *class_name,
    const char *title, DxBallUInt style, DxBallInt x, DxBallInt y, DxBallInt width,
    DxBallInt height, DxBallHandle parent, DxBallHandle menu, DxBallHandle instance, void *parameter)
{
    HWND hwnd;
    DWORD actual_style;
    int wx, wy, ww, wh;
    (void)title; (void)style; (void)x; (void)y; (void)width; (void)height;

    if (ultra_fullscreen) {
        int sw = GetSystemMetrics(SM_CXSCREEN);
        int sh = GetSystemMetrics(SM_CYSCREEN);
        actual_style = WS_POPUP | WS_VISIBLE;
        wx = 0; wy = 0; ww = sw; wh = sh;
    } else {
        RECT r = { 0, 0, 1280, 960 };
        int sw = GetSystemMetrics(SM_CXSCREEN);
        int sh = GetSystemMetrics(SM_CYSCREEN);
        actual_style = WS_OVERLAPPEDWINDOW;
        AdjustWindowRect(&r, actual_style, FALSE);
        ww = r.right - r.left;
        wh = r.bottom - r.top;
        if (ww > sw - 80 || wh > sh - 80) {
            RECT r2 = { 0, 0, 960, 720 };
            AdjustWindowRect(&r2, actual_style, FALSE);
            ww = r2.right - r2.left;
            wh = r2.bottom - r2.top;
        }
        wx = (sw - ww) / 2;
        wy = (sh - wh) / 2;
        if (wx < 0) wx = 0;
        if (wy < 0) wy = 0;
    }

    hwnd = CreateWindowExA(extended, class_name,
        "DX-Ball Ultra (240Hz VSync)  [Alt+Enter: Fullscreen | F9: Ultra/60Hz | F10: VSync | F11: HUD]",
        actual_style, wx, wy, ww, wh,
        (HWND)parent, (HMENU)menu, (HINSTANCE)instance, parameter);
    ultra_window_hwnd = hwnd;
    if (hwnd != NULL) {
        ultra_monitor_hz = ultra_detect_monitor_hz(hwnd);
    }
    return (DxBallHandle)hwnd;
}
static DxBallInt DXBALL_DDCALL show_window(DxBallHandle window, DxBallInt show)
{
    /* Avoid the original hide/show flicker during sound init */
    if (show == SW_HIDE) return 1;
    return ShowWindow((HWND)window, show);
}
static DxBallInt DXBALL_DDCALL update_window(DxBallHandle window)
{ return UpdateWindow((HWND)window); }
static DxBallHandle DXBALL_DDCALL set_focus(DxBallHandle window)
{ return (DxBallHandle)SetFocus((HWND)window); }
static DxBallInt DXBALL_DDCALL destroy_window(DxBallHandle window)
{ return DestroyWindow((HWND)window); }
static DxBallInt DXBALL_DDCALL message_box(DxBallHandle window, const char *message,
                                        const char *title, DxBallUInt flags)
{ return MessageBoxA((HWND)window, message, title, flags); }

static DxBallInt DXBALL_DDCALL cursor_position(DxBallPoint *point)
{
    ultra_update_mouse_from_cursor();
    if (point != NULL) {
        point->x = dxball_mouse_x;
        point->y = dxball_mouse_y;
    }
    return 1;
}
static DxBallInt DXBALL_DDCALL set_cursor_position(DxBallInt x, DxBallInt y)
{
    /* Clamp cursor inside playfield in fullscreen, or in windowed mode only while actively
       playing with the pointer already inside the client area (never fight moving outside). */
    if (ultra_window_hwnd != NULL && GetForegroundWindow() == ultra_window_hwnd) {
        if (!ultra_fullscreen) {
            POINT cur;
            RECT rc;
            if (dxball_display_mode != 1 || dxball_paused != 0) return 1;
            if (!GetCursorPos(&cur) || !ScreenToClient(ultra_window_hwnd, &cur)) return 1;
            GetClientRect(ultra_window_hwnd, &rc);
            if (cur.x < rc.left || cur.x >= rc.right || cur.y < rc.top || cur.y >= rc.bottom) {
                return 1;
            }
        }
        int sx, sy;
        ultra_game_to_screen(x, y, &sx, &sy);
        ultra_mouse_x_f = (float)x;
        ultra_mouse_y_f = (float)y;
        return SetCursorPos(sx, sy);
    }
    return 1;
}

static DxBallInt DXBALL_DDCALL peek_message(DxBallMessage *message, DxBallHandle window,
    DxBallUInt first, DxBallUInt last, DxBallUInt remove)
{
    MSG sdk; BOOL result;
    memcpy(&sdk, message, sizeof(sdk));
    result = PeekMessageA(&sdk, (HWND)window, first, last, remove);
    memcpy(message, &sdk, sizeof(sdk)); return result;
}
static DxBallInt DXBALL_DDCALL wait_message(void) { return WaitMessage(); }
static DxBallInt DXBALL_DDCALL get_message(DxBallMessage *message, DxBallHandle window,
    DxBallUInt first, DxBallUInt last)
{
    MSG sdk; BOOL result;
    memcpy(&sdk, message, sizeof(sdk)); result = GetMessageA(&sdk, (HWND)window, first, last);
    memcpy(message, &sdk, sizeof(sdk)); return result;
}
static DxBallInt DXBALL_DDCALL translate_message(const DxBallMessage *message)
{ MSG sdk; memcpy(&sdk, message, sizeof(sdk)); return TranslateMessage(&sdk); }
static DxBallWindowResult DXBALL_DDCALL dispatch_message(const DxBallMessage *message)
{ MSG sdk; memcpy(&sdk, message, sizeof(sdk)); return DispatchMessageA(&sdk); }
static DxBallWindowResult DXBALL_DDCALL default_proc(DxBallHandle window, DxBallUInt message,
    DxBallHandle wparam, DxBallWindowResult lparam)
{ return DefWindowProcA((HWND)window, message, (WPARAM)wparam, (LPARAM)lparam); }
static DxBallInt DXBALL_DDCALL post_message(DxBallHandle window, DxBallUInt message,
    DxBallHandle wparam, DxBallWindowResult lparam)
{ return PostMessageA((HWND)window, message, (WPARAM)wparam, (LPARAM)lparam); }
static void DXBALL_DDCALL post_quit(DxBallInt code) { PostQuitMessage(code); }
static DxBallHandle DXBALL_DDCALL set_cursor(DxBallHandle cursor)
{ return (DxBallHandle)SetCursor((HCURSOR)cursor); }
static DxBallHandle DXBALL_DDCALL set_capture(DxBallHandle window)
{ return (DxBallHandle)SetCapture((HWND)window); }
static DxBallInt DXBALL_DDCALL release_capture(void) { return ReleaseCapture(); }
static DxBallHandle DXBALL_DDCALL open_semaphore(DxBallUInt access, DxBallInt inherit, const char *name)
{ return (DxBallHandle)OpenSemaphoreA(access, inherit, name); }
static DxBallHandle DXBALL_DDCALL create_semaphore(const DxBallSecurityAttributes *attributes,
    DxBallInt initial, DxBallInt maximum, const char *name)
{
    SECURITY_ATTRIBUTES sdk;
    memcpy(&sdk, attributes, sizeof(sdk));
    return (DxBallHandle)CreateSemaphoreA(&sdk, initial, maximum, name);
}
static DxBallInt DXBALL_DDCALL close_handle(DxBallHandle handle)
{ return CloseHandle((HANDLE)handle); }
static DxBallInt DXBALL_DDCALL version_info(DxBallVersionInfo *version)
{
    /* Force platform = 1 so DX-Ball's internal clock uses timeGetTime() instead of the
       1996 32-bit QPC low-word division that wraps every 7 minutes on modern 10MHz QPC! */
    if (version != NULL) {
        version->major = 4;
        version->minor = 0;
        version->build = 950;
        version->platform = 1;
        version->service_pack[0] = '\0';
    }
    return 1;
}
static DxBallUInt DXBALL_DDCALL time_ms(void) { return timeGetTime(); }
static DxBallInt DXBALL_DDCALL clock_frequency(DxBallCounter *counter)
{
    LARGE_INTEGER sdk; BOOL result;
    memcpy(&sdk, counter, sizeof(sdk)); result = QueryPerformanceFrequency(&sdk);
    memcpy(counter, &sdk, sizeof(sdk)); return result;
}
static DxBallInt DXBALL_DDCALL clock_counter(DxBallCounter *counter)
{
    LARGE_INTEGER sdk; BOOL result;
    memcpy(&sdk, counter, sizeof(sdk)); result = QueryPerformanceCounter(&sdk);
    memcpy(counter, &sdk, sizeof(sdk)); return result;
}

static DxBallHandle DXBALL_DDCALL create_file(const char *name, DxBallUInt access,
    DxBallUInt share, void *security, DxBallUInt creation, DxBallUInt flags, DxBallHandle template_file)
{
    return (DxBallHandle)CreateFileA(name, access, share, (LPSECURITY_ATTRIBUTES)security,
        creation, flags, (HANDLE)template_file);
}
static DxBallUInt DXBALL_DDCALL file_size(DxBallHandle file, DxBallUInt *high)
{
    DWORD value, result;
    if (high != NULL) value = *high;
    result = GetFileSize((HANDLE)file, high != NULL ? &value : NULL);
    if (high != NULL) *high = value;
    return result;
}
static DxBallInt DXBALL_DDCALL read_file(DxBallHandle file, void *destination,
    DxBallUInt bytes, DxBallUInt *read, void *overlapped)
{
    DWORD transferred; BOOL result;
    result = ReadFile((HANDLE)file, destination, bytes, &transferred, (LPOVERLAPPED)overlapped);
    *read = transferred; return result;
}
static void *DXBALL_DDCALL local_alloc(DxBallUInt flags, size_t bytes)
{ return (void *)LocalAlloc(flags, bytes); }
static void *DXBALL_DDCALL local_free(void *memory) { return (void *)LocalFree((HLOCAL)memory); }
static DxBallMidiHandle DXBALL_DDCALL create_mapping(DxBallMidiHandle file, void *security,
    DxBallUInt protect, DxBallUInt high, DxBallUInt low, const char *name)
{ return (DxBallMidiHandle)CreateFileMappingA((HANDLE)file, (LPSECURITY_ATTRIBUTES)security, protect, high, low, name); }
static void *DXBALL_DDCALL map_view(DxBallMidiHandle mapping, DxBallUInt access,
    DxBallUInt high, DxBallUInt low, size_t bytes)
{ return MapViewOfFile((HANDLE)mapping, access, high, low, bytes); }
static DxBallInt DXBALL_DDCALL unmap_view(const void *memory) { return UnmapViewOfFile(memory); }
static DxBallMidiHandle DXBALL_DDCALL global_alloc(DxBallUInt flags, size_t bytes)
{ return (DxBallMidiHandle)GlobalAlloc(flags, bytes); }
static void *DXBALL_DDCALL global_lock(DxBallMidiHandle memory) { return GlobalLock((HGLOBAL)memory); }
static DxBallMidiHandle DXBALL_DDCALL global_handle(const void *memory)
{ return (DxBallMidiHandle)GlobalHandle(memory); }
static DxBallInt DXBALL_DDCALL global_unlock(DxBallMidiHandle memory) { return GlobalUnlock((HGLOBAL)memory); }
static DxBallMidiHandle DXBALL_DDCALL global_free(DxBallMidiHandle memory)
{ return (DxBallMidiHandle)GlobalFree((HGLOBAL)memory); }
static DxBallUInt DXBALL_DDCALL stream_open(DxBallMidiHandle *stream, DxBallUInt *device,
    DxBallUInt count, DxBallMidiCallback callback, size_t instance, DxBallUInt flags)
{
    HMIDISTRM sdk_stream; UINT sdk_device; MMRESULT result;
    stream_callback = callback; sdk_stream = (HMIDISTRM)*stream; sdk_device = *device;
    result = midiStreamOpen(&sdk_stream, &sdk_device, count, (DWORD_PTR)midi_callback, instance, flags);
    *stream = (DxBallMidiHandle)sdk_stream; *device = sdk_device; return result;
}
static DxBallUInt DXBALL_DDCALL stream_property(DxBallMidiHandle stream,
    DxBallMidiProperty *property, DxBallUInt flags)
{ return midiStreamProperty((HMIDISTRM)stream, (LPBYTE)property, flags); }
static DxBallUInt DXBALL_DDCALL prepare_header(DxBallMidiHandle stream, DxBallMidiHeader *header, DxBallUInt size)
{ return midiOutPrepareHeader((HMIDIOUT)stream, (LPMIDIHDR)header, size); }
static DxBallUInt DXBALL_DDCALL stream_out(DxBallMidiHandle stream, DxBallMidiHeader *header, DxBallUInt size)
{ return midiStreamOut((HMIDISTRM)stream, (LPMIDIHDR)header, size); }
static DxBallUInt DXBALL_DDCALL stream_restart(DxBallMidiHandle stream)
{ return midiStreamRestart((HMIDISTRM)stream); }
static DxBallUInt DXBALL_DDCALL stream_pause(DxBallMidiHandle stream)
{ return midiStreamPause((HMIDISTRM)stream); }
static DxBallUInt DXBALL_DDCALL out_reset(DxBallMidiHandle stream)
{ return midiOutReset((HMIDIOUT)stream); }
static DxBallUInt DXBALL_DDCALL unprepare_header(DxBallMidiHandle stream, DxBallMidiHeader *header, DxBallUInt size)
{ return midiOutUnprepareHeader((HMIDIOUT)stream, (LPMIDIHDR)header, size); }
static DxBallUInt DXBALL_DDCALL stream_close(DxBallMidiHandle stream)
{ return midiStreamClose((HMIDISTRM)stream); }

static DxBallInt DXBALL_RASTER_CALL raster_muldiv(DxBallInt number, DxBallInt numerator,
                              DxBallInt denominator)
{ return MulDiv(number, numerator, denominator); }

static void *DXBALL_HEAP_CALL heap_create(DxBallUInt flags, size_t initial, size_t maximum)
{ return (void *)HeapCreate((DWORD)flags, (DWORD)initial, (DWORD)maximum); }
static void *DXBALL_HEAP_CALL heap_allocate(void *heap, DxBallUInt flags, size_t bytes)
{ return HeapAlloc((HANDLE)heap, (DWORD)flags, (DWORD)bytes); }
static DxBallInt DXBALL_HEAP_CALL heap_release(void *heap, DxBallUInt flags, void *memory)
{ return (DxBallInt)HeapFree((HANDLE)heap, (DWORD)flags, memory); }

void ultra_bind_windows(void)
{
    DxBallHeapApi heap_api;
    heap_api.create = heap_create; heap_api.allocate = heap_allocate; heap_api.release = heap_release;
    dxball_bind_heap_api(&heap_api);
    dxball_window_load_icon = load_icon; dxball_window_load_cursor = load_cursor;
    dxball_window_stock_object = stock_object; dxball_window_register_class = register_class;
    dxball_window_create_window_ex = create_window; dxball_window_show_window = show_window;
    dxball_window_update_window = update_window; dxball_window_set_focus = set_focus;
    dxball_window_destroy_window = destroy_window; dxball_window_message_box = message_box;
    dxball_window_get_cursor_pos = cursor_position;
    dxball_window_peek_message = peek_message; dxball_window_wait_message = wait_message;
    dxball_window_get_message = get_message; dxball_window_translate_message = translate_message;
    dxball_window_dispatch_message = dispatch_message; dxball_window_default_window_proc = default_proc;
    dxball_window_post_message = post_message; dxball_window_post_quit_message = post_quit;
    dxball_window_set_cursor = set_cursor; dxball_window_set_capture = set_capture;
    dxball_window_release_capture = release_capture;
    dxball_window_open_semaphore = open_semaphore;
    dxball_window_create_semaphore = create_semaphore;
    dxball_window_get_version_ex = version_info;
    dxball_clock_ops.time_ms = time_ms; dxball_clock_ops.frequency = clock_frequency;
    dxball_clock_ops.counter = clock_counter; dxball_set_cursor_position = set_cursor_position;
    dxball_time_get_time = time_ms;
    dxball_query_performance_frequency = clock_frequency;
    dxball_query_performance_counter = clock_counter;
    dxball_raster_ops.muldiv = raster_muldiv;
    dxball_file_create = create_file; dxball_file_size = file_size;
    dxball_file_read = read_file; dxball_file_close = close_handle;
    dxball_local_alloc = local_alloc; dxball_local_free = local_free;
    dxball_midi_create_mapping = create_mapping; dxball_midi_map_view = map_view;
    dxball_midi_unmap_view = unmap_view;
    dxball_midi_global_alloc = global_alloc; dxball_midi_global_lock = global_lock;
    dxball_midi_global_handle = global_handle; dxball_midi_global_unlock = global_unlock;
    dxball_midi_global_free = global_free; dxball_midi_stream_open = stream_open;
    dxball_midi_stream_property = stream_property; dxball_midi_prepare_header = prepare_header;
    dxball_midi_stream_out = stream_out; dxball_midi_stream_restart = stream_restart;
    dxball_midi_stream_pause = stream_pause; dxball_midi_out_reset = out_reset;
    dxball_midi_unprepare_header = unprepare_header; dxball_midi_stream_close = stream_close;
}
