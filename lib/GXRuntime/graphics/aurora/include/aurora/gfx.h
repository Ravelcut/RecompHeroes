#ifndef AURORA_GFX_H
#define AURORA_GFX_H

#ifdef __cplusplus
#include <cstdint>

extern "C" {
#else
#include "stdint.h"
#endif

#if !defined(NDEBUG) && !defined(AURORA_GFX_DEBUG_GROUPS)
#define AURORA_GFX_DEBUG_GROUPS
#endif

void push_debug_group(const char* label);
void pop_debug_group();

typedef struct {
  uint32_t queuedPipelines;
  uint32_t createdPipelines;
  uint32_t drawCallCount;
  uint32_t mergedDrawCallCount;
  uint32_t lastVertSize;
  uint32_t lastUniformSize;
  uint32_t lastIndexSize;
  uint32_t lastStorageSize;
  uint32_t lastTextureUploadSize;
} AuroraStats;

const AuroraStats* aurora_get_stats();
float aurora_get_fps();

void aurora_enable_vsync(bool enabled);
/* Vsync mode: 0 on (FIFO), 1 off (immediate first: tears, follows VRR), 2 fast (mailbox first: no
   tearing, the newest image at each refresh). _init before the window exists (no surface refresh). */
void aurora_vsync_mode_init(int mode);
void aurora_set_vsync_mode(int mode);
/* Classic vsync (FIFO) regardless of the user's choice while force is set: frame interpolation
   presents one image per display refresh; without it (mailbox) its own clock drifted against the
   refreshes and an in-between image was now and then dropped or shown twice (jumps at 180 FPS). */
void aurora_force_vsync(bool force);
/* True when the user's vsync is off and the surface offers a present mode that does not wait for the
   refresh (mailbox, else immediate): frame interpolation above the refresh then presents at its own
   rate and the display shows the latest image at each refresh. */
bool aurora_uncapped_present(void);
/* Refresh rate (Hz, rounded) of the display the window is on; 0 if unknown. Render (SDL) thread. */
int aurora_display_refresh_hz(void);

/*
 * EFB readback (GXRuntime recomp patch): arm a one-shot copy of the next
 * submitted frame's present source; take returns tightly packed RGBA8 rows
 * (top-left origin) once the copy completed and consumes the result. The
 * returned pointer stays valid until the next readback completes.
 * Upstream remedy: a public aurora framebuffer readback API.
 */
void aurora_request_framebuffer_readback();
bool aurora_take_framebuffer_readback(const uint8_t** rgba, uint32_t* width, uint32_t* height);
/* Drive GPU event processing while waiting for take (no frame, no present). */
void aurora_pump_framebuffer_readback();

#ifdef __cplusplus
}
#endif

#endif
