/* UTAU resampler CLI protocol helpers.
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#ifndef AOTHERSSAMPLE_UTAU_H
#define AOTHERSSAMPLE_UTAU_H

typedef struct {
  int has_g; double g;   /* formant shift, -100..100 */
  double t;              /* pitch shift in cents */
  double b;              /* consonant emphasis, 0..100 */
  double B;              /* breath, 0..100, default 50 */
  double Ab;             /* breathiness (MORESampler Mb), -100..100, default 0 */
  double At;             /* tension (TENC / Mt / Ht), -100..100, default 0 */
  double Ao;             /* openness (Mo / Ho), -100..100, default 0 */
  double A;              /* auto volume, 0..100 (parsed, reserved) */
  double O;              /* brightness / opening, -100..100 */
  double W;              /* growl / f0 override */
  int e;                 /* straight stretch; always on in Aotherssample (compat no-op) */
  int has_p; double p;   /* peak normalize to -p dBFS */
  double P;              /* moresampler-style compressor/normalise degree, 0..100,
                            default 86: P100 = peak to half full scale, P0 = off,
                            in-between interpolates.  -1 = explicitly disabled. */
  double d;              /* source f0 smoothing radius for modulation */
} utau_flags_t;

int utau_note_to_midi(const char* note, double* midi_out);
void utau_parse_flags(const char* s, utau_flags_t* f);
int utau_decode_pitchbend(const char* s, double** cents_out, int* n_out);
double utau_velocity_factor(double velocity);

#endif
