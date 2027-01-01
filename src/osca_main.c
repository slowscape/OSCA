// OSCA terminal UI.
//
// This is a fork of Orca-c's tui_main.c (MIT licence, see
// thirdparty/ORCA-C-LICENSE.md): same grid editor, cursor, selection, undo,
// menus and keys. OSCA removes Orca-c's MIDI/OSC/UDP output and adds the
// audio engine, MIDI input, signal animation, the cursor inspector bar,
// recording, settings and Ecosystem themes.
#include "audio.h"
#include "base.h"
#include "engine.h"
#include "field.h"
#include "gbuffer.h"
#include "midi_in.h"
#include "oso.h"
#include "sim.h"
#include "sysmisc.h"
#include "term_util.h"
#include "theme.h"
#include <getopt.h>
#include <locale.h>
#include <math.h>
#include <stdio.h>
#include <time.h>

#define SOKOL_IMPL
#include "sokol_time.h"
#undef SOKOL_IMPL

#if !defined(PDCURSES) && defined(NCURSES_VERSION_PATCH) &&                    \
    NCURSES_VERSION_PATCH < 20081122
int _nc_has_mouse(void);
#define has_mouse _nc_has_mouse
#endif

#define staticni ORCA_NOINLINE static

#define OSCA_VERSION "0.1.0"

staticni void usage(void) { // clang-format off
fprintf(stderr,
"OSCA " OSCA_VERSION " - an ORCA-style modular synthesizer\n"
"Usage: osca [options] [file]\n\n"
"General options:\n"
"    --undo-limit <number>  Set the maximum number of undo steps.\n"
"                           Default: 100\n"
"    --initial-size <nxn>   When creating a new grid file, use these starting\n"
"                           dimensions.\n"
"    --bpm <number>         Set the tempo (beats per minute).\n"
"                           Default: 120\n"
"    --seed <number>        Set the seed for the random function.\n"
"                           Default: 1\n"
"    --hard-margins <nxn>   Set the hard margins (outside of the grid).\n"
"    --strict-timing        Reduce timing jitter, at the cost of more CPU use.\n"
"    --no-audio             Don't open an audio device.\n"
"    --midi-list            List MIDI input devices and exit.\n"
"    --audio-test           Open the audio device silently for 1s and exit.\n"
"    -h or --help           Print this message and exit.\n"
"\n"
"Headless options (no terminal UI):\n"
"    --render <out.wav>     Play <file> offline and write the audio to a WAV.\n"
"    --frames <number>      Frames to run for --render or --print.\n"
"                           Default: 64\n"
"    --print                Run <file> for --frames frames and print the grid.\n"
);} // clang-format on

//////// Glyph classes and colours (Orca-c, plus OSCA's modules)

typedef enum {
  Glyph_class_unknown,
  Glyph_class_grid,
  Glyph_class_comment,
  Glyph_class_uppercase,
  Glyph_class_module, // OSCA synth modules: O S N E K X & !
  Glyph_class_lowercase,
  Glyph_class_movement,
  Glyph_class_numeric,
  Glyph_class_bang,
} Glyph_class;

static Glyph_class glyph_class_of(Glyph glyph) {
  if (glyph == '.')
    return Glyph_class_grid;
  if (glyph >= '0' && glyph <= '9')
    return Glyph_class_numeric;
  switch (glyph) {
  case 'E':
  case 'e':
    return Glyph_class_movement;
  case '!':
  case '&':
  case 'O':
  case 'S':
  case 'N':
  case 'W':
  case 'K':
  case 'X':
    return Glyph_class_module;
  case '*':
    return Glyph_class_bang;
  case '#':
    return Glyph_class_comment;
  }
  if (glyph >= 'A' && glyph <= 'Z')
    return Glyph_class_uppercase;
  if (glyph >= 'a' && glyph <= 'z')
    return Glyph_class_lowercase;
  return Glyph_class_unknown;
}

static attr_t term_attrs_of_cell(Glyph g, Mark m) {
  Glyph_class gclass = glyph_class_of(g);
  attr_t attr = A_normal;
  switch (gclass) {
  case Glyph_class_unknown:
    attr = A_bold | fg_bg(C_red, C_natural);
    break;
  case Glyph_class_grid:
    attr = A_bold | fg_bg(C_black, C_natural);
    break;
  case Glyph_class_comment:
    attr = A_dim | Cdef_normal;
    break;
  case Glyph_class_uppercase:
    attr = A_normal | fg_bg(C_black, C_cyan); // ORCA ops: Orca-c's blue
    break;
  case Glyph_class_module:
    attr = A_normal | fg_bg(C_black, C_yellow); // synth modules: yellow
    break;
  case Glyph_class_lowercase:
  case Glyph_class_movement:
  case Glyph_class_numeric:
    attr = A_bold | Cdef_normal;
    break;
  case Glyph_class_bang:
    attr = A_bold | Cdef_normal;
    break;
  }
  if (gclass != Glyph_class_comment) {
    if ((m & (Mark_flag_lock | Mark_flag_input)) ==
        (Mark_flag_lock | Mark_flag_input)) {
      attr = A_normal | Cdef_normal;
    } else if ((m & Mark_flag_input) == Mark_flag_input) {
      attr = A_normal | Cdef_normal;
    } else if (m & Mark_flag_lock) {
      attr = A_dim | Cdef_normal;
    }
  }
  if (m & Mark_flag_output) {
    attr = A_reverse;
  }
  if (m & Mark_flag_haste_input) {
    attr = A_bold | fg_bg(C_cyan, C_natural);
  }
  return attr;
}

//////// Cursor (Orca-c)

typedef enum {
  Ged_input_mode_normal = 0,
  Ged_input_mode_append,
  Ged_input_mode_selresize,
  Ged_input_mode_slide,
} Ged_input_mode;

typedef struct {
  Usz y, x, h, w;
} Ged_cursor;

static void ged_cursor_init(Ged_cursor *tc) {
  tc->x = tc->y = 0;
  tc->w = tc->h = 1;
}

static void ged_cursor_move_relative(Ged_cursor *tc, Usz field_h, Usz field_w,
                                     Isz delta_y, Isz delta_x) {
  Isz y0 = (Isz)tc->y + delta_y;
  Isz x0 = (Isz)tc->x + delta_x;
  if (y0 >= (Isz)field_h)
    y0 = (Isz)field_h - 1;
  if (y0 < 0)
    y0 = 0;
  if (x0 >= (Isz)field_w)
    x0 = (Isz)field_w - 1;
  if (x0 < 0)
    x0 = 0;
  tc->y = (Usz)y0;
  tc->x = (Usz)x0;
}

staticni void draw_grid_cursor(WINDOW *win, int draw_y, int draw_x, int draw_h,
                               int draw_w, Glyph const *gbuffer, Usz field_h,
                               Usz field_w, int scroll_y, int scroll_x,
                               Usz cursor_y, Usz cursor_x, Usz cursor_h,
                               Usz cursor_w, bool is_playing) {
  if (cursor_y >= field_h || cursor_x >= field_w)
    return;
  if (scroll_y < 0) {
    draw_y += -scroll_y;
    scroll_y = 0;
  }
  if (scroll_x < 0) {
    draw_x += -scroll_x;
    scroll_x = 0;
  }
  Usz offset_y = (Usz)scroll_y;
  Usz offset_x = (Usz)scroll_x;
  if (offset_y >= field_h || offset_x >= field_w)
    return;
  if (draw_y >= draw_h || draw_x >= draw_w)
    return;
  attr_t const curs_attr = A_reverse | A_bold | fg_bg(C_yellow, C_natural);
  if (offset_y <= cursor_y && offset_x <= cursor_x) {
    Usz cdraw_y = cursor_y - offset_y + (Usz)draw_y;
    Usz cdraw_x = cursor_x - offset_x + (Usz)draw_x;
    if (cdraw_y < (Usz)draw_h && cdraw_x < (Usz)draw_w) {
      Glyph beneath = gbuffer[cursor_y * field_w + cursor_x];
      char displayed;
      if (beneath == '.') {
        displayed = is_playing ? '@' : '~';
      } else {
        displayed = beneath;
      }
      chtype ch = (chtype)(unsigned char)displayed | curs_attr;
      wmove(win, (int)cdraw_y, (int)cdraw_x);
      waddchnstr(win, &ch, 1);
    }
  }
  if (cursor_h <= 1 && cursor_w <= 1)
    return;
  Usz sel_rows = field_h - cursor_y;
  if (cursor_h < sel_rows)
    sel_rows = cursor_h;
  Usz sel_cols = field_w - cursor_x;
  if (cursor_w < sel_cols)
    sel_cols = cursor_w;
  Usz vis_sel_y;
  Usz vis_sel_x;
  if (offset_y > cursor_y) {
    vis_sel_y = 0;
    Usz sub_y = offset_y - cursor_y;
    if (sub_y > sel_rows)
      sel_rows = 0;
    else
      sel_rows -= sub_y;
  } else {
    vis_sel_y = cursor_y - offset_y;
  }
  if (offset_x > cursor_x) {
    vis_sel_x = 0;
    Usz sub_x = offset_x - cursor_x;
    if (sub_x > sel_cols)
      sel_cols = 0;
    else
      sel_cols -= sub_x;
  } else {
    vis_sel_x = cursor_x - offset_x;
  }
  vis_sel_y += (Usz)draw_y;
  vis_sel_x += (Usz)draw_x;
  if (vis_sel_y >= (Usz)draw_h || vis_sel_x >= (Usz)draw_w)
    return;
  Usz vis_sel_h = (Usz)draw_h - vis_sel_y;
  Usz vis_sel_w = (Usz)draw_w - vis_sel_x;
  if (sel_rows < vis_sel_h)
    vis_sel_h = sel_rows;
  if (sel_cols < vis_sel_w)
    vis_sel_w = sel_cols;
  if (vis_sel_w == 0 || vis_sel_h == 0)
    return;
  enum { Bufcount = 4096 };
  chtype chbuffer[Bufcount];
  if (Bufcount < vis_sel_w)
    vis_sel_w = Bufcount;
  for (Usz iy = 0; iy < vis_sel_h; ++iy) {
    int at_y = (int)(vis_sel_y + iy);
    // OSCA: PDCurses' winchnstr returns OK (0), not the count like ncurses,
    // which left the selection box undrawn on Windows.
    if (mvwinchnstr(win, at_y, (int)vis_sel_x, chbuffer, (int)vis_sel_w) == ERR)
      continue;
    int num = (int)vis_sel_w;
    wmove(win, at_y, (int)vis_sel_x);
    for (int ix = 0; ix < num; ++ix) {
      chbuffer[ix] = (chtype)((chbuffer[ix] & (A_CHARTEXT | A_ALTCHARSET)) |
                              (chtype)curs_attr);
    }
    waddchnstr(win, chbuffer, (int)num);
  }
}

//////// Undo (Orca-c)

typedef struct Undo_node {
  Field field;
  Usz tick_num;
  struct Undo_node *prev, *next;
} Undo_node;

typedef struct {
  Undo_node *first, *last;
  Usz count, limit;
} Undo_history;

static void undo_history_init(Undo_history *hist, Usz limit) {
  *hist = (Undo_history){0};
  hist->limit = limit;
}
static void undo_history_deinit(Undo_history *hist) {
  Undo_node *a = hist->first;
  while (a) {
    Undo_node *b = a->next;
    field_deinit(&a->field);
    free(a);
    a = b;
  }
}

staticni bool undo_history_push(Undo_history *hist, Field *field,
                                Usz tick_num) {
  if (hist->limit == 0)
    return false;
  Undo_node *new_node;
  if (hist->count == hist->limit) {
    new_node = hist->first;
    if (new_node == hist->last) {
      hist->first = NULL;
      hist->last = NULL;
    } else {
      hist->first = new_node->next;
      hist->first->prev = NULL;
    }
  } else {
    new_node = malloc(sizeof(Undo_node));
    if (!new_node)
      return false;
    ++hist->count;
    field_init(&new_node->field);
  }
  field_copy(field, &new_node->field);
  new_node->tick_num = tick_num;
  if (hist->last) {
    hist->last->next = new_node;
    new_node->prev = hist->last;
  } else {
    hist->first = new_node;
    hist->last = new_node;
    new_node->prev = NULL;
  }
  new_node->next = NULL;
  hist->last = new_node;
  return true;
}

staticni void undo_history_pop(Undo_history *hist, Field *out_field,
                               Usz *out_tick_num) {
  Undo_node *last = hist->last;
  if (!last)
    return;
  field_copy(&last->field, out_field);
  *out_tick_num = last->tick_num;
  if (hist->first == last) {
    hist->first = NULL;
    hist->last = NULL;
  } else {
    Undo_node *new_last = last->prev;
    new_last->next = NULL;
    hist->last = new_last;
  }
  field_deinit(&last->field);
  free(last);
  --hist->count;
}

staticni void undo_history_apply(Undo_history *hist, Field *out_field,
                                 Usz *out_tick_num) {
  Undo_node *last = hist->last;
  if (!last)
    return;
  field_copy(&last->field, out_field);
  *out_tick_num = last->tick_num;
}

static Usz undo_history_count(Undo_history *hist) { return hist->count; }

//////// HUD helpers (Orca-c)

staticni void print_activity_indicator(WINDOW *win, Usz activity_counter) {
  enum { Segments = 7, Colors = 4 };
  Usz states = 1;
  for (Usz i = 0; i < Segments; ++i)
    states *= Colors;
  Usz val = activity_counter % states;
  chtype lamps[Colors];
  lamps[0] = ACS_HLINE | fg_bg(C_black, C_natural) | A_bold;
  lamps[1] = ACS_HLINE | fg_bg(C_white, C_natural) | A_normal;
  lamps[2] = ACS_HLINE | A_bold;
  lamps[3] = lamps[1];
  chtype buffer[Segments];
  for (Usz i = 0; i < Segments; ++i) {
    Usz j = i % 2 ? (6 - i / 2) : (i / 2);
    buffer[j] = lamps[val % Colors];
    val = val / Colors;
  }
  waddchnstr(win, buffer, Segments);
}

staticni void advance_faketab(WINDOW *win, int offset_x, int tabstop) {
  if (tabstop < 1)
    return;
  int y, x, h, w;
  getyx(win, y, x);
  getmaxyx(win, h, w);
  (void)h;
  x = ((x + tabstop - 1) / tabstop) * tabstop + offset_x % tabstop;
  if (w < 1)
    w = 1;
  if (x >= w)
    x = w - 1;
  wmove(win, y, x);
}

//////// Editor state

typedef struct {
  Field field;
  Field scratch_field;
  Field clipboard_field;
  Mbuf_reusable mbuf_r;
  Undo_history undo_hist;
  Sim_graph graph;
  Ged_cursor ged_cursor;
  Usz tick_num;
  Usz ruler_spacing_y, ruler_spacing_x;
  Ged_input_mode input_mode;
  Usz bpm;
  U64 clock;
  double accum_secs;
  Usz activity_counter;
  Usz random_seed;
  Usz drag_start_y, drag_start_x;
  int win_h, win_w;
  int softmargin_y, softmargin_x;
  int grid_h;
  int grid_scroll_y, grid_scroll_x;
  // OSCA
  Engine *engine;
  Midi_state midi_state;
  Midi_in midi;
  Engine_params params;
  bool clamp_read;
  bool ext_clock;
  U32 last_midi_activity;
  U64 last_anim;
  float anim_prev[Sim_max_nodes];
  char anim_char[Sim_max_nodes];
  double anim_phase[Sim_max_nodes];
  double anim_time;
  Recorder *rec;
  oso *rec_path;
  // Frame scheduling against the audio clock (when an audio device runs).
  bool audio_clock;
  bool sched_init;
  double next_at;  // audio sample where the next frame starts
  U64 submit_at;   // start sample for the graph run_vm submits (0 = now)
  bool needs_remarking : 1;
  bool is_draw_dirty : 1;
  bool is_playing : 1;
  bool is_mouse_down : 1;
  bool is_mouse_dragging : 1;
  bool is_hud_visible : 1;
} Ged;

static void ged_init(Ged *a, Usz undo_limit, Usz init_bpm, Usz init_seed) {
  field_init(&a->field);
  field_init(&a->scratch_field);
  field_init(&a->clipboard_field);
  mbuf_reusable_init(&a->mbuf_r);
  undo_history_init(&a->undo_hist, undo_limit);
  sim_graph_init(&a->graph);
  ged_cursor_init(&a->ged_cursor);
  a->tick_num = 0;
  a->ruler_spacing_y = a->ruler_spacing_x = 8;
  a->input_mode = Ged_input_mode_normal;
  a->bpm = init_bpm;
  a->clock = 0;
  a->accum_secs = 0.0;
  a->activity_counter = 0;
  a->random_seed = init_seed;
  a->drag_start_y = a->drag_start_x = 0;
  a->win_h = a->win_w = 0;
  a->softmargin_y = a->softmargin_x = 0;
  a->grid_h = 0;
  a->grid_scroll_y = a->grid_scroll_x = 0;
  a->engine = NULL;
  memset(&a->midi_state, 0, sizeof a->midi_state);
  memset(&a->midi, 0, sizeof a->midi);
  a->params.bpm = (float)init_bpm;
  a->params.dc_block = false;
  a->params.limiter = false;
  a->params.wrap_math = false;
  a->params.env_frames = false;
  a->params.master = 0.8f;
  a->params.swing = 50;
  a->params.paused = true; // until playback starts
  a->clamp_read = false;
  a->ext_clock = false;
  a->audio_clock = false;
  a->sched_init = false;
  a->next_at = 0.0;
  a->submit_at = 0;
  a->last_midi_activity = 0;
  a->last_anim = 0;
  memset(a->anim_prev, 0, sizeof a->anim_prev);
  memset(a->anim_char, '.', sizeof a->anim_char);
  memset(a->anim_phase, 0, sizeof a->anim_phase);
  a->anim_time = 0.0;
  a->rec = NULL;
  a->rec_path = NULL;
  a->needs_remarking = true;
  a->is_draw_dirty = false;
  a->is_playing = false;
  a->is_mouse_down = false;
  a->is_mouse_dragging = false;
  a->is_hud_visible = false;
}

static void ged_deinit(Ged *a) {
  field_deinit(&a->field);
  field_deinit(&a->scratch_field);
  field_deinit(&a->clipboard_field);
  mbuf_reusable_deinit(&a->mbuf_r);
  undo_history_deinit(&a->undo_hist);
  sim_graph_deinit(&a->graph);
  osofree(a->rec_path);
}

static bool ged_is_draw_dirty(Ged *a) {
  return a->is_draw_dirty || a->needs_remarking;
}

static void ged_push_params(Ged *a) {
  a->params.clamp_read = a->clamp_read;
  if (!a->ext_clock)
    a->params.bpm = (float)a->bpm;
  if (a->engine)
    engine_set_params(a->engine, &a->params);
}

static float sig_value_cb(void *ctx, U32 key) {
  return engine_value_by_key((Engine *)ctx, key);
}

// Runs one VM frame on `gbuf` and hands the resulting graph to the engine.
staticni void run_vm(Ged *a, Glyph *gbuf, Usz tick) {
  Usz h = a->field.height, w = a->field.width;
  mbuffer_clear(a->mbuf_r.buffer, h, w);
  Sim_env env;
  env.sig_value = a->engine ? sig_value_cb : NULL;
  env.ctx = a->engine;
  env.clamp_read = a->clamp_read;
  env.midi_noteon_mask = 0;
  osca_run(gbuf, a->mbuf_r.buffer, h, w, tick, a->random_seed, &env,
           &a->graph);
  if (a->engine)
    engine_submit_at(a->engine, &a->graph, a->submit_at);
  a->submit_at = 0;
}

staticni void ged_resize_grid(Field *field, Mbuf_reusable *mbr, Usz new_height,
                              Usz new_width, Usz tick_num, Field *scratch_field,
                              Undo_history *undo_hist, Ged_cursor *ged_cursor);

static void ged_cursor_confine(Ged_cursor *tc, Usz height, Usz width) {
  if (height == 0 || width == 0)
    return;
  if (tc->y >= height)
    tc->y = height - 1;
  if (tc->x >= width)
    tc->x = width - 1;
}

staticni void ged_resize_grid(Field *field, Mbuf_reusable *mbr, Usz new_height,
                              Usz new_width, Usz tick_num, Field *scratch_field,
                              Undo_history *undo_hist, Ged_cursor *ged_cursor) {
  assert(new_height > 0 && new_width > 0);
  if (undo_hist) // NULL: auto-fit on window resize, kept out of undo
    undo_history_push(undo_hist, field, tick_num);
  field_copy(field, scratch_field);
  field_resize_raw(field, new_height, new_width);
  memset(field->buffer, '.', new_height * new_width * sizeof(Glyph));
  gbuffer_copy_subrect(scratch_field->buffer, field->buffer,
                       scratch_field->height, scratch_field->width,
                       field->height, field->width, 0, 0, 0, 0,
                       scratch_field->height, scratch_field->width);
  ged_cursor_confine(ged_cursor, new_height, new_width);
  mbuf_reusable_ensure_size(mbr, new_height, new_width);
}

staticni Usz adjust_rulers_humanized(Usz ruler, Usz in, Isz delta_rulers) {
  assert(ruler > 0);
  if (in == 0)
    return delta_rulers > 0 ? ruler * (Usz)delta_rulers : 1;
  if (delta_rulers < 0)
    in += ruler - 1;
  Isz n = ((Isz)in - 1) / (Isz)ruler + delta_rulers;
  if (n < 0)
    n = 0;
  return ruler * (Usz)n + 1;
}

staticni bool ged_resize_grid_snap_ruler(Field *field, Mbuf_reusable *mbr,
                                         Usz ruler_y, Usz ruler_x, Isz delta_h,
                                         Isz delta_w, Usz tick_num,
                                         Field *scratch_field,
                                         Undo_history *undo_hist,
                                         Ged_cursor *ged_cursor) {
  Usz field_h = field->height;
  Usz field_w = field->width;
  if (ruler_y == 0 || ruler_x == 0 || field_h == 0 || field_w == 0)
    return false;
  Usz new_field_h = field_h;
  Usz new_field_w = field_w;
  if (delta_h != 0)
    new_field_h = adjust_rulers_humanized(ruler_y, field_h, delta_h);
  if (delta_w != 0)
    new_field_w = adjust_rulers_humanized(ruler_x, field_w, delta_w);
  if (new_field_h > ORCA_Y_MAX)
    new_field_h = ORCA_Y_MAX;
  if (new_field_w > ORCA_X_MAX)
    new_field_w = ORCA_X_MAX;
  if (new_field_h == field_h && new_field_w == field_w)
    return false;
  ged_resize_grid(field, mbr, new_field_h, new_field_w, tick_num, scratch_field,
                  undo_hist, ged_cursor);
  return true;
}

//////// Timing

static ORCA_FORCEINLINE double ms_to_sec(double ms) { return ms / 1000.0; }

// MPC-style swing: each odd 16th (odd frame) lands at swing% of its 8th
// note instead of halfway, so 50% is straight, ~58% a light shuffle, 66% a
// triplet feel and 75% the hardest swing. Returns that frame's delay, in
// frames.
static double swing_delay_frames(Ged const *a, Usz tick) {
  if (!(tick & 1) || a->params.swing <= 50)
    return 0.0;
  return (double)a->params.swing / 50.0 - 1.0;
}

// Time from frame `tick - 1` to frame `tick`, in frames (1 when straight).
static double swing_span_frames(Ged const *a, Usz tick) {
  return 1.0 + swing_delay_frames(a, tick) - swing_delay_frames(a, tick - 1);
}

// Frames run this far ahead of the audio clock, and each graph starts on its
// exact sample. The main loop wakes with ~15 ms jitter on Windows and audio
// arrives in buffers, so starting frames "when we get to it" made them
// stutter audibly (worst on fast bangs like D2).
#define Sched_lookahead_secs 0.04

static double ged_secs_to_deadline(Ged const *a) {
  if (!a->is_playing || a->ext_clock)
    return 1.0;
  if (a->audio_clock && a->engine) {
    if (!a->sched_init)
      return 0.0;
    double sr = (double)Audio_sample_rate;
    double spf = 60.0 / (double)a->bpm / 4.0 * sr;
    double due = a->next_at + swing_delay_frames(a, a->tick_num) * spf -
                 Sched_lookahead_secs * sr;
    double r = (due - (double)engine_clock(a->engine)) / sr;
    return r < 0.0 ? 0.0 : r;
  }
  double secs_span =
      60.0 / (double)a->bpm / 4.0 * swing_span_frames(a, a->tick_num);
  double rem = secs_span - (stm_sec(stm_since(a->clock)) + a->accum_secs);
  if (rem < 0.0)
    rem = 0.0;
  return rem;
}

staticni void ged_step_frame(Ged *a) {
  run_vm(a, a->field.buffer, a->tick_num);
  ++a->tick_num;
  a->needs_remarking = true;
  a->is_draw_dirty = true;
}

staticni void ged_do_stuff(Ged *a) {
  if (!a->is_playing || a->ext_clock)
    return;
  if (a->audio_clock && a->engine) {
    double sr = (double)Audio_sample_rate;
    double spf = 60.0 / (double)a->bpm / 4.0 * sr;
    double horizon = (double)engine_clock(a->engine) + Sched_lookahead_secs * sr;
    if (!a->sched_init || a->next_at + spf * 4.0 < horizon - Sched_lookahead_secs * sr) {
      // First frame after play, or we stalled badly: restart the grid.
      a->next_at = horizon;
      a->sched_init = true;
    }
    int guard = 0;
    while (guard++ < 8) {
      // next_at is the straight grid; odd frames start later by the swing.
      double at = a->next_at + swing_delay_frames(a, a->tick_num) * spf;
      if (at > horizon)
        break;
      a->submit_at = (U64)at;
      ged_step_frame(a);
      a->next_at += spf;
    }
    return;
  }
  double secs_span =
      60.0 / (double)a->bpm / 4.0 * swing_span_frames(a, a->tick_num);
  bool crossed_deadline = false;
  for (;;) {
    U64 now = stm_now();
    U64 diff = stm_diff(now, a->clock);
    double sdiff = stm_sec(diff) + a->accum_secs;
    if (sdiff >= secs_span) {
      a->clock = now;
      a->accum_secs = sdiff - secs_span;
      crossed_deadline = true;
      break;
    }
    if (secs_span - sdiff > ms_to_sec(0.1))
      break;
  }
  if (!crossed_deadline)
    return;
  ged_step_frame(a);
}

//////// Geometry (Orca-c)

static inline Isz isz_clamp(Isz x, Isz low, Isz high) {
  return x < low ? low : x > high ? high : x;
}

staticni Isz scroll_offset_on_axis_for_cursor_pos(Isz win_len, Isz cont_len,
                                                  Isz cursor_pos, Isz pad,
                                                  Isz cur_scroll) {
  if (win_len <= 0 || cont_len <= 0)
    return 0;
  if (cont_len <= win_len)
    return -((win_len - cont_len) / 2);
  if (pad * 2 >= win_len) {
    pad = (win_len - 1) / 2;
  }
  Isz min_vis_scroll = cursor_pos - win_len + 1 + pad;
  Isz max_vis_scroll = cursor_pos - pad;
  Isz new_scroll;
  if (cur_scroll < min_vis_scroll)
    new_scroll = min_vis_scroll;
  else if (cur_scroll > max_vis_scroll)
    new_scroll = max_vis_scroll;
  else
    new_scroll = cur_scroll;
  return isz_clamp(new_scroll, 0, cont_len - win_len);
}

staticni void ged_make_cursor_visible(Ged *a) {
  int grid_h = a->grid_h;
  int cur_scr_y = a->grid_scroll_y;
  int cur_scr_x = a->grid_scroll_x;
  int new_scr_y = (int)scroll_offset_on_axis_for_cursor_pos(
      grid_h, (Isz)a->field.height, (Isz)a->ged_cursor.y, 5, cur_scr_y);
  int new_scr_x = (int)scroll_offset_on_axis_for_cursor_pos(
      a->win_w, (Isz)a->field.width, (Isz)a->ged_cursor.x, 5, cur_scr_x);
  if (new_scr_y == cur_scr_y && new_scr_x == cur_scr_x)
    return;
  a->grid_scroll_y = new_scr_y;
  a->grid_scroll_x = new_scr_x;
  a->is_draw_dirty = true;
}

// OSCA: Orca-c's two HUD rows plus the cursor inspector bar.
enum { Hud_height = 3 };

staticni void ged_update_internal_geometry(Ged *a) {
  int win_h = a->win_h;
  int softmargin_y = a->softmargin_y;
  bool show_hud = win_h > Hud_height + 1;
  int grid_h = show_hud ? win_h - Hud_height : win_h;
  if (grid_h > a->field.height) {
    int halfy = (grid_h - a->field.height + 1) / 2;
    grid_h -= halfy < softmargin_y ? halfy : softmargin_y;
  }
  a->grid_h = grid_h;
  a->is_draw_dirty = true;
  a->is_hud_visible = show_hud;
}

staticni void ged_set_window_size(Ged *a, int win_h, int win_w,
                                  int softmargin_y, int softmargin_x) {
  if (a->win_h == win_h && a->win_w == win_w &&
      a->softmargin_y == softmargin_y && a->softmargin_x == softmargin_x)
    return;
  a->win_h = win_h;
  a->win_w = win_w;
  a->softmargin_y = softmargin_y;
  a->softmargin_x = softmargin_x;
  ged_update_internal_geometry(a);
  ged_make_cursor_visible(a);
}

//////// Signal animation

static char const anim_ramp[] = "_,.-'`";
static char const anim_noise[] = ",.:;'`";

static float node_norm(Sim_node const *n, float v) {
  float norm = n->bipolar ? (v / 17.5f + 1.0f) * 0.5f : v / 35.0f;
  if (norm < 0.0f)
    norm = 0.0f;
  if (norm > 1.0f)
    norm = 1.0f;
  return norm;
}

// Value of a node's port as the display sees it: live value of the source
// node if the port is patched, otherwise the glyph value.
static float anim_port(Ged *a, Sim_node const *n, int p) {
  U16 s = n->in[p].sig;
  if (s && a->engine)
    return engine_value_by_index(a->engine, (Usz)(s - 1));
  return n->in[p].val;
}

// Audio-rate oscillators can't be shown sample by sample at 30 fps (it reads
// as noise), so O is drawn from a slow "display cycle" of its own wave shape.
// The display rate climbs with pitch (about +0.35 Hz per octave: C2 ~0.7 Hz,
// C4 ~1.4 Hz), so higher notes still visibly move faster.
static float osc_display_value(Ged *a, Sim_node const *n, Usz i, double dt) {
  float nn = anim_port(a, n, 0) * 12.0f + anim_port(a, n, 1) +
             anim_port(a, n, 3);
  float hz = 440.0f * powf(2.0f, (nn - 69.0f) / 12.0f);
  if (hz < 1.0f)
    hz = 1.0f;
  float rate = 0.35f * log2f(hz / 16.0f);
  if (rate < 0.2f)
    rate = 0.2f;
  if (rate > 3.0f)
    rate = 3.0f;
  double ph = a->anim_phase[i] + rate * dt;
  ph -= floor(ph);
  a->anim_phase[i] = ph;
  float p = (float)ph;
  switch (n->wave_hint) {
  case Wh_tri:
    return (p < 0.5f ? p * 4.0f - 1.0f : 3.0f - p * 4.0f) * 17.5f;
  case Wh_saw:
    return (p * 2.0f - 1.0f) * 17.5f;
  case Wh_square:
    return p < 0.5f ? 17.5f : -17.5f;
  default:
    return sinf(p * 6.2831853f) * 17.5f;
  }
}

staticni void ged_compute_anim(Ged *a) {
  Usz count = a->graph.count;
  double now = stm_sec(stm_now());
  double dt = a->anim_time > 0.0 ? now - a->anim_time : 0.0;
  if (dt > 0.25)
    dt = 0.25;
  a->anim_time = now;
  // Paused (space): the sound is stopped, so the signal cells freeze too.
  // (The engine's values already hold still; O's display cycle and noise
  // are clock-driven, so they're held here.)
  bool frozen = !a->is_playing;
  if (frozen)
    dt = 0.0;
  for (Usz i = 0; i < count; ++i) {
    Sim_node const *n = &a->graph.nodes[i];
    float v = a->engine ? engine_value_by_index(a->engine, i) : 0.0f;
    if (n->kind == Nk_osc)
      v = osc_display_value(a, n, i, dt);
    float prev = a->anim_prev[i];
    float norm = node_norm(n, v);
    char ch;
    switch (n->wave_hint) {
    case Wh_tri:
      ch = norm > 0.9f ? '^' : norm < 0.1f ? '_' : v >= prev ? '/' : '\\';
      break;
    case Wh_saw:
      ch = v < prev - 1.0f ? '|' : '/';
      break;
    case Wh_square:
      ch = norm >= 0.5f ? '"' : '_';
      break;
    case Wh_sah: {
      float r = a->clamp_read ? v : v + 17.5f;
      int iv = (int)(r + 0.5f);
      if (r < 0.0f || iv < 0)
        iv = 0;
      if (iv > 35)
        iv = 35;
      ch = sim_glyph_of((Usz)iv);
      break;
    }
    case Wh_noise:
      ch = frozen && a->anim_char[i] ? a->anim_char[i] : anim_noise[rand() % 6];
      break;
    default: {
      int idx = (int)(norm * 5.999f);
      ch = anim_ramp[idx];
      break;
    }
    }
    if (n->kind == Nk_midi) {
      int chn = n->in[0].sig ? 0 : (int)n->in[0].val;
      if (chn < 0)
        chn = 0;
      if (chn > 15)
        chn = 15;
      if (now - a->midi.noteon_time[chn] < 0.12)
        ch = '*';
    }
    a->anim_char[i] = ch;
    a->anim_prev[i] = v;
  }
}

staticni void draw_osca_grid(Ged *a, WINDOW *win, int draw_y, int draw_x,
                             int draw_h, int draw_w, int scroll_y,
                             int scroll_x, bool use_fancy_dots,
                             bool use_fancy_rulers) {
  if (scroll_y < 0) {
    draw_y += -scroll_y;
    scroll_y = 0;
  }
  if (scroll_x < 0) {
    draw_x += -scroll_x;
    scroll_x = 0;
  }
  Usz offset_y = (Usz)scroll_y, offset_x = (Usz)scroll_x;
  Usz field_h = a->field.height, field_w = a->field.width;
  Glyph const *gbuffer = a->field.buffer;
  Mark const *mbuffer = a->mbuf_r.buffer;
  bool have_sig = a->graph.sig && a->graph.height == field_h &&
                  a->graph.width == field_w;
  enum { Bufcount = 4096 };
  chtype chbuffer[Bufcount];
  if (offset_y >= field_h || offset_x >= field_w)
    return;
  if (draw_y >= draw_h || draw_x >= draw_w)
    return;
  Usz rows = (Usz)(draw_h - draw_y);
  if (field_h - offset_y < rows)
    rows = field_h - offset_y;
  Usz cols = (Usz)(draw_w - draw_x);
  if (field_w - offset_x < cols)
    cols = field_w - offset_x;
  if (Bufcount < cols)
    cols = Bufcount;
  if (rows == 0 || cols == 0)
    return;
  Usz ruler_spacing_y = a->ruler_spacing_y, ruler_spacing_x = a->ruler_spacing_x;
  bool use_rulers = ruler_spacing_y != 0 && ruler_spacing_x != 0;
  chtype bullet = use_fancy_dots ? ACS_BULLET : '.';
  enum { T = 1 << 0, B = 1 << 1, L = 1 << 2, R = 1 << 3 };
  chtype rs[(T | B | L | R) + 1];
  if (use_rulers) {
    for (Usz i = 0; i < sizeof rs / sizeof(chtype); ++i)
      rs[i] = '+';
    if (use_fancy_rulers) {
      rs[T | L] = ACS_ULCORNER;
      rs[T | R] = ACS_URCORNER;
      rs[B | L] = ACS_LLCORNER;
      rs[B | R] = ACS_LRCORNER;
      rs[T] = ACS_TTEE;
      rs[B] = ACS_BTEE;
      rs[L] = ACS_LTEE;
      rs[R] = ACS_RTEE;
    }
  }
  for (Usz iy = 0; iy < rows; ++iy) {
    Usz line_offset = (offset_y + iy) * field_w + offset_x;
    Glyph const *g_row = gbuffer + line_offset;
    Mark const *m_row = mbuffer + line_offset;
    U16 const *s_row = have_sig ? a->graph.sig + line_offset : NULL;
    bool use_y_ruler = use_rulers && (iy + offset_y) % ruler_spacing_y == 0;
    for (Usz ix = 0; ix < cols; ++ix) {
      Glyph g = g_row[ix];
      Mark m = m_row[ix];
      chtype ch;
      U16 sig = s_row ? s_row[ix] : 0;
      if (g == '.' && sig && sig - 1 < (int)a->graph.count) {
        ch = (chtype)(unsigned char)a->anim_char[sig - 1];
      } else if (g == '.') {
        if (use_y_ruler && (ix + offset_x) % ruler_spacing_x == 0) {
          int p = 0;
          if (iy + offset_y == 0)
            p |= T;
          if (iy + offset_y + 1 == field_h)
            p |= B;
          if (ix + offset_x == 0)
            p |= L;
          if (ix + offset_x + 1 == field_w)
            p |= R;
          ch = rs[p];
        } else {
          ch = bullet;
        }
      } else {
        ch = (chtype)(unsigned char)g;
      }
      attr_t attrs = term_attrs_of_cell(g, m);
      // T's active value: bold, so the playhead shows among its dim values.
      if (have_sig && (m & Mark_flag_lock) && (m & Mark_flag_input)) {
        Usz ci = line_offset + ix;
        U32 own = a->graph.pown[ci];
        char const *pn = a->graph.pname[ci];
        if (own && pn && pn[0] == 'v' && strcmp(pn, "val") == 0) {
          Glyph og = gbuffer[own - 1];
          if (og == 'T' || og == 't')
            attrs = A_bold | Cdef_normal;
        }
      }
      chbuffer[ix] = ch | attrs;
    }
    wmove(win, draw_y + (int)iy, draw_x);
    waddchnstr(win, chbuffer, (int)cols);
  }
}

//////// Inspector bar

static char const *table_meaning(char const *owner, char const *port, int v) {
  if (strcmp(port, "wave") == 0) {
    static char const *const w[] = {"sine", "tri", "saw", "square", "s&h"};
    if (v >= 0 && v <= 4 && !(v == 4 && strcmp(owner, "osc") == 0))
      return w[v];
  } else if (strcmp(port, "type") == 0 && strcmp(owner, "filter") == 0) {
    static char const *const t[] = {"moog", "lp", "hp", "bp", "notch", "korg35"};
    if (v >= 0 && v <= 5)
      return t[v];
  } else if (strcmp(port, "type") == 0 && strcmp(owner, "fx") == 0) {
    static char const *const t[] = {"reverb", "phaser", "delay", "fold",
                                    "comb"};
    if (v >= 0 && v <= 4)
      return t[v];
  } else if (strcmp(port, "color") == 0) {
    static char const *const c[] = {"white", "pink", "brown"};
    if (v >= 0 && v <= 2)
      return c[v];
  }
  return NULL;
}

static void note_name(float nn, char *buf, Usz cap) {
  static char const *const names[] = {"C", "c", "D", "d", "E", "F",
                                      "f", "G", "g", "A", "a", "B"};
  int n = (int)(nn + 0.5f);
  if (n < 0)
    n = 0;
  snprintf(buf, cap, "%d%s", n / 12, names[n % 12]);
}

static Sim_node const *node_at(Ged const *a, Usz y, Usz x) {
  for (Usz i = 0; i < a->graph.count; ++i) {
    Sim_node const *n = &a->graph.nodes[i];
    if (n->y == y && n->x == x)
      return n;
  }
  return NULL;
}

static char const *op_ports(Glyph g) {
  switch (g) {
  case 'A':
  case 'a':
  case 'B':
  case 'b':
  case 'F':
  case 'f':
  case 'L':
  case 'l':
  case 'M':
  case 'm':
    return "a b";
  case 'C':
  case 'c':
  case 'D':
  case 'd':
    return "rate mod";
  case 'G':
  case 'g':
    return "x y len";
  case 'I':
  case 'i':
    return "step mod";
  case 'P':
  case 'p':
    return "key len val";
  case 'Q':
  case 'q':
    return "x y len";
  case 'R':
  case 'r':
    return "min max";
  case 'T':
  case 't':
    return "key len";
  case 'U':
  case 'u':
    return "step max";
  case 'V':
  case 'v':
    return "write read";
  case 'Z':
  case 'z':
    return "rate target";
  case 'O':
    return "wave oct note fm shape";
  case 'S':
    return "wave rate shape";
  case 'N':
    return "color";
  case 'W':
    return "bang(left/top) atk dec sus rel";
  case 'K':
    return "in(left/top) type cut res";
  case 'X':
    return "in(left/top) type time size fb mix cut";
  case '&':
    return "aspect chan";
  case '!':
    return "in pan level";
  }
  return "";
}

static char const *src_name(Ged const *a, U16 sig) {
  if (!sig || sig - 1 >= (int)a->graph.count)
    return "?";
  return sim_kind_name((Node_kind)a->graph.nodes[sig - 1].kind);
}

staticni void ged_inspect(Ged *a, char *buf, Usz cap) {
  buf[0] = 0;
  Usz y = a->ged_cursor.y, x = a->ged_cursor.x;
  Usz fw = a->field.width, fh = a->field.height;
  if (a->ged_cursor.h > 1 || a->ged_cursor.w > 1) {
    snprintf(buf, cap, "multi");
    return;
  }
  if (y >= fh || x >= fw)
    return;
  Usz i = y * fw + x;
  Glyph g = a->field.buffer[i];
  Mark m = a->mbuf_r.buffer[i];
  bool have = a->graph.sig && a->graph.height == fh && a->graph.width == fw;
  U16 sig = have ? a->graph.sig[i] : 0;
  U32 pown = have ? a->graph.pown[i] : 0;
  char const *pname = have ? a->graph.pname[i] : NULL;
  // A module or op letter under the cursor
  if (g != '.' && !(m & Mark_flag_lock) && !(m & Mark_flag_sleep)) {
    char const *name = sim_op_name(g);
    if (name && (sim_glyph_is_module(g) ||
                 !(g >= 'a' && g <= 'z') || g == '*' || g == '#')) {
      Sim_node const *n = node_at(a, y, x);
      if (n && n->kind == Nk_speaker) {
        char const *l = n->in[0].sig ? src_name(a, n->in[0].sig) : NULL;
        char const *t = n->in[1].sig ? src_name(a, n->in[1].sig) : NULL;
        snprintf(buf, cap, "speaker \xe2\x86\x90 %s%s%s \xc2\xb7 pan %c \xc2\xb7 level %c",
                 l ? l : "", l && t ? "+" : "", t ? t : (l ? "" : "-"),
                 n->in[2].sig ? '~' : n->in[2].glyph,
                 n->in[3].sig ? '~' : n->in[3].glyph);
        return;
      }
      if (n && n->kind == Nk_midi) {
        int ch = n->in[0].sig ? 0 : (int)n->in[0].val;
        char const *asp = "pitch";
        char val[16] = "";
        float v = a->engine ? engine_value_by_key(a->engine, n->key) : 0.0f;
        switch (n->in[1].glyph) {
        case 'g':
        case 'G':
          asp = "gate";
          snprintf(val, sizeof val, "%s", v > 0.5f ? "on" : "off");
          break;
        case 'v':
        case 'V':
          asp = "velocity";
          snprintf(val, sizeof val, "%d", (int)(v + 0.5f));
          break;
        default:
          note_name(v, val, sizeof val);
          break;
        }
        snprintf(buf, cap, "midi %d %s %s", ch, asp, val);
        return;
      }
      char const *ports = op_ports(g);
      if (ports[0])
        snprintf(buf, cap, "%s: %s", name, ports);
      else
        snprintf(buf, cap, "%s", name);
      return;
    }
  }
  // A port, or a signal cell
  if (pown && pname) {
    Usz oi = pown - 1;
    Glyph og = a->field.buffer[oi];
    char const *owner = sim_op_name(og);
    if (!owner)
      owner = "?";
    bool own_out = strcmp(pname, "out") == 0;
    if (sig) {
      Sim_node const *src = &a->graph.nodes[sig - 1];
      Usz srci = (Usz)src->y * fw + src->x;
      if (own_out && (og == 'J' || og == 'j' || og == 'Y' || og == 'y')) {
        snprintf(buf, cap, "%s \xe2\x86\x90 %s",
                 og == 'J' || og == 'j' ? "jump" : "yump", src_name(a, sig));
      } else if (own_out && oi == srci) {
        snprintf(buf, cap, "%s out", src_name(a, sig));
      } else if (own_out) {
        snprintf(buf, cap, "%s out", owner);
      } else {
        snprintf(buf, cap, "%s.%s \xe2\x86\x90 %s", owner, pname,
                 src_name(a, sig));
      }
      return;
    }
    if (own_out) {
      snprintf(buf, cap, "%s out", owner);
      return;
    }
    char const *meaning = NULL;
    int v = g == '.' ? 0 : (int)sim_index_of(g);
    if (g == '.') {
      if ((strcmp(owner, "filter") == 0 || strcmp(owner, "fx") == 0) &&
          strcmp(pname, "cut") == 0)
        meaning = "open";
      else if (strcmp(owner, "fx") == 0 && strcmp(pname, "mix") == 0)
        meaning = "wet";
      else if (strcmp(owner, "speaker") == 0 && strcmp(pname, "pan") == 0)
        meaning = "centre";
      else if (strcmp(owner, "speaker") == 0 && strcmp(pname, "level") == 0)
        meaning = "full";
      else if (strcmp(owner, "midi") == 0 && strcmp(pname, "aspect") == 0)
        meaning = "pitch";
      else
        meaning = table_meaning(owner, pname, 0);
    } else {
      meaning = table_meaning(owner, pname, v);
    }
    if (meaning)
      snprintf(buf, cap, "%s.%s %c %s", owner, pname, g, meaning);
    else
      snprintf(buf, cap, "%s.%s %c", owner, pname, g);
    return;
  }
  if (sig) {
    snprintf(buf, cap, "%s out", src_name(a, sig));
    return;
  }
  if (g == '#' || (m & Mark_flag_lock && g != '.' && !pown)) {
    bool comment = false;
    for (Usz xx = x + 1; xx-- > 0;) {
      if (a->field.buffer[y * fw + xx] == '#') {
        comment = true;
        break;
      }
    }
    snprintf(buf, cap, comment ? "comment" : "locked");
    return;
  }
  if (g == '.') {
    snprintf(buf, cap, (m & Mark_flag_lock) ? "locked" : "empty");
    return;
  }
  snprintf(buf, cap, "%c %d", g, (int)sim_index_of(g));
}

//////// Draw

staticni void draw_hud(Ged *a, WINDOW *win, int win_y, int win_x, int width,
                       char const *filename) {
  enum { Tabstop = 8 };
  wmove(win, win_y, win_x);
  wprintw(win, "%dx%d", (int)a->field.width, (int)a->field.height);
  advance_faketab(win, win_x, Tabstop);
  wprintw(win, "%d/%d", (int)a->ruler_spacing_x, (int)a->ruler_spacing_y);
  advance_faketab(win, win_x, Tabstop);
  wprintw(win, "%luf", (unsigned long)a->tick_num);
  advance_faketab(win, win_x, Tabstop);
  if (a->ext_clock) {
    float b = midi_in_clock_bpm(&a->midi);
    wprintw(win, "%d", (int)(b + 0.5f));
    wattrset(win, A_bold);
    waddstr(win, "ext");
    wattrset(win, A_normal);
  } else {
    wprintw(win, "%lu", (unsigned long)a->bpm);
  }
  advance_faketab(win, win_x, Tabstop);
  print_activity_indicator(win, a->activity_counter);
  advance_faketab(win, win_x, Tabstop);
  wprintw(win, "vol%d", (int)(a->params.master * 100.0f + 0.5f));
  advance_faketab(win, win_x, Tabstop);
  if (a->params.swing > 50)
    wattrset(win, A_bold);
  wprintw(win, "swing%d", a->params.swing); // 50 = straight
  wattrset(win, A_normal);
  if (a->rec) {
    advance_faketab(win, win_x, Tabstop);
    wattrset(win, A_reverse | A_bold);
    waddstr(win, "rec");
    wattrset(win, A_normal);
  }
  wmove(win, win_y + 1, win_x);
  wprintw(win, "%d,%d", (int)a->ged_cursor.x, (int)a->ged_cursor.y);
  advance_faketab(win, win_x, Tabstop);
  wprintw(win, "%d:%d", (int)a->ged_cursor.w, (int)a->ged_cursor.h);
  advance_faketab(win, win_x, Tabstop);
  switch (a->input_mode) {
  case Ged_input_mode_normal:
    wattrset(win, A_normal);
    waddstr(win, "insert");
    break;
  case Ged_input_mode_append:
    wattrset(win, A_bold);
    waddstr(win, "append");
    break;
  case Ged_input_mode_selresize:
    wattrset(win, A_bold);
    waddstr(win, "select");
    break;
  case Ged_input_mode_slide:
    wattrset(win, A_reverse);
    waddstr(win, "slide");
    break;
  }
  advance_faketab(win, win_x, Tabstop);
  wattrset(win, A_normal);
  waddstr(win, filename);
  // Cursor inspector bar: one row, full width.
  char ibuf[256];
  ged_inspect(a, ibuf, sizeof ibuf);
  wmove(win, win_y + 2, 0);
  wclrtoeol(win);
  wmove(win, win_y + 2, win_x);
  wattrset(win, A_bold);
  waddnstr(win, ibuf, width - win_x > 0 ? width - win_x : 0);
  wattrset(win, A_normal);
}

staticni void ged_draw(Ged *a, WINDOW *win, char const *filename,
                       bool use_fancy_dots, bool use_fancy_rulers) {
  if (a->needs_remarking && !a->is_playing) {
    field_resize_raw_if_necessary(&a->scratch_field, a->field.height,
                                  a->field.width);
    field_copy(&a->field, &a->scratch_field);
    mbuf_reusable_ensure_size(&a->mbuf_r, a->field.height, a->field.width);
    run_vm(a, a->scratch_field.buffer, a->tick_num);
    a->needs_remarking = false;
  }
  ged_compute_anim(a);
  int win_w = a->win_w;
  draw_osca_grid(a, win, 0, 0, a->grid_h, win_w, a->grid_scroll_y,
                 a->grid_scroll_x, use_fancy_dots, use_fancy_rulers);
  draw_grid_cursor(win, 0, 0, a->grid_h, win_w, a->field.buffer,
                   a->field.height, a->field.width, a->grid_scroll_y,
                   a->grid_scroll_x, a->ged_cursor.y, a->ged_cursor.x,
                   a->ged_cursor.h, a->ged_cursor.w, a->is_playing);
  if (a->is_hud_visible) {
    filename = filename ? filename : "unnamed";
    int hud_x = win_w > 50 + a->softmargin_x * 2 ? a->softmargin_x : 0;
    draw_hud(a, win, a->grid_h, hud_x, win_w, filename);
  }
  a->is_draw_dirty = false;
}

//////// Editing (Orca-c)

staticni void ged_adjust_bpm(Ged *a, Isz delta_bpm) {
  Isz new_bpm = (Isz)a->bpm;
  if (delta_bpm < 0 || new_bpm < INT_MAX - delta_bpm)
    new_bpm += delta_bpm;
  else
    new_bpm = INT_MAX;
  if (new_bpm < 1)
    new_bpm = 1;
  if ((Usz)new_bpm != a->bpm) {
    a->bpm = (Usz)new_bpm;
    a->is_draw_dirty = true;
    ged_push_params(a);
  }
}

static void ged_move_cursor_relative(Ged *a, Isz delta_y, Isz delta_x) {
  ged_cursor_move_relative(&a->ged_cursor, a->field.height, a->field.width,
                           delta_y, delta_x);
  ged_make_cursor_visible(a);
  a->is_draw_dirty = true;
}

static Usz guarded_selection_axis_resize(Usz x, int delta) {
  if (delta < 0) {
    if (delta > INT_MIN && (Usz)(-delta) < x) {
      x -= (Usz)(-delta);
    }
  } else if (x < SIZE_MAX - (Usz)delta) {
    x += (Usz)delta;
  }
  return x;
}

staticni void ged_modify_selection_size(Ged *a, int delta_y, int delta_x) {
  Usz cur_h = a->ged_cursor.h, cur_w = a->ged_cursor.w;
  Usz new_h = guarded_selection_axis_resize(cur_h, delta_y);
  Usz new_w = guarded_selection_axis_resize(cur_w, delta_x);
  if (cur_h != new_h || cur_w != new_w) {
    a->ged_cursor.h = new_h;
    a->ged_cursor.w = new_w;
    a->is_draw_dirty = true;
  }
}

staticni bool ged_try_selection_clipped_to_field(Ged const *a, Usz *out_y,
                                                 Usz *out_x, Usz *out_h,
                                                 Usz *out_w) {
  Usz curs_y = a->ged_cursor.y, curs_x = a->ged_cursor.x;
  Usz curs_h = a->ged_cursor.h, curs_w = a->ged_cursor.w;
  Usz field_h = a->field.height, field_w = a->field.width;
  if (curs_y >= field_h || curs_x >= field_w)
    return false;
  if (field_h - curs_y < curs_h)
    curs_h = field_h - curs_y;
  if (field_w - curs_x < curs_w)
    curs_w = field_w - curs_x;
  *out_y = curs_y;
  *out_x = curs_x;
  *out_h = curs_h;
  *out_w = curs_w;
  return true;
}

staticni bool ged_slide_selection(Ged *a, int delta_y, int delta_x) {
  Usz curs_y_0, curs_x_0, curs_h_0, curs_w_0;
  Usz curs_y_1, curs_x_1, curs_h_1, curs_w_1;
  if (!ged_try_selection_clipped_to_field(a, &curs_y_0, &curs_x_0, &curs_h_0,
                                          &curs_w_0))
    return false;
  ged_move_cursor_relative(a, delta_y, delta_x);
  if (!ged_try_selection_clipped_to_field(a, &curs_y_1, &curs_x_1, &curs_h_1,
                                          &curs_w_1))
    return false;
  if (curs_y_0 == curs_y_1 && curs_x_0 == curs_x_1 && curs_h_0 == curs_h_1 &&
      curs_w_0 == curs_w_1)
    return false;
  undo_history_push(&a->undo_hist, &a->field, a->tick_num);
  Usz field_h = a->field.height;
  Usz field_w = a->field.width;
  gbuffer_copy_subrect(a->field.buffer, a->field.buffer, field_h, field_w,
                       field_h, field_w, curs_y_0, curs_x_0, curs_y_1, curs_x_1,
                       curs_h_0, curs_w_0);
  Usz ey, eh, ex, ew;
  if (curs_y_1 > curs_y_0) {
    ey = curs_y_0;
    eh = curs_y_1 - curs_y_0;
  } else {
    ey = curs_y_1 + curs_h_0;
    eh = (curs_y_0 + curs_h_0) - ey;
  }
  if (curs_x_1 > curs_x_0) {
    ex = curs_x_0;
    ew = curs_x_1 - curs_x_0;
  } else {
    ex = curs_x_1 + curs_w_0;
    ew = (curs_x_0 + curs_w_0) - ex;
  }
  gbuffer_fill_subrect(a->field.buffer, field_h, field_w, ey, curs_x_0, eh,
                       curs_w_0, '.');
  gbuffer_fill_subrect(a->field.buffer, field_h, field_w, curs_y_0, ex,
                       curs_h_0, ew, '.');
  a->needs_remarking = true;
  return true;
}

typedef enum {
  Ged_dir_up,
  Ged_dir_down,
  Ged_dir_left,
  Ged_dir_right,
} Ged_dir;

staticni void ged_dir_input(Ged *a, Ged_dir dir, int step_length) {
  switch (a->input_mode) {
  case Ged_input_mode_normal:
  case Ged_input_mode_append:
    switch (dir) {
    case Ged_dir_up:
      ged_move_cursor_relative(a, -step_length, 0);
      break;
    case Ged_dir_down:
      ged_move_cursor_relative(a, step_length, 0);
      break;
    case Ged_dir_left:
      ged_move_cursor_relative(a, 0, -step_length);
      break;
    case Ged_dir_right:
      ged_move_cursor_relative(a, 0, step_length);
      break;
    }
    break;
  case Ged_input_mode_selresize:
    switch (dir) {
    case Ged_dir_up:
      ged_modify_selection_size(a, -step_length, 0);
      break;
    case Ged_dir_down:
      ged_modify_selection_size(a, step_length, 0);
      break;
    case Ged_dir_left:
      ged_modify_selection_size(a, 0, -step_length);
      break;
    case Ged_dir_right:
      ged_modify_selection_size(a, 0, step_length);
      break;
    }
    break;
  case Ged_input_mode_slide:
    switch (dir) {
    case Ged_dir_up:
      ged_slide_selection(a, -step_length, 0);
      break;
    case Ged_dir_down:
      ged_slide_selection(a, step_length, 0);
      break;
    case Ged_dir_left:
      ged_slide_selection(a, 0, -step_length);
      break;
    case Ged_dir_right:
      ged_slide_selection(a, 0, step_length);
      break;
    }
    break;
  }
}

#ifndef FEAT_NOMOUSE
static Usz view_to_scrolled_grid(Usz field_len, Usz visual_coord,
                                 int scroll_offset) {
  if (field_len == 0)
    return 0;
  if (scroll_offset < 0) {
    if ((Usz)(-scroll_offset) <= visual_coord) {
      visual_coord -= (Usz)(-scroll_offset);
    } else {
      visual_coord = 0;
    }
  } else {
    visual_coord += (Usz)scroll_offset;
  }
  if (visual_coord >= field_len)
    visual_coord = field_len - 1;
  return visual_coord;
}

staticni void ged_mouse_event(Ged *a, Usz vis_y, Usz vis_x,
                              mmask_t mouse_bstate) {
  if (mouse_bstate & BUTTON1_RELEASED) {
    mousemask(ALL_MOUSE_EVENTS | REPORT_MOUSE_POSITION, NULL);
    a->is_mouse_down = false;
    a->is_mouse_dragging = false;
    a->drag_start_y = 0;
    a->drag_start_x = 0;
  } else if ((mouse_bstate & BUTTON1_PRESSED) || a->is_mouse_down) {
    Usz y = view_to_scrolled_grid(a->field.height, vis_y, a->grid_scroll_y);
    Usz x = view_to_scrolled_grid(a->field.width, vis_x, a->grid_scroll_x);
    if (!a->is_mouse_down) {
#ifndef PDCURSES
      // Ask xterm-style terminals for drag reports (PDCurses gets them).
      printf("\033[?1003h\n");
      fflush(stdout);
      wclear(stdscr);
#endif
      a->is_mouse_down = true;
      a->ged_cursor.y = y;
      a->ged_cursor.x = x;
      a->ged_cursor.h = 1;
      a->ged_cursor.w = 1;
      a->is_draw_dirty = true;
    } else {
      if (!a->is_mouse_dragging &&
          (y != a->ged_cursor.y || x != a->ged_cursor.x)) {
        a->is_mouse_dragging = true;
        a->drag_start_y = a->ged_cursor.y;
        a->drag_start_x = a->ged_cursor.x;
      }
      if (a->is_mouse_dragging) {
        Usz tcy = a->drag_start_y;
        Usz tcx = a->drag_start_x;
        Usz loy = y < tcy ? y : tcy;
        Usz lox = x < tcx ? x : tcx;
        Usz hiy = y > tcy ? y : tcy;
        Usz hix = x > tcx ? x : tcx;
        a->ged_cursor.y = loy;
        a->ged_cursor.x = lox;
        a->ged_cursor.h = hiy - loy + 1;
        a->ged_cursor.w = hix - lox + 1;
        a->is_draw_dirty = true;
      }
    }
  }
#if defined(NCURSES_MOUSE_VERSION) && NCURSES_MOUSE_VERSION >= 2
  else {
    if (mouse_bstate & BUTTON4_PRESSED) {
      a->grid_scroll_y -= 1;
      a->is_draw_dirty = true;
    } else if (mouse_bstate & BUTTON5_PRESSED) {
      a->grid_scroll_y += 1;
      a->is_draw_dirty = true;
    }
  }
#endif
}
#endif

staticni void ged_adjust_rulers_relative(Ged *a, Isz delta_y, Isz delta_x) {
  Isz new_y = (Isz)a->ruler_spacing_y + delta_y;
  Isz new_x = (Isz)a->ruler_spacing_x + delta_x;
  if (new_y < 4)
    new_y = 4;
  else if (new_y > 16)
    new_y = 16;
  if (new_x < 4)
    new_x = 4;
  else if (new_x > 16)
    new_x = 16;
  if ((Usz)new_y == a->ruler_spacing_y && (Usz)new_x == a->ruler_spacing_x)
    return;
  a->ruler_spacing_y = (Usz)new_y;
  a->ruler_spacing_x = (Usz)new_x;
  a->is_draw_dirty = true;
}

staticni void ged_resize_grid_relative(Ged *a, Isz delta_y, Isz delta_x) {
  ged_resize_grid_snap_ruler(&a->field, &a->mbuf_r, a->ruler_spacing_y,
                             a->ruler_spacing_x, delta_y, delta_x, a->tick_num,
                             &a->scratch_field, &a->undo_hist, &a->ged_cursor);
  a->needs_remarking = true;
  a->is_draw_dirty = true;
  ged_update_internal_geometry(a);
  ged_make_cursor_visible(a);
}

staticni void ged_write_character(Ged *a, char c) {
  undo_history_push(&a->undo_hist, &a->field, a->tick_num);
  gbuffer_poke(a->field.buffer, a->field.height, a->field.width,
               a->ged_cursor.y, a->ged_cursor.x, c);
  a->needs_remarking = true;
  if (a->input_mode == Ged_input_mode_append) {
    ged_cursor_move_relative(&a->ged_cursor, a->field.height, a->field.width, 0,
                             1);
  }
  a->is_draw_dirty = true;
}

staticni bool ged_fill_selection_with_char(Ged *a, Glyph c) {
  Usz curs_y, curs_x, curs_h, curs_w;
  if (!ged_try_selection_clipped_to_field(a, &curs_y, &curs_x, &curs_h,
                                          &curs_w))
    return false;
  gbuffer_fill_subrect(a->field.buffer, a->field.height, a->field.width, curs_y,
                       curs_x, curs_h, curs_w, c);
  return true;
}

staticni bool ged_copy_selection_to_clipbard(Ged *a) {
  Usz curs_y, curs_x, curs_h, curs_w;
  if (!ged_try_selection_clipped_to_field(a, &curs_y, &curs_x, &curs_h,
                                          &curs_w))
    return false;
  Usz field_h = a->field.height;
  Usz field_w = a->field.width;
  Field *cb_field = &a->clipboard_field;
  field_resize_raw_if_necessary(cb_field, curs_h, curs_w);
  gbuffer_copy_subrect(a->field.buffer, cb_field->buffer, field_h, field_w,
                       curs_h, curs_w, curs_y, curs_x, 0, 0, curs_h, curs_w);
  return true;
}

staticni void ged_input_character(Ged *a, char c) {
  switch (a->input_mode) {
  case Ged_input_mode_append:
    ged_write_character(a, c);
    break;
  case Ged_input_mode_normal:
  case Ged_input_mode_selresize:
  case Ged_input_mode_slide:
    if (a->ged_cursor.h <= 1 && a->ged_cursor.w <= 1) {
      ged_write_character(a, c);
    } else {
      undo_history_push(&a->undo_hist, &a->field, a->tick_num);
      ged_fill_selection_with_char(a, c);
      a->needs_remarking = true;
      a->is_draw_dirty = true;
    }
    break;
  }
}

typedef enum {
  Ged_input_cmd_undo,
  Ged_input_cmd_toggle_append_mode,
  Ged_input_cmd_toggle_selresize_mode,
  Ged_input_cmd_toggle_slide_mode,
  Ged_input_cmd_step_forward,
  Ged_input_cmd_toggle_play_pause,
  Ged_input_cmd_cut,
  Ged_input_cmd_copy,
  Ged_input_cmd_paste,
  Ged_input_cmd_escape,
} Ged_input_cmd;

staticni void ged_set_playing(Ged *a, bool playing) {
  if (playing == a->is_playing)
    return;
  if (playing) {
    undo_history_push(&a->undo_hist, &a->field, a->tick_num);
    a->is_playing = true;
    a->clock = stm_now();
    a->accum_secs = 60.0 / (double)a->bpm / 4.0;
    a->accum_secs -= 0.0001;
    a->sched_init = false;
  } else {
    a->is_playing = false;
    a->needs_remarking = true;
  }
  a->params.paused = !playing; // space stops the sound too
  ged_push_params(a);
  a->is_draw_dirty = true;
}

staticni void ged_input_cmd(Ged *a, Ged_input_cmd ev) {
  switch (ev) {
  case Ged_input_cmd_undo:
    if (undo_history_count(&a->undo_hist) == 0)
      break;
    if (a->is_playing)
      undo_history_apply(&a->undo_hist, &a->field, &a->tick_num);
    else
      undo_history_pop(&a->undo_hist, &a->field, &a->tick_num);
    ged_cursor_confine(&a->ged_cursor, a->field.height, a->field.width);
    ged_update_internal_geometry(a);
    ged_make_cursor_visible(a);
    a->needs_remarking = true;
    a->is_draw_dirty = true;
    break;
  case Ged_input_cmd_toggle_append_mode:
    a->input_mode = a->input_mode == Ged_input_mode_append
                        ? Ged_input_mode_normal
                        : Ged_input_mode_append;
    a->is_draw_dirty = true;
    break;
  case Ged_input_cmd_toggle_selresize_mode:
    a->input_mode = a->input_mode == Ged_input_mode_selresize
                        ? Ged_input_mode_normal
                        : Ged_input_mode_selresize;
    a->is_draw_dirty = true;
    break;
  case Ged_input_cmd_toggle_slide_mode:
    a->input_mode = a->input_mode == Ged_input_mode_slide
                        ? Ged_input_mode_normal
                        : Ged_input_mode_slide;
    a->is_draw_dirty = true;
    break;
  case Ged_input_cmd_step_forward:
    undo_history_push(&a->undo_hist, &a->field, a->tick_num);
    ged_step_frame(a);
    break;
  case Ged_input_cmd_toggle_play_pause:
    ged_set_playing(a, !a->is_playing);
    break;
  case Ged_input_cmd_cut:
    if (ged_copy_selection_to_clipbard(a)) {
      undo_history_push(&a->undo_hist, &a->field, a->tick_num);
      ged_fill_selection_with_char(a, '.');
      a->needs_remarking = true;
      a->is_draw_dirty = true;
    }
    break;
  case Ged_input_cmd_copy:
    ged_copy_selection_to_clipbard(a);
    break;
  case Ged_input_cmd_paste: {
    Usz field_h = a->field.height;
    Usz field_w = a->field.width;
    Usz curs_y = a->ged_cursor.y;
    Usz curs_x = a->ged_cursor.x;
    if (curs_y >= field_h || curs_x >= field_w)
      break;
    Field *cb_field = &a->clipboard_field;
    Usz cbfield_h = cb_field->height;
    Usz cbfield_w = cb_field->width;
    Usz cpy_h = cbfield_h;
    Usz cpy_w = cbfield_w;
    if (field_h - curs_y < cpy_h)
      cpy_h = field_h - curs_y;
    if (field_w - curs_x < cpy_w)
      cpy_w = field_w - curs_x;
    if (cpy_h == 0 || cpy_w == 0)
      break;
    undo_history_push(&a->undo_hist, &a->field, a->tick_num);
    gbuffer_copy_subrect(cb_field->buffer, a->field.buffer, cbfield_h,
                         cbfield_w, field_h, field_w, 0, 0, curs_y, curs_x,
                         cpy_h, cpy_w);
    a->ged_cursor.h = cpy_h;
    a->ged_cursor.w = cpy_w;
    a->needs_remarking = true;
    a->is_draw_dirty = true;
    break;
  }
  case Ged_input_cmd_escape:
    if (a->input_mode != Ged_input_mode_normal) {
      a->input_mode = Ged_input_mode_normal;
      a->is_draw_dirty = true;
    } else if (a->ged_cursor.h != 1 || a->ged_cursor.w != 1) {
      a->ged_cursor.h = 1;
      a->ged_cursor.w = 1;
      a->is_draw_dirty = true;
    }
    break;
  }
}

static bool hacky_try_save(Field *field, char const *filename) {
  if (!filename)
    return false;
  if (field->height == 0 || field->width == 0)
    return false;
  FILE *f = fopen(filename, "w");
  if (!f)
    return false;
  field_fput(field, f);
  fclose(f);
  return true;
}

//////// Recording

staticni void ged_drain_recording(Ged *a) {
  if (!a->engine)
    return;
  float buf[4096 * 2];
  for (;;) {
    Usz n = engine_drain_recording(a->engine, buf, 4096);
    if (n == 0)
      break;
    if (a->rec)
      recorder_write(a->rec, buf, n);
  }
}

staticni void ged_toggle_recording(Ged *a) {
  if (!a->engine)
    return;
  if (a->rec) {
    engine_set_recording(a->engine, false);
    ged_drain_recording(a);
    recorder_close(a->rec);
    a->rec = NULL;
    Qmsg *qm = qmsg_printf_push(NULL, "Recorded to:\n%s", osoc(a->rec_path));
    qmsg_set_dismiss_mode(qm, Qmsg_dismiss_mode_passthrough);
  } else {
    time_t t = time(NULL);
    struct tm *lt = localtime(&t);
    char name[64];
    strftime(name, sizeof name, "osca-%Y%m%d-%H%M%S.wav", lt);
    osoput(&a->rec_path, name);
    char const *err = NULL;
    a->rec = recorder_open(name, &err);
    if (!a->rec) {
      qmsg_printf_push("Recording Error", "Can't write %s:\n%s", name,
                       err ? err : "unknown error");
      return;
    }
    ged_drain_recording(a); // discard stale frames
    engine_set_recording(a->engine, true);
  }
  a->is_draw_dirty = true;
}

//
// menu stuff
//

enum {
  Main_menu_id = 1,
  Open_form_id,
  Save_as_form_id,
  Set_tempo_form_id,
  Set_grid_dims_form_id,
  Autofit_menu_id,
  Confirm_new_file_menu_id,
  Cosmetics_menu_id,
  Settings_menu_id,
  Master_volume_form_id,
  Theme_form_id,
  Set_soft_margins_form_id,
  Set_fancy_grid_dots_menu_id,
  Set_fancy_grid_rulers_menu_id,
  Midi_input_menu_id,
  File_browser_menu_id,
  Swing_form_id,
};
enum {
  Browse_type_path_id = 1,
  Browse_parent_id,
  Browse_save_here_id,
  Browse_entry_base_id = 100,
};
enum {
  Autofit_nicely_id = 1,
  Autofit_tightly_id,
};
enum {
  Confirm_new_file_reject_id = 1,
  Confirm_new_file_accept_id,
};
enum {
  Main_menu_quit = 1,
  Main_menu_controls,
  Main_menu_opers_guide,
  Main_menu_new,
  Main_menu_open,
  Main_menu_save,
  Main_menu_save_as,
  Main_menu_set_tempo,
  Main_menu_set_grid_dims,
  Main_menu_autofit_grid,
  Main_menu_about,
  Main_menu_cosmetics,
  Main_menu_settings,
  Main_menu_record,
  Main_menu_midi_input,
};

static void push_main_menu(bool recording) {
  Qmenu *qm = qmenu_create(Main_menu_id);
  qmenu_set_title(qm, "OSCA");
  qmenu_add_choice(qm, Main_menu_new, "New");
  qmenu_add_choice(qm, Main_menu_open, "Open...");
  qmenu_add_choice(qm, Main_menu_save, "Save");
  qmenu_add_choice(qm, Main_menu_save_as, "Save As...");
  qmenu_add_spacer(qm);
  qmenu_add_choice(qm, Main_menu_set_tempo, "Set BPM...");
  qmenu_add_choice(qm, Main_menu_set_grid_dims, "Set Grid Size...");
  qmenu_add_choice(qm, Main_menu_autofit_grid, "Auto-fit Grid");
  qmenu_add_spacer(qm);
  qmenu_add_choice(qm, Main_menu_record,
                   recording ? "Stop Recording" : "Start Recording");
  qmenu_add_choice(qm, Main_menu_midi_input, "MIDI Input...");
  qmenu_add_choice(qm, Main_menu_settings, "Settings...");
  qmenu_add_choice(qm, Main_menu_cosmetics, "Appearance...");
  qmenu_add_spacer(qm);
  qmenu_add_choice(qm, Main_menu_controls, "Controls...");
  qmenu_add_choice(qm, Main_menu_opers_guide, "Operators...");
  qmenu_add_choice(qm, Main_menu_about, "About OSCA...");
  qmenu_add_spacer(qm);
  qmenu_add_choice(qm, Main_menu_quit, "Quit");
  qmenu_push_to_nav(qm);
}

staticni void pop_qnav_if_main_menu(void) {
  Qblock *qb = qnav_top_block();
  if (qb && qb->tag == Qblock_type_qmenu &&
      qmenu_id(qmenu_of(qb)) == Main_menu_id)
    qnav_stack_pop();
}

static void push_confirm_new_file_menu(void) {
  Qmenu *qm = qmenu_create(Confirm_new_file_menu_id);
  qmenu_set_title(qm, "Are you sure?");
  qmenu_add_choice(qm, Confirm_new_file_reject_id, "Cancel");
  qmenu_add_choice(qm, Confirm_new_file_accept_id, "Create New File");
  qmenu_push_to_nav(qm);
}

static void push_autofit_menu(void) {
  Qmenu *qm = qmenu_create(Autofit_menu_id);
  qmenu_set_title(qm, "Auto-fit Grid");
  qmenu_add_choice(qm, Autofit_nicely_id, "Nicely");
  qmenu_add_choice(qm, Autofit_tightly_id, "Tightly");
  qmenu_push_to_nav(qm);
}

enum {
  Cosmetics_soft_margins_id = 1,
  Cosmetics_grid_dots_id,
  Cosmetics_grid_rulers_id,
  Cosmetics_theme_id,
};
static void push_cosmetics_menu(void) {
  Qmenu *qm = qmenu_create(Cosmetics_menu_id);
  qmenu_set_title(qm, "Appearance");
  qmenu_add_choice(qm, Cosmetics_soft_margins_id, "Margins...");
  qmenu_add_choice(qm, Cosmetics_grid_dots_id, "Grid dots...");
  qmenu_add_choice(qm, Cosmetics_grid_rulers_id, "Grid rulers...");
  qmenu_add_choice(qm, Cosmetics_theme_id, "Theme...");
  qmenu_push_to_nav(qm);
}
static void push_soft_margins_form(int init_y, int init_x) {
  char buff[128];
  int snres = snprintf(buff, sizeof buff, "%dx%d", init_x, init_y);
  char const *inistr = snres > 0 && (Usz)snres < sizeof buff ? buff : "2x1";
  qform_single_line_input(Set_soft_margins_form_id, "Set Margins", inistr);
}
static void push_plainorfancy_menu(int menu_id, char const *title,
                                   bool initial_fancy) {
  Qmenu *qm = qmenu_create(menu_id);
  qmenu_set_title(qm, title);
  qmenu_add_printf(qm, 1, "(%c) Fancy", initial_fancy ? '*' : ' ');
  qmenu_add_printf(qm, 2, "(%c) Plain", !initial_fancy ? '*' : ' ');
  if (!initial_fancy)
    qmenu_set_current_item(qm, 2);
  qmenu_push_to_nav(qm);
}

enum {
  Settings_dc_block = 1,
  Settings_limiter,
  Settings_wrap_math,
  Settings_signal_read,
  Settings_env_time,
  Settings_master_volume,
  Settings_swing,
  Settings_autofit_grid,
};
static void push_settings_menu(Engine_params const *p, bool clamp_read,
                               bool autofit_grid) {
  Qmenu *qm = qmenu_create(Settings_menu_id);
  qmenu_set_title(qm, "Settings");
  qmenu_add_printf(qm, Settings_dc_block, "[%c] DC-Blocker on Master",
                   p->dc_block ? '*' : ' ');
  qmenu_add_printf(qm, Settings_limiter, "[%c] Limiter on Master",
                   p->limiter ? '*' : ' ');
  qmenu_add_printf(qm, Settings_wrap_math, "[%c] Wrapped Audio Math",
                   p->wrap_math ? '*' : ' ');
  qmenu_add_printf(qm, Settings_signal_read, "Signal Read: %s",
                   clamp_read ? "Clamp" : "Shift");
  qmenu_add_printf(qm, Settings_env_time, "Env/LFO Time: %s",
                   p->env_frames ? "Frames" : "Seconds");
  qmenu_add_printf(qm, Settings_master_volume, "Master Volume: %d...",
                   (int)(p->master * 100.0f + 0.5f));
  qmenu_add_printf(qm, Settings_swing, "Swing: %d%%...", p->swing);
  qmenu_add_printf(qm, Settings_autofit_grid, "[%c] Auto-fit Grid to Window",
                   autofit_grid ? '*' : ' ');
  qmenu_push_to_nav(qm);
}

staticni void push_midi_input_menu(Midi_in *m) {
  char names[Midi_in_max_devices][128];
  int ids[Midi_in_max_devices];
  int n = midi_in_list(m, names, ids, Midi_in_max_devices);
  if (n == 0) {
    qmsg_printf_push("No MIDI Inputs", "No MIDI input devices found.");
    return;
  }
  Qmenu *qm = qmenu_create(Midi_input_menu_id);
  qmenu_set_title(qm, "MIDI Input");
  for (int i = 0; i < n; ++i)
    qmenu_add_printf(qm, ids[i] + 1, "(%c) #%d - %s",
                     ids[i] == m->device_id ? '*' : ' ', ids[i], names[i]);
  if (m->device_id >= 0)
    qmenu_set_current_item(qm, m->device_id + 1);
  qmenu_push_to_nav(qm);
}

static void push_about_msg(void) {
  // clang-format off
  static char const* logo[] = {
  "lqqqk|lqqqq|lqqqk|lqqqk",
  "x   x|mqqqk|x    |lqqqu",
  "mqqqj|qqqqj|mqqqj|m   j",
  };
  static char const* footer =
  "Live Synthesis Environment";
  // clang-format on
  int rows = (int)ORCA_ARRAY_COUNTOF(logo);
  int cols = (int)strlen(logo[0]);
  int hpad = 5, tpad = 2, bpad = 2;
  int sep = 1;
  int footer_len = (int)strlen(footer);
  int width = footer_len;
  if (cols > width)
    width = cols;
  width += hpad * 2;
  int logo_left_pad = (width - cols) / 2;
  int footer_left_pad = (width - footer_len) / 2;
  Qmsg *qm = qmsg_push(tpad + rows + sep + 1 + bpad, width);
  WINDOW *w = qmsg_window(qm);
  for (int row = 0; row < rows; ++row) {
    wmove(w, row + tpad, logo_left_pad);
    wattrset(w, A_BOLD);
    for (int col = 0; col < cols; ++col) {
      char c = logo[row][col];
      chtype ch;
      switch (c) {
      case ' ':
        ch = (chtype)' ';
        break;
      case '|':
        ch = ACS_VLINE | (chtype)fg_bg(C_black, C_natural) | A_BOLD;
        break;
      case 'l':
        ch = ACS_ULCORNER | A_BOLD;
        break;
      case 'k':
        ch = ACS_URCORNER | A_BOLD;
        break;
      case 'm':
        ch = ACS_LLCORNER | A_BOLD;
        break;
      case 'j':
        ch = ACS_LRCORNER | A_BOLD;
        break;
      case 'q':
        ch = ACS_HLINE | A_BOLD;
        break;
      case 'x':
        ch = ACS_VLINE | A_BOLD;
        break;
      case 'u':
        ch = ACS_RTEE | A_BOLD;
        break;
      default:
        ch = (chtype)c | A_BOLD;
        break;
      }
      waddch(w, ch);
    }
  }
  wattrset(w, A_DIM);
  wmove(w, tpad + rows + sep, footer_left_pad);
  waddstr(w, footer);
}

static void push_controls_msg(void) {
  struct Ctrl_item {
    char const *input;
    char const *desc;
  };
  static struct Ctrl_item items[] = {
      {"Ctrl+Q", "Quit"},
      {"Arrow Keys", "Move Cursor"},
      {"Ctrl+D or F1", "Open Main Menu"},
      {"0-9, A-Z, a-z,", "Insert Character"},
      {"! & # *", NULL},
      {"Spacebar", "Play/Pause"},
      {"Ctrl+Z or Ctrl+U", "Undo"},
      {"Ctrl+X", "Cut"},
      {"Ctrl+C", "Copy"},
      {"Ctrl+V", "Paste"},
      {"Ctrl+S", "Save"},
      {"Ctrl+F", "Frame Step Forward"},
      {"Ctrl+R", "Reset Frame Number"},
      {"Ctrl+W", "Start/Stop Recording"},
      {"Ctrl+I or Insert", "Append/Overwrite Mode"},
      {"' (quote)", "Rectangle Selection Mode"},
      {"Shift+Arrow Keys", "Adjust Rectangle Selection"},
      {"Alt+Arrow Keys", "Slide Selection"},
      {"` (grave) or ~", "Slide Selection Mode"},
      {"Escape", "Return to Normal Mode or Deselect"},
      {"( ) _ + [ ] { }", "Adjust Grid Size and Rulers"},
      {"< and >", "Adjust BPM"},
      {"Alt+Shift+< >", "Adjust Swing (50-75%)"},
      {"- and =", "Adjust Master Volume"},
      {"?", "Controls (this message)"},
  };
  int w_input = 0;
  int w_desc = 0;
  for (Usz i = 0; i < ORCA_ARRAY_COUNTOF(items); ++i) {
    if (items[i].input) {
      int wl = (int)strlen(items[i].input);
      if (wl > w_input)
        w_input = wl;
    }
    if (items[i].desc) {
      int wr = (int)strlen(items[i].desc);
      if (wr > w_desc)
        w_desc = wr;
    }
  }
  int mid_pad = 2;
  int total_width = 1 + w_input + mid_pad + w_desc + 1;
  Qmsg *qm = qmsg_push(ORCA_ARRAY_COUNTOF(items), total_width);
  qmsg_set_title(qm, "Controls");
  WINDOW *w = qmsg_window(qm);
  for (int i = 0; i < (int)ORCA_ARRAY_COUNTOF(items); ++i) {
    if (items[i].input) {
      wmove(w, i, 1 + w_input - (int)strlen(items[i].input));
      waddstr(w, items[i].input);
    }
    if (items[i].desc) {
      wmove(w, i, 1 + w_input + mid_pad);
      waddstr(w, items[i].desc);
    }
  }
}

static void push_opers_guide_msg(void) {
  struct Guide_item {
    char glyph;
    char const *desc;
  };
  static struct Guide_item items[] = {
      {'A', "Add. On signals: mix or offset."},
      {'B', "Subtract. On signals: a minus b."},
      {'C', "Outputs modulo of frame."},
      {'D', "Bangs on modulo of frame."},
      {'E', "Moves eastward, or bangs."},
      {'F', "Bangs if inputs are equal."},
      {'G', "Writes operands with offset."},
      {'H', "Halts southward operand."},
      {'I', "Increments southward operand."},
      {'J', "Carries northward glyph or signal."},
      {'K', "Filter: in(left/top) type cut res."},
      {'L', "Lesser. On signals: clipper."},
      {'M', "Multiply. On signals: VCA, ring mod."},
      {'N', "Noise: color."},
      {'O', "Oscillator: wave oct note fm shape."},
      {'P', "Writes eastward operand."},
      {'Q', "Reads operands with offset."},
      {'R', "Outputs random value."},
      {'S', "LFO: wave rate shape."},
      {'T', "Reads eastward operand."},
      {'U', "Bangs on Euclidean rhythm."},
      {'V', "Reads and writes variable."},
      {'W', "Envelope: bang left/top, atk dec sus rel."},
      {'X', "Effect: in(left/top) type time size fb mix cut."},
      {'Y', "Carries westward glyph or signal."},
      {'Z', "Lerp. On signals: slew."},
      {'*', "Bangs neighboring operands."},
      {'#', "Halts line."},
      {'&', "MIDI reader: aspect (p g v) chan."},
      {'!', "Speaker: reads left/top, pan level."},
  };
  int w_desc = 0;
  for (Usz i = 0; i < ORCA_ARRAY_COUNTOF(items); ++i) {
    int wr = (int)strlen(items[i].desc);
    if (wr > w_desc)
      w_desc = wr;
  }
  int left_pad = 1, mid_pad = 1, right_pad = 1;
  int total_width = left_pad + 1 + mid_pad + w_desc + right_pad;
  Qmsg *qm = qmsg_push(ORCA_ARRAY_COUNTOF(items), total_width);
  qmsg_set_title(qm, "Operators");
  WINDOW *w = qmsg_window(qm);
  for (int i = 0; i < (int)ORCA_ARRAY_COUNTOF(items); ++i) {
    wmove(w, i, left_pad);
    waddch(w, (chtype)items[i].glyph | A_bold);
    wmove(w, i, left_pad + 1 + mid_pad);
    wattrset(w, A_normal);
    waddstr(w, items[i].desc);
  }
}
static void push_open_form(char const *initial) {
  qform_single_line_input(Open_form_id, "Open", initial);
}
staticni bool try_save_with_msg(Field *field, oso const *str) {
  if (!osolen(str))
    return false;
  bool ok = hacky_try_save(field, osoc(str));
  if (ok) {
    Qmsg *qm = qmsg_printf_push(NULL, "Saved to:\n%s", osoc(str));
    qmsg_set_dismiss_mode(qm, Qmsg_dismiss_mode_passthrough);
  } else {
    qmsg_printf_push("Error Saving File", "Unable to save file to:\n%s",
                     osoc(str));
  }
  return ok;
}
static void push_save_as_form(char const *initial) {
  qform_single_line_input(Save_as_form_id, "Save As (name or path)", initial);
}
static void push_set_tempo_form(Usz initial) {
  char buff[64];
  int snres = snprintf(buff, sizeof buff, "%lu", (unsigned long)initial);
  char const *inistr = snres > 0 && (Usz)snres < sizeof buff ? buff : "120";
  qform_single_line_input(Set_tempo_form_id, "Set BPM", inistr);
}
static void push_set_grid_dims_form(Usz init_height, Usz init_width) {
  char buff[128];
  int snres = snprintf(buff, sizeof buff, "%lux%lu", (unsigned long)init_width,
                       (unsigned long)init_height);
  char const *inistr = snres > 0 && (Usz)snres < sizeof buff ? buff : "57x25";
  qform_single_line_input(Set_grid_dims_form_id, "Set Grid Size", inistr);
}
static void push_master_volume_form(float master) {
  char buff[32];
  snprintf(buff, sizeof buff, "%d", (int)(master * 100.0f + 0.5f));
  qform_single_line_input(Master_volume_form_id, "Master Volume (0-100)", buff);
}
static void push_swing_form(int swing) {
  char buff[32];
  snprintf(buff, sizeof buff, "%d", swing);
  qform_single_line_input(Swing_form_id, "Swing % (50 = straight, 75 max)",
                          buff);
}
static void push_theme_form(char const *initial) {
  qform_single_line_input(Theme_form_id, "Theme .svg (empty = default)",
                          initial);
}

staticni bool read_int(char const *str, int *out) {
  int a;
  int res = sscanf(str, "%d", &a);
  if (res != 1)
    return false;
  *out = a;
  return true;
}

staticni bool read_nxn_or_n(char const *str, int *out_a, int *out_b) {
  int a, b;
  int res = sscanf(str, "%dx%d", &a, &b);
  if (res == EOF)
    return false;
  if (res == 1) {
    *out_a = a;
    *out_b = a;
    return true;
  }
  if (res == 2) {
    *out_a = a;
    *out_b = b;
    return true;
  }
  return false;
}

typedef enum {
  Brackpaste_seq_none = 0,
  Brackpaste_seq_begin,
  Brackpaste_seq_end,
} Brackpaste_seq;

staticni Brackpaste_seq brackpaste_seq_getungetch(WINDOW *win) {
  int chs[5], n = 0, begorend; // clang-format off
  if ((chs[n++] = wgetch(win)) != '[') goto unwind;
  if ((chs[n++] = wgetch(win)) != '2') goto unwind;
  if ((chs[n++] = wgetch(win)) != '0') goto unwind;
  chs[n++] = begorend = wgetch(win);
  if (begorend != '0' && begorend != '1') goto unwind;
  if ((chs[n++] = wgetch(win)) != '~') goto unwind;
  return begorend == '0' ? Brackpaste_seq_begin : Brackpaste_seq_end;
unwind:
  while (n > 0) ungetch(chs[--n]);
  return Brackpaste_seq_none; // clang-format on
}

#ifdef PDCURSES
static bool is_paste_char(int k) {
  return (k >= 32 && k < 127) || k == '\r' || k == '\n' || k == '\t' ||
         k == KEY_ENTER;
}

static void burst_push(int **buf, Usz *cap, Usz *n, int k) {
  if (*n == *cap) {
    Usz nc = *cap ? *cap * 2 : 256;
    int *nb = (int *)realloc(*buf, nc * sizeof(int));
    if (!nb)
      return;
    *buf = nb;
    *cap = nc;
  }
  (*buf)[(*n)++] = k;
}

// Write pasted text as a block at the cursor (same rules as Orca-c's
// bracketed paste: spaces skip a cell, invalid glyphs become '.').
staticni void paste_burst(Ged *a, int const *chs, Usz n) {
  undo_history_push(&a->undo_hist, &a->field, a->tick_num);
  Usz y0 = a->ged_cursor.y, x0 = a->ged_cursor.x;
  Usz y = y0, x = x0, max_y = y0, max_x = x0;
  for (Usz i = 0; i < n; ++i) {
    int k = chs[i];
    if (k == '\n' && i > 0 && chs[i - 1] == '\r')
      continue; // CRLF = one line break
    if (k == '\r' || k == '\n' || k == KEY_ENTER) {
      x = x0;
      ++y;
      continue;
    }
    if (k != ' ' && y < a->field.height && x < a->field.width) {
      Glyph g = orca_is_valid_glyph((Glyph)k) ? (Glyph)k : '.';
      gbuffer_poke(a->field.buffer, a->field.height, a->field.width, y, x, g);
      if (y > max_y)
        max_y = y;
      if (x > max_x)
        max_x = x;
    }
    ++x;
  }
  a->ged_cursor.h = max_y - y0 + 1;
  a->ged_cursor.w = max_x - x0 + 1;
  a->needs_remarking = true;
  a->is_draw_dirty = true;
}
#endif

staticni void try_send_to_gui_clipboard(Ged const *a,
                                        bool *io_use_gui_clipboard) {
  if (!*io_use_gui_clipboard)
    return;
  Usz cb_h = a->clipboard_field.height, cb_w = a->clipboard_field.width;
  if (cb_h < 1 || cb_w < 1)
    return;
  Cboard_error cberr =
      cboard_copy(a->clipboard_field.buffer, cb_h, cb_w, 0, 0, cb_h, cb_w);
  if (cberr)
    *io_use_gui_clipboard = false;
}

//////// Config (osca.conf)

static char const *const conf_file_name = "osca.conf";
#define CONFOPT_STRING(x) #x,
#define CONFOPT_ENUM(x) Confopt_##x,
#define CONFOPTS(_)                                                            \
  _(midi_input_device)                                                         \
  _(margins)                                                                   \
  _(grid_dot_type)                                                             \
  _(grid_ruler_type)                                                           \
  _(dc_blocker)                                                                \
  _(limiter)                                                                   \
  _(wrapped_audio_math)                                                        \
  _(signal_read)                                                               \
  _(env_time)                                                                  \
  _(master_volume)                                                             \
  _(swing)                                                                     \
  _(autofit_grid)                                                              \
  _(theme)
char const *const confopts[] = {CONFOPTS(CONFOPT_STRING)};
enum { Confoptslen = ORCA_ARRAY_COUNTOF(confopts) };
enum { CONFOPTS(CONFOPT_ENUM) };
#undef CONFOPTS
#undef CONFOPT_STRING
#undef CONFOPT_ENUM

char const *const prefval_plain = "plain";
char const *const prefval_fancy = "fancy";

staticni bool plainorfancy(char const *val, bool *out) {
  if (strcmp(val, prefval_plain) == 0) {
    *out = false;
    return true;
  }
  if (strcmp(val, prefval_fancy) == 0) {
    *out = true;
    return true;
  }
  return false;
}

staticni bool conf_read_boolish(char const *val, bool *out) {
  static char const *const trues[] = {"1", "true", "yes"};
  static char const *const falses[] = {"0", "false", "no"};
  for (Usz i = 0; i < ORCA_ARRAY_COUNTOF(trues); i++) {
    if (strcmp(val, trues[i]) != 0)
      continue;
    *out = true;
    return true;
  }
  for (Usz i = 0; i < ORCA_ARRAY_COUNTOF(falses); i++) {
    if (strcmp(val, falses[i]) != 0)
      continue;
    *out = false;
    return true;
  }
  return false;
}

typedef struct {
  Ged ged;
  oso *file_name;
  oso *theme_path;
  oso *midi_device_name;
  int undo_history_limit;
  int softmargin_y, softmargin_x;
  int hardmargin_y, hardmargin_x;
  bool use_gui_cboard;
  bool strict_timing;
  bool fancy_grid_dots, fancy_grid_rulers;
  bool autofit_grid; // grid follows window resizes
  // File browser (Open / Save As)
  oso *browse_dir;
  Dir_entry *browse_ents;
  int browse_n;
  bool browse_saving;
} Tui;

staticni void print_loading_message(char const *s) {
  Usz len = strlen(s);
  if (len > INT_MAX)
    return;
  int h, w;
  getmaxyx(stdscr, h, w);
  int y = h / 2;
  int x = (int)len < w ? (w - (int)len) / 2 : 0;
  werase(stdscr);
  wmove(stdscr, y, x);
  waddstr(stdscr, s);
  refresh();
}

staticni bool tui_apply_theme(Tui *t, bool show_errors) {
  if (osolen(t->theme_path) == 0) {
    term_util_set_theme(false, NULL);
    t->ged.is_draw_dirty = true;
    return true;
  }
  Theme th;
  if (!theme_load_svg(osoc(t->theme_path), &th)) {
    if (show_errors)
      qmsg_printf_push("Theme Error", "Couldn't read a theme from:\n%s",
                       osoc(t->theme_path));
    return false;
  }
  unsigned int rgb[9];
  for (int i = 0; i < 9; ++i)
    rgb[i] = th.rgb[i];
  if (!term_util_set_theme(true, rgb)) {
    if (show_errors)
      qmsg_printf_push("Theme Error",
                       "This terminal can't change its colours.");
    return false;
  }
  wbkgd(stdscr, (chtype)Cdef_normal);
  clearok(stdscr, TRUE);
  t->ged.is_draw_dirty = true;
  return true;
}

staticni void tui_load_conf(Tui *t) {
  Ezconf_r ez;
  for (ezconf_r_start(&ez, conf_file_name);
       ezconf_r_step(&ez, confopts, Confoptslen);) {
    bool b;
    switch (ez.index) {
    case Confopt_midi_input_device:
      osoput(&t->midi_device_name, ez.value);
      break;
    case Confopt_margins: {
      int softmargin_y, softmargin_x;
      if (read_nxn_or_n(ez.value, &softmargin_x, &softmargin_y) &&
          softmargin_y >= 0 && softmargin_x >= 0) {
        t->softmargin_y = softmargin_y;
        t->softmargin_x = softmargin_x;
      }
      break;
    }
    case Confopt_grid_dot_type:
      plainorfancy(ez.value, &t->fancy_grid_dots);
      break;
    case Confopt_grid_ruler_type:
      plainorfancy(ez.value, &t->fancy_grid_rulers);
      break;
    case Confopt_dc_blocker:
      if (conf_read_boolish(ez.value, &b))
        t->ged.params.dc_block = b;
      break;
    case Confopt_limiter:
      if (conf_read_boolish(ez.value, &b))
        t->ged.params.limiter = b;
      break;
    case Confopt_wrapped_audio_math:
      if (conf_read_boolish(ez.value, &b))
        t->ged.params.wrap_math = b;
      break;
    case Confopt_signal_read:
      t->ged.clamp_read = strcmp(ez.value, "clamp") == 0;
      break;
    case Confopt_env_time:
      t->ged.params.env_frames = strcmp(ez.value, "frames") == 0;
      break;
    case Confopt_master_volume: {
      int v;
      if (read_int(ez.value, &v) && v >= 0 && v <= 100)
        t->ged.params.master = (float)v / 100.0f;
      break;
    }
    case Confopt_swing: {
      int v;
      if (read_int(ez.value, &v) && v >= 50 && v <= 75)
        t->ged.params.swing = v;
      break;
    }
    case Confopt_autofit_grid:
      if (conf_read_boolish(ez.value, &b))
        t->autofit_grid = b;
      break;
    case Confopt_theme:
      osoput(&t->theme_path, ez.value);
      break;
    }
  }
}

staticni void tui_save_prefs(Tui *t) {
  Ezconf_opt optsbuff[Confoptslen];
  Ezconf_w ez;
  ezconf_w_start(&ez, optsbuff, ORCA_ARRAY_COUNTOF(optsbuff), conf_file_name);
  for (int i = 0; i < Confoptslen; i++)
    ezconf_w_addopt(&ez, confopts[i], i);
  Ged *g = &t->ged;
  while (ezconf_w_step(&ez)) {
    switch (ez.optid) {
    case Confopt_midi_input_device:
      if (g->midi.device_id >= 0)
        fputs(g->midi.device_name, ez.file);
      break;
    case Confopt_margins:
      fprintf(ez.file, "%dx%d", t->softmargin_x, t->softmargin_y);
      break;
    case Confopt_grid_dot_type:
      fputs(t->fancy_grid_dots ? prefval_fancy : prefval_plain, ez.file);
      break;
    case Confopt_grid_ruler_type:
      fputs(t->fancy_grid_rulers ? prefval_fancy : prefval_plain, ez.file);
      break;
    case Confopt_dc_blocker:
      fputc(g->params.dc_block ? '1' : '0', ez.file);
      break;
    case Confopt_limiter:
      fputc(g->params.limiter ? '1' : '0', ez.file);
      break;
    case Confopt_wrapped_audio_math:
      fputc(g->params.wrap_math ? '1' : '0', ez.file);
      break;
    case Confopt_signal_read:
      fputs(g->clamp_read ? "clamp" : "shift", ez.file);
      break;
    case Confopt_env_time:
      fputs(g->params.env_frames ? "frames" : "seconds", ez.file);
      break;
    case Confopt_master_volume:
      fprintf(ez.file, "%d", (int)(g->params.master * 100.0f + 0.5f));
      break;
    case Confopt_swing:
      fprintf(ez.file, "%d", g->params.swing);
      break;
    case Confopt_autofit_grid:
      fputs(t->autofit_grid ? "1" : "0", ez.file);
      break;
    case Confopt_theme:
      if (osolen(t->theme_path))
        fputs(osoc(t->theme_path), ez.file);
      break;
    }
  }
  if (ez.error) {
    char const *msg = ezconf_w_errorstring(ez.error);
    qmsg_printf_push("Config Error",
                     "Error when writing configuration file:\n%s", msg);
  }
}

staticni bool tui_suggest_nice_grid_size(Tui *t, int win_h, int win_w,
                                         Usz *out_grid_h, Usz *out_grid_w) {
  int softmargin_y = t->softmargin_y, softmargin_x = t->softmargin_x;
  int ruler_spacing_y = (int)t->ged.ruler_spacing_y,
      ruler_spacing_x = (int)t->ged.ruler_spacing_x;
  if (win_h < 1 || win_w < 1 || softmargin_y < 0 || softmargin_x < 0 ||
      ruler_spacing_y < 1 || ruler_spacing_x < 1)
    return false;
  int h = (win_h - softmargin_y - Hud_height - 1) / ruler_spacing_y;
  h *= ruler_spacing_y;
  int w = (win_w - softmargin_x * 2 - 1) / ruler_spacing_x;
  w *= ruler_spacing_x;
  if (h < ruler_spacing_y)
    h = ruler_spacing_y;
  if (w < ruler_spacing_x)
    w = ruler_spacing_x;
  h++;
  w++;
  if (h >= ORCA_Y_MAX || w >= ORCA_X_MAX)
    return false;
  *out_grid_h = (Usz)h;
  *out_grid_w = (Usz)w;
  return true;
}

staticni bool tui_suggest_tight_grid_size(Tui *t, int win_h, int win_w,
                                          Usz *out_grid_h, Usz *out_grid_w) {
  int softmargin_y = t->softmargin_y, softmargin_x = t->softmargin_x;
  if (win_h < 1 || win_w < 1 || softmargin_y < 0 || softmargin_x < 0)
    return false;
  int h = win_h - softmargin_y - Hud_height;
  int w = win_w - softmargin_x * 2;
  if (h < 1 || w < 1 || h >= ORCA_Y_MAX || w >= ORCA_X_MAX)
    return false;
  *out_grid_h = (Usz)h;
  *out_grid_w = (Usz)w;
  return true;
}

staticni void plainorfancy_menu_was_picked(Tui *t, int picked_id,
                                           bool *p_is_fancy) {
  bool is_fancy = picked_id == 1; // 1 -> fancy, 2 -> plain
  qnav_stack_pop();
  if (is_fancy == *p_is_fancy)
    return;
  *p_is_fancy = is_fancy;
  tui_save_prefs(t);
  t->ged.is_draw_dirty = true;
}


// Auto-fit: when the window is resized, the grid grows or shrinks to fill it
// (like Ctrl+D > Auto-fit Grid > Nicely), but never smaller than the patch:
// it keeps every non-empty cell. These resizes stay out of undo.
staticni void tui_autofit_to_window(Tui *t) {
  Usz fit_h, fit_w;
  if (!tui_suggest_nice_grid_size(t, t->ged.win_h, t->ged.win_w, &fit_h,
                                  &fit_w))
    return;
  Field *f = &t->ged.field;
  Usz need_h = 1, need_w = 1;
  for (Usz y = 0; y < f->height; ++y)
    for (Usz x = 0; x < f->width; ++x)
      if (f->buffer[y * f->width + x] != '.') {
        if (y + 1 > need_h)
          need_h = y + 1;
        if (x + 1 > need_w)
          need_w = x + 1;
      }
  if (fit_h < need_h)
    fit_h = need_h;
  if (fit_w < need_w)
    fit_w = need_w;
  if (fit_h == f->height && fit_w == f->width)
    return;
  ged_resize_grid(f, &t->ged.mbuf_r, fit_h, fit_w, t->ged.tick_num,
                  &t->ged.scratch_field, NULL, &t->ged.ged_cursor);
  ged_update_internal_geometry(&t->ged);
  t->ged.needs_remarking = true;
  t->ged.is_draw_dirty = true;
  ged_make_cursor_visible(&t->ged);
}

staticni void tui_adjust_term_size(Tui *t, WINDOW **cont_window) {
  int term_h, term_w;
  getmaxyx(stdscr, term_h, term_w);
  assert(term_h >= 0 && term_w >= 0);
  int content_y = 0, content_x = 0;
  int content_h = term_h, content_w = term_w;
  if (t->hardmargin_y > 0 && term_h > t->hardmargin_y * 2 + 2) {
    content_y += t->hardmargin_y;
    content_h -= t->hardmargin_y * 2;
  }
  if (t->hardmargin_x > 0 && term_w > t->hardmargin_x * 2 + 2) {
    content_x += t->hardmargin_x;
    content_w -= t->hardmargin_x * 2;
  }
  bool remake_window = true;
  if (*cont_window) {
    int cwin_y, cwin_x, cwin_h, cwin_w;
    getbegyx(*cont_window, cwin_y, cwin_x);
    getmaxyx(*cont_window, cwin_h, cwin_w);
    remake_window = cwin_y != content_y || cwin_x != content_x ||
                    cwin_h != content_h || cwin_w != content_w;
  }
  if (remake_window) {
    if (*cont_window)
      delwin(*cont_window);
    wclear(stdscr);
    *cont_window = derwin(stdscr, content_h, content_w, content_y, content_x);
    wbkgd(*cont_window, (chtype)Cdef_normal);
    t->ged.is_draw_dirty = true;
  }
  ged_set_window_size(&t->ged, content_h, content_w, t->softmargin_y,
                      t->softmargin_x);
}


// Loads a grid file into the editor. Shows an error and returns false if it
// can't be read.
staticni bool tui_load_file(Tui *t, char const *path) {
  bool added_hist =
      undo_history_push(&t->ged.undo_hist, &t->ged.field, t->ged.tick_num);
  Field_load_error fle = field_load_file(path, &t->ged.field);
  if (fle != Field_load_error_ok) {
    if (added_hist)
      undo_history_pop(&t->ged.undo_hist, &t->ged.field, &t->ged.tick_num);
    qmsg_printf_push("Error Loading File", "%s:\n%s", path,
                     field_load_error_string(fle));
    return false;
  }
  osoput(&t->file_name, path);
  mbuf_reusable_ensure_size(&t->ged.mbuf_r, t->ged.field.height,
                            t->ged.field.width);
  ged_cursor_confine(&t->ged.ged_cursor, t->ged.field.height,
                     t->ged.field.width);
  ged_update_internal_geometry(&t->ged);
  ged_make_cursor_visible(&t->ged);
  t->ged.needs_remarking = true;
  t->ged.is_draw_dirty = true;
  return true;
}

static bool browse_shows_file(char const *name) {
  char const *dot = strrchr(name, '.');
  if (!dot)
    return false;
  return strcmp(dot, ".osca") == 0 || strcmp(dot, ".orca") == 0;
}

// File browser: folders and .osca/.orca files in `t->browse_dir`.
// Arrows + Enter to move; Esc to close.
staticni void push_file_browser(Tui *t, bool saving) {
  if (!t->browse_dir)
    dir_of_path(osoc(t->file_name) ? osoc(t->file_name) : "", &t->browse_dir);
  if (t->browse_ents)
    dir_list_free(t->browse_ents, t->browse_n);
  t->browse_ents = NULL;
  t->browse_n = dir_list(osoc(t->browse_dir), &t->browse_ents);
  t->browse_saving = saving;
  Qmenu *qm = qmenu_create(File_browser_menu_id);
  // Title: the folder, trimmed from the left to fit.
  static char title[72];
  char const *d = osoc(t->browse_dir);
  size_t dl = strlen(d);
  snprintf(title, sizeof title, "%s %s%s", saving ? "Save in" : "Open from",
           dl > 50 ? "..." : "", dl > 50 ? d + dl - 47 : d);
  qmenu_set_title(qm, title);
  if (saving)
    qmenu_add_choice(qm, Browse_save_here_id, "[ Save in this folder... ]");
  else
    qmenu_add_choice(qm, Browse_type_path_id, "[ Type a path... ]");
  qmenu_add_choice(qm, Browse_parent_id, "../");
  if (t->browse_n < 0) {
    qmenu_add_spacer(qm);
  } else {
    for (int i = 0; i < t->browse_n; ++i) {
      Dir_entry const *e = &t->browse_ents[i];
      if (e->is_dir)
        qmenu_add_printf(qm, Browse_entry_base_id + i, "%s/", e->name);
      else if (browse_shows_file(e->name))
        qmenu_add_printf(qm, Browse_entry_base_id + i, "%s", e->name);
    }
  }
  qmenu_set_current_item(qm, t->browse_n > 0 ? Browse_parent_id : 1);
  qmenu_push_to_nav(qm);
}

// Handles a pick in the file browser.
staticni void file_browser_picked(Tui *t, int id) {
  bool saving = t->browse_saving;
  if (id == Browse_type_path_id) {
    qnav_stack_pop();
    push_open_form(osoc(t->file_name));
    return;
  }
  if (id == Browse_save_here_id) {
    qnav_stack_pop();
    oso *init = NULL;
    dir_join(&init, osoc(t->browse_dir), "");
    push_save_as_form(osoc(init));
    osofree(init);
    return;
  }
  if (id == Browse_parent_id) {
    dir_parent(&t->browse_dir);
    qnav_stack_pop();
    push_file_browser(t, saving);
    return;
  }
  int i = id - Browse_entry_base_id;
  if (i < 0 || i >= t->browse_n)
    return;
  Dir_entry const *e = &t->browse_ents[i];
  oso *full = NULL;
  dir_join(&full, osoc(t->browse_dir), e->name);
  if (e->is_dir) {
    osoputoso(&t->browse_dir, full);
    qnav_stack_pop();
    push_file_browser(t, saving);
  } else if (saving) {
    // Existing file: confirm (or edit) the name in the Save As box.
    qnav_stack_pop();
    push_save_as_form(osoc(full));
  } else if (tui_load_file(t, osoc(full))) {
    qnav_stack_pop();
    pop_qnav_if_main_menu();
  }
  osofree(full);
}

static void tui_try_save(Tui *t) {
  if (osolen(t->file_name) > 0)
    try_save_with_msg(&t->ged.field, t->file_name);
  else
    push_file_browser(t, true);
}

static void refresh_settings_menu(Tui *t, int item) {
  qnav_stack_pop();
  push_settings_menu(&t->ged.params, t->ged.clamp_read, t->autofit_grid);
  qmenu_set_current_item(qmenu_of(qnav_top_block()), item);
  ged_push_params(&t->ged);
  tui_save_prefs(t);
}

typedef enum {
  Tui_menus_nothing = 0,
  Tui_menus_quit,
  Tui_menus_consumed_input,
} Tui_menus_result;

staticni Tui_menus_result tui_drive_menus(Tui *t, int key) {
  Qblock *qb = qnav_top_block();
  if (!qb)
    return Tui_menus_nothing;
  if (key == CTRL_PLUS('q'))
    return Tui_menus_quit;
  switch (qb->tag) {
  case Qblock_type_qmsg: {
    Qmsg *qm = qmsg_of(qb);
    Qmsg_action act;
    if (qmsg_drive(qm, key, &act)) {
      if (act.dismiss)
        qnav_stack_pop();
      if (act.passthrough)
        return Tui_menus_nothing;
    }
    break;
  }
  case Qblock_type_qmenu: {
    Qmenu *qm = qmenu_of(qb);
    Qmenu_action act;
    if (qmenu_id(qm) == Main_menu_id &&
        (key == CTRL_PLUS('d') || key == KEY_F(1))) {
      qnav_stack_pop();
      break;
    }
    if (!qmenu_drive(qm, key, &act))
      break;
    switch (act.any.type) {
    case Qmenu_action_type_canceled:
      qnav_stack_pop();
      break;
    case Qmenu_action_type_picked:
      switch (qmenu_id(qm)) {
      case File_browser_menu_id:
        file_browser_picked(t, act.picked.id);
        break;
      case Main_menu_id:
        switch (act.picked.id) {
        case Main_menu_quit:
          return Tui_menus_quit;
        case Main_menu_cosmetics:
          push_cosmetics_menu();
          break;
        case Main_menu_settings:
          push_settings_menu(&t->ged.params, t->ged.clamp_read, t->autofit_grid);
          break;
        case Main_menu_record:
          qnav_stack_pop();
          ged_toggle_recording(&t->ged);
          break;
        case Main_menu_midi_input:
          push_midi_input_menu(&t->ged.midi);
          break;
        case Main_menu_controls:
          push_controls_msg();
          break;
        case Main_menu_opers_guide:
          push_opers_guide_msg();
          break;
        case Main_menu_about:
          push_about_msg();
          break;
        case Main_menu_new:
          push_confirm_new_file_menu();
          break;
        case Main_menu_open:
          push_file_browser(t, false);
          break;
        case Main_menu_save:
          tui_try_save(t);
          break;
        case Main_menu_save_as:
          push_file_browser(t, true);
          break;
        case Main_menu_set_tempo:
          push_set_tempo_form(t->ged.bpm);
          break;
        case Main_menu_set_grid_dims:
          push_set_grid_dims_form(t->ged.field.height, t->ged.field.width);
          break;
        case Main_menu_autofit_grid:
          push_autofit_menu();
          break;
        }
        break;
      case Autofit_menu_id: {
        Usz new_field_h, new_field_w;
        bool did_get_ok_size = false;
        switch (act.picked.id) {
        case Autofit_nicely_id:
          did_get_ok_size = tui_suggest_nice_grid_size(
              t, t->ged.win_h, t->ged.win_w, &new_field_h, &new_field_w);
          break;
        case Autofit_tightly_id:
          did_get_ok_size = tui_suggest_tight_grid_size(
              t, t->ged.win_h, t->ged.win_w, &new_field_h, &new_field_w);
          break;
        }
        if (did_get_ok_size) {
          ged_resize_grid(&t->ged.field, &t->ged.mbuf_r, new_field_h,
                          new_field_w, t->ged.tick_num, &t->ged.scratch_field,
                          &t->ged.undo_hist, &t->ged.ged_cursor);
          ged_update_internal_geometry(&t->ged);
          t->ged.needs_remarking = true;
          t->ged.is_draw_dirty = true;
          ged_make_cursor_visible(&t->ged);
        }
        qnav_stack_pop();
        pop_qnav_if_main_menu();
        break;
      }
      case Confirm_new_file_menu_id:
        switch (act.picked.id) {
        case Confirm_new_file_reject_id:
          qnav_stack_pop();
          break;
        case Confirm_new_file_accept_id: {
          Usz new_field_h, new_field_w;
          if (tui_suggest_nice_grid_size(t, t->ged.win_h, t->ged.win_w,
                                         &new_field_h, &new_field_w)) {
            undo_history_push(&t->ged.undo_hist, &t->ged.field,
                              t->ged.tick_num);
            field_resize_raw(&t->ged.field, new_field_h, new_field_w);
            memset(t->ged.field.buffer, '.',
                   new_field_h * new_field_w * sizeof(Glyph));
            ged_cursor_confine(&t->ged.ged_cursor, new_field_h, new_field_w);
            mbuf_reusable_ensure_size(&t->ged.mbuf_r, new_field_h, new_field_w);
            ged_update_internal_geometry(&t->ged);
            ged_make_cursor_visible(&t->ged);
            t->ged.needs_remarking = true;
            t->ged.is_draw_dirty = true;
            osoclear(&t->file_name);
            qnav_stack_pop();
            pop_qnav_if_main_menu();
          }
          break;
        }
        }
        break;
      case Cosmetics_menu_id:
        switch (act.picked.id) {
        case Cosmetics_soft_margins_id:
          push_soft_margins_form(t->softmargin_y, t->softmargin_x);
          break;
        case Cosmetics_grid_dots_id:
          push_plainorfancy_menu(Set_fancy_grid_dots_menu_id, "Grid Dots",
                                 t->fancy_grid_dots);
          break;
        case Cosmetics_grid_rulers_id:
          push_plainorfancy_menu(Set_fancy_grid_rulers_menu_id, "Grid Rulers",
                                 t->fancy_grid_rulers);
          break;
        case Cosmetics_theme_id:
          push_theme_form(osoc(t->theme_path));
          break;
        }
        break;
      case Settings_menu_id: {
        Engine_params *p = &t->ged.params;
        switch (act.picked.id) {
        case Settings_dc_block:
          p->dc_block = !p->dc_block;
          refresh_settings_menu(t, act.picked.id);
          break;
        case Settings_limiter:
          p->limiter = !p->limiter;
          refresh_settings_menu(t, act.picked.id);
          break;
        case Settings_wrap_math:
          p->wrap_math = !p->wrap_math;
          refresh_settings_menu(t, act.picked.id);
          break;
        case Settings_signal_read:
          t->ged.clamp_read = !t->ged.clamp_read;
          t->ged.needs_remarking = true;
          refresh_settings_menu(t, act.picked.id);
          break;
        case Settings_env_time:
          p->env_frames = !p->env_frames;
          refresh_settings_menu(t, act.picked.id);
          break;
        case Settings_master_volume:
          push_master_volume_form(p->master);
          break;
        case Settings_swing:
          push_swing_form(p->swing);
          break;
        case Settings_autofit_grid:
          t->autofit_grid = !t->autofit_grid;
          if (t->autofit_grid)
            tui_autofit_to_window(t);
          refresh_settings_menu(t, act.picked.id);
          break;
        }
        break;
      }
      case Set_fancy_grid_dots_menu_id:
        plainorfancy_menu_was_picked(t, act.picked.id, &t->fancy_grid_dots);
        break;
      case Set_fancy_grid_rulers_menu_id:
        plainorfancy_menu_was_picked(t, act.picked.id, &t->fancy_grid_rulers);
        break;
      case Midi_input_menu_id: {
        char const *err = NULL;
        int id = act.picked.id - 1;
        qnav_stack_pop();
        if (midi_in_open(&t->ged.midi, id, &err)) {
          osoput(&t->midi_device_name, t->ged.midi.device_name);
          tui_save_prefs(t);
        } else {
          qmsg_printf_push("MIDI Error", "Couldn't open MIDI input:\n%s",
                           err ? err : "unknown error");
        }
        break;
      }
      }
      break;
    }
    break;
  }
  case Qblock_type_qform: {
    Qform *qf = qform_of(qb);
    Qform_action act;
    if (qform_drive(qf, key, &act)) {
      switch (act.any.type) {
      case Qform_action_type_canceled:
        qnav_stack_pop();
        break;
      case Qform_action_type_submitted: {
        switch (qform_id(qf)) {
        case Open_form_id: {
          oso *temp_name = qform_get_nonempty_single_line_input(qf);
          if (!temp_name)
            break;
          expand_home_tilde(&temp_name);
          if (!temp_name)
            break;
          if (tui_load_file(t, osoc(temp_name))) {
            qnav_stack_pop();
            pop_qnav_if_main_menu();
          }
          osofree(temp_name);
          break;
        }
        case Save_as_form_id: {
          oso *temp_name = qform_get_nonempty_single_line_input(qf);
          if (!temp_name)
            break;
          expand_home_tilde(&temp_name);
          if (!temp_name)
            break;
          {
            // No extension typed: save as .osca
            char const *nm = osoc(temp_name);
            char const *base = nm;
            for (char const *c = nm; *c; ++c)
              if (*c == '/' || *c == '\\')
                base = c + 1;
            if (*base && !strchr(base, '.'))
              osocat(&temp_name, ".osca");
          }
          qnav_stack_pop();
          bool saved_ok = try_save_with_msg(&t->ged.field, temp_name);
          if (saved_ok)
            osoputoso(&t->file_name, temp_name);
          osofree(temp_name);
          break;
        }
        case Set_tempo_form_id: {
          oso *tmpstr = qform_get_nonempty_single_line_input(qf);
          if (!tmpstr)
            break;
          int newbpm = atoi(osoc(tmpstr));
          if (newbpm > 0) {
            t->ged.bpm = (Usz)newbpm;
            ged_push_params(&t->ged);
            qnav_stack_pop();
          }
          osofree(tmpstr);
          break;
        }
        case Swing_form_id: {
          oso *tmpstr = qform_get_nonempty_single_line_input(qf);
          if (!tmpstr)
            break;
          int v;
          if (read_int(osoc(tmpstr), &v) && v >= 50 && v <= 75) {
            t->ged.params.swing = v;
            qnav_stack_pop();
            Qblock *under = qnav_top_block();
            if (under && under->tag == Qblock_type_qmenu &&
                qmenu_id(qmenu_of(under)) == Settings_menu_id)
              refresh_settings_menu(t, Settings_swing);
            else
              tui_save_prefs(t);
            t->ged.is_draw_dirty = true;
          }
          osofree(tmpstr);
          break;
        }
        case Master_volume_form_id: {
          oso *tmpstr = qform_get_nonempty_single_line_input(qf);
          if (!tmpstr)
            break;
          int v;
          if (read_int(osoc(tmpstr), &v) && v >= 0 && v <= 100) {
            t->ged.params.master = (float)v / 100.0f;
            qnav_stack_pop();
            // refresh the settings menu label underneath
            Qblock *under = qnav_top_block();
            if (under && under->tag == Qblock_type_qmenu &&
                qmenu_id(qmenu_of(under)) == Settings_menu_id)
              refresh_settings_menu(t, Settings_master_volume);
            else {
              ged_push_params(&t->ged);
              tui_save_prefs(t);
            }
            t->ged.is_draw_dirty = true;
          }
          osofree(tmpstr);
          break;
        }
        case Theme_form_id: {
          oso *path = NULL;
          if (qform_get_single_text_line(qf, &path)) {
            expand_home_tilde(&path);
            qnav_stack_pop();
            oso *old = NULL;
            osoputoso(&old, t->theme_path);
            if (osolen(path))
              osoputoso(&t->theme_path, path);
            else
              osowipe(&t->theme_path);
            if (tui_apply_theme(t, true)) {
              tui_save_prefs(t);
            } else {
              ososwap(&t->theme_path, &old);
            }
            osofree(old);
          }
          osofree(path);
          break;
        }
        case Set_grid_dims_form_id: {
          oso *tmpstr = qform_get_nonempty_single_line_input(qf);
          if (!tmpstr)
            break;
          int newheight, newwidth;
          if (sscanf(osoc(tmpstr), "%dx%d", &newwidth, &newheight) == 2 &&
              newheight > 0 && newwidth > 0 && newheight < ORCA_Y_MAX &&
              newwidth < ORCA_X_MAX) {
            if (t->ged.field.height != (Usz)newheight ||
                t->ged.field.width != (Usz)newwidth) {
              ged_resize_grid(&t->ged.field, &t->ged.mbuf_r, (Usz)newheight,
                              (Usz)newwidth, t->ged.tick_num,
                              &t->ged.scratch_field, &t->ged.undo_hist,
                              &t->ged.ged_cursor);
              ged_update_internal_geometry(&t->ged);
              t->ged.needs_remarking = true;
              t->ged.is_draw_dirty = true;
              ged_make_cursor_visible(&t->ged);
            }
            qnav_stack_pop();
          }
          osofree(tmpstr);
          break;
        }
        case Set_soft_margins_form_id: {
          oso *tmpstr = qform_get_nonempty_single_line_input(qf);
          if (!tmpstr)
            break;
          bool do_save = false;
          int newy, newx;
          if (read_nxn_or_n(osoc(tmpstr), &newx, &newy) && newy >= 0 &&
              newx >= 0 &&
              (newy != t->softmargin_y || newx != t->softmargin_x)) {
            t->softmargin_y = newy;
            t->softmargin_x = newx;
            ungetch(KEY_RESIZE);
            do_save = true;
          }
          qnav_stack_pop();
          if (do_save)
            tui_save_prefs(t);
          osofree(tmpstr);
          break;
        }
        }
        break;
      }
      }
    }
    break;
  }
  }
  return Tui_menus_consumed_input;
}

//////// Headless modes (testing / offline render)

static bool load_field_or_die(char const *path, Field *field) {
  Field_load_error fle = field_load_file(path, field);
  if (fle != Field_load_error_ok) {
    fprintf(stderr, "File load error: %s\n", field_load_error_string(fle));
    return false;
  }
  return true;
}

staticni int headless_print(char const *path, int frames, Usz seed) {
  Ged g;
  ged_init(&g, 0, 120, seed);
  if (!load_field_or_die(path, &g.field))
    return 1;
  mbuf_reusable_ensure_size(&g.mbuf_r, g.field.height, g.field.width);
  for (int i = 0; i < frames; ++i)
    ged_step_frame(&g);
  field_fput(&g.field, stdout);
  ged_deinit(&g);
  return 0;
}

staticni int headless_render(char const *path, char const *out, int frames,
                             Usz bpm, Usz seed, int swing) {
  Ged g;
  ged_init(&g, 0, bpm, seed);
  g.params.swing = swing;
  if (!load_field_or_die(path, &g.field))
    return 1;
  mbuf_reusable_ensure_size(&g.mbuf_r, g.field.height, g.field.width);
  midi_state_init(&g.midi_state); // no MIDI device offline
  g.engine = engine_create(Audio_sample_rate, &g.midi_state);
  g.params.paused = false; // offline renders always play
  ged_push_params(&g);
  char const *err = NULL;
  Recorder *r = recorder_open(out, &err);
  if (!r) {
    fprintf(stderr, "Can't write %s: %s\n", out, err ? err : "?");
    return 1;
  }
  double frame_secs = 60.0 / (double)bpm / 4.0;
  double carry = 0.0;
  enum { Chunk = 512 };
  float buf[Chunk * 2];
  double sumsq[2] = {0.0, 0.0}, peak = 0.0;
  bool bad = false;
  U64 total = 0;
  for (int f = 0; f < frames; ++f) {
    ged_step_frame(&g);
    // this frame lasts until the next one starts (shorter/longer with swing)
    double want = frame_secs * swing_span_frames(&g, g.tick_num) *
                      Audio_sample_rate +
                  carry;
    U64 n = (U64)want;
    carry = want - (double)n;
    while (n > 0) {
      U32 c = n > Chunk ? Chunk : (U32)n;
      engine_process(g.engine, buf, c);
      for (U32 i = 0; i < c * 2; ++i) {
        double v = buf[i];
        if (!(v == v))
          bad = true;
        sumsq[i & 1] += v * v;
        if (fabs(v) > peak)
          peak = fabs(v);
      }
      recorder_write(r, buf, c);
      total += c;
      n -= c;
    }
  }
  recorder_close(r);
  double rl = total ? sqrt(sumsq[0] / (double)total) : 0.0;
  double rr = total ? sqrt(sumsq[1] / (double)total) : 0.0;
  printf("frames=%d samples=%lu nodes=%lu peak=%.4f rms=%.4f rmsL=%.4f "
         "rmsR=%.4f nan=%d\n",
         frames, (unsigned long)total, (unsigned long)g.graph.count, peak,
         sqrt((rl * rl + rr * rr) / 2.0), rl, rr, bad ? 1 : 0);
  engine_destroy(g.engine);
  ged_deinit(&g);
  return 0;
}

//
// main
//

enum {
  Argopt_hardmargins = UCHAR_MAX + 1,
  Argopt_undo_limit,
  Argopt_init_grid_size,
  Argopt_strict_timing,
  Argopt_bpm,
  Argopt_seed,
  Argopt_no_audio,
  Argopt_midi_list,
  Argopt_render,
  Argopt_frames,
  Argopt_print,
  Argopt_audio_test,
  Argopt_swing,
};

// Opens the audio device with an empty (silent) graph for one second and
// reports whether the device pulled audio from the engine.
staticni int audio_self_test(void) {
  Midi_state ms;
  midi_state_init(&ms);
  Engine *e = engine_create(Audio_sample_rate, &ms);
  char const *err = NULL;
  if (!audio_start(e, &err)) {
    printf("audio FAILED: %s\n", err ? err : "unknown error");
    engine_destroy(e);
    return 1;
  }
  U64 start = stm_now();
  while (stm_sec(stm_since(start)) < 1.0)
    napms(10);
  audio_stop();
  U64 frames = engine_frames_done(e);
  engine_destroy(e);
  printf("audio %s: %lu frames rendered in 1s (%d Hz)\n",
         frames > 0 ? "ok" : "FAILED", (unsigned long)frames,
         Audio_sample_rate);
  return frames > 0 ? 0 : 1;
}

// Alt+Shift+< / > : swing down / up by 1% (50..75), saved with the prefs.
staticni void tui_adjust_swing(Tui *t, int delta) {
  int v = t->ged.params.swing + delta;
  if (v < 50)
    v = 50;
  if (v > 75)
    v = 75;
  if (v == t->ged.params.swing)
    return;
  t->ged.params.swing = v;
  tui_save_prefs(t);
  t->ged.is_draw_dirty = true;
}

int main(int argc, char **argv) {
  static struct option tui_options[] = {
      {"hard-margins", required_argument, 0, Argopt_hardmargins},
      {"undo-limit", required_argument, 0, Argopt_undo_limit},
      {"initial-size", required_argument, 0, Argopt_init_grid_size},
      {"help", no_argument, 0, 'h'},
      {"strict-timing", no_argument, 0, Argopt_strict_timing},
      {"bpm", required_argument, 0, Argopt_bpm},
      {"seed", required_argument, 0, Argopt_seed},
      {"no-audio", no_argument, 0, Argopt_no_audio},
      {"midi-list", no_argument, 0, Argopt_midi_list},
      {"render", required_argument, 0, Argopt_render},
      {"frames", required_argument, 0, Argopt_frames},
      {"print", no_argument, 0, Argopt_print},
      {"audio-test", no_argument, 0, Argopt_audio_test},
      {"swing", required_argument, 0, Argopt_swing},
      {NULL, 0, NULL, 0}};
  int init_bpm = 120;
  int init_swing = 50;
  int init_seed = 1;
  int init_grid_dim_y = 25, init_grid_dim_x = 57;
  bool explicit_initial_grid_size = false;
  bool no_audio = false;
  char const *render_out = NULL;
  int frames = 64;
  bool print_mode = false;

  Tui t = {.file_name = NULL};
  t.undo_history_limit = 100;
  t.softmargin_y = 1;
  t.softmargin_x = 2;
  t.use_gui_cboard = true;
  t.fancy_grid_dots = true;
  t.fancy_grid_rulers = true;
  t.autofit_grid = true;

  int longindex = 0;
  for (;;) {
    int c = getopt_long(argc, argv, "h", tui_options, &longindex);
    if (c == -1)
      break;
    switch (c) {
    case 'h':
      usage();
      exit(0);
    case '?':
      usage();
      exit(1);
#define OPTFAIL(...)                                                           \
  {                                                                            \
    fprintf(stderr, "Bad %s argument: %s\n", tui_options[longindex].name,      \
            optarg);                                                           \
    fprintf(stderr, __VA_ARGS__);                                              \
    fputc('\n', stderr);                                                       \
    exit(1);                                                                   \
  }
    case Argopt_hardmargins:
      if (read_nxn_or_n(optarg, &t.hardmargin_x, &t.hardmargin_y) &&
          t.hardmargin_x >= 0 && t.hardmargin_y >= 0)
        break;
      OPTFAIL("Must be 0 or positive integer.");
    case Argopt_undo_limit:
      if (read_int(optarg, &t.undo_history_limit) && t.undo_history_limit >= 0)
        break;
      OPTFAIL("Must be 0 or positive integer.");
    case Argopt_bpm:
      if (read_int(optarg, &init_bpm) && init_bpm >= 1)
        break;
      OPTFAIL("Must be positive integer.");
    case Argopt_seed:
      if (read_int(optarg, &init_seed) && init_seed >= 0)
        break;
      OPTFAIL("Must be 0 or positive integer.");
    case Argopt_swing:
      if (read_int(optarg, &init_swing) && init_swing >= 50 && init_swing <= 75)
        break;
      OPTFAIL("Must be 50-75.");
    case Argopt_init_grid_size:
      if (sscanf(optarg, "%dx%d", &init_grid_dim_x, &init_grid_dim_y) != 2)
        OPTFAIL("Bad format or count. Expected something like: 40x30");
      if (init_grid_dim_x <= 0 || init_grid_dim_x > ORCA_X_MAX)
        OPTFAIL("X dimension for initial-size must be 1 <= n <= %d, was %d.",
                ORCA_X_MAX, init_grid_dim_x);
      if (init_grid_dim_y <= 0 || init_grid_dim_y > ORCA_Y_MAX)
        OPTFAIL("Y dimension for initial-size must be 1 <= n <= %d, was %d.",
                ORCA_Y_MAX, init_grid_dim_y);
      explicit_initial_grid_size = true;
      break;
    case Argopt_strict_timing:
      t.strict_timing = true;
      break;
    case Argopt_no_audio:
      no_audio = true;
      break;
    case Argopt_midi_list: {
      Midi_state ms;
      Midi_in mi;
      midi_in_init(&mi, &ms);
      char names[Midi_in_max_devices][128];
      int ids[Midi_in_max_devices];
      int n = midi_in_list(&mi, names, ids, Midi_in_max_devices);
      if (n == 0)
        printf("No MIDI input devices.\n");
      for (int i = 0; i < n; ++i)
        printf("#%d - %s\n", ids[i], names[i]);
      midi_in_deinit(&mi);
      exit(0);
    }
    case Argopt_render:
      render_out = optarg;
      break;
    case Argopt_frames:
      if (read_int(optarg, &frames) && frames >= 0)
        break;
      OPTFAIL("Must be 0 or positive integer.");
    case Argopt_print:
      print_mode = true;
      break;
    case Argopt_audio_test:
      stm_setup();
      exit(audio_self_test());
    }
  }
#undef OPTFAIL
  if (optind == argc - 1) {
    osoput(&t.file_name, argv[optind]);
  } else if (optind < argc - 1) {
    fprintf(stderr, "Expected only 1 file argument.\n");
    exit(1);
  }
  stm_setup();
  if (print_mode || render_out) {
    if (!osolen(t.file_name)) {
      fprintf(stderr, "Headless modes need a file argument.\n");
      exit(1);
    }
    int res = print_mode
                  ? headless_print(osoc(t.file_name), frames, (Usz)init_seed)
                  : headless_render(osoc(t.file_name), render_out, frames,
                                    (Usz)init_bpm, (Usz)init_seed, init_swing);
    osofree(t.file_name);
    return res;
  }

  qnav_init();
  ged_init(&t.ged, (Usz)t.undo_history_limit, (Usz)init_bpm, (Usz)init_seed);
  setlocale(LC_ALL, "");
  initscr();
  nonl();
  intrflush(stdscr, FALSE);
  raw();
  noecho();
  keypad(stdscr, TRUE);
  curs_set(0);
#ifndef PDCURSES
  set_escdelay(1);
#endif
  term_util_init_colors();
  wbkgd(stdscr, (chtype)Cdef_normal);
#ifndef FEAT_NOMOUSE
  mousemask(ALL_MOUSE_EVENTS | REPORT_MOUSE_POSITION, NULL);
  if (has_mouse())
    mouseinterval(0);
#endif
#ifndef PDCURSES
  printf("\033[?2004h\n"); // Ask terminal to use bracketed paste.
#endif

  tui_load_conf(&t);
  tui_apply_theme(&t, false);

  // MIDI input
  print_loading_message("Waiting on MIDI...");
  midi_in_init(&t.ged.midi, &t.ged.midi_state);
  if (osolen(t.midi_device_name) == 0 ||
      !midi_in_open_by_name(&t.ged.midi, osoc(t.midi_device_name)))
    midi_in_open_default(&t.ged.midi);

  // Audio
  t.ged.engine = engine_create(Audio_sample_rate, &t.ged.midi_state);
  ged_push_params(&t.ged);
  char const *audio_err = NULL;
  bool audio_ok = no_audio ? false : audio_start(t.ged.engine, &audio_err);
  t.ged.audio_clock = audio_ok;

  wtimeout(stdscr, 0);
  int cur_timeout = 0;
  Usz brackpaste_starting_x = 0, brackpaste_y = 0, brackpaste_x = 0,
      brackpaste_max_y = 0, brackpaste_max_x = 0;
  bool is_in_brackpaste = false;
#ifdef PDCURSES
  int *burst = NULL;
  Usz burst_cap = 0;
  int paste_burst_skip = 0;
#endif

  WINDOW *cont_window = NULL;
  tui_adjust_term_size(&t, &cont_window);

  bool grid_initialized = false;
  if (osolen(t.file_name)) {
    Field_load_error fle = field_load_file(osoc(t.file_name), &t.ged.field);
    switch (fle) {
    case Field_load_error_ok:
      if (t.ged.field.height < 1 || t.ged.field.width < 1) {
        field_deinit(&t.ged.field);
        qmsg_printf_push("Unusable File", "Not a usable file:\n%s",
                         (osoc(t.file_name)));
        break;
      }
      grid_initialized = true;
      break;
    case Field_load_error_cant_open_file: {
      Qmsg *qm = qmsg_printf_push(NULL, "New file: %s", osoc(t.file_name));
      qmsg_set_dismiss_mode(qm, Qmsg_dismiss_mode_passthrough);
      break;
    }
    default:
      qmsg_printf_push("File Load Error", "File load error:\n%s.",
                       field_load_error_string(fle));
      break;
    }
  }
  if (!grid_initialized) {
    Usz new_field_h, new_field_w;
    if (explicit_initial_grid_size ||
        !tui_suggest_nice_grid_size(&t, t.ged.win_h, t.ged.win_w, &new_field_h,
                                    &new_field_w)) {
      new_field_h = (Usz)init_grid_dim_y;
      new_field_w = (Usz)init_grid_dim_x;
    }
    field_init_fill(&t.ged.field, (Usz)new_field_h, (Usz)new_field_w, '.');
  }
  mbuf_reusable_ensure_size(&t.ged.mbuf_r, t.ged.field.height,
                            t.ged.field.width);
  ged_make_cursor_visible(&t.ged);
  if (!no_audio && !audio_ok)
    qmsg_printf_push("Audio Error", "Couldn't open the audio device:\n%s",
                     audio_err ? audio_err : "unknown error");
  ged_set_playing(&t.ged, true); // Auto-play
event_loop:;
  int key = wgetch(stdscr);
  if (cur_timeout != 0) {
    wtimeout(stdscr, 0);
    cur_timeout = 0;
  }
  switch (key) {
  case ERR: {
    Ged *g = &t.ged;
    double now = stm_sec(stm_now());
    // MIDI in: notes into global state; clock may drive frames.
    int clock_frames = midi_in_poll(&g->midi, now);
    bool ext = midi_in_clock_active(&g->midi, now);
    if (ext != g->ext_clock) {
      g->ext_clock = ext;
      if (!ext) {
        g->clock = stm_now();
        g->accum_secs = 0.0;
      }
      g->is_draw_dirty = true;
    }
    if (g->midi.got_start) {
      g->midi.got_start = false;
      g->tick_num = 0;
      if (!g->is_playing)
        ged_set_playing(g, true);
    }
    g->midi.got_stop = false;
    if (g->ext_clock) {
      float b = midi_in_clock_bpm(&g->midi);
      if (b > 0.0f && fabsf(b - g->params.bpm) > 0.25f) {
        g->params.bpm = b;
        engine_set_params(g->engine, &g->params);
      }
      if (g->is_playing)
        for (int i = 0; i < clock_frames; ++i) {
          double d = swing_delay_frames(g, g->tick_num);
          if (d > 0.0 && g->audio_clock && g->params.bpm > 0.0f)
            g->submit_at = engine_clock(g->engine) +
                           (U64)(d * 60.0 / g->params.bpm / 4.0 *
                                 (double)Audio_sample_rate);
          ged_step_frame(g);
        }
    } else {
      ged_do_stuff(g);
    }
    if (g->midi.activity != g->last_midi_activity) {
      g->activity_counter += g->midi.activity - g->last_midi_activity;
      g->last_midi_activity = g->midi.activity;
      g->is_draw_dirty = true;
    }
    if (g->rec)
      ged_drain_recording(g);
    // Animate signal cells ~30 times a second.
    U64 tnow = stm_now();
    bool animating = g->graph.count > 0 && g->is_playing;
    if (animating && stm_ms(stm_diff(tnow, g->last_anim)) >= 33.0) {
      g->last_anim = tnow;
      g->is_draw_dirty = true;
    }
    bool drew_any = false;
    if (ged_is_draw_dirty(g) || qnav_stack.occlusion_dirty) {
      werase(cont_window);
      ged_draw(g, cont_window, osoc(t.file_name), t.fancy_grid_dots,
               t.fancy_grid_rulers);
      wnoutrefresh(cont_window);
      drew_any = true;
    }
    drew_any |= qnav_draw();
    if (drew_any)
      doupdate();
    double secs_to_d = ged_secs_to_deadline(g);
#define DEADTIME(_millisecs, _new_timeout)                                     \
  else if (secs_to_d < ms_to_sec(_millisecs)) new_timeout = _new_timeout;
    int new_timeout;
    if (t.strict_timing) { // clang-format off
      if (false) {}
      DEADTIME(  1.5,  0)
      DEADTIME(  3.0,  1)
      DEADTIME(  5.0,  2)
      DEADTIME(  7.0,  3)
      DEADTIME(  9.0,  4)
      DEADTIME( 11.0,  5)
      DEADTIME( 13.0,  6)
      DEADTIME( 15.0,  7)
      DEADTIME( 25.0, 12)
      DEADTIME( 50.0, 20)
      DEADTIME(100.0, 40)
      else new_timeout = 50;
    } else {
      if (false) {}
      DEADTIME(  1.0,  0)
      DEADTIME(  2.0,  1)
      DEADTIME(  7.0,  2)
      DEADTIME( 15.0,  5)
      DEADTIME( 25.0, 10)
      DEADTIME( 50.0, 20)
      DEADTIME(100.0, 40)
      else new_timeout = 50;
    } // clang-format on
#undef DEADTIME
    // MIDI wants frequent polling (notes, clock); animation wants ~30fps.
    if (g->midi.stream && new_timeout > 2)
      new_timeout = 2;
    if (animating && new_timeout > 15)
      new_timeout = 15;
    if (g->rec && new_timeout > 20)
      new_timeout = 20;
#ifdef PDCURSES
    // PDCurses waits in 50 ms steps: poll instead and sleep precisely, at
    // most 5 ms at a time so keys still feel instant.
    osca_sleep_ms(new_timeout < 5 ? new_timeout : 5);
#else
    if (new_timeout != cur_timeout) {
      wtimeout(stdscr, new_timeout);
      cur_timeout = new_timeout;
    }
#endif
    goto event_loop;
  }
  case KEY_RESIZE:
#ifdef PDCURSES
    resize_term(0, 0);
#endif
    tui_adjust_term_size(&t, &cont_window);
    if (t.autofit_grid)
      tui_autofit_to_window(&t);
    qnav_adjust_term_size();
    goto event_loop;
#ifndef FEAT_NOMOUSE
  case KEY_MOUSE: {
    MEVENT mevent;
    if (cont_window && getmouse(&mevent) == OK) {
      int win_y, win_x;
      int win_h, win_w;
      getbegyx(cont_window, win_y, win_x);
      getmaxyx(cont_window, win_h, win_w);
      int inwin_y = mevent.y - win_y;
      int inwin_x = mevent.x - win_x;
      if (inwin_y >= win_h)
        inwin_y = win_h - 1;
      if (inwin_y < 0)
        inwin_y = 0;
      if (inwin_x >= win_w)
        inwin_x = win_w - 1;
      if (inwin_x < 0)
        inwin_x = 0;
      ged_mouse_event(&t.ged, (Usz)inwin_y, (Usz)inwin_x, mevent.bstate);
    }
    goto event_loop;
  }
#endif
  }

  switch (tui_drive_menus(&t, key)) {
  case Tui_menus_nothing:
    break;
  case Tui_menus_quit:
    goto quit;
  case Tui_menus_consumed_input:
    goto event_loop;
  }

#ifdef PDCURSES
  // Windows consoles don't pass bracketed paste through: a paste arrives as a
  // burst of key events all queued at once. A burst of 3+ characters, or of
  // 2+ with a line break, is written as a block at the cursor, like Orca-c's
  // bracketed paste. Shorter bursts (fast typing) are replayed as keys.
  if (paste_burst_skip > 0) {
    --paste_burst_skip;
  } else if (!is_in_brackpaste && is_paste_char(key)) {
    Usz n = 0;
    bool printable = true, has_break = false;
    burst_push(&burst, &burst_cap, &n, key);
    for (int k; (k = wgetch(stdscr)) != ERR;) {
      if (!is_paste_char(k))
        printable = false;
      burst_push(&burst, &burst_cap, &n, k);
    }
    for (Usz i = 0; i < n; ++i)
      if (burst[i] == '\r' || burst[i] == '\n' || burst[i] == KEY_ENTER)
        has_break = true;
    if (printable && (n >= 3 || (n >= 2 && has_break))) {
      paste_burst(&t.ged, burst, n);
      goto event_loop;
    }
    Usz back = n - 1;
    if (back > 250)
      back = 250;
    for (Usz i = back; i >= 1; --i)
      ungetch(burst[i]);
    paste_burst_skip = (int)back;
  }
#endif
  if (is_in_brackpaste) {
    if (key == 27 /* escape */) {
      if (brackpaste_seq_getungetch(stdscr) == Brackpaste_seq_end) {
        is_in_brackpaste = false;
        if (brackpaste_max_y > t.ged.ged_cursor.y)
          t.ged.ged_cursor.h = brackpaste_max_y - t.ged.ged_cursor.y + 1;
        if (brackpaste_max_x > t.ged.ged_cursor.x)
          t.ged.ged_cursor.w = brackpaste_max_x - t.ged.ged_cursor.x + 1;
        t.ged.needs_remarking = true;
        t.ged.is_draw_dirty = true;
      }
      goto event_loop;
    }
    if (key == KEY_ENTER)
      key = '\r';
    if (key >= CHAR_MIN && key <= CHAR_MAX) {
      if ((char)key == '\r' || (char)key == '\n') {
        brackpaste_x = brackpaste_starting_x;
        ++brackpaste_y;
        goto event_loop;
      }
      if (key != ' ') {
        char cleaned = (char)key;
        if (!orca_is_valid_glyph((Glyph)key))
          cleaned = '.';
        if (brackpaste_y < t.ged.field.height &&
            brackpaste_x < t.ged.field.width) {
          gbuffer_poke(t.ged.field.buffer, t.ged.field.height,
                       t.ged.field.width, brackpaste_y, brackpaste_x, cleaned);
          if (brackpaste_y > brackpaste_max_y)
            brackpaste_max_y = brackpaste_y;
          if (brackpaste_x > brackpaste_max_x)
            brackpaste_max_x = brackpaste_x;
        }
      }
      ++brackpaste_x;
    }
    goto event_loop;
  }

  switch (key) {
  case CTRL_PLUS('q'):
    goto quit;
  case CTRL_PLUS('o'):
    push_file_browser(&t, false);
    break;
#ifdef PDCURSES
  case 8: // PDCurses sends the Backspace key as ^H (so ^H no longer moves)
#endif
  case 127:
  case KEY_BACKSPACE:
    if (t.ged.input_mode == Ged_input_mode_append) {
      ged_dir_input(&t.ged, Ged_dir_left, 1);
      ged_input_character(&t.ged, '.');
      ged_dir_input(&t.ged, Ged_dir_left, 1);
    } else {
      // OSCA: erase the cell (or selection), then step left, so repeated
      // backspaces clear a run right-to-left. Typing still doesn't advance.
      ged_input_character(&t.ged, '.');
      if (t.ged.ged_cursor.h <= 1 && t.ged.ged_cursor.w <= 1)
        ged_dir_input(&t.ged, Ged_dir_left, 1);
    }
    break;
  case CTRL_PLUS('z'):
  case CTRL_PLUS('u'):
    ged_input_cmd(&t.ged, Ged_input_cmd_undo);
    break;
  case CTRL_PLUS('r'):
    t.ged.tick_num = 0;
    t.ged.needs_remarking = true;
    t.ged.is_draw_dirty = true;
    break;
  case CTRL_PLUS('w'):
    ged_toggle_recording(&t.ged);
    break;
  case '[':
    ged_adjust_rulers_relative(&t.ged, 0, -1);
    break;
  case ']':
    ged_adjust_rulers_relative(&t.ged, 0, 1);
    break;
  case '{':
    ged_adjust_rulers_relative(&t.ged, -1, 0);
    break;
  case '}':
    ged_adjust_rulers_relative(&t.ged, 1, 0);
    break;
  case '(':
    ged_resize_grid_relative(&t.ged, 0, -1);
    break;
  case ')':
    ged_resize_grid_relative(&t.ged, 0, 1);
    break;
  case '_':
    ged_resize_grid_relative(&t.ged, -1, 0);
    break;
  case '+':
    ged_resize_grid_relative(&t.ged, 1, 0);
    break;
  case '-':
  case '=': {
    int v = (int)(t.ged.params.master * 100.0f + 0.5f);
    v += key == '-' ? -5 : 5;
    if (v < 0)
      v = 0;
    if (v > 100)
      v = 100;
    t.ged.params.master = (float)v / 100.0f;
    ged_push_params(&t.ged);
    tui_save_prefs(&t);
    t.ged.is_draw_dirty = true;
    break;
  }
  case '\r':
  case KEY_ENTER:
    break;
  case CTRL_PLUS('i'):
  case KEY_IC:
    ged_input_cmd(&t.ged, Ged_input_cmd_toggle_append_mode);
    break;
#ifdef PDCURSES
  case 0x4000 + '<': // Alt+Shift+< : less swing
  case 0x4000 + ',':
    tui_adjust_swing(&t, -1);
    break;
  case 0x4000 + '>': // Alt+Shift+> : more swing
  case 0x4000 + '.':
    tui_adjust_swing(&t, 1);
    break;
#endif
  case '<':
    ged_adjust_bpm(&t.ged, -1);
    break;
  case '>':
    ged_adjust_bpm(&t.ged, 1);
    break;
  case CTRL_PLUS('f'):
    ged_input_cmd(&t.ged, Ged_input_cmd_step_forward);
    break;
  case CTRL_PLUS('x'):
    ged_input_cmd(&t.ged, Ged_input_cmd_cut);
    try_send_to_gui_clipboard(&t.ged, &t.use_gui_cboard);
    break;
  case CTRL_PLUS('c'):
    ged_input_cmd(&t.ged, Ged_input_cmd_copy);
    try_send_to_gui_clipboard(&t.ged, &t.use_gui_cboard);
    break;
  case CTRL_PLUS('v'):
    if (t.use_gui_cboard) {
      bool added_hist =
          undo_history_push(&t.ged.undo_hist, &t.ged.field, t.ged.tick_num);
      Usz pasted_h, pasted_w;
      Cboard_error cberr = cboard_paste(
          t.ged.field.buffer, t.ged.field.height, t.ged.field.width,
          t.ged.ged_cursor.y, t.ged.ged_cursor.x, &pasted_h, &pasted_w);
      if (cberr) {
        if (added_hist)
          undo_history_pop(&t.ged.undo_hist, &t.ged.field, &t.ged.tick_num);
        t.use_gui_cboard = false;
        ged_input_cmd(&t.ged, Ged_input_cmd_paste);
      } else {
        if (pasted_h > 0 && pasted_w > 0) {
          t.ged.ged_cursor.h = pasted_h;
          t.ged.ged_cursor.w = pasted_w;
        }
      }
      t.ged.needs_remarking = true;
      t.ged.is_draw_dirty = true;
    } else {
      ged_input_cmd(&t.ged, Ged_input_cmd_paste);
    }
    break;
  case '\'':
    ged_input_cmd(&t.ged, Ged_input_cmd_toggle_selresize_mode);
    break;
  case '`':
  case '~':
    ged_input_cmd(&t.ged, Ged_input_cmd_toggle_slide_mode);
    break;
  case ' ':
    if (t.ged.input_mode == Ged_input_mode_append)
      ged_input_character(&t.ged, '.');
    else
      ged_input_cmd(&t.ged, Ged_input_cmd_toggle_play_pause);
    break;
  case 27: // Escape
#ifndef PDCURSES
    {
      // Terminals send Alt+key as Escape then the key: Alt+Shift+< / > is
      // swing down / up.
      int nk = wgetch(stdscr);
      if (nk == '<' || nk == '>') {
        tui_adjust_swing(&t, nk == '<' ? -1 : 1);
        break;
      }
      if (nk != ERR)
        ungetch(nk);
    }
#endif
    if (brackpaste_seq_getungetch(stdscr) == Brackpaste_seq_begin) {
      is_in_brackpaste = true;
      undo_history_push(&t.ged.undo_hist, &t.ged.field, t.ged.tick_num);
      brackpaste_y = t.ged.ged_cursor.y;
      brackpaste_x = t.ged.ged_cursor.x;
      brackpaste_starting_x = brackpaste_x;
      brackpaste_max_y = brackpaste_y;
      brackpaste_max_x = brackpaste_x;
      break;
    }
    ged_input_cmd(&t.ged, Ged_input_cmd_escape);
    break;

  case KEY_DC:
    ged_input_character(&t.ged, '.');
    break;

  // Cursor movement
  case KEY_UP:
  case CTRL_PLUS('k'):
    ged_dir_input(&t.ged, Ged_dir_up, 1);
    break;
  case CTRL_PLUS('j'):
  case KEY_DOWN:
    ged_dir_input(&t.ged, Ged_dir_down, 1);
    break;
#ifndef PDCURSES
  case CTRL_PLUS('h'):
#endif
  case KEY_LEFT:
    ged_dir_input(&t.ged, Ged_dir_left, 1);
    break;
  case CTRL_PLUS('l'):
  case KEY_RIGHT:
    ged_dir_input(&t.ged, Ged_dir_right, 1);
    break;

#ifdef PDCURSES
  // (thirdparty/pdcurses/wincon/pdckbd.c is patched so arrows arriving
  // without the ENHANCED_KEY flag are still arrows, not keypad digits.)
  // PDCurses names its modified arrow keys.
  case KEY_SUP:
    ged_modify_selection_size(&t.ged, -1, 0);
    break;
  case KEY_SDOWN:
    ged_modify_selection_size(&t.ged, 1, 0);
    break;
  case KEY_SLEFT:
    ged_modify_selection_size(&t.ged, 0, -1);
    break;
  case KEY_SRIGHT:
    ged_modify_selection_size(&t.ged, 0, 1);
    break;
  case CTL_UP:
    ged_dir_input(&t.ged, Ged_dir_up, (int)t.ged.ruler_spacing_y);
    break;
  case CTL_DOWN:
    ged_dir_input(&t.ged, Ged_dir_down, (int)t.ged.ruler_spacing_y);
    break;
  case CTL_LEFT:
    ged_dir_input(&t.ged, Ged_dir_left, (int)t.ged.ruler_spacing_x);
    break;
  case CTL_RIGHT:
    ged_dir_input(&t.ged, Ged_dir_right, (int)t.ged.ruler_spacing_x);
    break;
  case ALT_UP:
    ged_slide_selection(&t.ged, -1, 0);
    break;
  case ALT_DOWN:
    ged_slide_selection(&t.ged, 1, 0);
    break;
  case ALT_LEFT:
    ged_slide_selection(&t.ged, 0, -1);
    break;
  case ALT_RIGHT:
    ged_slide_selection(&t.ged, 0, 1);
    break;
#else
  // Selection size modification. These may not work in all terminals.
  case 337: // shift-up
    ged_modify_selection_size(&t.ged, -1, 0);
    break;
  case 336: // shift-down
    ged_modify_selection_size(&t.ged, 1, 0);
    break;
  case 393: // shift-left
    ged_modify_selection_size(&t.ged, 0, -1);
    break;
  case 402: // shift-right
    ged_modify_selection_size(&t.ged, 0, 1);
    break;
  case 567: // shift-control-up
    ged_modify_selection_size(&t.ged, -(int)t.ged.ruler_spacing_y, 0);
    break;
  case 526: // shift-control-down
    ged_modify_selection_size(&t.ged, (int)t.ged.ruler_spacing_y, 0);
    break;
  case 546: // shift-control-left
    ged_modify_selection_size(&t.ged, 0, -(int)t.ged.ruler_spacing_x);
    break;
  case 561: // shift-control-right
    ged_modify_selection_size(&t.ged, 0, (int)t.ged.ruler_spacing_x);
    break;
  case 566: // control-up
    ged_dir_input(&t.ged, Ged_dir_up, (int)t.ged.ruler_spacing_y);
    break;
  case 525: // control-down
    ged_dir_input(&t.ged, Ged_dir_down, (int)t.ged.ruler_spacing_y);
    break;
  case 545: // control-left
    ged_dir_input(&t.ged, Ged_dir_left, (int)t.ged.ruler_spacing_x);
    break;
  case 560: // control-right
    ged_dir_input(&t.ged, Ged_dir_right, (int)t.ged.ruler_spacing_x);
    break;
  case 564: // alt-up
    ged_slide_selection(&t.ged, -1, 0);
    break;
  case 523: // alt-down
    ged_slide_selection(&t.ged, 1, 0);
    break;
  case 543: // alt-left
    ged_slide_selection(&t.ged, 0, -1);
    break;
  case 558: // alt-right
    ged_slide_selection(&t.ged, 0, 1);
    break;
#endif

  case CTRL_PLUS('d'):
  case KEY_F(1):
    push_main_menu(t.ged.rec != NULL);
    break;
  case '?':
    push_controls_msg();
    break;
  case CTRL_PLUS('g'):
    push_opers_guide_msg();
    break;
  case CTRL_PLUS('s'):
    tui_try_save(&t);
    break;

  default:
    if (key >= CHAR_MIN && key <= CHAR_MAX && orca_is_valid_glyph((Glyph)key))
      ged_input_character(&t.ged, (char)key);
    break;
  }
  goto event_loop;
quit:
#ifdef PDCURSES
  free(burst);
#endif
  if (t.ged.rec) {
    engine_set_recording(t.ged.engine, false);
    ged_drain_recording(&t.ged);
    recorder_close(t.ged.rec);
    t.ged.rec = NULL;
  }
  audio_stop();
  {
    // OSCA_SCHED_STATS=<file>: write frame-timing stats there (diagnostics).
    char const *sp = getenv("OSCA_SCHED_STATS");
    if (sp && *sp && t.ged.engine) {
      U64 n, late, max_late;
      engine_sched_stats(t.ged.engine, &n, &late, &max_late);
      FILE *f = fopen(sp, "w");
      if (f) {
        fprintf(f, "frames=%llu late=%llu max_late_samples=%llu\n",
                (unsigned long long)n, (unsigned long long)late,
                (unsigned long long)max_late);
        fclose(f);
      }
    }
  }
  midi_in_deinit(&t.ged.midi);
  qnav_deinit();
  if (cont_window)
    delwin(cont_window);
#ifndef FEAT_NOMOUSE
  printf("\033[?1003l\n");
#endif
#ifndef PDCURSES
  printf("\033[?2004l\n"); // Tell terminal to stop using bracketed paste
#endif
  term_util_set_theme(false, NULL);
  endwin();
  engine_destroy(t.ged.engine);
  ged_deinit(&t.ged);
  osofree(t.file_name);
  osofree(t.browse_dir);
  if (t.browse_ents)
    dir_list_free(t.browse_ents, t.browse_n);
  osofree(t.theme_path);
  osofree(t.midi_device_name);
  return 0;
}

#undef staticni
