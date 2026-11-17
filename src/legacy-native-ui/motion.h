#ifndef DELTA_MOTION_H
#define DELTA_MOTION_H

#include <windows.h>
#include <stdint.h>

typedef struct DDMotion DDMotion;

#define DD_POP_STAGE_RESOURCE 201
#define DD_POP_SPRITES_RESOURCE 202
#define DD_POP_WORDMARK_RESOURCE 203
#define DD_MOTION_QUEUE_SELECT (WM_APP+47)

typedef struct {
    uint64_t rendered_frames;
    uint64_t missed_deadlines;
    double last_render_ms;
    double average_render_ms;
    double last_interval_ms;
    int high_resolution_timer;
    int hardware_renderer;
    int running;
    int artwork_loaded;
    int render_target_ready;
    int tempo;
    int energy;
} DDMotionStats;

DDMotion *dd_motion_create(HWND parent, HINSTANCE instance);
HWND dd_motion_window(const DDMotion *motion);
/* Normally frames arrive as coalesced child-window messages. If the wait-only
   worker could not be created, this returns a fallback timer for the caller's
   message-aware wait; call dd_motion_step after it is signaled. NULL is valid. */
HANDLE dd_motion_timer(const DDMotion *motion);
void dd_motion_step(DDMotion *motion);
void dd_motion_set_state(DDMotion *motion, double progress, int connections,
                         int transfer_active, int reduced_motion);
void dd_motion_set_visible(DDMotion *motion, int visible);
void dd_motion_set_paused(DDMotion *motion, int paused);
void dd_motion_set_background(DDMotion *motion, COLORREF color);
void dd_motion_set_tempo(DDMotion *motion, int beats_per_minute);
void dd_motion_set_energy(DDMotion *motion, int energy);
void dd_motion_replay(DDMotion *motion);
void dd_motion_set_transfer(DDMotion *motion, const wchar_t *title,
                            const wchar_t *subtitle, const wchar_t *speed,
                            const wchar_t *eta, const wchar_t *status,
                            int percent, int action);
void dd_motion_set_queue_item(DDMotion *motion, int slot, uint32_t id,
                              const wchar_t *name, const wchar_t *meta,
                              int percent, int action, int selected);
void dd_motion_set_queue_count(DDMotion *motion, int shown, int total);
void dd_motion_stats(const DDMotion *motion, DDMotionStats *stats);
void dd_motion_destroy(DDMotion *motion);
/* UI-thread cache: call after destroying all motion surfaces, before COM shutdown. */
void dd_motion_release_shared_resources(void);

#endif
