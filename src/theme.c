#include "theme.h"
#include <ctype.h>
#include <stdio.h>

static char const *const slot_ids[Theme_count] = {
    "background", "f_high", "f_med", "f_low", "f_inv",
    "b_high",     "b_med",  "b_low", "b_inv",
};

static bool parse_hex(char const *p, U32 *out) {
  if (*p != '#')
    return false;
  ++p;
  U32 v = 0;
  int n = 0;
  while (n < 6 && isxdigit((unsigned char)p[n])) {
    char c = p[n];
    v = v * 16 + (U32)(isdigit((unsigned char)c) ? c - '0'
                                                 : (tolower((unsigned char)c) - 'a' + 10));
    ++n;
  }
  if (n == 3) {
    U32 r = (v >> 8) & 0xf, g = (v >> 4) & 0xf, b = v & 0xf;
    v = (r * 17) << 16 | (g * 17) << 8 | (b * 17);
  } else if (n != 6) {
    return false;
  }
  *out = v;
  return true;
}

// Finds the element carrying id="name" and reads its fill="#..." attribute.
static bool find_fill(char const *svg, char const *name, U32 *out) {
  char pat[64];
  snprintf(pat, sizeof pat, "id=\"%s\"", name);
  char const *at = strstr(svg, pat);
  if (!at)
    return false;
  // element bounds
  char const *start = at;
  while (start > svg && *start != '<')
    --start;
  char const *end = strchr(at, '>');
  if (!end)
    return false;
  for (char const *p = start; p < end; ++p) {
    if (strncmp(p, "fill=\"", 6) == 0)
      return parse_hex(p + 6, out);
  }
  return false;
}

bool theme_load_svg(char const *path, Theme *out) {
  FILE *f = fopen(path, "rb");
  if (!f)
    return false;
  fseek(f, 0, SEEK_END);
  long len = ftell(f);
  fseek(f, 0, SEEK_SET);
  if (len <= 0 || len > 1 << 20) {
    fclose(f);
    return false;
  }
  char *buf = (char *)malloc((size_t)len + 1);
  size_t got = fread(buf, 1, (size_t)len, f);
  fclose(f);
  buf[got] = 0;
  bool ok = true;
  for (int i = 0; i < Theme_count && ok; ++i)
    ok = find_fill(buf, slot_ids[i], &out->rgb[i]);
  free(buf);
  return ok;
}
