#ifndef DXBALL_ULTRA_DDRAW_H
#define DXBALL_ULTRA_DDRAW_H

#include "resources.h"
#include "platform.h"
#include <stdint.h>

#ifdef __cplusplus
#include <vector>

struct UltraSurface final : public DxBallDDSurface {
    int width;
    int height;
    int pitch;
    int ref_count;
    int is_primary;
    int has_color_key;
    uint8_t color_key_low;
    uint8_t color_key_high;
    uint32_t version;
    std::vector<uint8_t> pixels;
    UltraSurface *attached_back;
    DxBallDDPalette *palette;
    DxBallDDClipper *clipper;
    void *gpu_handle;

    UltraSurface(int w, int h, int primary);
    ~UltraSurface();

    void mark_dirty() { ++version; }

    /* DxBallDDUnknown */
    HRESULT DXBALL_DDCALL query_interface(const DxBallDDGuid &, void **) override;
    ULONG DXBALL_DDCALL add_ref() override;
    ULONG DXBALL_DDCALL release() override;

    /* DxBallDDSurface */
    HRESULT DXBALL_DDCALL add_attached_surface(DxBallDDSurface *) override;
    HRESULT DXBALL_DDCALL add_overlay_dirty_rect(DxBallRect *) override;
    HRESULT DXBALL_DDCALL blt(DxBallRect *, DxBallDDSurface *, DxBallRect *, DWORD, DxBallDDBltFx *) override;
    HRESULT DXBALL_DDCALL blt_batch(DxBallDDBltBatch *, DWORD, DWORD) override;
    HRESULT DXBALL_DDCALL blt_fast(DWORD, DWORD, DxBallDDSurface *, DxBallRect *, DWORD) override;
    HRESULT DXBALL_DDCALL delete_attached_surface(DWORD, DxBallDDSurface *) override;
    HRESULT DXBALL_DDCALL enum_attached_surfaces(void *, DxBallDDEnumSurface) override;
    HRESULT DXBALL_DDCALL enum_overlay_z_orders(DWORD, void *, DxBallDDEnumSurface) override;
    HRESULT DXBALL_DDCALL flip(DxBallDDSurface *, DWORD) override;
    HRESULT DXBALL_DDCALL get_attached_surface(DxBallDDCaps *, DxBallDDSurface **) override;
    HRESULT DXBALL_DDCALL get_blt_status(DWORD) override;
    HRESULT DXBALL_DDCALL get_caps(DxBallDDCaps *) override;
    HRESULT DXBALL_DDCALL get_clipper(DxBallDDClipper **) override;
    HRESULT DXBALL_DDCALL get_color_key(DWORD, DxBallColorKey *) override;
    HRESULT DXBALL_DDCALL get_dc(HDC *) override;
    HRESULT DXBALL_DDCALL get_flip_status(DWORD) override;
    HRESULT DXBALL_DDCALL get_overlay_position(LONG *, LONG *) override;
    HRESULT DXBALL_DDCALL get_palette(DxBallDDPalette **) override;
    HRESULT DXBALL_DDCALL get_pixel_format(DxBallDDPixelFormat *) override;
    HRESULT DXBALL_DDCALL get_desc(DxBallSurfaceDesc *) override;
    HRESULT DXBALL_DDCALL initialize(DxBallDDraw *, DxBallSurfaceDesc *) override;
    HRESULT DXBALL_DDCALL is_lost() override;
    HRESULT DXBALL_DDCALL lock(DxBallRect *, DxBallSurfaceDesc *, DWORD, HANDLE) override;
    HRESULT DXBALL_DDCALL release_dc(HDC) override;
    HRESULT DXBALL_DDCALL restore() override;
    HRESULT DXBALL_DDCALL set_clipper(DxBallDDClipper *) override;
    HRESULT DXBALL_DDCALL set_color_key(DWORD, DxBallColorKey *) override;
    HRESULT DXBALL_DDCALL set_overlay_position(LONG, LONG) override;
    HRESULT DXBALL_DDCALL set_palette(DxBallDDPalette *) override;
    HRESULT DXBALL_DDCALL unlock(void *) override;
    HRESULT DXBALL_DDCALL update_overlay(DxBallRect *, DxBallDDSurface *, DxBallRect *, DWORD, DxBallDDOverlayFx *) override;
    HRESULT DXBALL_DDCALL update_overlay_display(DWORD) override;
    HRESULT DXBALL_DDCALL update_overlay_z_order(DWORD, DxBallDDSurface *) override;
};

struct UltraPalette final : public DxBallDDPalette {
    int ref_count;
    DxBallPaletteEntry entries[256];

    UltraPalette(const DxBallPaletteEntry *initial);
    ~UltraPalette();

    HRESULT DXBALL_DDCALL query_interface(const DxBallDDGuid &, void **) override;
    ULONG DXBALL_DDCALL add_ref() override;
    ULONG DXBALL_DDCALL release() override;

    HRESULT DXBALL_DDCALL get_caps(DWORD *) override;
    HRESULT DXBALL_DDCALL get_entries(DWORD, DWORD, DWORD, DxBallPaletteEntry *) override;
    HRESULT DXBALL_DDCALL initialize(DxBallDDraw *, DWORD, DxBallPaletteEntry *) override;
    HRESULT DXBALL_DDCALL set_entries(DWORD, DWORD, DWORD, DxBallPaletteEntry *) override;
};

/* Helpers for D3D11 renderer to read palette & surface pixels */
const DxBallPaletteEntry *ultra_ddraw_get_palette(void);
UltraSurface *ultra_as_surface(DxBallDDSurface *surface);

#endif /* __cplusplus */

#endif /* DXBALL_ULTRA_DDRAW_H */
