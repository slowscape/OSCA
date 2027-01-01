#pragma once
#include "base.h"

// Incoming MIDI as global state (written by the main thread, read by the
// audio thread). Mono, last-note priority per channel.
typedef struct {
  volatile float note[16];      // MIDI note number of the active/last note
  volatile float velocity[16];  // 0..127 of the last note-on
  volatile int gate[16];        // 1 while any note is held
  volatile U32 retrig[16];      // increments on every note-on
} Midi_state;
