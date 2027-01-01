/* OSCA: minimal soundpipe.h for the vendored subset of Soundpipe (MIT).
   Upstream generates this file by concatenating h/ *.h; we include only the
   modules OSCA uses. */
#ifndef SOUNDPIPE_H
#define SOUNDPIPE_H
#ifndef SPFLOAT
#define SPFLOAT float
#endif
#include "sp_base.h"
#include "brown.h"
#include "dcblock.h"
#include "moogladder.h"
#include "noise.h"
#include "peaklim.h"
#include "phaser.h"
#include "pinknoise.h"
#include "wpkorg35.h"
#include "zitarev.h"
#endif
