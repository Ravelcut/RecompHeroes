// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef GXRUNTIME_AURORA_BACKEND_H
#define GXRUNTIME_AURORA_BACKEND_H

#include "gxruntime/platform.h"

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct AuroraBackendConfig {
    const char* app_name;
    unsigned window_width;
    unsigned window_height;
    bool vsync;
    bool allow_texture_dumps;
    bool info_logging;
    bool graphics_logging;
    bool force_untextured;
    bool start_fullscreen;
    unsigned msaa;
    int backend;  // AuroraBackend (0 = auto); falls back to the default order if it fails
    const char* resources_path;  // read-only files (initial_pipeline_cache.db); null = working directory
    const char* user_path;   // pad mappings, key bindings; null = SDL_GetPrefPath(app_name)
    const char* cache_path;  // shader / pipeline caches; null = SDL_GetPrefPath(app_name)
    const void* icon_rgba8;  // window icon, RGBA8 icon_width x icon_height (null = none)
    unsigned icon_width;
    unsigned icon_height;
} AuroraBackendConfig;

bool dol_aurora_initialize(int argc, char** argv,
                           const AuroraBackendConfig* config);
void dol_aurora_shutdown(void);
// SDL audio device of the game's output (0 = none): other streams (movies) play on it.
unsigned dol_aurora_audio_device(void);

// Threaded GX: runs game_main on a new thread (stack_size bytes reserved) while
// the calling thread, which owns the window, parses the GX FIFO and presents.
// Returns game_main's result once it exits.
int dol_aurora_run_threaded(int (*game_main)(void*), void* user, unsigned stack_size);
bool dol_aurora_gx_threaded(void);
// Blocks the game thread until the render thread has consumed all GX
// commands written so far (GXDrawDone semantics).
void dol_aurora_gx_sync(void);
// Non-blocking: callback(arg) runs on the render thread once it has consumed
// every GX command written before this call (immediately when not threaded).
void dol_aurora_gx_fence(void (*callback)(unsigned), unsigned arg);
// Called on the render thread after each presented frame.
void dol_aurora_set_present_callback(void (*callback)(void));
/* steady_clock time (ns) of the VI retrace the current game frame started at: presents are paced
   from it at 60 FPS (aurora_gx_thread.cpp pace_present). Called on the game thread. */
void dol_aurora_set_retrace_source(long long (*source)(void));
// Frame interpolation pace guard: its latest decision (once), nullptr when none.
const char* dol_aurora_interp_note(void);
/* Present pacing at 60 FPS (non-zero: on). The runtime turns it on with vsync off. */
void dol_aurora_set_present_pacing(int on);

#ifdef __cplusplus
}
#endif

#endif
