#pragma once
#include "base.h"

// Hundred Rabbits Ecosystem theme (an .svg with nine colour ids).
typedef enum {
  Theme_background = 0,
  Theme_f_high,
  Theme_f_med,
  Theme_f_low,
  Theme_f_inv,
  Theme_b_high,
  Theme_b_med,
  Theme_b_low,
  Theme_b_inv,
  Theme_count,
} Theme_slot;

typedef struct {
  U32 rgb[Theme_count]; // 0xRRGGBB
} Theme;

// Parses an Ecosystem theme SVG. Returns false if any colour is missing.
bool theme_load_svg(char const *path, Theme *out);
