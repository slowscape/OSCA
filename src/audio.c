// miniaudio implementation lives here (single-header library, MIT-0/PD).
// (Decoding stays on: miniaudio's WAV encoder lives in the same section.)
#define MA_NO_RESOURCE_MANAGER
#define MA_NO_NODE_GRAPH
#define MA_NO_ENGINE
#define MA_NO_GENERATION
#define MINIAUDIO_IMPLEMENTATION
#include "miniaudio.h"

#include "audio.h"

static ma_device g_device;
static bool g_running = false;

static void data_callback(ma_device *dev, void *output, void const *input,
                          ma_uint32 frame_count) {
  (void)input;
  Engine *e = (Engine *)dev->pUserData;
  engine_process(e, (float *)output, frame_count);
}

bool audio_start(Engine *e, char const **out_error) {
  if (out_error)
    *out_error = NULL;
  if (g_running)
    return true;
  ma_device_config cfg = ma_device_config_init(ma_device_type_playback);
  cfg.playback.format = ma_format_f32;
  cfg.playback.channels = 2;
  cfg.sampleRate = Audio_sample_rate;
  cfg.dataCallback = data_callback;
  cfg.pUserData = e;
  cfg.periodSizeInMilliseconds = 10;
  ma_result r = ma_device_init(NULL, &cfg, &g_device);
  if (r != MA_SUCCESS) {
    if (out_error)
      *out_error = ma_result_description(r);
    return false;
  }
  r = ma_device_start(&g_device);
  if (r != MA_SUCCESS) {
    ma_device_uninit(&g_device);
    if (out_error)
      *out_error = ma_result_description(r);
    return false;
  }
  g_running = true;
  return true;
}

void audio_stop(void) {
  if (!g_running)
    return;
  ma_device_uninit(&g_device);
  g_running = false;
}

bool audio_is_running(void) { return g_running; }

struct Recorder {
  ma_encoder enc;
};

Recorder *recorder_open(char const *path, char const **out_error) {
  if (out_error)
    *out_error = NULL;
  Recorder *r = (Recorder *)calloc(1, sizeof(Recorder));
  ma_encoder_config cfg = ma_encoder_config_init(
      ma_encoding_format_wav, ma_format_f32, 2, Audio_sample_rate);
  ma_result res = ma_encoder_init_file(path, &cfg, &r->enc);
  if (res != MA_SUCCESS) {
    if (out_error)
      *out_error = ma_result_description(res);
    free(r);
    return NULL;
  }
  return r;
}

void recorder_write(Recorder *r, float const *frames, Usz count) {
  if (!r || count == 0)
    return;
  ma_encoder_write_pcm_frames(&r->enc, frames, count, NULL);
}

void recorder_close(Recorder *r) {
  if (!r)
    return;
  ma_encoder_uninit(&r->enc);
  free(r);
}
