#pragma once
#include "base.h"

// OSCA VM. Runs the ORCA operators that OSCA keeps (ported from Orca-c's
// sim.c, MIT licence) plus OSCA's synth modules. One call = one frame.
//
// Modules don't make sound here. They describe a signal graph (Sim_graph)
// that the audio engine runs per sample. Signal cells are tracked in a
// separate per-cell layer (Sim_graph.sig), not in the glyph buffer.

enum {
  Sim_max_ports = 8,
  Sim_max_nodes = 4096,
};

typedef enum {
  Nk_osc = 0,
  Nk_lfo,
  Nk_noise,
  Nk_env,
  Nk_filter,
  Nk_fx,
  Nk_midi,
  Nk_speaker,
  Nk_add,
  Nk_sub,
  Nk_mul,
  Nk_min,
  Nk_slew,
  Nk_count,
} Node_kind;

// Wave hint, used for animation glyphs.
typedef enum {
  Wh_default = 0, // smooth "sine" ramp
  Wh_tri,
  Wh_saw,
  Wh_square,
  Wh_sah,
  Wh_noise,
} Wave_hint;

typedef struct {
  U16 sig;     // 0 = constant, else node index + 1
  Glyph glyph; // the glyph in the port cell ('.' if empty)
  float val;   // constant value in glyph units (only if sig == 0)
  U8 shift;    // a dial: a bipolar signal here reads shifted to 0..35
  U8 smooth;   // a fixed value here glides ~5 ms when it changes (no clicks)
} Port_in;

typedef struct {
  U8 kind;      // Node_kind
  U8 wave_hint; // Wave_hint
  U8 bipolar;   // signal swings around 0 (O, S, N, K, X, mixes of them)
  U8 bang;      // W: a bang '*' sits left of or above it this frame
  U8 nin;
  U16 y, x;
  U32 key; // identity for DSP state, stable while the module doesn't move
  Port_in in[Sim_max_ports];
} Sim_node;

typedef struct {
  Sim_node *nodes;
  Usz count;
  Usz height, width;
  U16 *sig;            // per cell: node index + 1 carried in this cell
  U32 *pown;           // per cell: owner cell index + 1 of the port
  char const **pname;  // per cell: port name, or NULL
  U16 midi_bang_mask;  // channels whose reader showed '*' (display)
} Sim_graph;

// Values the VM needs from the live engine and settings.
typedef struct {
  // Latest value of the node with this key in the running engine, in glyph
  // units. May be NULL (all signals read as 0).
  float (*sig_value)(void *ctx, U32 key);
  void *ctx;
  bool clamp_read;      // settings: negatives read as 0 instead of shifted
  U16 midi_noteon_mask; // channels with a note-on since the previous frame
} Sim_env;

void sim_graph_init(Sim_graph *g);
void sim_graph_deinit(Sim_graph *g);
void sim_graph_ensure_size(Sim_graph *g, Usz height, Usz width);

void osca_run(Glyph *restrict gbuf, Mark *restrict mbuf, Usz height,
              Usz width, Usz tick_number, Usz random_seed, Sim_env const *env,
              Sim_graph *out);

// Helpers shared with the UI.
char const *sim_kind_name(Node_kind k);
char const *sim_op_name(Glyph g); // ORCA op or module name, NULL if none
Usz sim_index_of(Glyph c);
Glyph sim_glyph_of(Usz index);
U8 sim_midi_note_number_of(Glyph g); // UINT8_MAX if not a note letter
bool sim_glyph_is_module(Glyph g);
