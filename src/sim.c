// OSCA VM.
//
// The ORCA operators here are ported from Orca-c's sim.c (MIT licence,
// see thirdparty/ORCA-C-LICENSE.md) and keep Orca-c's exact behaviour on
// glyphs. OSCA adds:
//   - a signal layer: modules write live signals into their output cell,
//     tracked per cell in Sim_graph.sig instead of the glyph buffer;
//   - synth modules O S N E K X & ! that describe a signal graph;
//   - math ops A B L M Z that become signal nodes when an input is a signal;
//   - J, Y and the copy ops G P Q T V carrying signals as well as glyphs;
//   - ORCA ops reading a signal cell see it as a glyph ("shift at the read").
#include "sim.h"
#include "gbuffer.h"

//////// Glyph utilities (from Orca-c)

static Glyph const glyph_table[36] = {
    '0', '1', '2', '3', '4', '5', '6', '7', '8', '9', 'a', 'b', //  0-11
    'c', 'd', 'e', 'f', 'g', 'h', 'i', 'j', 'k', 'l', 'm', 'n', // 12-23
    'o', 'p', 'q', 'r', 's', 't', 'u', 'v', 'w', 'x', 'y', 'z', // 24-35
};
enum { Glyphs_index_count = sizeof glyph_table };
static inline Glyph glyph_of(Usz index) {
  assert(index < Glyphs_index_count);
  return glyph_table[index];
}

static U8 const index_table[128] = {
    0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  //   0-15
    0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  //  16-31
    0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  //  32-47
    0,  1,  2,  3,  4,  5,  6,  7,  8,  9,  0,  0,  0,  0,  0,  0,  //  48-63
    0,  10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24, //  64-79
    25, 26, 27, 28, 29, 30, 31, 32, 33, 34, 35, 0,  0,  0,  0,  0,  //  80-95
    0,  10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24, //  96-111
    25, 26, 27, 28, 29, 30, 31, 32, 33, 34, 35, 0,  0,  0,  0,  0}; // 112-127
static ORCA_FORCEINLINE Usz index_of(Glyph c) { return index_table[c & 0x7f]; }

static ORCA_FORCEINLINE bool glyph_is_lowercase(Glyph g) { return g & 1 << 5; }
static ORCA_FORCEINLINE Glyph glyph_lowered_unsafe(Glyph g) {
  return (Glyph)(g | 1 << 5);
}
static inline Glyph glyph_with_case(Glyph g, Glyph caser) {
  enum { Case_bit = 1 << 5, Alpha_bit = 1 << 6 };
  return (Glyph)((g & ~Case_bit) | ((~g & Alpha_bit) >> 1) |
                 (caser & Case_bit));
}

// Returns UINT8_MAX if not a valid note. (Orca-c)
static U8 midi_note_number_of(Glyph g) {
  int sharp = (g & 1 << 5) >> 5; // sharp=1 if lowercase
  g &= (Glyph) ~(1 << 5);        // make uppercase
  if (g < 'A' || g > 'Z')        // A through Z only
    return UINT8_MAX;
  // C=0, D=1, E=2, etc. A and B are equivalent to H and I.
  int deg = g <= 'B' ? 'G' - 'B' + g - 'A' : g - 'C';
  return (U8)(deg / 7 * 12 + (I8[]){0, 2, 4, 5, 7, 9, 11}[deg % 7] + sharp);
}

Usz sim_index_of(Glyph c) { return index_of(c); }
Glyph sim_glyph_of(Usz index) { return glyph_of(index % 36); }
U8 sim_midi_note_number_of(Glyph g) { return midi_note_number_of(g); }

bool sim_glyph_is_module(Glyph g) {
  switch (g) {
  case 'O':
  case 'S':
  case 'N':
  case 'W':
  case 'K':
  case 'X':
  case '&':
  case '!':
    return true;
  }
  return false;
}

//////// Graph buffers

void sim_graph_init(Sim_graph *g) {
  g->nodes = (Sim_node *)malloc(sizeof(Sim_node) * Sim_max_nodes);
  g->count = 0;
  g->height = g->width = 0;
  g->sig = NULL;
  g->pown = NULL;
  g->pname = NULL;
  g->midi_bang_mask = 0;
}

void sim_graph_deinit(Sim_graph *g) {
  free(g->nodes);
  free(g->sig);
  free(g->pown);
  free(g->pname);
  memset(g, 0, sizeof *g);
}

void sim_graph_ensure_size(Sim_graph *g, Usz height, Usz width) {
  if (g->height == height && g->width == width && g->sig)
    return;
  Usz n = height * width;
  if (n == 0)
    n = 1;
  free(g->sig);
  free(g->pown);
  free(g->pname);
  g->sig = (U16 *)calloc(n, sizeof(U16));
  g->pown = (U32 *)calloc(n, sizeof(U32));
  g->pname = (char const **)calloc(n, sizeof(char const *));
  g->height = height;
  g->width = width;
}

//////// Run context

typedef struct {
  Glyph *gbuf;
  Mark *mbuf;
  Usz height, width;
  Usz tick;
  Usz seed;
  Sim_env const *env;
  Sim_graph *g;
  Glyph vars[Glyphs_index_count];
  U16 vsig[Glyphs_index_count]; // signal stored in a V variable, 0 if none
} Ctx;

// Per-operator state, mirrors Orca-c's BEGIN_OPERATOR parameters.
typedef struct {
  Ctx *c;
  Usz y, x;
  Glyph ch; // this operator's glyph
} Op;

static inline bool in_bounds(Ctx *c, Isz y, Isz x) {
  return y >= 0 && x >= 0 && (Usz)y < c->height && (Usz)x < c->width;
}

// Raw glyph from the buffer, '.' out of bounds.
static Glyph raw(Op *o, Isz dy, Isz dx) {
  Isz y = (Isz)o->y + dy, x = (Isz)o->x + dx;
  if (!in_bounds(o->c, y, x))
    return '.';
  return o->c->gbuf[(Usz)y * o->c->width + (Usz)x];
}

// Signal carried in a cell, 0 if none.
static U16 sigat(Op *o, Isz dy, Isz dx) {
  Isz y = (Isz)o->y + dy, x = (Isz)o->x + dx;
  if (!in_bounds(o->c, y, x))
    return 0;
  return o->c->g->sig[(Usz)y * o->c->width + (Usz)x];
}

// A signal value seen as a glyph by a discrete op ("shift at the read").
static Glyph sig_as_glyph(Ctx *c, U16 sig) {
  Sim_node const *n = &c->g->nodes[sig - 1];
  float v = 0.0f;
  if (c->env && c->env->sig_value)
    v = c->env->sig_value(c->env->ctx, n->key);
  if (!(c->env && c->env->clamp_read) && n->bipolar)
    v += 17.5f;
  int iv = (int)(v + 0.5f);
  if (v < 0.0f)
    iv = 0;
  if (iv < 0)
    iv = 0;
  if (iv > 35)
    iv = 35;
  return glyph_of((Usz)iv);
}

// What an ORCA op sees in a cell: the glyph, or a signal read as a glyph.
static Glyph peek(Op *o, Isz dy, Isz dx) {
  U16 s = sigat(o, dy, dx);
  if (s)
    return sig_as_glyph(o->c, s);
  return raw(o, dy, dx);
}

static void poke(Op *o, Isz dy, Isz dx, Glyph g) {
  Isz y = (Isz)o->y + dy, x = (Isz)o->x + dx;
  if (!in_bounds(o->c, y, x))
    return;
  Usz i = (Usz)y * o->c->width + (Usz)x;
  o->c->gbuf[i] = g;
  o->c->g->sig[i] = 0; // a glyph write replaces any signal (collision rule)
}

static void poke_sig(Op *o, Isz dy, Isz dx, U16 sig) {
  Isz y = (Isz)o->y + dy, x = (Isz)o->x + dx;
  if (!in_bounds(o->c, y, x))
    return;
  Usz i = (Usz)y * o->c->width + (Usz)x;
  o->c->gbuf[i] = '.';
  o->c->g->sig[i] = sig;
}

// Copy-type ops (G P Q T V) move whatever a cell holds: its signal if it
// carries one, otherwise its glyph.
static void copy_cell(Op *o, Isz sy, Isz sx, Isz dy, Isz dx) {
  U16 s = sigat(o, sy, sx);
  if (s)
    poke_sig(o, dy, dx, s);
  else
    poke(o, dy, dx, raw(o, sy, sx));
}

static void mark_or(Op *o, Isz dy, Isz dx, Mark flags) {
  Isz y = (Isz)o->y + dy, x = (Isz)o->x + dx;
  if (!in_bounds(o->c, y, x))
    return;
  o->c->mbuf[(Usz)y * o->c->width + (Usz)x] |= flags;
}

static void stun(Op *o, Isz dy, Isz dx) { mark_or(o, dy, dx, Mark_flag_sleep); }
static void lock(Op *o, Isz dy, Isz dx) { mark_or(o, dy, dx, Mark_flag_lock); }

#define IN Mark_flag_input
#define OUT Mark_flag_output
#define NONLOCKING Mark_flag_lock
#define PARAM Mark_flag_haste_input

static void port(Op *o, Isz dy, Isz dx, Mark flags, char const *name) {
  Isz y = (Isz)o->y + dy, x = (Isz)o->x + dx;
  if (!in_bounds(o->c, y, x))
    return;
  Usz i = (Usz)y * o->c->width + (Usz)x;
  o->c->mbuf[i] |= (Mark)(flags ^ Mark_flag_lock);
  o->c->g->pown[i] = (U32)(o->y * o->c->width + o->x + 1);
  o->c->g->pname[i] = name;
}

static bool has_neighboring_bang(Op *o) {
  return raw(o, 0, 1) == '*' || raw(o, 0, -1) == '*' || raw(o, 1, 0) == '*' ||
         raw(o, -1, 0) == '*';
}

#define LOWERCASE_REQUIRES_BANG                                                \
  if (glyph_is_lowercase(o->ch) && !has_neighboring_bang(o))                   \
  return

//////// Node helpers

static Sim_node *add_node(Op *o, Node_kind kind, U16 *out_index) {
  Sim_graph *g = o->c->g;
  if (g->count >= Sim_max_nodes)
    return NULL;
  Sim_node *n = &g->nodes[g->count];
  memset(n, 0, sizeof *n);
  n->kind = (U8)kind;
  n->y = (U16)o->y;
  n->x = (U16)o->x;
  n->key = (U32)((o->y * o->c->width + o->x) * Nk_count + kind);
  *out_index = (U16)(g->count + 1);
  ++g->count;
  return n;
}

// D and U write a bang or '.' into the cell below them. Read by an audio
// port, that cell is a gate: '*' = z (35) and '.' = 0 (not the default).
static bool bang_out_value(Op *o, Isz dy, Isz dx, Glyph g, float *val) {
  Glyph above = raw(o, dy - 1, dx);
  if (above != 'D' && above != 'U')
    return false;
  if (g != '*' && g != '.')
    return false;
  *val = g == '*' ? 35.0f : 0.0f;
  return true;
}

// Read a module port: mark it, record signal or glyph. `dflt` is the value
// used when the port holds '.'.
static void node_port(Op *o, Sim_node *n, int i, Isz dy, Isz dx,
                      char const *name, float dflt) {
  port(o, dy, dx, IN, name);
  Port_in *p = &n->in[i];
  p->sig = sigat(o, dy, dx);
  p->glyph = p->sig ? '.' : raw(o, dy, dx);
  p->shift = 1; // dial by default; audio/gate inputs clear it (no_shift)
  p->smooth = 1; // selectors, pitch and bang inputs clear it (no_smooth)
  if (p->sig)
    p->val = 0.0f;
  else if (bang_out_value(o, dy, dx, p->glyph, &p->val))
    ;
  else if (p->glyph == '.')
    p->val = dflt;
  else
    p->val = (float)index_of(p->glyph);
  if (i + 1 > n->nin)
    n->nin = (U8)(i + 1);
}

// `!` sits on the lowest level: its ports read like any other, but they
// never lock a cell and never take over a cell another op already claimed
// (so the inspector keeps showing that op's port). Later ops still override.
static void node_port_low(Op *o, Sim_node *n, int i, Isz dy, Isz dx,
                          char const *name, float dflt) {
  Isz y = (Isz)o->y + dy, x = (Isz)o->x + dx;
  if (in_bounds(o->c, y, x)) {
    Usz ci = (Usz)y * o->c->width + (Usz)x;
    if (!o->c->g->pown[ci]) {
      o->c->g->pown[ci] = (U32)(o->y * o->c->width + o->x + 1);
      o->c->g->pname[ci] = name;
    }
    o->c->mbuf[ci] |= (Mark)Mark_flag_input;
  }
  Port_in *p = &n->in[i];
  p->sig = sigat(o, dy, dx);
  p->glyph = p->sig ? '.' : raw(o, dy, dx);
  p->shift = 1;
  p->smooth = 1;
  if (p->sig || !bang_out_value(o, dy, dx, p->glyph, &p->val))
    p->val = p->glyph == '.' ? dflt : (float)index_of(p->glyph);
  if (i + 1 > n->nin)
    n->nin = (U8)(i + 1);
}

// Audio and gate inputs read signals as they are (bipolar stays bipolar).
static void no_shift(Sim_node *n, int i) { n->in[i].shift = 0; }
// Selectors (wave, type, colour, aspect, channel), pitch and bang inputs
// jump straight to a new glyph; everything else glides ~5 ms.
static void no_smooth(Sim_node *n, int i) { n->in[i].smooth = 0; }

static bool any_bipolar(Ctx *c, Sim_node *n) {
  for (int i = 0; i < n->nin; ++i) {
    U16 s = n->in[i].sig;
    if (s && c->g->nodes[s - 1].bipolar)
      return true;
  }
  return false;
}

//////// ORCA operators (kept set)

static void op_comment(Op *o) {
  Ctx *c = o->c;
  Glyph const *gline = c->gbuf + o->y * c->width;
  Mark *mline = c->mbuf + o->y * c->width;
  Usz max_x = o->x + 255;
  if (c->width < max_x)
    max_x = c->width;
  for (Usz x0 = o->x + 1; x0 < max_x; ++x0) {
    Glyph g = gline[x0];
    mline[x0] |= (Mark)Mark_flag_lock;
    if (g == '#')
      break;
  }
}

static void op_bang(Op *o) {
  o->c->gbuf[o->y * o->c->width + o->x] = '.';
}

static void op_movement(Op *o) {
  LOWERCASE_REQUIRES_BANG;
  Isz dy = 0, dx = 0;
  switch (glyph_lowered_unsafe(o->ch)) {
  case 'e':
    dx = 1;
    break;
  }
  Ctx *c = o->c;
  Isz y0 = (Isz)o->y + dy, x0 = (Isz)o->x + dx;
  if (!in_bounds(c, y0, x0)) {
    c->gbuf[o->y * c->width + o->x] = '*';
    return;
  }
  Usz di = (Usz)y0 * c->width + (Usz)x0;
  if (c->gbuf[di] == '.') {
    c->gbuf[di] = o->ch;
    c->g->sig[di] = 0;
    c->gbuf[o->y * c->width + o->x] = '.';
    c->mbuf[di] |= Mark_flag_sleep;
  } else {
    c->gbuf[o->y * c->width + o->x] = '*';
  }
}

static void op_clock(Op *o) {
  LOWERCASE_REQUIRES_BANG;
  port(o, 0, -1, IN | PARAM, "rate");
  port(o, 0, 1, IN, "mod");
  port(o, 1, 0, OUT, "out");
  Glyph b = peek(o, 0, 1);
  Usz rate = index_of(peek(o, 0, -1));
  Usz mod_num = index_of(b);
  if (rate == 0)
    rate = 1;
  if (mod_num == 0)
    mod_num = 8;
  Glyph g = glyph_of(o->c->tick / rate % mod_num);
  poke(o, 1, 0, glyph_with_case(g, b));
}

static void op_delay(Op *o) {
  LOWERCASE_REQUIRES_BANG;
  port(o, 0, -1, IN | PARAM, "rate");
  port(o, 0, 1, IN, "mod");
  port(o, 1, 0, OUT, "out");
  Usz rate = index_of(peek(o, 0, -1));
  Usz mod_num = index_of(peek(o, 0, 1));
  if (rate == 0)
    rate = 1;
  if (mod_num == 0)
    mod_num = 8;
  Glyph g = o->c->tick % (rate * mod_num) == 0 ? '*' : '.';
  poke(o, 1, 0, g);
}

static void op_if(Op *o) {
  LOWERCASE_REQUIRES_BANG;
  port(o, 0, -1, IN | PARAM, "a");
  port(o, 0, 1, IN, "b");
  port(o, 1, 0, OUT, "out");
  Glyph g0 = peek(o, 0, -1);
  Glyph g1 = peek(o, 0, 1);
  poke(o, 1, 0, g0 == g1 ? '*' : '.');
}

static void op_generator(Op *o) {
  LOWERCASE_REQUIRES_BANG;
  Isz out_x = (Isz)index_of(peek(o, 0, -3));
  Isz out_y = (Isz)index_of(peek(o, 0, -2)) + 1;
  Isz len = (Isz)index_of(peek(o, 0, -1));
  port(o, 0, -3, IN | PARAM, "x");
  port(o, 0, -2, IN | PARAM, "y");
  port(o, 0, -1, IN | PARAM, "len");
  for (Isz i = 0; i < len; ++i) {
    port(o, 0, i + 1, IN, "val");
    port(o, out_y, out_x + i, OUT | NONLOCKING, "out");
    copy_cell(o, 0, i + 1, out_y, out_x + i);
    stun(o, out_y, out_x + i);
  }
}

static void op_halt(Op *o) {
  LOWERCASE_REQUIRES_BANG;
  port(o, 1, 0, IN | PARAM, "halted");
}

static void op_increment(Op *o) {
  LOWERCASE_REQUIRES_BANG;
  port(o, 0, -1, IN | PARAM, "step");
  port(o, 0, 1, IN, "mod");
  port(o, 1, 0, IN | OUT, "out");
  Glyph ga = peek(o, 0, -1);
  Glyph gb = peek(o, 0, 1);
  Usz rate = 1;
  if (ga != '.' && ga != '*')
    rate = index_of(ga);
  Usz max = index_of(gb);
  Usz val = index_of(peek(o, 1, 0));
  if (max == 0)
    max = 36;
  val = val + rate;
  val = val % max;
  poke(o, 1, 0, glyph_with_case(glyph_of(val), gb));
}

// J and Y carry glyphs (ORCA) and signals (OSCA).
static void op_jump(Op *o) {
  LOWERCASE_REQUIRES_BANG;
  Glyph g = raw(o, -1, 0);
  U16 s = sigat(o, -1, 0);
  if (g == 'J' && !s)
    return;
  port(o, -1, 0, IN, "in");
  for (Isz i = 1; i <= 256; ++i) {
    if (raw(o, i, 0) != o->ch) {
      port(o, i, 0, OUT, "out");
      if (s)
        poke_sig(o, i, 0, s);
      else
        poke(o, i, 0, g);
      break;
    }
    stun(o, i, 0);
  }
}

static void op_yump(Op *o) {
  LOWERCASE_REQUIRES_BANG;
  Glyph g = raw(o, 0, -1);
  U16 s = sigat(o, 0, -1);
  if (g == 'Y' && !s)
    return;
  port(o, 0, -1, IN, "in");
  for (Isz i = 1; i <= 256; ++i) {
    if (raw(o, 0, i) != o->ch) {
      port(o, 0, i, OUT, "out");
      if (s)
        poke_sig(o, 0, i, s);
      else
        poke(o, 0, i, g);
      break;
    }
    stun(o, 0, i);
  }
}

static void op_push(Op *o) {
  LOWERCASE_REQUIRES_BANG;
  Usz key = index_of(peek(o, 0, -2));
  Usz len = index_of(peek(o, 0, -1));
  port(o, 0, -1, IN | PARAM, "len");
  port(o, 0, -2, IN | PARAM, "key");
  port(o, 0, 1, IN, "val");
  if (len == 0)
    return;
  Isz out_x = (Isz)(key % len);
  for (Usz i = 0; i < len; ++i)
    lock(o, 1, (Isz)i);
  port(o, 1, out_x, OUT, "out");
  copy_cell(o, 0, 1, 1, out_x);
}

static void op_query(Op *o) {
  LOWERCASE_REQUIRES_BANG;
  Isz in_x = (Isz)index_of(peek(o, 0, -3)) + 1;
  Isz in_y = (Isz)index_of(peek(o, 0, -2));
  Isz len = (Isz)index_of(peek(o, 0, -1));
  Isz out_x = 1 - len;
  port(o, 0, -3, IN | PARAM, "x");
  port(o, 0, -2, IN | PARAM, "y");
  port(o, 0, -1, IN | PARAM, "len");
  for (Isz i = 0; i < len; ++i) {
    port(o, in_y, in_x + i, IN, "in");
    port(o, 1, out_x + i, OUT, "out");
    copy_cell(o, in_y, in_x + i, 1, out_x + i);
  }
}

static void op_random(Op *o) {
  LOWERCASE_REQUIRES_BANG;
  port(o, 0, -1, IN | PARAM, "min");
  port(o, 0, 1, IN, "max");
  port(o, 1, 0, OUT, "out");
  Glyph gb = peek(o, 0, 1);
  Usz a = index_of(peek(o, 0, -1));
  Usz b = index_of(gb);
  if (b == 0)
    b = 36;
  Usz min, max;
  if (a == b) {
    poke(o, 1, 0, glyph_of(a));
    return;
  } else if (a < b) {
    min = a;
    max = b;
  } else {
    min = b;
    max = a;
  }
  Ctx *c = o->c;
  Usz key = (c->seed + o->y * c->width + o->x) ^ (c->tick << UINT32_C(16));
  key = (key ^ UINT32_C(61)) ^ (key >> UINT32_C(16));
  key = key + (key << UINT32_C(3));
  key = key ^ (key >> UINT32_C(4));
  key = key * UINT32_C(0x27d4eb2d);
  key = key ^ (key >> UINT32_C(15));
  Usz val = key % (max - min) + min;
  poke(o, 1, 0, glyph_with_case(glyph_of(val), gb));
}

static void op_track(Op *o) {
  LOWERCASE_REQUIRES_BANG;
  Usz key = index_of(peek(o, 0, -2));
  Usz len = index_of(peek(o, 0, -1));
  port(o, 0, -2, IN | PARAM, "key");
  port(o, 0, -1, IN | PARAM, "len");
  if (len == 0)
    return;
  Isz read_val_x = (Isz)(key % len) + 1;
  for (Usz i = 0; i < len; ++i)
    lock(o, 0, (Isz)(i + 1));
  port(o, 0, read_val_x, IN, "val");
  port(o, 1, 0, OUT, "out");
  copy_cell(o, 0, read_val_x, 1, 0);
}

static void op_uclid(Op *o) {
  LOWERCASE_REQUIRES_BANG;
  port(o, 0, -1, IN | PARAM, "step");
  port(o, 0, 1, IN, "max");
  port(o, 1, 0, OUT, "out");
  Glyph left = peek(o, 0, -1);
  Usz steps = 1;
  if (left != '.' && left != '*')
    steps = index_of(left);
  Usz max = index_of(peek(o, 0, 1));
  if (max == 0)
    max = 8;
  Usz bucket = (steps * (o->c->tick + max - 1)) % max + steps;
  Glyph g = (bucket >= max) ? '*' : '.';
  poke(o, 1, 0, g);
}

static void op_variable(Op *o) {
  LOWERCASE_REQUIRES_BANG;
  port(o, 0, -1, IN | PARAM, "write");
  port(o, 0, 1, IN, "read");
  Glyph left = peek(o, 0, -1);
  Glyph right = peek(o, 0, 1);
  if (left != '.') {
    o->c->vars[index_of(left)] = right;
    o->c->vsig[index_of(left)] = sigat(o, 0, 1);
  } else if (right != '.') {
    port(o, 1, 0, OUT, "out");
    U16 s = o->c->vsig[index_of(right)];
    if (s)
      poke_sig(o, 1, 0, s);
    else
      poke(o, 1, 0, o->c->vars[index_of(right)]);
  }
}

//////// Math ops: ORCA on glyphs, signal nodes when an input is a signal

static bool math_as_signal(Op *o, Node_kind kind, char const *na,
                           char const *nb) {
  U16 sa = sigat(o, 0, -1), sb = sigat(o, 0, 1);
  if (!sa && !sb)
    return false;
  U16 idx;
  Sim_node *n = add_node(o, kind, &idx);
  if (!n)
    return true;
  node_port(o, n, 0, 0, -1, na, 0.0f);
  node_port(o, n, 1, 0, 1, nb, 0.0f);
  no_shift(n, 0);
  no_shift(n, 1);
  // node_port marked them IN; ORCA marks the left one as haste too.
  mark_or(o, 0, -1, PARAM);
  n->bipolar = any_bipolar(o->c, n);
  n->wave_hint = Wh_default;
  port(o, 1, 0, OUT, "out");
  poke_sig(o, 1, 0, idx);
  return true;
}

static void op_add(Op *o) {
  LOWERCASE_REQUIRES_BANG;
  port(o, 0, -1, IN | PARAM, "a");
  port(o, 0, 1, IN, "b");
  port(o, 1, 0, OUT, "out");
  if (math_as_signal(o, Nk_add, "a", "b"))
    return;
  Glyph a = raw(o, 0, -1);
  Glyph b = raw(o, 0, 1);
  Glyph g = glyph_table[(index_of(a) + index_of(b)) % Glyphs_index_count];
  poke(o, 1, 0, glyph_with_case(g, b));
}

static void op_subtract(Op *o) {
  LOWERCASE_REQUIRES_BANG;
  port(o, 0, -1, IN | PARAM, "a");
  port(o, 0, 1, IN, "b");
  port(o, 1, 0, OUT, "out");
  if (math_as_signal(o, Nk_sub, "a", "b"))
    return;
  Glyph a = raw(o, 0, -1);
  Glyph b = raw(o, 0, 1);
  Isz val = (Isz)index_of(b) - (Isz)index_of(a);
  if (val < 0)
    val = -val;
  poke(o, 1, 0, glyph_with_case(glyph_of((Usz)val), b));
}

static void op_lesser(Op *o) {
  LOWERCASE_REQUIRES_BANG;
  port(o, 0, -1, IN | PARAM, "a");
  port(o, 0, 1, IN, "b");
  port(o, 1, 0, OUT, "out");
  if (math_as_signal(o, Nk_min, "a", "b"))
    return;
  Glyph ga = raw(o, 0, -1);
  Glyph gb = raw(o, 0, 1);
  if (ga == '.' || gb == '.') {
    poke(o, 1, 0, '.');
  } else {
    Usz ia = index_of(ga);
    Usz ib = index_of(gb);
    Usz out = ia < ib ? ia : ib;
    poke(o, 1, 0, glyph_with_case(glyph_of(out), gb));
  }
}

static void op_multiply(Op *o) {
  LOWERCASE_REQUIRES_BANG;
  port(o, 0, -1, IN | PARAM, "a");
  port(o, 0, 1, IN, "b");
  port(o, 1, 0, OUT, "out");
  if (math_as_signal(o, Nk_mul, "a", "b"))
    return;
  Glyph a = raw(o, 0, -1);
  Glyph b = raw(o, 0, 1);
  Glyph g = glyph_table[(index_of(a) * index_of(b)) % Glyphs_index_count];
  poke(o, 1, 0, glyph_with_case(g, b));
}

static void op_lerp(Op *o) {
  LOWERCASE_REQUIRES_BANG;
  port(o, 0, -1, IN | PARAM, "rate");
  port(o, 0, 1, IN, "target");
  port(o, 1, 0, IN | OUT, "out");
  if (math_as_signal(o, Nk_slew, "rate", "target"))
    return;
  Glyph g = raw(o, 0, -1);
  Glyph b = raw(o, 0, 1);
  Isz rate = g == '.' || g == '*' ? 1 : (Isz)index_of(g);
  Isz goal = (Isz)index_of(b);
  Isz val = (Isz)index_of(peek(o, 1, 0));
  Isz mod = val <= goal - rate ? rate : val >= goal + rate ? -rate : goal - val;
  poke(o, 1, 0, glyph_with_case(glyph_of((Usz)(val + mod)), b));
}

//////// Synth modules

static void mod_osc(Op *o) {
  U16 idx;
  Sim_node *n = add_node(o, Nk_osc, &idx);
  if (!n)
    return;
  // OSCA port convention: inputs left · type first · dials · amounts last.
  // O: wave oct note fm (node slots keep the engine's order).
  node_port(o, n, 2, 0, 1, "wave", 0.0f);
  node_port(o, n, 0, 0, 2, "oct", 5.0f);
  node_port(o, n, 1, 0, 3, "note", 0.0f);
  node_port(o, n, 3, 0, 4, "fm", 0.0f);
  node_port(o, n, 4, 0, 5, "shape", 17.5f);
  no_shift(n, 3); // fm bends both ways
  no_smooth(n, 0);
  no_smooth(n, 1);
  no_smooth(n, 2);
  // A bare O plays middle C (octave 5: ORCA counts octaves from MIDI note 0,
  // so O5C = MIDI 60, the same note Orca-c's `:` sends for octave 5). MIDI pitch already carries its octave, so with
  // an & feeding the note port the octave port is a transpose: `.` = none.
  Port_in *oct = &n->in[0];
  U16 nsig = n->in[1].sig;
  if (!oct->sig && oct->glyph == '.' && nsig &&
      o->c->g->nodes[nsig - 1].kind == Nk_midi)
    oct->val = 0.0f;
  // Note letters: uppercase natural, lowercase sharp, letters above B climb.
  Port_in *note = &n->in[1];
  if (!note->sig && note->glyph != '.') {
    U8 nn = midi_note_number_of(note->glyph);
    note->val = nn == UINT8_MAX ? (float)index_of(note->glyph) : (float)nn;
  }
  n->bipolar = 1;
  int w = n->in[2].sig ? 0 : (int)n->in[2].val;
  // shape `.` = the wave's own shape: a saw is /| (0), the rest are even (h)
  if (!n->in[4].sig && n->in[4].glyph == '.')
    n->in[4].val = w == 2 ? 0.0f : 17.5f;
  n->wave_hint = w == 1 ? Wh_tri : w == 2 ? Wh_saw : w == 3 ? Wh_square
                                                            : Wh_default;
  port(o, 1, 0, OUT, "out");
  poke_sig(o, 1, 0, idx);
}

static void mod_lfo(Op *o) {
  U16 idx;
  Sim_node *n = add_node(o, Nk_lfo, &idx);
  if (!n)
    return;
  node_port(o, n, 1, 0, 1, "wave", 0.0f);
  node_port(o, n, 0, 0, 2, "rate", 1.0f);
  node_port(o, n, 2, 0, 3, "shape", 17.5f);
  no_smooth(n, 1);
  n->bipolar = 1;
  int w = n->in[1].sig ? 0 : (int)n->in[1].val;
  if (!n->in[2].sig && n->in[2].glyph == '.')
    n->in[2].val = w == 2 ? 0.0f : 17.5f;
  n->wave_hint = w == 1   ? Wh_tri
                 : w == 2 ? Wh_saw
                 : w == 3 ? Wh_square
                 : w == 4 ? Wh_sah
                          : Wh_default;
  port(o, 1, 0, OUT, "out");
  poke_sig(o, 1, 0, idx);
}

static void mod_noise(Op *o) {
  U16 idx;
  Sim_node *n = add_node(o, Nk_noise, &idx);
  if (!n)
    return;
  node_port(o, n, 0, 0, 1, "color", 0.0f);
  no_smooth(n, 0);
  n->bipolar = 1;
  n->wave_hint = Wh_noise;
  port(o, 1, 0, OUT, "out");
  poke_sig(o, 1, 0, idx);
}

static void mod_env(Op *o) {
  U16 idx;
  Sim_node *n = add_node(o, Nk_env, &idx);
  if (!n)
    return;
  // W has no gate port: like an ORCA op it fires on a bang to its left or
  // top. A signal there (e.g. & gate) holds it while above 0.5. Plain
  // glyphs do nothing. The top port sits on the lowest level, like `!`'s.
  // Defaults make a bare W a kick-drum style hit: instant attack, ~1/3 s
  // exponential decay to silence.
  node_port(o, n, 0, 0, -1, "bang", 0.0f);
  node_port(o, n, 1, 0, 1, "atk", 0.0f);
  node_port(o, n, 2, 0, 2, "dec", 10.0f);
  node_port(o, n, 3, 0, 3, "sus", 0.0f);
  node_port(o, n, 4, 0, 4, "rel", 10.0f);
  node_port_low(o, n, 5, -1, 0, "bang", 0.0f);
  no_shift(n, 0);
  no_shift(n, 5);
  no_smooth(n, 0);
  no_smooth(n, 5);
  n->bang = n->in[0].glyph == '*' || n->in[5].glyph == '*';
  if (!n->in[0].sig)
    n->in[0].val = 0.0f;
  if (!n->in[5].sig)
    n->in[5].val = 0.0f;
  n->bipolar = 0;
  n->wave_hint = Wh_default;
  port(o, 1, 0, OUT, "out");
  poke_sig(o, 1, 0, idx);
}

// K and X also take audio from above, summed with the left input like `!`.
// Only a signal counts there (a glyph above is ignored), and the port sits
// on the lowest level so it never takes over another op's cell.
static void top_audio_in(Op *o, Sim_node *n, int i) {
  node_port_low(o, n, i, -1, 0, "in", 0.0f);
  no_shift(n, i);
  no_smooth(n, i);
  if (!n->in[i].sig)
    n->in[i].val = 0.0f;
}

static void mod_filter(Op *o) {
  U16 idx;
  Sim_node *n = add_node(o, Nk_filter, &idx);
  if (!n)
    return;
  node_port(o, n, 0, 0, -1, "in", 0.0f);
  no_shift(n, 0);
  node_port(o, n, 3, 0, 1, "type", 0.0f);
  node_port(o, n, 1, 0, 2, "cut", 35.0f);
  node_port(o, n, 2, 0, 3, "res", 0.0f);
  no_smooth(n, 3);
  top_audio_in(o, n, 4);
  n->bipolar = 1;
  n->wave_hint = Wh_default;
  port(o, 1, 0, OUT, "out");
  poke_sig(o, 1, 0, idx);
}

static void mod_fx(Op *o) {
  U16 idx;
  Sim_node *n = add_node(o, Nk_fx, &idx);
  if (!n)
    return;
  node_port(o, n, 0, 0, -1, "in", 0.0f);
  no_shift(n, 0);
  node_port(o, n, 1, 0, 1, "type", 0.0f);
  node_port(o, n, 2, 0, 2, "time", 0.0f);
  node_port(o, n, 3, 0, 3, "size", 0.0f);
  node_port(o, n, 4, 0, 4, "fb", 0.0f);
  node_port(o, n, 5, 0, 5, "mix", 17.5f); // `.` = half dry, half wet
  node_port(o, n, 6, 0, 6, "cut", 35.0f); // lowpass on X's output, `.` = open
  no_smooth(n, 1);
  top_audio_in(o, n, 7);
  // Reverb defaults: size `.` = k (~4 s tail), fb `.` = h (tank wobble).
  if (!n->in[1].sig && (int)(n->in[1].val + 0.5f) == 0) {
    if (!n->in[3].sig && n->in[3].glyph == '.')
      n->in[3].val = 20.0f;
    if (!n->in[4].sig && n->in[4].glyph == '.')
      n->in[4].val = 17.0f;
  }
  n->bipolar = 1;
  n->wave_hint = Wh_default;
  port(o, 1, 0, OUT, "out");
  poke_sig(o, 1, 0, idx);
}

static void mod_midi(Op *o) {
  U16 idx;
  Sim_node *n = add_node(o, Nk_midi, &idx);
  if (!n)
    return;
  node_port(o, n, 1, 0, 1, "aspect", 0.0f);
  node_port(o, n, 0, 0, 2, "chan", 0.0f);
  no_smooth(n, 0);
  no_smooth(n, 1);
  n->bipolar = 0;
  n->wave_hint = Wh_default;
  Usz chan = n->in[0].sig ? 0 : (Usz)n->in[0].val;
  if (chan > 15)
    chan = 15;
  if (o->c->env && (o->c->env->midi_noteon_mask >> chan) & 1)
    o->c->g->midi_bang_mask |= (U16)(1u << chan);
  port(o, 1, 0, OUT, "out");
  poke_sig(o, 1, 0, idx);
}

static void mod_speaker(Op *o) {
  U16 idx;
  Sim_node *n = add_node(o, Nk_speaker, &idx);
  if (!n)
    return;
  node_port_low(o, n, 0, 0, -1, "in", 0.0f);
  node_port_low(o, n, 1, -1, 0, "in", 0.0f);
  no_shift(n, 0);
  no_shift(n, 1);
  node_port_low(o, n, 2, 0, 1, "pan", 17.5f);
  node_port_low(o, n, 3, 0, 2, "level", 35.0f);
  n->bipolar = 1;
}

//////// Names

char const *sim_kind_name(Node_kind k) {
  switch (k) {
  case Nk_osc:
    return "osc";
  case Nk_lfo:
    return "lfo";
  case Nk_noise:
    return "noise";
  case Nk_env:
    return "env";
  case Nk_filter:
    return "filter";
  case Nk_fx:
    return "fx";
  case Nk_midi:
    return "midi";
  case Nk_speaker:
    return "speaker";
  case Nk_add:
    return "add";
  case Nk_sub:
    return "sub";
  case Nk_mul:
    return "mul";
  case Nk_min:
    return "lesser";
  case Nk_slew:
    return "lerp";
  case Nk_count:
    break;
  }
  return "?";
}

char const *sim_op_name(Glyph g) {
  switch (g) {
  case 'A':
  case 'a':
    return "add";
  case 'B':
  case 'b':
    return "subtract";
  case 'C':
  case 'c':
    return "clock";
  case 'D':
  case 'd':
    return "delay";
  case 'F':
  case 'f':
    return "if";
  case 'G':
  case 'g':
    return "generator";
  case 'H':
  case 'h':
    return "halt";
  case 'I':
  case 'i':
    return "increment";
  case 'J':
  case 'j':
    return "jumper";
  case 'L':
  case 'l':
    return "lesser";
  case 'M':
  case 'm':
    return "multiply";
  case 'P':
  case 'p':
    return "push";
  case 'Q':
  case 'q':
    return "query";
  case 'R':
  case 'r':
    return "random";
  case 'T':
  case 't':
    return "track";
  case 'U':
  case 'u':
    return "uclid";
  case 'V':
  case 'v':
    return "variable";
  case 'E':
  case 'e':
    return "east";
  case 'Y':
  case 'y':
    return "yumper";
  case 'Z':
  case 'z':
    return "lerp";
  case 'O':
    return "osc";
  case 'S':
    return "lfo";
  case 'N':
    return "noise";
  case 'W':
    return "env";
  case 'K':
    return "filter";
  case 'X':
    return "fx";
  case '&':
    return "midi";
  case '!':
    return "speaker";
  case '*':
    return "bang";
  case '#':
    return "comment";
  }
  return NULL;
}

//////// Run

void osca_run(Glyph *restrict gbuf, Mark *restrict mbuf, Usz height,
              Usz width, Usz tick_number, Usz random_seed, Sim_env const *env,
              Sim_graph *out) {
  sim_graph_ensure_size(out, height, width);
  out->count = 0;
  out->midi_bang_mask = 0;
  Usz n = height * width;
  memset(out->sig, 0, n * sizeof(U16));
  memset(out->pown, 0, n * sizeof(U32));
  memset(out->pname, 0, n * sizeof(char const *));

  Ctx c;
  c.gbuf = gbuf;
  c.mbuf = mbuf;
  c.height = height;
  c.width = width;
  c.tick = tick_number;
  c.seed = random_seed;
  c.env = env;
  c.g = out;
  memset(c.vars, '.', sizeof c.vars);
  memset(c.vsig, 0, sizeof c.vsig);

  for (Usz iy = 0; iy < height; ++iy) {
    for (Usz ix = 0; ix < width; ++ix) {
      Usz i = iy * width + ix;
      Glyph ch = gbuf[i];
      if (ORCA_LIKELY(ch == '.'))
        continue;
      if (mbuf[i] & (Mark_flag_lock | Mark_flag_sleep))
        continue;
      Op o = {&c, iy, ix, ch};
      switch (ch) {
      case '#':
        op_comment(&o);
        break;
      case '*':
        op_bang(&o);
        break;
      case 'A':
      case 'a':
        op_add(&o);
        break;
      case 'B':
      case 'b':
        op_subtract(&o);
        break;
      case 'C':
      case 'c':
        op_clock(&o);
        break;
      case 'D':
      case 'd':
        op_delay(&o);
        break;
      case 'F':
      case 'f':
        op_if(&o);
        break;
      case 'G':
      case 'g':
        op_generator(&o);
        break;
      case 'H':
      case 'h':
        op_halt(&o);
        break;
      case 'I':
      case 'i':
        op_increment(&o);
        break;
      case 'J':
      case 'j':
        op_jump(&o);
        break;
      case 'L':
      case 'l':
        op_lesser(&o);
        break;
      case 'M':
      case 'm':
        op_multiply(&o);
        break;
      case 'P':
      case 'p':
        op_push(&o);
        break;
      case 'Q':
      case 'q':
        op_query(&o);
        break;
      case 'R':
      case 'r':
        op_random(&o);
        break;
      case 'T':
      case 't':
        op_track(&o);
        break;
      case 'U':
      case 'u':
        op_uclid(&o);
        break;
      case 'V':
      case 'v':
        op_variable(&o);
        break;
      case 'E':
      case 'e':
        op_movement(&o);
        break;
      case 'Y':
      case 'y':
        op_yump(&o);
        break;
      case 'Z':
      case 'z':
        op_lerp(&o);
        break;
      // Synth modules (uppercase / symbols only; case has no meaning yet, so
      // lowercase module letters are plain glyphs).
      case 'O':
        mod_osc(&o);
        break;
      case 'S':
        mod_lfo(&o);
        break;
      case 'N':
        mod_noise(&o);
        break;
      case 'W':
        mod_env(&o);
        break;
      case 'K':
        mod_filter(&o);
        break;
      case 'X':
        mod_fx(&o);
        break;
      case '&':
        mod_midi(&o);
        break;
      case '!':
        mod_speaker(&o);
        break;
      }
    }
  }
}
