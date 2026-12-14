#include "ultra_ddraw.h"
#include "ultra_engine.h"

extern "C" {
#include "directx_factory.h"
#include "display.h"
#include "device.h"
}

#include <algorithm>
#include <cstring>

static DxBallPaletteEntry g_active_palette[256];

const DxBallPaletteEntry *ultra_ddraw_get_palette(void)
{
    return g_active_palette;
}

UltraSurface *ultra_as_surface(DxBallDDSurface *surface)
{
    return static_cast<UltraSurface *>(surface);
}

/* =========================== UltraSurface =========================== */

UltraSurface::UltraSurface(int w, int h, int primary)
    : width(w > 0 ? w : 640),
      height(h > 0 ? h : 480),
      pitch(w > 0 ? w : 640),
      ref_count(1),
      is_primary(primary),
      has_color_key(0),
      color_key_low(0),
      color_key_high(0),
      version(1),
      pixels((size_t)(w > 0 ? w : 640) * (size_t)(h > 0 ? h : 480), 0),
      attached_back(nullptr),
      palette(nullptr),
      clipper(nullptr),
      gpu_handle(nullptr)
{
}

UltraSurface::~UltraSurface()
{
    if (gpu_handle != nullptr) {
        ultra_d3d11_release_surface_gpu(gpu_handle);
        gpu_handle = nullptr;
    }
    if (attached_back != nullptr) {
        attached_back->release();
        attached_back = nullptr;
    }
}

HRESULT DXBALL_DDCALL UltraSurface::query_interface(const DxBallDDGuid &, void **out)
{
    if (out) *out = nullptr;
    return E_NOINTERFACE;
}

ULONG DXBALL_DDCALL UltraSurface::add_ref()
{
    return (ULONG)(++ref_count);
}

ULONG DXBALL_DDCALL UltraSurface::release()
{
    int r = --ref_count;
    if (r <= 0) {
        delete this;
        return 0;
    }
    return (ULONG)r;
}

HRESULT DXBALL_DDCALL UltraSurface::add_attached_surface(DxBallDDSurface *) { return 0; }
HRESULT DXBALL_DDCALL UltraSurface::add_overlay_dirty_rect(DxBallRect *) { return 0; }
HRESULT DXBALL_DDCALL UltraSurface::blt_batch(DxBallDDBltBatch *, DWORD, DWORD) { return 0; }
HRESULT DXBALL_DDCALL UltraSurface::delete_attached_surface(DWORD, DxBallDDSurface *) { return 0; }
HRESULT DXBALL_DDCALL UltraSurface::enum_attached_surfaces(void *, DxBallDDEnumSurface) { return 0; }
HRESULT DXBALL_DDCALL UltraSurface::enum_overlay_z_orders(DWORD, void *, DxBallDDEnumSurface) { return 0; }

HRESULT DXBALL_DDCALL UltraSurface::blt(DxBallRect *dst_rect, DxBallDDSurface *src_iface,
                                        DxBallRect *src_rect, DWORD flags, DxBallDDBltFx *blt_fx)
{
    int dl = 0, dt = 0, dr = width, db = height;
    if (dst_rect != nullptr) {
        dl = dst_rect->left;
        dt = dst_rect->top;
        dr = dst_rect->right;
        db = dst_rect->bottom;
    }

    /* DDBLT_COLORFILL (0x400) */
    if ((flags & 0x400u) != 0) {
        uint8_t fill_color = 0;
        if (blt_fx != nullptr) {
            const DxBallColorFillFx *cf = reinterpret_cast<const DxBallColorFillFx *>(blt_fx);
            fill_color = (uint8_t)(cf->fill_color & 0xFFu);
        }
        int cl = std::max(0, dl);
        int ct = std::max(0, dt);
        int cr = std::min(width, dr);
        int cb = std::min(height, db);
        if (cl < cr && ct < cb) {
            for (int y = ct; y < cb; ++y) {
                std::memset(pixels.data() + (size_t)y * (size_t)pitch + (size_t)cl,
                            fill_color, (size_t)(cr - cl));
            }
            mark_dirty();
        }
        return 0;
    }

    if (src_iface == nullptr) {
        return 0;
    }

    UltraSurface *src = static_cast<UltraSurface *>(src_iface);
    int sl = 0, st = 0, sr = src->width, sb = src->height;
    if (src_rect != nullptr) {
        sl = src_rect->left;
        st = src_rect->top;
        sr = src_rect->right;
        sb = src_rect->bottom;
    }

    int dw = dr - dl;
    int dh = db - dt;
    int sw = sr - sl;
    int sh = sb - st;
    if (dw <= 0 || dh <= 0 || sw <= 0 || sh <= 0) {
        return 0;
    }

    bool use_key = ((flags & 0x8000u) != 0);
    uint8_t key_lo = src->color_key_low;
    uint8_t key_hi = src->color_key_high;

    /* Fast path: 1:1 non-stretched copy */
    if (dw == sw && dh == sh) {
        int copy_dl = dl, copy_dt = dt;
        int copy_sl = sl, copy_st = st;
        int copy_w = dw, copy_h = dh;

        if (copy_dl < 0) { copy_sl -= copy_dl; copy_w += copy_dl; copy_dl = 0; }
        if (copy_dt < 0) { copy_st -= copy_dt; copy_h += copy_dt; copy_dt = 0; }
        if (copy_sl < 0) { copy_dl -= copy_sl; copy_w += copy_sl; copy_sl = 0; }
        if (copy_st < 0) { copy_dt -= copy_st; copy_h += copy_st; copy_st = 0; }
        if (copy_dl + copy_w > width) copy_w = width - copy_dl;
        if (copy_dt + copy_h > height) copy_h = height - copy_dt;
        if (copy_sl + copy_w > src->width) copy_w = src->width - copy_sl;
        if (copy_st + copy_h > src->height) copy_h = src->height - copy_st;

        if (copy_w <= 0 || copy_h <= 0) return 0;

        if (!use_key) {
            if (src == this && copy_dt > copy_st) {
                for (int row = copy_h - 1; row >= 0; --row) {
                    std::memmove(pixels.data() + (size_t)(copy_dt + row) * (size_t)pitch + (size_t)copy_dl,
                                 src->pixels.data() + (size_t)(copy_st + row) * (size_t)src->pitch + (size_t)copy_sl,
                                 (size_t)copy_w);
                }
            } else {
                for (int row = 0; row < copy_h; ++row) {
                    std::memmove(pixels.data() + (size_t)(copy_dt + row) * (size_t)pitch + (size_t)copy_dl,
                                 src->pixels.data() + (size_t)(copy_st + row) * (size_t)src->pitch + (size_t)copy_sl,
                                 (size_t)copy_w);
                }
            }
        } else {
            for (int row = 0; row < copy_h; ++row) {
                uint8_t *dst_row = pixels.data() + (size_t)(copy_dt + row) * (size_t)pitch + (size_t)copy_dl;
                const uint8_t *src_row = src->pixels.data() + (size_t)(copy_st + row) * (size_t)src->pitch + (size_t)copy_sl;
                for (int col = 0; col < copy_w; ++col) {
                    uint8_t px = src_row[col];
                    if (px < key_lo || px > key_hi) {
                        dst_row[col] = px;
                    }
                }
            }
        }
        mark_dirty();
        return 0;
    }

    /* Stretched nearest-neighbor blit */
    int cl = std::max(0, dl);
    int ct = std::max(0, dt);
    int cr = std::min(width, dr);
    int cb = std::min(height, db);
    if (cl >= cr || ct >= cb) return 0;

    std::vector<uint8_t> self_copy;
    const uint8_t *src_base = src->pixels.data();
    if (src == this) {
        self_copy = pixels;
        src_base = self_copy.data();
    }

    for (int y = ct; y < cb; ++y) {
        int sy = st + ((y - dt) * sh) / dh;
        if (sy < 0 || sy >= src->height) continue;
        uint8_t *dst_row = pixels.data() + (size_t)y * (size_t)pitch;
        const uint8_t *src_row = src_base + (size_t)sy * (size_t)src->pitch;
        for (int x = cl; x < cr; ++x) {
            int sx = sl + ((x - dl) * sw) / dw;
            if (sx < 0 || sx >= src->width) continue;
            uint8_t px = src_row[sx];
            if (!use_key || px < key_lo || px > key_hi) {
                dst_row[x] = px;
            }
        }
    }

    mark_dirty();
    return 0;
}

HRESULT DXBALL_DDCALL UltraSurface::blt_fast(DWORD dx, DWORD dy, DxBallDDSurface *src_iface,
                                             DxBallRect *src_rect, DWORD flags)
{
    if (src_iface == nullptr) return 0;
    UltraSurface *src = static_cast<UltraSurface *>(src_iface);

    int sl = 0, st = 0, sr = src->width, sb = src->height;
    if (src_rect != nullptr) {
        sl = src_rect->left;
        st = src_rect->top;
        sr = src_rect->right;
        sb = src_rect->bottom;
    }

    DxBallRect dst;
    dst.left = (DxBallInt)dx;
    dst.top = (DxBallInt)dy;
    dst.right = dst.left + (sr - sl);
    dst.bottom = dst.top + (sb - st);

    /* DDBLTFAST_SRCCOLORKEY is bit 0 (0x01) -> map to DDBLT_KEYSRC (0x8000) */
    DWORD blt_flags = ((flags & 0x01u) != 0) ? 0x8000u : 0u;
    return blt(&dst, src_iface, src_rect, blt_flags, nullptr);
}

HRESULT DXBALL_DDCALL UltraSurface::flip(DxBallDDSurface *, DWORD)
{
    if (attached_back != nullptr) {
        /* True page-flip: swap pixel buffers so ping-pong dirty regions stay exact! */
        pixels.swap(attached_back->pixels);
        mark_dirty();
        attached_back->mark_dirty();
    }
    ultra_notify_game_flip();
    return 0;
}

HRESULT DXBALL_DDCALL UltraSurface::get_attached_surface(DxBallDDCaps *, DxBallDDSurface **out)
{
    if (out == nullptr) return E_POINTER;
    if (attached_back != nullptr) {
        attached_back->add_ref();
        *out = attached_back;
        return 0;
    }
    *out = nullptr;
    return E_FAIL;
}

HRESULT DXBALL_DDCALL UltraSurface::get_blt_status(DWORD) { return 0; }
HRESULT DXBALL_DDCALL UltraSurface::get_caps(DxBallDDCaps *) { return 0; }
HRESULT DXBALL_DDCALL UltraSurface::get_clipper(DxBallDDClipper **out)
{
    if (out) *out = clipper;
    return 0;
}
HRESULT DXBALL_DDCALL UltraSurface::get_color_key(DWORD, DxBallColorKey *out)
{
    if (out) {
        out->low = color_key_low;
        out->high = color_key_high;
    }
    return 0;
}
HRESULT DXBALL_DDCALL UltraSurface::get_dc(HDC *) { return E_NOTIMPL; }
HRESULT DXBALL_DDCALL UltraSurface::get_flip_status(DWORD) { return 0; }
HRESULT DXBALL_DDCALL UltraSurface::get_overlay_position(LONG *, LONG *) { return E_NOTIMPL; }
HRESULT DXBALL_DDCALL UltraSurface::get_palette(DxBallDDPalette **out)
{
    if (out) *out = palette;
    return 0;
}
HRESULT DXBALL_DDCALL UltraSurface::get_pixel_format(DxBallDDPixelFormat *) { return 0; }

HRESULT DXBALL_DDCALL UltraSurface::get_desc(DxBallSurfaceDesc *desc)
{
    if (desc == nullptr) return E_POINTER;
    desc->size = sizeof(DxBallSurfaceDesc);
    desc->flags = 0x0E;
    desc->width = (DWORD)width;
    desc->height = (DWORD)height;
    desc->pitch = (LONG)pitch;
    desc->pixels = pixels.data();
    return 0;
}

HRESULT DXBALL_DDCALL UltraSurface::initialize(DxBallDDraw *, DxBallSurfaceDesc *) { return 0; }
HRESULT DXBALL_DDCALL UltraSurface::is_lost() { return 0; }

HRESULT DXBALL_DDCALL UltraSurface::lock(DxBallRect *rect, DxBallSurfaceDesc *desc, DWORD, HANDLE)
{
    if (desc == nullptr) return E_POINTER;
    desc->size = sizeof(DxBallSurfaceDesc);
    desc->flags = 0x0E;
    desc->width = (DWORD)width;
    desc->height = (DWORD)height;
    desc->pitch = (LONG)pitch;
    if (rect != nullptr) {
        desc->pixels = pixels.data() + (size_t)rect->top * (size_t)pitch + (size_t)rect->left;
    } else {
        desc->pixels = pixels.data();
    }
    return 0;
}

HRESULT DXBALL_DDCALL UltraSurface::release_dc(HDC) { return 0; }
HRESULT DXBALL_DDCALL UltraSurface::restore() { return 0; }
HRESULT DXBALL_DDCALL UltraSurface::set_clipper(DxBallDDClipper *c) { clipper = c; return 0; }

HRESULT DXBALL_DDCALL UltraSurface::set_color_key(DWORD, DxBallColorKey *key)
{
    if (key != nullptr) {
        has_color_key = 1;
        color_key_low = (uint8_t)(key->low & 0xFFu);
        color_key_high = (uint8_t)(key->high & 0xFFu);
    }
    return 0;
}

HRESULT DXBALL_DDCALL UltraSurface::set_overlay_position(LONG, LONG) { return 0; }

HRESULT DXBALL_DDCALL UltraSurface::set_palette(DxBallDDPalette *pal)
{
    palette = pal;
    if (pal != nullptr) {
        UltraPalette *up = static_cast<UltraPalette *>(pal);
        std::memcpy(g_active_palette, up->entries, sizeof(g_active_palette));
        ultra_d3d11_notify_palette_dirty();
    }
    return 0;
}

HRESULT DXBALL_DDCALL UltraSurface::unlock(void *)
{
    mark_dirty();
    return 0;
}

HRESULT DXBALL_DDCALL UltraSurface::update_overlay(DxBallRect *, DxBallDDSurface *, DxBallRect *, DWORD, DxBallDDOverlayFx *) { return 0; }
HRESULT DXBALL_DDCALL UltraSurface::update_overlay_display(DWORD) { return 0; }
HRESULT DXBALL_DDCALL UltraSurface::update_overlay_z_order(DWORD, DxBallDDSurface *) { return 0; }

/* =========================== UltraPalette =========================== */

UltraPalette::UltraPalette(const DxBallPaletteEntry *initial)
    : ref_count(1)
{
    if (initial != nullptr) {
        std::memcpy(entries, initial, sizeof(entries));
    } else {
        std::memset(entries, 0, sizeof(entries));
    }
}

UltraPalette::~UltraPalette() {}

HRESULT DXBALL_DDCALL UltraPalette::query_interface(const DxBallDDGuid &, void **out)
{
    if (out) *out = nullptr;
    return E_NOINTERFACE;
}

ULONG DXBALL_DDCALL UltraPalette::add_ref()
{
    return (ULONG)(++ref_count);
}

ULONG DXBALL_DDCALL UltraPalette::release()
{
    int r = --ref_count;
    if (r <= 0) {
        delete this;
        return 0;
    }
    return (ULONG)r;
}

HRESULT DXBALL_DDCALL UltraPalette::get_caps(DWORD *caps)
{
    if (caps) *caps = 4;
    return 0;
}

HRESULT DXBALL_DDCALL UltraPalette::get_entries(DWORD, DWORD start, DWORD count, DxBallPaletteEntry *out)
{
    if (out == nullptr) return E_POINTER;
    for (DWORD i = 0; i < count && (start + i) < 256; ++i) {
        out[i] = entries[start + i];
    }
    return 0;
}

HRESULT DXBALL_DDCALL UltraPalette::initialize(DxBallDDraw *, DWORD, DxBallPaletteEntry *) { return 0; }

HRESULT DXBALL_DDCALL UltraPalette::set_entries(DWORD, DWORD start, DWORD count, DxBallPaletteEntry *in)
{
    if (in == nullptr) return E_POINTER;
    for (DWORD i = 0; i < count && (start + i) < 256; ++i) {
        entries[start + i] = in[i];
        g_active_palette[start + i] = in[i];
    }
    ultra_d3d11_notify_palette_dirty();
    return 0;
}

/* =========================== UltraClipper =========================== */

struct UltraClipperImpl {
    const DxBallDDClipperVTable *vtable;
    int ref_count;
    size_t hwnd;
};

static void DXBALL_DDCALL clipper_noop(void) {}

static DxBallInt DXBALL_DDCALL clipper_set_window(DxBallDDClipper *self, DxBallUInt, size_t hwnd)
{
    reinterpret_cast<UltraClipperImpl *>(self)->hwnd = hwnd;
    return 0;
}

static const DxBallDDClipperVTable g_clipper_vtable = {
    {
        clipper_noop, clipper_noop, clipper_noop, clipper_noop,
        clipper_noop, clipper_noop, clipper_noop, clipper_noop
    },
    clipper_set_window
};

/* =========================== UltraDDraw =========================== */

struct UltraDDrawImpl {
    const DxBallDDrawVTable *vtable;
    int ref_count;
    HWND hwnd;
};

static void DXBALL_DDCALL ddraw_noop(void) {}

static DxBallInt DXBALL_DDCALL ddraw_create_clipper(DxBallDDraw *, DxBallUInt, DxBallDDClipper **out, void *)
{
    if (out == nullptr) return E_POINTER;
    UltraClipperImpl *c = new UltraClipperImpl();
    c->vtable = &g_clipper_vtable;
    c->ref_count = 1;
    c->hwnd = 0;
    *out = reinterpret_cast<DxBallDDClipper *>(c);
    return 0;
}

static HRESULT DXBALL_DDCALL ddraw_create_palette(DxBallDDraw *, DWORD,
                                                  DxBallPaletteEntry *initial,
                                                  DxBallDDPalette **out, void *)
{
    if (out == nullptr) return E_POINTER;
    UltraPalette *pal = new UltraPalette(initial);
    std::memcpy(g_active_palette, pal->entries, sizeof(g_active_palette));
    ultra_d3d11_notify_palette_dirty();
    *out = pal;
    return 0;
}

static HRESULT DXBALL_DDCALL ddraw_create_surface(DxBallDDraw *, DxBallSurfaceDesc *desc,
                                                  DxBallDDSurface **out, void *)
{
    if (desc == nullptr || out == nullptr) return E_POINTER;
    bool is_primary = ((desc->caps & 0x200u) != 0);
    int w = is_primary ? 640 : (int)desc->width;
    int h = is_primary ? 480 : (int)desc->height;
    if (w <= 0) w = 640;
    if (h <= 0) h = 480;

    UltraSurface *surf = new UltraSurface(w, h, is_primary ? 1 : 0);
    if (is_primary && (desc->flags & 0x20u) != 0 && desc->ancillary[0] > 0) {
        surf->attached_back = new UltraSurface(w, h, 0);
    }
    *out = surf;
    return 0;
}

static DxBallInt DXBALL_DDCALL ddraw_get_caps(DxBallDDraw *, void *hal_caps, void *hel_caps)
{
    if (hal_caps != nullptr) {
        DxBallDrawCaps *caps = reinterpret_cast<DxBallDrawCaps *>(hal_caps);
        std::memset(caps, 0, sizeof(DxBallDrawCaps));
        caps->size = sizeof(DxBallDrawCaps);
        /* Report hardware acceleration + generous VRAM -> enables FULL particles! */
        caps->caps = 0;
        caps->free_video_memory = 16u * 1024u * 1024u;
    }
    if (hel_caps != nullptr) {
        DxBallDrawCaps *caps = reinterpret_cast<DxBallDrawCaps *>(hel_caps);
        std::memset(caps, 0, sizeof(DxBallDrawCaps));
        caps->size = sizeof(DxBallDrawCaps);
    }
    return 0;
}

static DxBallInt DXBALL_DDCALL ddraw_set_cooperative_level(DxBallDDraw *self, size_t hwnd, DxBallUInt)
{
    UltraDDrawImpl *dd = reinterpret_cast<UltraDDrawImpl *>(self);
    dd->hwnd = (HWND)hwnd;
    if (dd->hwnd != nullptr) {
        ultra_d3d11_init(dd->hwnd);
    }
    return 0;
}

static DxBallInt DXBALL_DDCALL ddraw_set_display_mode(DxBallDDraw *, DxBallUInt, DxBallUInt, DxBallUInt)
{
    /* Never switch the monitor's physical resolution; D3D11 scales 640x480 cleanly! */
    return 0;
}

static HRESULT DXBALL_DDCALL ddraw_wait_vertical_blank(DxBallDDraw *, DWORD, void *)
{
    /* Startup calibration calls this 32 times; return immediately and let Ultra handle pacing. */
    return 0;
}

static DxBallDDrawVTable build_ddraw_vtable()
{
    DxBallDDrawVTable vt;
    std::memset(&vt, 0, sizeof(vt));
    for (int i = 0; i < 4; ++i) vt.slots_0_to_4[i] = ddraw_noop;
    vt.slots_0_to_4[4] = reinterpret_cast<DxBallUnknownDDMethod>(ddraw_create_clipper);
    vt.create_palette = ddraw_create_palette;
    vt.create_surface = ddraw_create_surface;
    for (int i = 0; i < 15; ++i) vt.slots_7_to_21[i] = ddraw_noop;
    vt.slots_7_to_21[4] = reinterpret_cast<DxBallUnknownDDMethod>(ddraw_get_caps);
    vt.slots_7_to_21[13] = reinterpret_cast<DxBallUnknownDDMethod>(ddraw_set_cooperative_level);
    vt.slots_7_to_21[14] = reinterpret_cast<DxBallUnknownDDMethod>(ddraw_set_display_mode);
    vt.wait_vertical_blank = ddraw_wait_vertical_blank;
    return vt;
}

static const DxBallDDrawVTable g_ddraw_vtable = build_ddraw_vtable();

extern "C" DxBallInt DXBALL_DDCALL DirectDrawCreate(void *, DxBallDDraw **device, void *)
{
    if (device == nullptr) return E_POINTER;
    UltraDDrawImpl *dd = new UltraDDrawImpl();
    dd->vtable = &g_ddraw_vtable;
    dd->ref_count = 1;
    dd->hwnd = nullptr;
    *device = reinterpret_cast<DxBallDDraw *>(dd);
    return 0;
}
