#pragma once
#include "base.h"
#include "midi_state.h"
#include "sim.h"

typedef struct {
  float bpm;        // effective tempo (internal or from MIDI clock)
  bool dc_block;    // settings: DC-blocker on master
  bool limiter;     // settings: limiter on master
  bool wrap_math;   // settings: A/B/M on signals wrap mod 36
  bool clamp_read;  // settings: bipolar signals read clamped, not shifted
  bool env_frames;  // settings: E/S times in frames instead of seconds
  float master;     // master volume 0..1
  bool paused;      // space: fade out, then freeze the graph until play
  int swing;        // 50..75 (%): MPC-style 16th-note swing (main thread)
} Engine_params;

typedef struct Engine Engine;

Engine *engine_create(int sample_rate, Midi_state *midi);
void engine_destroy(Engine *e);
void engine_set_params(Engine *e, Engine_params const *p);
// Main thread: hand over the graph built by osca_run() for this frame.
void engine_submit(Engine *e, Sim_graph const *g);
// Same, but the graph starts at sample `at` of engine_clock() (0 = at once).
// Lets the main thread run frames a little ahead with sample-exact timing.
void engine_submit_at(Engine *e, Sim_graph const *g, U64 at);
// Samples rendered so far (the audio clock).
U64 engine_clock(Engine *e);
// Frames started on a scheduled sample, how many started late, worst lateness.
void engine_sched_stats(Engine *e, U64 *n, U64 *late, U64 *max_late);
// Audio thread: render interleaved stereo float frames.
void engine_process(Engine *e, float *out, U32 frame_count);
// Main thread: latest output of the node with this key (glyph units).
float engine_value_by_key(Engine *e, U32 key);
// Main thread: latest output of node `index` of the last submitted graph.
float engine_value_by_index(Engine *e, Usz index);
// Peak level of the master output since the last call (for the HUD).
float engine_take_peak(Engine *e);
// Total frames rendered so far (for the audio self-test).
U64 engine_frames_done(Engine *e);

// Recording ring (audio thread writes, main thread drains).
void engine_set_recording(Engine *e, bool on);
// Copies up to max_frames stereo frames into out, returns frames copied.
Usz engine_drain_recording(Engine *e, float *out, Usz max_frames);
