/* OSCA: replacement for Soundpipe's modules/base.c without libsndfile.
   Same behaviour for the functions the vendored modules use. */
#include "soundpipe.h"
#include <math.h>
#include <stdlib.h>

int sp_create(sp_data **spp) {
  sp_data *sp = (sp_data *)calloc(1, sizeof(sp_data));
  if (!sp)
    return SP_NOT_OK;
  sp->out = (SPFLOAT *)calloc(1, sizeof(SPFLOAT));
  sp->sr = 44100;
  sp->nchan = 1;
  sp->len = 5 * sp->sr;
  sp->pos = 0;
  sp->rand = 0;
  *spp = sp;
  return SP_OK;
}

int sp_destroy(sp_data **spp) {
  if (!spp || !*spp)
    return SP_OK;
  free((*spp)->out);
  free(*spp);
  *spp = NULL;
  return SP_OK;
}

int sp_auxdata_alloc(sp_auxdata *aux, size_t size) {
  aux->ptr = calloc(1, size);
  aux->size = size;
  return aux->ptr ? SP_OK : SP_NOT_OK;
}

int sp_auxdata_free(sp_auxdata *aux) {
  free(aux->ptr);
  aux->ptr = NULL;
  return SP_OK;
}

SPFLOAT sp_midi2cps(SPFLOAT nn) { return pow(2, (nn - 69.0) / 12.0) * 440.0; }

int sp_set(sp_param *p, SPFLOAT val) {
  p->state = 1;
  p->val = val;
  return SP_OK;
}

uint32_t sp_rand(sp_data *sp) {
  uint32_t val = (uint32_t)((1103515245u * sp->rand + 12345u) % SP_RANDMAX);
  sp->rand = val;
  return val;
}

void sp_srand(sp_data *sp, uint32_t val) { sp->rand = val; }
