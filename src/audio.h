#pragma once
#include "base.h"
#include "engine.h"

enum { Audio_sample_rate = 48000 };

// Opens the default playback device and runs the engine on it.
bool audio_start(Engine *e, char const **out_error);
void audio_stop(void);
bool audio_is_running(void);

// WAV recording (stereo float). Main thread only.
typedef struct Recorder Recorder;
Recorder *recorder_open(char const *path, char const **out_error);
void recorder_write(Recorder *r, float const *frames, Usz count);
void recorder_close(Recorder *r);
