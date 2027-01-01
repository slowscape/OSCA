#include "midi_in.h"
#include <stdio.h>

#ifdef FEAT_PORTMIDI
#include <portmidi.h>
#include <porttime.h>
#endif
#ifdef PMALSA
#include <alsa/asoundlib.h>
// ALSA prints errors to stderr, which would scribble over the curses screen.
static void alsa_quiet(char const *file, int line, char const *function,
                       int err, char const *fmt, ...) {
  (void)file;
  (void)line;
  (void)function;
  (void)err;
  (void)fmt;
}
#endif

void midi_state_init(Midi_state *state) {
  for (int c = 0; c < 16; ++c) {
    state->note[c] = 60.0f;
    state->velocity[c] = 100.0f;
    state->gate[c] = 0;
    state->retrig[c] = 0;
  }
}

void midi_in_init(Midi_in *m, Midi_state *state) {
  memset(m, 0, sizeof *m);
  m->state = state;
  m->device_id = -1;
  midi_state_init(state);
#ifdef PMALSA
  snd_lib_error_set_handler(alsa_quiet);
#endif
#ifdef FEAT_PORTMIDI
  if (Pm_Initialize() == pmNoError) {
    m->pm_ok = true;
    Pt_Start(1, NULL, NULL);
  }
#endif
}

void midi_in_deinit(Midi_in *m) {
  midi_in_close(m);
#ifdef FEAT_PORTMIDI
  if (m->pm_ok) {
    Pt_Stop();
    Pm_Terminate();
  }
#endif
  m->pm_ok = false;
}

int midi_in_list(Midi_in *m, char names[][128], int *ids, int max) {
  int n = 0;
#ifdef FEAT_PORTMIDI
  if (!m->pm_ok)
    return 0;
  int count = Pm_CountDevices();
  for (int i = 0; i < count && n < max; ++i) {
    PmDeviceInfo const *info = Pm_GetDeviceInfo(i);
    if (!info || !info->input)
      continue;
    snprintf(names[n], 128, "%s", info->name ? info->name : "?");
    ids[n] = i;
    ++n;
  }
#else
  (void)m;
  (void)names;
  (void)ids;
  (void)max;
#endif
  return n;
}

void midi_in_close(Midi_in *m) {
#ifdef FEAT_PORTMIDI
  if (m->stream)
    Pm_Close((PortMidiStream *)m->stream);
#endif
  m->stream = NULL;
  m->device_id = -1;
  m->device_name[0] = 0;
}

bool midi_in_open(Midi_in *m, int device_id, char const **out_error) {
  if (out_error)
    *out_error = NULL;
#ifdef FEAT_PORTMIDI
  if (!m->pm_ok) {
    if (out_error)
      *out_error = "PortMidi is not available";
    return false;
  }
  midi_in_close(m);
  PortMidiStream *s = NULL;
  PmError err = Pm_OpenInput(&s, device_id, NULL, 1024, NULL, NULL);
  if (err != pmNoError) {
    if (out_error)
      *out_error = Pm_GetErrorText(err);
    return false;
  }
  // Keep note and clock messages; drop sysex and active sensing.
  Pm_SetFilter(s, PM_FILT_ACTIVE | PM_FILT_SYSEX);
  m->stream = s;
  m->device_id = device_id;
  PmDeviceInfo const *info = Pm_GetDeviceInfo(device_id);
  snprintf(m->device_name, sizeof m->device_name, "%s",
           info && info->name ? info->name : "?");
  return true;
#else
  (void)m;
  (void)device_id;
  if (out_error)
    *out_error = "Built without MIDI support";
  return false;
#endif
}

bool midi_in_open_by_name(Midi_in *m, char const *name) {
  char names[Midi_in_max_devices][128];
  int ids[Midi_in_max_devices];
  int n = midi_in_list(m, names, ids, Midi_in_max_devices);
  for (int i = 0; i < n; ++i)
    if (strcmp(names[i], name) == 0)
      return midi_in_open(m, ids[i], NULL);
  return false;
}

void midi_in_open_default(Midi_in *m) {
#ifdef FEAT_PORTMIDI
  if (!m->pm_ok)
    return;
  PmDeviceID id = Pm_GetDefaultInputDeviceID();
  if (id != pmNoDevice)
    midi_in_open(m, id, NULL);
#else
  (void)m;
#endif
}

static void note_on(Midi_in *m, int ch, int note, int vel, double now) {
  Midi_state *s = m->state;
  // remove if already held, then push
  int n = m->nheld[ch];
  for (int i = 0; i < n; ++i) {
    if (m->held[ch][i] == note) {
      memmove(&m->held[ch][i], &m->held[ch][i + 1], (size_t)(n - i - 1));
      --n;
      break;
    }
  }
  if (n >= 32) {
    memmove(&m->held[ch][0], &m->held[ch][1], 31);
    n = 31;
  }
  m->held[ch][n++] = (U8)note;
  m->nheld[ch] = n;
  s->note[ch] = (float)note;
  s->velocity[ch] = (float)vel;
  s->retrig[ch] = s->retrig[ch] + 1;
  s->gate[ch] = 1;
  m->noteon_mask |= (U16)(1u << ch);
  m->noteon_time[ch] = now;
  ++m->activity;
}

static void note_off(Midi_in *m, int ch, int note) {
  Midi_state *s = m->state;
  int n = m->nheld[ch];
  for (int i = 0; i < n; ++i) {
    if (m->held[ch][i] == note) {
      memmove(&m->held[ch][i], &m->held[ch][i + 1], (size_t)(n - i - 1));
      --n;
      break;
    }
  }
  m->nheld[ch] = n;
  if (n > 0) {
    s->note[ch] = (float)m->held[ch][n - 1];
  } else {
    s->gate[ch] = 0;
  }
}

int midi_in_poll(Midi_in *m, double now) {
  int frames = 0;
#ifdef FEAT_PORTMIDI
  if (!m->stream)
    return 0;
  PmEvent buf[64];
  for (;;) {
    int n = Pm_Read((PortMidiStream *)m->stream, buf, 64);
    if (n <= 0)
      break;
    for (int i = 0; i < n; ++i) {
      PmMessage msg = buf[i].message;
      int status = Pm_MessageStatus(msg);
      int d1 = Pm_MessageData1(msg);
      int d2 = Pm_MessageData2(msg);
      int kind = status & 0xF0;
      int ch = status & 0x0F;
      if (status == 0xF8) { // clock tick
        if (m->last_tick > 0.0) {
          double dt = now - m->last_tick;
          if (dt > 0.0 && dt < 0.5)
            m->tick_interval = m->tick_interval > 0.0
                                   ? m->tick_interval * 0.9 + dt * 0.1
                                   : dt;
        }
        m->last_tick = now;
        if (m->clock_ticks == 0)
          ++frames;
        m->clock_ticks = (m->clock_ticks + 1) % 6;
      } else if (status == 0xFA) { // start
        m->clock_ticks = 0;
        m->got_start = true;
      } else if (status == 0xFB) { // continue
      } else if (status == 0xFC) { // stop
        m->got_stop = true;
      } else if (kind == 0x90 && d2 > 0) {
        note_on(m, ch, d1, d2, now);
      } else if (kind == 0x80 || (kind == 0x90 && d2 == 0)) {
        note_off(m, ch, d1);
      }
    }
  }
#else
  (void)m;
  (void)now;
#endif
  return frames;
}

bool midi_in_clock_active(Midi_in const *m, double now) {
  return m->last_tick > 0.0 && now - m->last_tick < 0.5;
}

float midi_in_clock_bpm(Midi_in const *m) {
  if (m->tick_interval <= 0.0)
    return 0.0f;
  return (float)(60.0 / (m->tick_interval * 24.0));
}

U16 midi_in_take_noteon_mask(Midi_in *m) {
  U16 v = m->noteon_mask;
  m->noteon_mask = 0;
  return v;
}
