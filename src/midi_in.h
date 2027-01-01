#pragma once
#include "base.h"
#include "midi_state.h"

// MIDI input via PortMidi: notes into Midi_state, plus MIDI clock.
// Without FEAT_PORTMIDI everything compiles to no-ops.

enum { Midi_in_max_devices = 64 };

typedef struct {
  Midi_state *state;
  void *stream;   // PortMidiStream*
  int device_id;  // -1 if none open
  char device_name[128];
  bool pm_ok;     // PortMidi initialised
  // held notes per channel (mono, last-note priority)
  U8 held[16][32];
  int nheld[16];
  U16 noteon_mask;     // channels with a note-on since last take
  double noteon_time[16]; // seconds (stm) of the last note-on, for display
  U32 activity;
  // clock
  int clock_ticks;      // 0..5 within the current frame
  double last_tick;     // seconds of the last 0xF8
  double tick_interval; // smoothed seconds between ticks
  bool got_start;
  bool got_stop;
} Midi_in;

void midi_state_init(Midi_state *state); // defaults: note 60, gate off
void midi_in_init(Midi_in *m, Midi_state *state);
void midi_in_deinit(Midi_in *m);
// Fills names (up to max) of input devices and their PortMidi ids.
int midi_in_list(Midi_in *m, char names[][128], int *ids, int max);
bool midi_in_open(Midi_in *m, int device_id, char const **out_error);
bool midi_in_open_by_name(Midi_in *m, char const *name);
void midi_in_open_default(Midi_in *m);
void midi_in_close(Midi_in *m);
// Reads pending messages. `now` in seconds. Returns how many ORCA frames
// the MIDI clock advanced (every 6 ticks).
int midi_in_poll(Midi_in *m, double now);
// True while MIDI clock ticks keep arriving.
bool midi_in_clock_active(Midi_in const *m, double now);
float midi_in_clock_bpm(Midi_in const *m);
U16 midi_in_take_noteon_mask(Midi_in *m);
