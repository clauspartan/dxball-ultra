#include "ultra_engine.h"

extern "C" {
#include "display.h"
#include "clock_api.h"
}

/* Drop-in replacement for src/frame_wait.cpp in dxball_ultra:
   Paces blocking waits (palette fades, transitions, game-over pause) at authentic
   60Hz timing while continuously presenting at the monitor's native 240Hz VSync! */
extern "C" void dxball_wait_frames(DxBallInt frames)
{
    if (frames <= 0) return;
    ultra_wait_frames_paced((int)frames);
    dxball_frame_wait_tick = dxball_current_time();
}
