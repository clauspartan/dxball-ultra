#ifndef DXBALL_ULTRA_D3D11_H
#define DXBALL_ULTRA_D3D11_H

#include "ultra_ddraw.h"
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Internal frame drawing commands used by ultra_sim_interp.cpp during ultra_render_and_present */
void ultra_d3d11_begin_frame(void);
void ultra_d3d11_draw_surface(UltraSurface *surf,
                              float dx, float dy, float dw, float dh,
                              float sl, float st, float sr, float sb,
                              int color_key);
void ultra_d3d11_draw_pal_rect(float dx, float dy, float dw, float dh, uint8_t pal_index);
void ultra_d3d11_draw_hud(void);
void ultra_d3d11_end_frame_and_present(void);

#ifdef __cplusplus
}
#endif

#endif /* DXBALL_ULTRA_D3D11_H */
