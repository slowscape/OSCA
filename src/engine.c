// OSCA audio engine: runs the signal graph described by the VM, per sample.
// All values are in glyph units: audio swings +-17.5, envelopes 0..35.
#include "engine.h"
#include "miniaudio.h"
#include "soundpipe.h"
#include <math.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

enum {
  Delay_max_secs = 32,
  Comb_max_secs = 2,
  Rec_ring_frames = 48000 * 4,
};

static float const Half = 17.5f;


typedef enum {
  Aspect_pitch = 0,
  Aspect_gate,
  Aspect_velocity,
} Midi_aspect;

typedef struct {
  U32 key;
  U8 kind;
  // generic
  float out;
  double phase;
  float fbprev;
  U32 rng;
  float hold;
  // noise
  sp_noise *wn;
  sp_pinknoise *pn;
  sp_brown *bn;
  // env
  int stage;
  bool gated;
  bool was_held;
  float level, rel_step;
  volatile int trig_pending;
  // filter
  sp_moogladder *moog;
  sp_wpkorg35 *korg;
  float ic1, ic2;
  float cut_s, res_s; // smoothed cutoff/res (glyph units), no zipper steps
  float pv[Sim_max_ports]; // smoothed fixed port values (see Port_in.smooth)
  bool pv_init;
  bool smooth_init;
  // fx: delay loop damping and wow; plate reverb; stereo out
  float lp1;
  double mphase;
  struct Plate *plate;
  float outL, outR; // stereo output (glyph units) when `stereo`
  bool stereo;
  float jc1, jc2; // right-channel state of X's cut filter
  // fx
  sp_zitarev *rev;
  sp_phaser *ph;
  float *dbuf;
  U32 dlen, dpos;
  float *cbuf;
  U32 clen, cpos;
  // midi
  U32 last_retrig;
} Nstate;

typedef struct {
  U8 kind;
  U8 aspect;
  U8 bipolar;
  U8 nin;
  Port_in in[Sim_max_ports];
} Gnode;

typedef struct {
  U32 *keys;
  I32 *vals;
  Usz cap; // power of two
} Keymap;

typedef struct Fx_alloc Fx_alloc;

// A frame's graph, scheduled to start at an exact sample (so frame timing
// doesn't depend on when the main thread happens to wake up).
typedef struct {
  Gnode *nodes;
  Nstate **st;
  Usz count;
  bool *trig;
  Fx_alloc *allocs;
  Usz nallocs;
  Nstate **dead; // states the previous graph had and this one dropped
  Usz ndead;
  U64 at;
} Pending;

typedef struct {
  Gnode *nodes;
  Nstate **st;
  Nstate **dead;
  Usz ndead;
  bool *trig;       // scratch of the graph that replaced `nodes`
  Fx_alloc *allocs; // (freed with it, never by the audio thread)
} Retired;

enum { Pend_max = 8, Ret_max = 16 };

struct Engine {
  int sr;
  sp_data *sp;
  Midi_state *midi;
  ma_mutex lock;
  // Active graph (audio thread; swapped under lock)
  Gnode *nodes;
  Nstate **st;
  Usz count;
  // Latest submitted graph (main thread's view; may still be pending)
  Gnode *lat_nodes;
  Nstate **lat_st;
  Usz lat_count;
  Keymap map; // key -> index into the latest graph (main thread only)
  // Graphs waiting for their start sample, and swapped-out ones to free.
  Pending pend[Pend_max];
  Usz pend_head, pend_n;
  Retired ret[Ret_max];
  Usz ret_n;
  // scheduling stats (OSCA_SCHED_STATS=1 prints them on exit)
  U64 sched_n, sched_late, sched_max_late;
  Engine_params params;
  // master
  sp_dcblock *dcl, *dcr;
  sp_peaklim *liml, *limr;
  float run_gain; // 0..1, fades to 0 while paused
  volatile float peak;
  volatile U64 frames_done;
  // recording
  volatile int recording;
  float *ring;
  volatile Usz ring_w, ring_r;
};

static void apply_pending(Engine *e);
static void collect_retired(Engine *e);

//////// Keymap

static void keymap_free(Keymap *m) {
  free(m->keys);
  free(m->vals);
  m->keys = NULL;
  m->vals = NULL;
  m->cap = 0;
}

static U32 hash32(U32 x) {
  x ^= x >> 16;
  x *= 0x7feb352dU;
  x ^= x >> 15;
  x *= 0x846ca68bU;
  x ^= x >> 16;
  return x;
}

static void keymap_build(Keymap *m, Gnode const *nodes, Nstate *const *st,
                         Usz count) {
  (void)nodes;
  keymap_free(m);
  Usz cap = 16;
  while (cap < count * 2 + 1)
    cap <<= 1;
  m->cap = cap;
  m->keys = (U32 *)malloc(cap * sizeof(U32));
  m->vals = (I32 *)malloc(cap * sizeof(I32));
  for (Usz i = 0; i < cap; ++i)
    m->vals[i] = -1;
  for (Usz i = 0; i < count; ++i) {
    U32 k = st[i]->key;
    Usz h = hash32(k) & (cap - 1);
    while (m->vals[h] >= 0 && m->keys[h] != k)
      h = (h + 1) & (cap - 1);
    m->keys[h] = k;
    m->vals[h] = (I32)i;
  }
}

static I32 keymap_get(Keymap const *m, U32 k) {
  if (!m->cap)
    return -1;
  Usz h = hash32(k) & (m->cap - 1);
  while (m->vals[h] >= 0) {
    if (m->keys[h] == k)
      return m->vals[h];
    h = (h + 1) & (m->cap - 1);
  }
  return -1;
}


//////// Plate reverb (audio thread, allocated on the main thread)

// A Dattorro plate (J. Dattorro, "Effect Design Part 1", JAES 1997), the
// same family as the reverbs in Mutable Instruments' Clouds, Rings and
// Elements: four input diffusers, then a figure-eight "tank" of slowly
// modulated allpasses, delays and damping that feeds back on itself. Left
// and right are tapped from different points of the tank, so it is stereo.
// The slow wobble of the tank allpasses is what makes it lush rather than
// metallic.
typedef struct {
  float *buf;
  U32 len, pos;
} Dline;

typedef struct Plate {
  Dline pre, in_ap[4], mod_ap[2], d1[2], ap2[2], d2[2];
  float bw_state, damp_state[2];
  double lfo;
  float k; // sample-rate scale from Dattorro's 29761 Hz
  float *mem;
} Plate;

static inline float dl_read(Dline const *d, float delay) {
  float pos = (float)d->pos - delay;
  while (pos < 0.0f)
    pos += (float)d->len;
  U32 i0 = (U32)pos;
  float fr = pos - (float)i0;
  float a = d->buf[i0 % d->len], b = d->buf[(i0 + 1) % d->len];
  return a + (b - a) * fr;
}
static inline float dl_tap(Dline const *d, U32 delay) {
  return d->buf[(d->pos + d->len - delay % d->len) % d->len];
}
static inline void dl_write(Dline *d, float x) {
  d->buf[d->pos] = x;
  d->pos = (d->pos + 1) % d->len;
}
// Schroeder allpass on a delay line, read `delay` samples back.
static inline float dl_allpass(Dline *d, float x, float delay, float g) {
  float del = dl_read(d, delay);
  float in = x + g * del;
  dl_write(d, in);
  return del - g * in;
}

static Plate *plate_new(int sr) {
  float k = (float)sr / 29761.0f;
  static int const in_len[4] = {142, 107, 379, 277};
  static int const mod_len[2] = {672, 908}, d1_len[2] = {4453, 4217},
                   ap2_len[2] = {1800, 2656}, d2_len[2] = {3720, 3163};
  U32 extra = (U32)(80.0f * k) + 4; // room for modulation
  U32 lens[13];
  int n = 0;
  lens[n++] = (U32)(0.2f * (float)sr) + 4; // pre-delay, up to 200 ms
  for (int i = 0; i < 4; ++i)
    lens[n++] = (U32)((float)in_len[i] * k) + 4;
  for (int i = 0; i < 2; ++i) {
    lens[n++] = (U32)((float)mod_len[i] * k) + extra;
    lens[n++] = (U32)((float)d1_len[i] * k) + 4;
    lens[n++] = (U32)((float)ap2_len[i] * k) + 4;
    lens[n++] = (U32)((float)d2_len[i] * k) + 4;
  }
  Usz total = 0;
  for (int i = 0; i < n; ++i)
    total += lens[i];
  Plate *p = (Plate *)calloc(1, sizeof(Plate));
  p->mem = (float *)calloc(total, sizeof(float));
  p->k = k;
  Dline *lines[13];
  n = 0;
  lines[n++] = &p->pre;
  for (int i = 0; i < 4; ++i)
    lines[n++] = &p->in_ap[i];
  for (int i = 0; i < 2; ++i) {
    lines[n++] = &p->mod_ap[i];
    lines[n++] = &p->d1[i];
    lines[n++] = &p->ap2[i];
    lines[n++] = &p->d2[i];
  }
  float *m = p->mem;
  for (int i = 0; i < n; ++i) {
    lines[i]->buf = m;
    lines[i]->len = lens[i];
    m += lens[i];
  }
  return p;
}

static void plate_free(Plate *p) {
  if (!p)
    return;
  free(p->mem);
  free(p);
}

// pre: pre-delay in samples. decay: 0..~0.97 tank gain. mod: wobble depth
// in samples (at 48 kHz). damp: 0..1 high damping in the tank.
static void plate_process(Plate *p, int sr, float x, float pre, float decay,
                          float mod, float damp, float *outL, float *outR) {
  float k = p->k;
  dl_write(&p->pre, x);
  float in = dl_read(&p->pre, pre < 1.0f ? 1.0f : pre);
  // input bandwidth: a gentle lowpass so the tail starts soft
  p->bw_state += 0.7f * (in - p->bw_state);
  in = p->bw_state;
  static float const in_len[4] = {142, 107, 379, 277};
  static float const in_g[4] = {0.75f, 0.75f, 0.625f, 0.625f};
  for (int i = 0; i < 4; ++i)
    in = dl_allpass(&p->in_ap[i], in, in_len[i] * k, in_g[i]);
  // two slow, out-of-phase LFOs wobble the tank allpasses
  p->lfo += 0.31 / (double)sr;
  p->lfo -= floor(p->lfo);
  float ph = 2.0f * (float)M_PI * (float)p->lfo;
  float m0 = mod * sinf(ph), m1 = mod * cosf(ph * 1.0f + 0.7f);
  static float const mod_len[2] = {672, 908}, d1_len[2] = {4453, 4217},
                     ap2_len[2] = {1800, 2656}, d2_len[2] = {3720, 3163};
  // figure-eight: each side is fed the input plus the other side's tail
  float fbA = dl_read(&p->d2[1], d2_len[1] * k);
  float fbB = dl_read(&p->d2[0], d2_len[0] * k);
  float side_in[2] = {in + decay * fbA, in + decay * fbB};
  float mods[2] = {m0, m1};
  for (int i = 0; i < 2; ++i) {
    float t = dl_allpass(&p->mod_ap[i], side_in[i],
                         mod_len[i] * k + 2.0f + mod + mods[i], -0.7f);
    dl_write(&p->d1[i], t);
    t = dl_read(&p->d1[i], d1_len[i] * k);
    p->damp_state[i] += (1.0f - damp) * (t - p->damp_state[i]);
    t = p->damp_state[i] * decay;
    t = dl_allpass(&p->ap2[i], t, ap2_len[i] * k, 0.5f);
    dl_write(&p->d2[i], t);
  }
  // output taps (Dattorro's table, scaled to this sample rate)
#define TAP(line, n) dl_tap(&p->line, (U32)((float)(n) * k))
  float l = TAP(d1[1], 266) + TAP(d1[1], 2974) - TAP(ap2[1], 1913) +
            TAP(d2[1], 1996) - TAP(d1[0], 1990) - TAP(ap2[0], 187) -
            TAP(d2[0], 1066);
  float r = TAP(d1[0], 353) + TAP(d1[0], 3627) - TAP(ap2[0], 1228) +
            TAP(d2[0], 2673) - TAP(d1[1], 2111) - TAP(ap2[1], 335) -
            TAP(d2[1], 121);
#undef TAP
  *outL = l * 0.6f;
  *outR = r * 0.6f;
}

//////// Node state lifetime (main thread)

static void nstate_free(Nstate *s) {
  if (!s)
    return;
  if (s->wn)
    sp_noise_destroy(&s->wn);
  if (s->pn)
    sp_pinknoise_destroy(&s->pn);
  if (s->bn)
    sp_brown_destroy(&s->bn);
  if (s->moog)
    sp_moogladder_destroy(&s->moog);
  if (s->korg)
    sp_wpkorg35_destroy(&s->korg);
  if (s->rev)
    sp_zitarev_destroy(&s->rev);
  plate_free(s->plate);
  if (s->ph)
    sp_phaser_destroy(&s->ph);
  free(s->dbuf);
  free(s->cbuf);
  free(s);
}

static Nstate *nstate_new(Engine *e, U32 key, U8 kind) {
  Nstate *s = (Nstate *)calloc(1, sizeof(Nstate));
  s->key = key;
  s->kind = kind;
  s->rng = hash32(key) | 1u;
  sp_data *sp = e->sp;
  switch (kind) {
  case Nk_noise:
    sp_noise_create(&s->wn);
    sp_noise_init(sp, s->wn);
    s->wn->amp = 1.0f;
    sp_pinknoise_create(&s->pn);
    sp_pinknoise_init(sp, s->pn);
    s->pn->amp = 1.0f;
    sp_brown_create(&s->bn);
    sp_brown_init(sp, s->bn);
    break;
  case Nk_filter:
    sp_moogladder_create(&s->moog);
    sp_moogladder_init(sp, s->moog);
    sp_wpkorg35_create(&s->korg);
    sp_wpkorg35_init(sp, s->korg);
    s->korg->saturation = 1.0f;
    break;
  }
  return s;
}

// Lazily allocate what an fx node needs for its current type. Returns
// allocations to attach under the lock (so the audio thread never sees a
// half-built buffer).
struct Fx_alloc {
  Nstate *s;
  struct Plate *plate;
  sp_zitarev *rev;
  sp_phaser *ph;
  float *dbuf;
  U32 dlen;
  float *cbuf;
  U32 clen;
};

static bool fx_prepare(Engine *e, Nstate *s, Gnode const *n, Fx_alloc *a) {
  memset(a, 0, sizeof *a);
  a->s = s;
  bool any_type = n->in[1].sig != 0;
  int type = (int)(n->in[1].val + 0.5f);
  if ((any_type || type == 0) && !s->plate)
    a->plate = plate_new(e->sr);
  if ((any_type || type == 1) && !s->ph) {
    sp_phaser_create(&a->ph);
    sp_phaser_init(e->sp, a->ph);
  }
  if ((any_type || type == 2) && !s->dbuf) {
    a->dlen = (U32)(e->sr * Delay_max_secs);
    a->dbuf = (float *)calloc(a->dlen, sizeof(float));
  }
  if ((any_type || type == 4) && !s->cbuf) {
    a->clen = (U32)(e->sr * Comb_max_secs);
    a->cbuf = (float *)calloc(a->clen, sizeof(float));
  }
  return a->plate || a->rev || a->ph || a->dbuf || a->cbuf;
}

static void fx_attach(Fx_alloc *a) {
  Nstate *s = a->s;
  if (a->plate)
    s->plate = a->plate;
  if (a->rev)
    s->rev = a->rev;
  if (a->ph)
    s->ph = a->ph;
  if (a->dbuf) {
    s->dbuf = a->dbuf;
    s->dlen = a->dlen;
    s->dpos = 0;
  }
  if (a->cbuf) {
    s->cbuf = a->cbuf;
    s->clen = a->clen;
    s->cpos = 0;
  }
}

//////// Create / destroy

Engine *engine_create(int sample_rate, Midi_state *midi) {
  Engine *e = (Engine *)calloc(1, sizeof(Engine));
  e->sr = sample_rate;
  sp_create(&e->sp);
  e->sp->sr = sample_rate;
  e->midi = midi;
  ma_mutex_init(&e->lock);
  e->params.bpm = 120.0f;
  e->params.master = 0.8f;
  e->run_gain = 1.0f;
  sp_dcblock_create(&e->dcl);
  sp_dcblock_init(e->sp, e->dcl);
  sp_dcblock_create(&e->dcr);
  sp_dcblock_init(e->sp, e->dcr);
  sp_peaklim_create(&e->liml);
  sp_peaklim_init(e->sp, e->liml);
  sp_peaklim_create(&e->limr);
  sp_peaklim_init(e->sp, e->limr);
  e->liml->thresh = e->limr->thresh = -1.0f;
  e->liml->atk = e->limr->atk = 0.002f;
  e->liml->rel = e->limr->rel = 0.1f;
  e->ring = (float *)calloc(Rec_ring_frames * 2, sizeof(float));
  return e;
}

void engine_destroy(Engine *e) {
  if (!e)
    return;
  while (e->pend_n)
    apply_pending(e);
  collect_retired(e);
  for (Usz i = 0; i < e->count; ++i)
    nstate_free(e->st[i]);
  free(e->st);
  free(e->nodes);
  keymap_free(&e->map);
  sp_dcblock_destroy(&e->dcl);
  sp_dcblock_destroy(&e->dcr);
  sp_peaklim_destroy(&e->liml);
  sp_peaklim_destroy(&e->limr);
  sp_destroy(&e->sp);
  ma_mutex_uninit(&e->lock);
  free(e->ring);
  free(e);
}

void engine_set_params(Engine *e, Engine_params const *p) {
  ma_mutex_lock(&e->lock);
  e->params = *p;
  if (e->params.bpm < 1.0f)
    e->params.bpm = 1.0f;
  ma_mutex_unlock(&e->lock);
}

//////// Submit (main thread)

static U8 aspect_of(Port_in const *p) {
  if (p->sig)
    return Aspect_pitch;
  switch (p->glyph) {
  case 'g':
  case 'G':
    return Aspect_gate;
  case 'v':
  case 'V':
    return Aspect_velocity;
  }
  return Aspect_pitch;
}

// Swap in the oldest pending graph (lock held; audio or main thread).
static void apply_pending(Engine *e) {
  if (!e->pend_n)
    return;
  Pending *p = &e->pend[e->pend_head];
  for (Usz i = 0; i < p->nallocs; ++i)
    fx_attach(&p->allocs[i]);
  for (Usz i = 0; i < p->count; ++i)
    if (p->trig[i])
      p->st[i]->trig_pending = 1;
  if (e->ret_n < Ret_max) {
    Retired *r = &e->ret[e->ret_n++];
    r->nodes = e->nodes;
    r->st = e->st;
    r->dead = p->dead;
    r->ndead = p->ndead;
    r->trig = p->trig;
    r->allocs = p->allocs;
  }
  e->nodes = p->nodes;
  e->st = p->st;
  e->count = p->count;
  e->pend_head = (e->pend_head + 1) % Pend_max;
  --e->pend_n;
}

// Free what the audio thread no longer uses (main thread).
static void collect_retired(Engine *e) {
  Retired r[Ret_max];
  ma_mutex_lock(&e->lock);
  Usz n = e->ret_n;
  memcpy(r, e->ret, n * sizeof(Retired));
  e->ret_n = 0;
  ma_mutex_unlock(&e->lock);
  for (Usz k = 0; k < n; ++k) {
    for (Usz i = 0; i < r[k].ndead; ++i)
      nstate_free(r[k].dead[i]);
    free(r[k].dead);
    free(r[k].trig);
    free(r[k].allocs);
    free(r[k].st);
    free(r[k].nodes);
  }
}

void engine_submit_at(Engine *e, Sim_graph const *g, U64 at) {
  // Make room: if the queue is full, start the oldest graph now.
  ma_mutex_lock(&e->lock);
  while (e->pend_n >= Pend_max || e->ret_n >= Ret_max - 1)
    apply_pending(e);
  ma_mutex_unlock(&e->lock);
  collect_retired(e);

  Usz count = g->count;
  Gnode *nodes = (Gnode *)malloc((count ? count : 1) * sizeof(Gnode));
  Nstate **st = (Nstate **)malloc((count ? count : 1) * sizeof(Nstate *));
  bool *reused = (bool *)calloc(e->lat_count ? e->lat_count : 1, sizeof(bool));
  Fx_alloc *allocs = (Fx_alloc *)malloc((count ? count : 1) * sizeof(Fx_alloc));
  Usz nallocs = 0;
  bool *trig = (bool *)calloc(count ? count : 1, sizeof(bool));
  for (Usz i = 0; i < count; ++i) {
    Sim_node const *sn = &g->nodes[i];
    Gnode *n = &nodes[i];
    n->kind = sn->kind;
    n->bipolar = sn->bipolar;
    n->nin = sn->nin;
    memcpy(n->in, sn->in, sizeof n->in);
    n->aspect = sn->kind == Nk_midi ? aspect_of(&sn->in[1]) : 0;
    I32 old = keymap_get(&e->map, sn->key);
    if (old >= 0 && !reused[old] && e->lat_st[old]->kind == sn->kind) {
      st[i] = e->lat_st[old];
      reused[old] = true;
    } else {
      st[i] = nstate_new(e, sn->key, sn->kind);
    }
    if (sn->kind == Nk_fx && fx_prepare(e, st[i], n, &allocs[nallocs]))
      ++nallocs;
    trig[i] = sn->kind == Nk_env && sn->bang;
  }
  Usz ndead = 0;
  Nstate **dead = (Nstate **)malloc((e->lat_count ? e->lat_count : 1) * sizeof(Nstate *));
  for (Usz i = 0; i < e->lat_count; ++i)
    if (!reused[i])
      dead[ndead++] = e->lat_st[i];
  free(reused);

  ma_mutex_lock(&e->lock);
  Pending *p = &e->pend[(e->pend_head + e->pend_n) % Pend_max];
  p->nodes = nodes;
  p->st = st;
  p->count = count;
  p->trig = trig;
  p->allocs = allocs;
  p->nallocs = nallocs;
  p->dead = dead;
  p->ndead = ndead;
  p->at = at;
  ++e->pend_n;
  ma_mutex_unlock(&e->lock);

  e->lat_nodes = nodes;
  e->lat_st = st;
  e->lat_count = count;
  keymap_build(&e->map, e->lat_nodes, e->lat_st, e->lat_count);
}

void engine_submit(Engine *e, Sim_graph const *g) { engine_submit_at(e, g, 0); }

U64 engine_clock(Engine *e) { return e->frames_done; }

void engine_sched_stats(Engine *e, U64 *n, U64 *late, U64 *max_late) {
  *n = e->sched_n;
  *late = e->sched_late;
  *max_late = e->sched_max_late;
}

float engine_value_by_key(Engine *e, U32 key) {
  I32 i = keymap_get(&e->map, key);
  if (i < 0)
    return 0.0f;
  return e->lat_st[i]->out;
}

float engine_value_by_index(Engine *e, Usz index) {
  if (index >= e->lat_count)
    return 0.0f;
  return e->lat_st[index]->out;
}

float engine_take_peak(Engine *e) {
  float p = e->peak;
  e->peak = 0.0f;
  return p;
}

//////// DSP helpers

static inline float clampf(float x, float lo, float hi) {
  return x < lo ? lo : x > hi ? hi : x;
}

static inline float rand_bipolar(U32 *state) {
  U32 x = *state;
  x ^= x << 13;
  x ^= x >> 17;
  x ^= x << 5;
  *state = x;
  return (float)(x & 0xffffff) / (float)0x800000 - 1.0f;
}

static inline float midi_to_hz(float nn) {
  return 440.0f * powf(2.0f, (nn - 69.0f) / 12.0f);
}

static inline float frame_secs(Engine const *e) {
  return 60.0f / e->params.bpm / 4.0f;
}

// E/S time in seconds for a glyph-unit value.
static inline float env_time(Engine const *e, float v) {
  v = clampf(v, 0.0f, 35.0f);
  float t;
  if (e->params.env_frames)
    t = v * frame_secs(e);
  else
    t = (v / 35.0f) * (v / 35.0f) * 4.0f;
  return t < 0.001f ? 0.001f : t;
}

static inline float fold1(float x) {
  float u = (x + 1.0f) * 0.25f;
  u = u - floorf(u);
  return 1.0f - 4.0f * fabsf(u - 0.5f);
}

static inline float wrap36(float y) {
  y = fmodf(y, 36.0f);
  if (y < 0.0f)
    y += 36.0f;
  return y;
}

static inline float sanitize(float x, float *state1, float *state2) {
  if (!(x == x) || x > 1e6f || x < -1e6f) {
    if (state1)
      *state1 = 0.0f;
    if (state2)
      *state2 = 0.0f;
    return 0.0f;
  }
  return x;
}

//////// Per-node processing (audio thread)

// PolyBLEP step correction (our own extra: Soundpipe's DPW band-limited
// oscillators spike when the frequency jumps, i.e. on every sequenced note
// and under audio-rate FM).
static inline double polyblep(double t, double dt) {
  if (t < dt) {
    t /= dt;
    return t + t - t * t - 1.0;
  }
  if (t > 1.0 - dt) {
    t = (t - 1.0) / dt;
    return t * t + t + t + 1.0;
  }
  return 0.0;
}

// Shape (0..35) skews a wave: the rise takes (1 - shape/35) of each cycle.
// 0 = /| (ramp up), h = /\ (even), z = |\ (ramp down). On a square it is the
// pulse width, on a sine a phase skew. Returns the rise fraction.
static inline double shape_rise(float v) {
  double r = 1.0 - (double)clampf(v, 0.0f, 35.0f) / 35.0;
  return r;
}

// Skewed triangle in -1..1 rising for `r` of the cycle (naive; the steep
// side aliases a little at extreme skews).
static inline double skew_tri(double p, double r) {
  if (p < r)
    return -1.0 + 2.0 * p / r;
  return 1.0 - 2.0 * (p - r) / (1.0 - r);
}

// Sine with its phase skewed the same way: the first half-cycle takes `r`
// of the period (r = 0.5 is a plain sine, so sweeping shape is seamless).
static inline double skew_sine(double p, double r) {
  double u = p < r ? 0.5 * p / r : 0.5 + 0.5 * (p - r) / (1.0 - r);
  return sin(2.0 * M_PI * u);
}

static float run_osc(Engine *e, Nstate *s, float const *in) {
  float nn = in[0] * 12.0f + in[1] + in[3];
  float hz = clampf(midi_to_hz(nn), 0.01f, (float)e->sr * 0.45f);
  int wave = (int)(in[2] + 0.5f);
  double r = shape_rise(in[4]);
  double dt = (double)hz / (double)e->sr;
  double p = s->phase;
  double o;
  switch (wave) {
  case 1: // triangle and saw are one family: a skewed triangle
  case 2:
    if (r >= 0.995) // pure ramp up: band-limited saw
      o = 2.0 * p - 1.0 - polyblep(p, dt);
    else if (r <= 0.005) // pure ramp down
      o = 1.0 - 2.0 * p + polyblep(p, dt);
    else
      o = skew_tri(p, r);
    break;
  case 3: { // square: shape = pulse width
    double d = r < 0.02 ? 0.02 : r > 0.98 ? 0.98 : r;
    double p2 = p + 1.0 - d;
    p2 -= floor(p2);
    o = (p < d ? 1.0 : -1.0) + polyblep(p, dt) - polyblep(p2, dt);
    o -= 2.0 * d - 1.0; // keep it centred
    break;
  }
  default: {
    double rr = r < 0.02 ? 0.02 : r > 0.98 ? 0.98 : r;
    o = skew_sine(p, rr);
    break;
  }
  }
  p += dt;
  p -= floor(p);
  s->phase = p;
  return (float)o * Half;
}

static float run_lfo(Engine *e, Nstate *s, float const *in) {
  float r = in[0];
  if (r < 0.05f)
    r = 0.05f;
  float period = e->params.env_frames ? r * 2.0f * frame_secs(e) : r * 0.25f;
  double inc = 1.0 / ((double)period * (double)e->sr);
  s->phase += inc;
  bool wrapped = false;
  if (s->phase >= 1.0) {
    s->phase -= floor(s->phase);
    wrapped = true;
  }
  float p = (float)s->phase;
  int wave = (int)(in[1] + 0.5f);
  double sk = shape_rise(in[2]);
  double rc = sk < 0.001 ? 0.001 : sk > 0.999 ? 0.999 : sk;
  float o;
  switch (wave) {
  case 1: // triangle / saw: skewed by shape (`.` = even / ramp up)
  case 2:
    o = (float)skew_tri(p, rc);
    break;
  case 3: // square: shape = pulse width
    o = p < (float)sk ? 1.0f : -1.0f;
    break;
  case 4:
    if (wrapped || s->hold == 0.0f)
      s->hold = rand_bipolar(&s->rng) + 1e-6f;
    o = s->hold;
    break;
  default:
    o = (float)skew_sine(p, rc);
    break;
  }
  return o * Half;
}

static float run_noise(Engine *e, Nstate *s, float const *in) {
  int color = (int)(in[0] + 0.5f);
  SPFLOAT o = 0, zero = 0;
  switch (color) {
  case 1:
    sp_pinknoise_compute(e->sp, s->pn, &zero, &o);
    break;
  case 2:
    sp_brown_compute(e->sp, s->bn, &zero, &o);
    break;
  default:
    sp_noise_compute(e->sp, s->wn, &zero, &o);
    break;
  }
  return clampf((float)o, -1.0f, 1.0f) * Half;
}

enum { Env_idle = 0, Env_attack, Env_decay, Env_sustain, Env_release };

// Attack is linear; decay and release are exponential (like an analog
// envelope), so a short decay is punchy instead of a flat ramp. A stage's
// time is how long it takes to get within about 1% of its target.
static inline float env_coef(Engine const *e, float v) {
  return expf(-4.6f / (env_time(e, v) * (float)e->sr));
}

static float run_env(Engine *e, Nstate *s, float const *in) {
  bool held = in[0] > 0.5f || in[5] > 0.5f; // W: left or top
  bool rising = held && !s->was_held;
  s->was_held = held;
  float sus = clampf(in[3], 0.0f, 35.0f) / 35.0f;
  if (s->trig_pending) {
    s->trig_pending = 0;
    s->stage = Env_attack;
    s->gated = false;
  }
  if (rising) {
    s->stage = Env_attack;
    s->gated = true;
  }
  float sr = (float)e->sr;
  switch (s->stage) {
  case Env_attack:
    // at least 2 ms, so an instant attack doesn't click
    s->level += 1.0f / (fmaxf(env_time(e, in[1]), 0.002f) * sr);
    if (s->level >= 1.0f) {
      s->level = 1.0f;
      s->stage = Env_decay;
    }
    if (s->gated && !held)
      s->stage = Env_release;
    break;
  case Env_decay: {
    float c = env_coef(e, in[2]);
    s->level = sus + (s->level - sus) * c;
    if (s->level - sus < 0.001f) {
      s->level = sus;
      s->stage = (s->gated && held) ? Env_sustain : Env_release;
    } else if (s->gated && !held) {
      s->stage = Env_release;
    }
    break;
  }
  case Env_sustain:
    s->level = sus;
    if (!held)
      s->stage = Env_release;
    break;
  case Env_release:
    s->level *= env_coef(e, in[4]);
    if (s->level < 0.0001f) {
      s->level = 0.0f;
      s->stage = Env_idle;
    }
    break;
  default:
    s->level = 0.0f;
    break;
  }
  return s->level * 35.0f;
}

static inline float cut_hz(Engine const *e, float c) {
  float hz = 20.0f * powf(2.0f, clampf(c, 0.0f, 35.0f) * 10.0f / 35.0f);
  float nyq = (float)e->sr * 0.45f;
  return hz > nyq ? nyq : hz;
}

// Filters have drive: the Moog ladder's transistor stages saturate, and the
// SVF's resonant state soft-clips, so resonance growls and `z` res
// self-oscillates instead of blowing up. Cutoff and res glide over ~5 ms so
// stepped glyph changes sweep instead of clicking.
static float run_filter(Engine *e, Nstate *s, float const *in) {
  float x = (in[0] + in[4]) / Half; // left + top
  float sr = (float)e->sr;
  float g5 = 1.0f - expf(-1.0f / (0.005f * sr));
  if (!s->smooth_init) {
    s->cut_s = in[1];
    s->res_s = in[2];
    s->smooth_init = true;
  }
  s->cut_s += (in[1] - s->cut_s) * g5;
  s->res_s += (in[2] - s->res_s) * g5;
  float hz = cut_hz(e, s->cut_s);
  float r = clampf(s->res_s, 0.0f, 35.0f) / 35.0f;
  int type = (int)(in[3] + 0.5f);
  float y;
  SPFLOAT si = x, so = 0;
  switch (type) {
  case 1:
  case 2:
  case 3:
  case 4: {
    float g = tanf((float)M_PI * hz / sr);
    float k = 2.0f - 1.98f * r;
    float a1 = 1.0f / (1.0f + g * (g + k));
    float a2 = g * a1;
    float a3 = g * a2;
    float v3 = x - s->ic2;
    float v1 = a1 * s->ic1 + a2 * v3;
    float v2 = s->ic2 + a2 * s->ic1 + a3 * v3;
    s->ic1 = 2.0f * v1 - s->ic1;
    s->ic2 = 2.0f * v2 - s->ic2;
    s->ic1 = 1.5f * tanhf(s->ic1 / 1.5f); // soft-clip the resonance
    float lp = v2, bp = v1, hp = x - k * v1 - v2;
    y = type == 1 ? lp : type == 2 ? hp : type == 3 ? bp : lp + hp;
    y = sanitize(y, &s->ic1, &s->ic2);
    break;
  }
  case 5:
    s->korg->cutoff = hz;
    s->korg->res = r * 1.98f;
    si = x * 1.5f;
    sp_wpkorg35_compute(e->sp, s->korg, &si, &so);
    y = sanitize((float)so / 1.5f, NULL, NULL);
    if (y == 0.0f && so != 0)
      sp_wpkorg35_init(e->sp, s->korg);
    break;
  default: {
    // Soundpipe's ladder saturates at 1/THERMAL (40000) input units, so
    // plain +-1 audio never touched its tanh stages. Scale into them.
    float const drive = 1.4f * 40000.0f;
    s->moog->freq = hz;
    s->moog->res = r * 1.02f;
    si = x * drive;
    sp_moogladder_compute(e->sp, s->moog, &si, &so);
    y = (float)so / drive * (1.0f + r); // make up the bass the ladder loses
    if (!(y == y) || y > 1e6f || y < -1e6f) {
      sp_moogladder_init(e->sp, s->moog);
      y = 0.0f;
    }
    break;
  }
  }
  return y * Half;
}

static float run_fx(Engine *e, Nstate *s, Gnode const *n, float const *in) {
  float x = (in[0] + in[7]) / Half; // left + top
  int type = (int)(in[1] + 0.5f);
  float tm = in[2] < 0.0f ? 0.0f : in[2];
  float sz = clampf(in[3], 0.0f, 35.0f);
  float fb = clampf(in[4], 0.0f, 35.0f) / 35.0f;
  float mix = clampf(in[5], 0.0f, 35.0f) / 35.0f;
  float fs = frame_secs(e);
  float sr = (float)e->sr;
  float wet = 0.0f;
  bool stereo = false;
  float wetL = 0.0f, wetR = 0.0f;
  (void)n;
  switch (type) {
  case 0: { // reverb: lush stereo plate
    if (!s->plate)
      break;
    // time = pre-delay in frames (up to 200 ms); size = decay (`.` = k,
    // ~4 s; z ~ near-endless); fb = how much the tank wobbles (`.` = h).
    float pre = clampf(tm * fs, 0.0f, 0.195f) * sr;
    float d = 1.0f - sz / 35.0f;
    float decay = 0.97f - 0.77f * d * sqrtf(d);
    float mod = (2.0f + 40.0f * fb) * sr / 48000.0f;
    float wl, wr;
    plate_process(s->plate, e->sr, x, pre, decay, mod, 0.3f, &wl, &wr);
    stereo = true;
    wetL = wl;
    wetR = wr;
    wet = 0.5f * (wl + wr);
    break;
  }
  case 1: { // phaser
    if (!s->ph)
      break;
    float period = (tm < 1.0f ? 1.0f : tm) * fs;
    *s->ph->lfobpm = 60.0f / period;
    *s->ph->depth = sz / 35.0f;
    *s->ph->feedback_gain = fb * 0.95f;
    *s->ph->MaxNotch1Freq = 800.0f;
    *s->ph->MinNotch1Freq = 100.0f;
    *s->ph->Notch_width = 1000.0f;
    *s->ph->NotchFreq = 1.5f;
    *s->ph->VibratoMode = 0.0f;
    *s->ph->invert = 0.0f;
    *s->ph->level = 0.0f;
    SPFLOAT xin = x, l = 0, r = 0;
    sp_phaser_compute(e->sp, s->ph, &xin, &xin, &l, &r);
    wet = (float)(l + r) * 0.5f;
    break;
  }
  case 2: { // delay: a feedback loop; each repeat darker and a bit warmer
    if (!s->dbuf)
      break;
    float d = (tm < 1.0f ? 1.0f : tm) * fs * sr;
    // size = how many repeats you hear (`.` = 4): the loop gain is set so
    // the last one is about -30 dB. fb pushes it longer, up to near-endless.
    float reps = sz < 0.5f ? 4.0f : sz;
    float g = powf(0.03f, 1.0f / reps);
    g = g + (1.0f - g) * fb * 0.98f;
    // a little tape wow on the read head
    s->mphase += 0.4 / sr;
    s->mphase -= floor(s->mphase);
    float wow = fminf(0.0015f * d, 24.0f) *
                sinf(2.0f * (float)M_PI * (float)s->mphase);
    float rd = d + wow;
    if (rd > (float)(s->dlen - 2))
      rd = (float)(s->dlen - 2);
    float pos = (float)s->dpos - rd;
    while (pos < 0.0f)
      pos += (float)s->dlen;
    U32 i0 = (U32)pos;
    float fr = pos - (float)i0;
    float y0 = s->dbuf[i0 % s->dlen], y1 = s->dbuf[(i0 + 1) % s->dlen];
    float y = y0 + (y1 - y0) * fr;
    // damping: one-pole lowpass ~4.5 kHz inside the loop, then soft-clip
    float a = 1.0f - expf(-2.0f * (float)M_PI * 4500.0f / sr);
    s->lp1 += (y - s->lp1) * a;
    s->dbuf[s->dpos] = x + g * tanhf(s->lp1);
    s->dpos = (s->dpos + 1) % s->dlen;
    wet = y;
    break;
  }
  case 3: { // wavefolder
    float gain = 1.0f + sz * 0.5f;
    float xin = x + fb * s->fbprev;
    wet = fold1(xin * gain);
    break;
  }
  case 4: { // comb
    if (!s->cbuf)
      break;
    float lt = fs / powf(2.0f, tm / 4.0f);
    U32 d = (U32)(lt * sr);
    if (d < 1)
      d = 1;
    if (d >= s->clen)
      d = s->clen - 1;
    float revtime = 0.05f + sz * 0.15f;
    float g = powf(0.001f, lt / revtime);
    g = g + (1.0f - g) * fb * 0.9f;
    if (g > 0.999f)
      g = 0.999f;
    U32 idx = (s->cpos + s->clen - d) % s->clen;
    float y = s->cbuf[idx];
    s->cbuf[s->cpos] = x + g * y;
    s->cpos = (s->cpos + 1) % s->clen;
    wet = y;
    break;
  }
  default:
    wet = x;
    break;
  }
  wet = sanitize(wet, &s->fbprev, NULL);
  s->fbprev = wet;
  float y = (1.0f - mix) * x + mix * wet;
  float yl = y, yr = y;
  if (stereo) {
    yl = (1.0f - mix) * x + mix * sanitize(wetL, NULL, NULL);
    yr = (1.0f - mix) * x + mix * sanitize(wetR, NULL, NULL);
  }
  // cut: 12 dB/oct lowpass on X's whole output (same scale as K's cutoff).
  // `.`/z = open, and then it's bypassed so the output is untouched.
  float c = clampf(in[6], 0.0f, 35.0f);
  if (c < 34.5f) {
    float hz = 20.0f * powf(2.0f, c * 10.0f / 35.0f);
    if (hz > sr * 0.45f)
      hz = sr * 0.45f;
    float g = tanf((float)M_PI * hz / sr);
    float k = 1.41421356f;
    float a1 = 1.0f / (1.0f + g * (g + k));
    float a2 = g * a1;
    float a3 = g * a2;
    float v3 = yl - s->ic2;
    float v1 = a1 * s->ic1 + a2 * v3;
    float v2 = s->ic2 + a2 * s->ic1 + a3 * v3;
    s->ic1 = 2.0f * v1 - s->ic1;
    s->ic2 = 2.0f * v2 - s->ic2;
    yl = sanitize(v2, &s->ic1, &s->ic2);
    if (stereo) {
      v3 = yr - s->jc2;
      v1 = a1 * s->jc1 + a2 * v3;
      v2 = s->jc2 + a2 * s->jc1 + a3 * v3;
      s->jc1 = 2.0f * v1 - s->jc1;
      s->jc2 = 2.0f * v2 - s->jc2;
      yr = sanitize(v2, &s->jc1, &s->jc2);
    } else {
      yr = yl;
    }
  } else {
    s->ic1 = s->ic2 = s->jc1 = s->jc2 = 0.0f;
  }
  s->stereo = stereo;
  s->outL = yl * Half;
  s->outR = yr * Half;
  return 0.5f * (yl + yr) * Half;
}

static float run_midi(Engine *e, Nstate *s, Gnode const *n, float const *in) {
  int ch = (int)(in[0] + 0.5f);
  if (ch < 0)
    ch = 0;
  if (ch > 15)
    ch = 15;
  Midi_state *m = e->midi;
  if (!m)
    return 0.0f;
  switch (n->aspect) {
  case Aspect_gate: {
    U32 rt = m->retrig[ch];
    if (rt != s->last_retrig) {
      s->last_retrig = rt;
      return 0.0f; // one-sample dip so envelopes retrigger on legato notes
    }
    return m->gate[ch] ? 35.0f : 0.0f;
  }
  case Aspect_velocity:
    return m->velocity[ch] * 35.0f / 127.0f;
  default:
    return m->note[ch];
  }
}

static float run_math(Engine *e, Nstate *s, Gnode const *n, float const *in) {
  float a = in[0], b = in[1], y;
  switch (n->kind) {
  case Nk_add:
    y = a + b;
    if (e->params.wrap_math)
      y = wrap36(y);
    break;
  case Nk_sub:
    y = a - b;
    if (e->params.wrap_math)
      y = wrap36(y);
    break;
  case Nk_mul:
    y = a * b / 35.0f;
    if (e->params.wrap_math)
      y = wrap36(y);
    break;
  case Nk_min:
    y = a < b ? a : b;
    break;
  default: { // slew: move toward b; `a` = time (x10ms) to cover the range
    float rate = a;
    if (!n->in[0].sig && n->in[0].glyph == '.')
      rate = 1.0f;
    if (rate <= 0.0f) {
      y = b;
    } else {
      float step = 35.0f / (rate * 0.01f * (float)e->sr);
      float d = b - s->out;
      y = s->out + (d > step ? step : d < -step ? -step : d);
    }
    break;
  }
  }
  return y;
}

//////// Process (audio thread)

void engine_process(Engine *e, float *out, U32 frame_count) {
  ma_mutex_lock(&e->lock);
  Usz count = e->count;
  Gnode *nodes = e->nodes;
  Nstate **st = e->st;
  float peak = e->peak;
  bool rec = e->recording != 0;
  bool paused = e->params.paused;
  float gstep = 1.0f / (0.01f * (float)e->sr); // 10 ms fade
  float pv_g = 1.0f - expf(-1.0f / (0.005f * (float)e->sr));
  U64 clock = e->frames_done;
  for (U32 f = 0; f < frame_count; ++f) {
    // Start scheduled graphs on their exact sample.
    while (e->pend_n && e->pend[e->pend_head].at <= clock + f) {
      U64 at = e->pend[e->pend_head].at;
      if (at) {
        U64 late = clock + f - at;
        ++e->sched_n;
        if (late)
          ++e->sched_late;
        if (late > e->sched_max_late)
          e->sched_max_late = late;
      }
      apply_pending(e);
      count = e->count;
      nodes = e->nodes;
      st = e->st;
    }
    // Paused: fade out, then stop running the graph (DSP state freezes and
    // picks up where it left off on play). Recording skips the pause.
    if (paused && e->run_gain <= 0.0f) {
      out[f * 2] = out[f * 2 + 1] = 0.0f;
      continue;
    }
    e->run_gain += paused ? -gstep : gstep;
    if (e->run_gain > 1.0f)
      e->run_gain = 1.0f;
    if (e->run_gain < 0.0f)
      e->run_gain = 0.0f;
    float L = 0.0f, R = 0.0f;
    for (Usz i = 0; i < count; ++i) {
      Gnode const *n = &nodes[i];
      Nstate *s = st[i];
      float in[Sim_max_ports];
      for (int p = 0; p < n->nin; ++p) {
        U16 sg = n->in[p].sig;
        if (!sg) {
          float v = n->in[p].val;
          // Typed values glide ~5 ms so changing M's gain, levels etc.
          // doesn't click. Selectors, pitch and bangs jump.
          if (n->in[p].smooth) {
            if (!s->pv_init)
              s->pv[p] = v;
            s->pv[p] += (v - s->pv[p]) * pv_g;
            v = s->pv[p];
          } else {
            s->pv[p] = v;
          }
          in[p] = v;
          continue;
        }
        float v = st[sg - 1]->out;
        // A dial reads a bipolar signal shifted to 0..z, like ORCA ops do
        // ("shift at the read"), so an LFO sweeps the whole dial range.
        if (n->in[p].shift && nodes[sg - 1].bipolar && !e->params.clamp_read)
          v += Half;
        in[p] = v;
        s->pv[p] = v; // a later typed value glides from here
      }
      s->pv_init = true;
      float y = 0.0f;
      switch (n->kind) {
      case Nk_osc:
        y = run_osc(e, s, in);
        break;
      case Nk_lfo:
        y = run_lfo(e, s, in);
        break;
      case Nk_noise:
        y = run_noise(e, s, in);
        break;
      case Nk_env:
        y = run_env(e, s, in);
        break;
      case Nk_filter:
        y = run_filter(e, s, in);
        break;
      case Nk_fx:
        y = run_fx(e, s, n, in);
        break;
      case Nk_midi:
        y = run_midi(e, s, n, in);
        break;
      case Nk_speaker: {
        // A stereo source (X's reverb, also through J/Y/V) keeps its
        // width; pan then works as a balance control.
        float aL = 0.0f, aR = 0.0f;
        for (int k = 0; k < 2; ++k) {
          U16 sg = n->in[k].sig;
          if (!sg)
            continue;
          Nstate const *src = st[sg - 1];
          if (nodes[sg - 1].kind == Nk_fx && src->stereo) {
            aL += src->outL;
            aR += src->outR;
          } else {
            aL += in[k];
            aR += in[k];
          }
        }
        float lvl = clampf(in[3], 0.0f, 35.0f) / 35.0f;
        float vL = aL / Half * lvl, vR = aR / Half * lvl;
        float p = clampf(in[2], 0.0f, 35.0f) / 35.0f;
        L += vL * cosf(p * (float)M_PI * 0.5f);
        R += vR * sinf(p * (float)M_PI * 0.5f);
        y = 0.5f * (vL + vR) * Half;
        break;
      }
      default:
        y = run_math(e, s, n, in);
        break;
      }
      s->out = y;
    }
    SPFLOAT l = L, r = R;
    if (e->params.dc_block) {
      SPFLOAT tl = l, tr = r;
      sp_dcblock_compute(e->sp, e->dcl, &tl, &l);
      sp_dcblock_compute(e->sp, e->dcr, &tr, &r);
    }
    if (e->params.limiter) {
      SPFLOAT tl = l, tr = r;
      sp_peaklim_compute(e->sp, e->liml, &tl, &l);
      sp_peaklim_compute(e->sp, e->limr, &tr, &r);
    }
    float m = e->params.master * e->run_gain;
    float ol = clampf((float)l * m, -1.0f, 1.0f);
    float or_ = clampf((float)r * m, -1.0f, 1.0f);
    out[f * 2] = ol;
    out[f * 2 + 1] = or_;
    float al = fabsf(ol), ar = fabsf(or_);
    if (al > peak)
      peak = al;
    if (ar > peak)
      peak = ar;
    if (rec) {
      Usz w = e->ring_w;
      Usz next = (w + 1) % Rec_ring_frames;
      if (next != e->ring_r) {
        e->ring[w * 2] = ol;
        e->ring[w * 2 + 1] = or_;
#if defined(__GNUC__) || defined(__clang__)
        __sync_synchronize();
#endif
        e->ring_w = next;
      }
    }
  }
  e->peak = peak;
  e->frames_done = e->frames_done + frame_count;
  ma_mutex_unlock(&e->lock);
}

U64 engine_frames_done(Engine *e) { return e->frames_done; }

void engine_set_recording(Engine *e, bool on) { e->recording = on ? 1 : 0; }

Usz engine_drain_recording(Engine *e, float *out, Usz max_frames) {
  Usz n = 0;
  while (n < max_frames) {
    Usz r = e->ring_r;
    if (r == e->ring_w)
      break;
    out[n * 2] = e->ring[r * 2];
    out[n * 2 + 1] = e->ring[r * 2 + 1];
#if defined(__GNUC__) || defined(__clang__)
    __sync_synchronize();
#endif
    e->ring_r = (r + 1) % Rec_ring_frames;
    ++n;
  }
  return n;
}
