/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef AOTHERSSAMPLE_LLSM_RENDER_H
#define AOTHERSSAMPLE_LLSM_RENDER_H

typedef struct {
  int fs;                 /* must be 44100 */
  double offset_ms;
  double length_ms;
  double consonant_ms;
  double cutoff_ms;
  double velocity;
  double volume;          /* percent, 100 = unchanged */
  double modulation;      /* percent, 0..100 */
  double note_midi;
  const double* bend_cents;
  int bend_n;
  double tempo_bpm;
  /* UTAU flags */
  double g; int has_g;
  double t_cents;
  double b;
  double B;
  double Ab;
  double At;
  double Ao;
  double d;               /* source f0 smoothing radius for modulation */
  double O;
  double A;
  double W;
  int has_p;
  double p_db;
  double P;      /* moresampler-style normalise degree, 0..100 (default 86):
                    P100 = full (peak to half full scale), P0 = off,
                    in-between interpolates.  Runs before the volume arg. */
  int use_pbp;
} RenderParams;

int render_vocal(const float* x, int nx, int fs, const RenderParams* p,
                 float** out, int* nout, char* err, int errlen);

#endif
