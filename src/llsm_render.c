/* LLSM2-based UTAU resampler core.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Pipeline:
 *   pyin F0 -> LLSM layer 0 analysis -> layer 1 (VTMAGN, Rd, VSPHSE)
 *   -> frame time mapping (UTAU offset / consonant / length / cutoff)
 *   -> per-frame F0 + spectral modifications (pitch, formant, brightness)
 *   -> phase propagation -> LLSM synthesis (layer1 directly, optional PbP)
 *
 * The frame interpolation helpers are adapted from libllsm2
 * (test/demo-stretch.c, GPL-3.0) so that stretched frames keep sane
 * amplitudes / phases when only one side is voiced.
 *
 * NOTE: all LLSM / pyin buffers use FP_TYPE (float in this build).
 */
#include "llsm_render.h"

#include <ciglet/ciglet.h>
#include <libpyin/pyin.h>
#include <llsm.h>

#include <math.h>
#include <stdlib.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#define HOP 220          /* 220 / 44100 = 4.9887 ms */
#define NFFT 2048        /* layer-1 spectral envelope resolution */
#define MAXNHAR 256      /* enough harmonics for low male notes */
#define PI_F 3.14159265358979323846

static double clampd(double v, double lo, double hi) { return v < lo ? lo : (v > hi ? hi : v); }
static double mag2db(double x) {
  if (x < 1e-12) x = 1e-12;
  return 20.0 * log10(x);
}
static FP_TYPE circ_interp(FP_TYPE a, FP_TYPE b, FP_TYPE ratio) {
  FP_TYPE ax = cos_2(a), ay = sin_2(a), bx = cos_2(b), by = sin_2(b);
  FP_TYPE cx = linterp(ax, bx, ratio), cy = linterp(ay, by, ratio);
  return atan2(cy, cx);
}

/* ---- frame interpolation (adapted from demo-stretch.c) ---- */
static void interp_nmframe(llsm_nmframe* dst, llsm_nmframe* src, FP_TYPE ratio) {
  for (int i = 0; i < dst->npsd && i < src->npsd; i++)
    dst->psd[i] = linterp(dst->psd[i], src->psd[i], ratio);

  for (int b = 0; b < dst->nchannel && b < src->nchannel; b++) {
    llsm_hmframe* srceenv = src->eenv[b];
    llsm_hmframe* dsteenv = dst->eenv[b];
    if (!srceenv || !dsteenv) continue;
    dst->edc[b] = linterp(dst->edc[b], src->edc[b], ratio);
    int b_minnhar = srceenv->nhar < dsteenv->nhar ? srceenv->nhar : dsteenv->nhar;
    int b_maxnhar = srceenv->nhar > dsteenv->nhar ? srceenv->nhar : dsteenv->nhar;
    if (dsteenv->nhar < b_maxnhar) {
      dsteenv->ampl = realloc(dsteenv->ampl, sizeof(FP_TYPE) * (size_t)b_maxnhar);
      dsteenv->phse = realloc(dsteenv->phse, sizeof(FP_TYPE) * (size_t)b_maxnhar);
    }
    for (int i = 0; i < b_minnhar; i++) {
      dsteenv->ampl[i] = linterp(dsteenv->ampl[i], srceenv->ampl[i], ratio);
      dsteenv->phse[i] = circ_interp(dsteenv->phse[i], srceenv->phse[i], ratio);
    }
    if (b_maxnhar == srceenv->nhar) {
      for (int i = b_minnhar; i < b_maxnhar; i++) {
        dsteenv->ampl[i] = srceenv->ampl[i];
        dsteenv->phse[i] = srceenv->phse[i];
      }
    }
    dsteenv->nhar = b_maxnhar;
  }
}

/* dst <- blend(dst, src, ratio)  (after demo-stretch.c interp_llsm_frame) */
static void interp_llsm_frame(llsm_container* dst, llsm_container* src, FP_TYPE ratio) {
  const FP_TYPE EPS = 1e-8f;
  FP_TYPE* dst_f0p = llsm_container_get(dst, LLSM_FRAME_F0);
  FP_TYPE* src_f0p = llsm_container_get(src, LLSM_FRAME_F0);
  FP_TYPE dst_f0 = dst_f0p ? *dst_f0p : 0;
  FP_TYPE src_f0 = src_f0p ? *src_f0p : 0;
  llsm_nmframe* dst_nm = llsm_container_get(dst, LLSM_FRAME_NM);
  llsm_nmframe* src_nm = llsm_container_get(src, LLSM_FRAME_NM);
  FP_TYPE* src_rd = llsm_container_get(src, LLSM_FRAME_RD);
  FP_TYPE* dst_rd = llsm_container_get(dst, LLSM_FRAME_RD);
  FP_TYPE* dst_vsphse = llsm_container_get(dst, LLSM_FRAME_VSPHSE);
  FP_TYPE* src_vsphse = llsm_container_get(src, LLSM_FRAME_VSPHSE);
  FP_TYPE* dst_vtmagn = llsm_container_get(dst, LLSM_FRAME_VTMAGN);
  FP_TYPE* src_vtmagn = llsm_container_get(src, LLSM_FRAME_VTMAGN);

  llsm_container* voiced = (dst_f0 <= 0 && src_f0 <= 0) ? NULL : (src_f0 > 0 ? src : dst);
  int bothvoiced = (dst_f0 > 0 && src_f0 > 0);

  int dstnhar = dst_vsphse ? llsm_fparray_length(dst_vsphse) : 0;
  int srcnhar = src_vsphse ? llsm_fparray_length(src_vsphse) : 0;
  int maxnhar = dstnhar > srcnhar ? dstnhar : srcnhar;
  int minnhar = dstnhar < srcnhar ? dstnhar : srcnhar;

  if (!bothvoiced && voiced == src) {
    llsm_container_attach(dst, LLSM_FRAME_F0, llsm_create_fp(src_f0),
                          llsm_delete_fp, llsm_copy_fp);
    if (src_rd)
      llsm_container_attach(dst, LLSM_FRAME_RD, llsm_create_fp(*src_rd),
                            llsm_delete_fp, llsm_copy_fp);
  } else if (voiced == NULL) {
    llsm_container_attach(dst, LLSM_FRAME_F0, llsm_create_fp(0),
                          llsm_delete_fp, llsm_copy_fp);
    llsm_container_attach(dst, LLSM_FRAME_RD, llsm_create_fp(1.0f),
                          llsm_delete_fp, llsm_copy_fp);
  }

  int nspec = dst_vtmagn ? llsm_fparray_length(dst_vtmagn)
             : (src_vtmagn ? llsm_fparray_length(src_vtmagn) : 0);

  if (bothvoiced) {
    llsm_container_attach(dst, LLSM_FRAME_F0, llsm_create_fp(linterp(dst_f0, src_f0, ratio)),
                          llsm_delete_fp, llsm_copy_fp);
    if (dst_rd && src_rd)
      llsm_container_attach(dst, LLSM_FRAME_RD, llsm_create_fp(linterp(*dst_rd, *src_rd, ratio)),
                            llsm_delete_fp, llsm_copy_fp);
    FP_TYPE* vsphse = llsm_create_fparray(maxnhar);
    FP_TYPE* vtmagn = llsm_create_fparray(nspec);
    for (int i = 0; i < minnhar; i++)
      vsphse[i] = circ_interp(dst_vsphse[i], src_vsphse[i], ratio);
    for (int i = 0; i < nspec; i++) {
      FP_TYPE a = (dst_vtmagn && i < llsm_fparray_length(dst_vtmagn)) ? dst_vtmagn[i] : -80.0f;
      FP_TYPE b = (src_vtmagn && i < llsm_fparray_length(src_vtmagn)) ? src_vtmagn[i] : -80.0f;
      vtmagn[i] = linterp(a, b, ratio);
    }
    if (srcnhar > dstnhar)
      for (int i = minnhar; i < maxnhar; i++) vsphse[i] = src_vsphse[i];
    llsm_container_attach(dst, LLSM_FRAME_VSPHSE, vsphse,
                          llsm_delete_fparray, llsm_copy_fparray);
    llsm_container_attach(dst, LLSM_FRAME_VTMAGN, vtmagn,
                          llsm_delete_fparray, llsm_copy_fparray);
  } else if (voiced == src) {
    if (src_vsphse)
      llsm_container_attach(dst, LLSM_FRAME_VSPHSE, llsm_copy_fparray(src_vsphse),
                            llsm_delete_fparray, llsm_copy_fparray);
    if (src_vtmagn) {
      FP_TYPE* vtmagn = llsm_copy_fparray(src_vtmagn);
      FP_TYPE fade = (FP_TYPE)mag2db(ratio > EPS ? ratio : EPS);
      for (int i = 0; i < nspec; i++) vtmagn[i] += fade;
      llsm_container_attach(dst, LLSM_FRAME_VTMAGN, vtmagn,
                            llsm_delete_fparray, llsm_copy_fparray);
    }
  } else {
    if (dst_vtmagn) {
      FP_TYPE* vtmagn = llsm_copy_fparray(dst_vtmagn);
      FP_TYPE fade = (FP_TYPE)mag2db(1.0 - ratio > EPS ? (1.0 - ratio) : EPS);
      for (int i = 0; i < nspec; i++) vtmagn[i] += fade;
      llsm_container_attach(dst, LLSM_FRAME_VTMAGN, vtmagn,
                            llsm_delete_fparray, llsm_copy_fparray);
    }
  }
  if (dst_vtmagn) {
    FP_TYPE* vtmagn = llsm_container_get(dst, LLSM_FRAME_VTMAGN);
    if (vtmagn)
      for (int i = 0; i < llsm_fparray_length(vtmagn); i++)
        if (vtmagn[i] < -100.0f) vtmagn[i] = -100.0f;
  }
  if (dst_nm && src_nm) interp_nmframe(dst_nm, src_nm, ratio);
}

/* ---- melody / f0 helpers ---- */
static double midi_to_hz(double midi) {
  return 440.0 * pow(2.0, (midi - 69.0) / 12.0);
}

static double bend_at(const double* bend, int n, double t_sec, double tempo_bpm) {
  if (!bend || n <= 0) return 0.0;
  if (n == 1) return bend[0];
  double tick = 60.0 / (tempo_bpm * 96.0);
  if (tick <= 0) return bend[0];
  double pos = t_sec / tick;
  double last = (double)(n - 1);
  if (pos <= 0) return bend[0];
  if (pos >= last) return bend[n - 1];
  int i = (int)floor(pos);
  double fr = pos - i;
  return bend[i] * (1.0 - fr) + bend[i + 1] * fr;
}

/* Target pitch for one output frame, taken from the continuous pitch curve
 * with an anti-alias prefilter. Dense pitch input changes many times within
 * a frame; sampling it once per frame (200 Hz) folds everything above
 * ~100 Hz back into the track (e.g. a 250 Hz alternation lands at 50 Hz),
 * so the curve is evaluated on an adaptive sub-grid (a quarter of the
 * smaller of the frame interval and the pitch-point interval) and averaged
 * with a Gaussian kernel (sigma 3.5 ms). This is a true anti-alias filter
 * on the pitch curve: 12 Hz vibrato keeps ~97% depth while a 250 Hz
 * fence is attenuated ~130 dB before the frame grid samples it. */
static double bend_avg_cents(const double* bend, int n, double t_sec,
                             double tempo_bpm, double dt) {
  if (!bend || n <= 0) return 0.0;
  if (n == 1) return bend[0];
  const double sigma = 0.0035;     /* 3.5 ms Gaussian sigma */
  /* The sub-grid has to resolve the pitch-point spacing, not just the
     frame: bend_at() is piecewise linear between points, and sampling it
     with a step that is not a small fraction of the point interval folds
     the corner harmonics straight into baseband. At 200 BPM the point
     interval is 3.125 ms while dt/4 = 1.247 ms (= 2.5 intervals), so an
     alternating +-1200 cent fence left a ~46 cent baseband residual
     (aliased 5th harmonic at 800 Hz vs. the 802 Hz sub-grid rate). */
  double tick = 60.0 / (tempo_bpm * 96.0);
  if (!(tick > 0.0)) tick = dt;
  double base = tick < dt ? tick : dt;
  const double step = base / 4.0;
  int K = (int)ceil(3.0 * sigma / step);
  if (K > 64) K = 64;
  double sum = 0.0, wsum = 0.0;
  for (int k = -K; k <= K; k++) {
    double d = k * step;
    double w = exp(-0.5 * (d * d) / (sigma * sigma));
    sum += w * bend_at(bend, n, t_sec + d, tempo_bpm);
    wsum += w;
  }
  return wsum > 0.0 ? sum / wsum : bend_at(bend, n, t_sec, tempo_bpm);
}

/* f0 of a source frame after linear time interpolation, matching
 * interp_llsm_frame (which only blends when both sides are voiced). */
static double frame_old_f0(const FP_TYPE* f0, int nfrm, int base, double ratio) {
  if (!f0 || base < 0 || base >= nfrm) return 0.0;
  double a = f0[base] > 0.0f ? (double)f0[base] : 0.0;
  if (ratio <= 0.0 || base + 1 >= nfrm) return a;
  double b = f0[base + 1] > 0.0f ? (double)f0[base + 1] : 0.0;
  if (a > 0.0 && b > 0.0) return a * (1.0 - ratio) + b * ratio;
  return a > 0.0 ? a : b;
}

/* Dense / jumpy pitch data cannot be synthesised frame by frame: a 5 ms
 * frame grid can only represent pitch changes slow compared to its rate, so
 * pitch points that flip between far-apart notes every few ms make each
 * frame need a different harmonic stack and the harmonic model collapses
 * into broadband noise. Condition the target pitch track into something the
 * frame grid can carry while leaving the timbre (spectral envelope, noise,
 * harmonic count) governed by one smooth f0 trajectory:
 *   1) two passes of a 3-point moving average in the log2(cents) domain
 *      (zero-phase; a 12 Hz vibrato keeps ~90% of its depth),
 *   2) a slew limit of max_slew_cents per frame so anything left becomes a
 *      short glide instead of a step (an octave jump needs >=8 frames).
 * Voiced runs are processed independently; unvoiced frames stay 0. */
static void smooth_pitch_track(double* f0, int n, int passes,
                               double max_slew_cents) {
  if (n <= 0) return;
  double* tmp = malloc(sizeof(double) * (size_t)n);
  if (!tmp) return;
  double slew = max_slew_cents > 0.0 ? max_slew_cents / 1200.0 : 0.0;
  int i = 0;
  while (i < n) {
    if (f0[i] <= 0.0) { i++; continue; }
    int a = i;
    while (i < n && f0[i] > 0.0) i++;
    int len = i - a;
    for (int k = 0; k < len; k++) f0[a + k] = log2(f0[a + k]);
    if (len >= 2) {
      for (int p = 0; p < passes; p++) {
        for (int k = 0; k < len; k++) {
          double l = f0[a + (k > 0 ? k - 1 : k)];
          double c = f0[a + k];
          double r = f0[a + (k + 1 < len ? k + 1 : k)];
          tmp[k] = (l + c + r) / 3.0;
        }
        for (int k = 0; k < len; k++) f0[a + k] = tmp[k];
      }
      if (slew > 0.0) {
        for (int k = 1; k < len; k++) {
          double d = f0[a + k] - f0[a + k - 1];
          if (d > slew) f0[a + k] = f0[a + k - 1] + slew;
          else if (d < -slew) f0[a + k] = f0[a + k - 1] - slew;
        }
      }
    }
    for (int k = 0; k < len; k++) f0[a + k] = exp2(f0[a + k]);
  }
  free(tmp);
}

static double median_f0(const FP_TYPE* f0, int n) {
  FP_TYPE* tmp = malloc(sizeof(FP_TYPE) * (size_t)(n > 0 ? n : 1));
  int m = 0;
  for (int i = 0; i < n; i++)
    if (f0[i] > 0) tmp[m++] = f0[i];
  if (m == 0) { free(tmp); return 0.0; }
  for (int i = 1; i < m; i++) {
    FP_TYPE v = tmp[i];
    int j = i - 1;
    while (j >= 0 && tmp[j] > v) { tmp[j + 1] = tmp[j]; j--; }
    tmp[j + 1] = v;
  }
  double r = tmp[m / 2];
  free(tmp);
  return r;
}

/* UTAU O flag: low shelf -10*O/100 dB below 500 Hz, high shelf +10*O/100 dB
 * above 2 kHz, cosine transition in between (same as tn_fnds). */
static double opening_db(double freq, double O) {
  double opn = O / 100.0;
  const double sRatio = -10.0, eRatio = 10.0;
  const double sFreq = 500.0, eFreq = 2000.0;
  if (freq <= sFreq) return sRatio * opn;
  if (freq >= eFreq) return eRatio * opn;
  double t = (0.5 + 0.5 * cos(PI_F + PI_F / (eFreq - sFreq) * (freq - sFreq)));
  return (t * (eRatio - sRatio) + sRatio) * opn;
}

/* Ao flag: MORESampler Mo-compatible openness.
 *
 * MORESampler implements Mo as a second-order resonator whose double pole sits
 * at exp(-300*pi/fs) on the unit circle, evaluated at (freq - f0) and
 * normalized to unity at f0; the log-magnitude is scaled by -Mo/300 (see
 * OpenMoresampler lmix/lmix_synth.c, lmix_gender_warp). With ln-amplitude
 * (neper) units the resulting gain is
 *
 *   delta_dB = 20 * log10(|1 + r*e^{-i*theta}|^2 / (1-r)^2) * Ao / 300
 *   r = exp(-300*pi/fs),  theta = 2*pi*(freq - f0)/fs + pi
 *
 * which anchors the fundamental at 0 dB and lifts everything above/below it
 * (up to ~26 dB at Nyquist for Ao=+100). Negative Ao reverses the curve.
 * The same dB curve is applied to the noise PSD (see modify_spectrum) so the
 * noise floor tilts with the harmonics, matching MORESampler's Mo. */
static double openness_db(double freq, double f0, double Ao, int fs) {
  Ao = clampd(Ao, -100.0, 100.0);
  if (fabs(Ao) < 1e-6) return 0.0;
  double r = exp(-300.0 * M_PI / (double)fs);
  double theta = 2.0 * M_PI * (freq - f0) / (double)fs + M_PI;
  double num = 1.0 + 2.0 * r * cos(theta) + r * r;
  double den = (1.0 - r) * (1.0 - r);
  if (num < 1e-12) num = 1e-12;
  return 20.0 * log10(num / den) * (Ao / 300.0);
}

/* Frequencies of the 64-bin warped noise PSD vector (same mapping as
 * llsm_warp_frequency(0, fnyq, npsd, noswarp)). */
static FP_TYPE* make_noise_axis(llsm_container* conf, int* npsd_out) {
  int* npsd = llsm_container_get(conf, LLSM_CONF_NPSD);
  FP_TYPE* warp = llsm_container_get(conf, LLSM_CONF_NOSWARP);
  FP_TYPE* fnyq = llsm_container_get(conf, LLSM_CONF_FNYQ);
  *npsd_out = 0;
  if (!npsd || !warp || !fnyq || *npsd <= 0) return NULL;
  int n = *npsd;
  FP_TYPE* axis = calloc((size_t)n, sizeof(FP_TYPE));
  if (!axis) return NULL;
  double wmax = 5000.0 * log(1.0 + (double)*fnyq / (double)*warp);
  for (int i = 0; i < n; i++)
    axis[i] = (FP_TYPE)((double)*warp *
      (exp(((double)i / (double)n * wmax) / 5000.0) - 1.0));
  *npsd_out = n;
  return axis;
}

/* At flag: glottal tension (OpenUtau TENC / MORESampler Mt / hifisampler Ht).
 * Warp Rd (glottal shape): +At -> smaller Rd (steeper closure, brighter and
 * more pressed), -At -> larger Rd (softer, more lax). The harmonic magnitudes
 * are rebuilt from Rd during layer-1 synthesis; VSPHSE is shifted by the LF
 * phase difference so the pulse shape stays consistent. */
static void apply_tension(llsm_container* frame, double f0, double At, int fs,
                          const FP_TYPE* nfreq, int npsd) {
  FP_TYPE* rd = llsm_container_get(frame, LLSM_FRAME_RD);
  if (!rd) return;
  double old_rd = clampd((double)*rd, 0.05, 3.0);
  double new_rd = clampd(old_rd * pow(0.35, At / 100.0), 0.05, 3.0);
  if (fabs(new_rd - old_rd) < 1e-4) return;

  lfmodel g_old = lfmodel_from_rd((FP_TYPE)old_rd, (FP_TYPE)(1.0 / f0), 1.0);
  lfmodel g_new = lfmodel_from_rd((FP_TYPE)new_rd, (FP_TYPE)(1.0 / f0), 1.0);

  FP_TYPE* vsp = llsm_container_get(frame, LLSM_FRAME_VSPHSE);
  if (vsp && f0 > 0.0) {
    int nh = llsm_fparray_length(vsp);
    if (nh > 0) {
      FP_TYPE* freq = malloc(sizeof(FP_TYPE) * (size_t)nh);
      FP_TYPE* ph_old = calloc((size_t)nh, sizeof(FP_TYPE));
      FP_TYPE* ph_new = calloc((size_t)nh, sizeof(FP_TYPE));
      if (freq && ph_old && ph_new) {
        for (int i = 0; i < nh; i++) freq[i] = (FP_TYPE)(f0 * (i + 1));
        lfmodel_spectrum(g_old, freq, nh, ph_old);
        lfmodel_spectrum(g_new, freq, nh, ph_new);
        for (int i = 0; i < nh; i++)
          vsp[i] = wrap(vsp[i] + (ph_new[i] - ph_old[i]));
      }
      free(freq);
      free(ph_old);
      free(ph_new);
    }
  }

  /* Link the noise channel to the glottal-source change. Harmonics change by
   * lfmodel(new_rd)/lfmodel(old_rd) (normalized at the fundamental), so apply
   * the same dB curve to the noise PSD. Without this, -At makes the harmonics
   * dull while the breath noise stays bright ("muffled but sandy"). */
  llsm_nmframe* nm = llsm_container_get(frame, LLSM_FRAME_NM);
  if (nm && nm->psd && nm->npsd > 0 && nfreq && npsd > 0 && f0 > 0.0) {
    int nh = (int)floor((fs / 2.0) / f0);
    if (nh > MAXNHAR) nh = MAXNHAR;
    if (nh < 2) nh = 2;
    FP_TYPE* freq = malloc(sizeof(FP_TYPE) * (size_t)nh);
    if (freq) {
      for (int i = 0; i < nh; i++) freq[i] = (FP_TYPE)(f0 * (i + 1));
      FP_TYPE* a_old = lfmodel_spectrum(g_old, freq, nh, NULL);
      FP_TYPE* a_new = lfmodel_spectrum(g_new, freq, nh, NULL);
      if (a_old && a_new && a_old[0] > 1e-12f && a_new[0] > 1e-12f) {
        double* db = malloc(sizeof(double) * (size_t)nh);
        if (db) {
          for (int i = 0; i < nh; i++) {
            double r_new = (double)a_new[i] / (double)a_new[0];
            double r_old = (double)a_old[i] / (double)a_old[0];
            db[i] = 20.0 * log10((r_new + 1e-12) / (r_old + 1e-12));
          }
          int m = nm->npsd < npsd ? nm->npsd : npsd;
          for (int j = 0; j < m; j++) {
            double f = (double)nfreq[j];
            double g_db;
            if (f <= f0) g_db = 0.0;
            else if (f >= (double)freq[nh - 1]) g_db = db[nh - 1];
            else {
              double x = f / f0 - 1.0;
              int i0 = (int)floor(x);
              double fr = x - i0;
              if (i0 < 0) { i0 = 0; fr = 0.0; }
              if (i0 >= nh - 1) g_db = db[nh - 1];
              else g_db = db[i0] * (1.0 - fr) + db[i0 + 1] * fr;
            }
            /* MORESampler clamps the LF ratio added to its noise spectrum to
             * +/-0.8 neper (~+/-6.9 dB; its log_2 is actually ln). Keep that limit on the
             * positive side (otherwise a small-Rd source dumps +26 dB of hiss
             * near Nyquist); the negative side may go further because -At is
             * supposed to clean the breath noise along with the harmonics. */
            g_db = clampd(g_db, -18.0, 6.9);
            nm->psd[j] += (FP_TYPE)g_db;
          }
          free(db);
        }
      }
      free(a_old);
      free(a_new);
      free(freq);
    }
  }
  *rd = (FP_TYPE)new_rd;
}

/* Formant-tracking exponent: formants follow the pitch ratio r = new/old as
   r^alpha. 0.0 (the default) keeps the formants where they were recorded,
   which is what Moresampler / WORLD-style engines do: the vowel keeps its
   identity and only the pitch moves. 1.0 = full tracking, i.e. classic
   waveform-resampling UTAU engines (dop / resampler.exe): +5 semitones
   raises every formant by 1.335x, which sounds like a chipmunk on large
   shifts - it is an option, not the default. AOTHERSSAMPLE_FT=0..2 overrides
   it for tuning. */
static double formant_track_alpha(void) {
  static int init = 0;
  static double a = 0.0;
  if (!init) {
    const char* e = getenv("AOTHERSSAMPLE_FT");
    if (e) {
      double v = atof(e);
      if (v >= 0.0 && v <= 2.0) a = v;
    }
    init = 1;
  }
  return a;
}

/* Lip-radiation corner frequency of llsm_lipfilter (Rr/Lr/(2*pi)):
 * Rr = 128/(9*pi^2), Lr = 8*lip_radius/(100*3*pi*340), lip_radius = 1.5.
 * |lip(f)| = (f/fc) / sqrt(1 + (f/fc)^2). */
#define LIP_CORNER_HZ 6123.0
static double lip_ratio_db(double f, double ratio) {
  if (ratio <= 0.0 || fabs(ratio - 1.0) < 1e-6) return 0.0;
  double x = f / LIP_CORNER_HZ;
  double xr = x / ratio;
  if (x < 1e-9) return -20.0 * log10(ratio);
  return -20.0 * log10(ratio) -
         10.0 * log10((1.0 + xr * xr) / (1.0 + x * x));
}

/* LF source tilt indexed by harmonic number k (k = f / f0):
 *   S(k) = 20 log10( |LF(k)| / (k * |LF(1)|) )   [dB relative to H1]
 * llsm_frame_tolayer0() rebuilds the glottal source at the target f0 and
 * multiplies harmonic k by this tilt, i.e. the LF roll-off is applied per
 * harmonic index instead of per absolute frequency.  For a formant-preserving
 * transposition (alpha = 0) the harmonics must keep sampling the recording's
 * envelope at absolute frequency, so the source tilt has to be swapped from
 * the source f0 to the target f0:
 *   delta(f) = S(f / (formant_scale * old_f0)) - S(f / new_f0)
 * alpha = 1 gives formant_scale = new/old, so delta = 0 (classic resampling
 * keeps the harmonic index and needs no correction).  Without it, high notes
 * come out too bright/thin (harmonics 2..12 up to ~8 dB above the recorded
 * envelope) and low notes slightly dark, compared with Moresampler. */
static void lf_source_tilt_correct(FP_TYPE* vt, int nspec, double fnyq,
                                   FP_TYPE rd, double old_f0, double new_f0,
                                   double formant_scale) {
  if (nspec <= 1 || rd <= 0.0f) return;
  if (old_f0 <= 0.0 || new_f0 <= 0.0) return;
  const int nk = 48;
  const double k_lo = 0.08, k_hi = 48.0;
  FP_TYPE fr[nk];
  double ks[nk], sd[nk], lk[nk];
  for (int i = 0; i < nk; i++) {
    ks[i] = k_lo * pow(k_hi / k_lo, (double)i / (double)(nk - 1));
    lk[i] = log(ks[i]);
    fr[i] = (FP_TYPE)(ks[i] * 200.0);
  }
  lfmodel g = lfmodel_from_rd(rd, (FP_TYPE)(1.0 / 200.0), 1.0f);
  FP_TYPE* amp = lfmodel_spectrum(g, fr, nk, NULL);
  FP_TYPE f1 = 200.0f;
  FP_TYPE* a1p = lfmodel_spectrum(g, &f1, 1, NULL);
  if (!amp || !a1p) { free(amp); free(a1p); return; }
  double a1 = (double)a1p[0] > 1e-12 ? (double)a1p[0] : 1e-12;
  free(a1p);
  for (int i = 0; i < nk; i++)
    sd[i] = (double)amp[i] > 1e-12
                ? 20.0 * log10((double)amp[i] / (ks[i] * a1))
                : -120.0;
  free(amp);

  double f_old_eff = old_f0 * formant_scale;
  if (f_old_eff <= 0.0) return;
  for (int j = 0; j < nspec; j++) {
    double f = fnyq * (double)j / (double)(nspec - 1);
    if (f < 1.0) continue;
    double ko = f / f_old_eff, kn = f / new_f0;
    double so = sd[nk - 1], sn = sd[nk - 1];
    double lo = log(ko);
    if (lo <= lk[0]) so = sd[0];
    else if (lo < lk[nk - 1]) {
      int a = 0, b = nk - 1;
      while (b - a > 1) { int m = (a + b) >> 1; if (lk[m] <= lo) a = m; else b = m; }
      double t = (lo - lk[a]) / (lk[b] - lk[a]);
      so = sd[a] + (sd[b] - sd[a]) * t;
    }
    double ln = log(kn);
    if (ln <= lk[0]) sn = sd[0];
    else if (ln < lk[nk - 1]) {
      int a = 0, b = nk - 1;
      while (b - a > 1) { int m = (a + b) >> 1; if (lk[m] <= ln) a = m; else b = m; }
      double t = (ln - lk[a]) / (lk[b] - lk[a]);
      sn = sd[a] + (sd[b] - sd[a]) * t;
    }
    double delta = so - sn;
    if (delta < -72.0) delta = -72.0;
    if (delta > 72.0) delta = 72.0;
    vt[j] += (FP_TYPE)delta;
  }
}

/* Apply spectral modifications to a voiced frame in place.
 *   old_f0: f0 of the (time-interpolated) source frame before transposition.
 *   new_f0: target f0. */
static void modify_spectrum(llsm_container* frame, double old_f0, double new_f0,
                            double base_f0, const RenderParams* p, int fs,
                            const FP_TYPE* nfreq, int npsd) {
  FP_TYPE* vt = llsm_container_get(frame, LLSM_FRAME_VTMAGN);
  int nspec = vt ? llsm_fparray_length(vt) : 0;

  /* Frequency-axis warp of the vocal-tract envelope.  LLSM2 keeps VTMAGN on
     an absolute Hz grid, whereas classic UTAU engines resample the waveform
     so every formant scales 1:1 with the pitch ratio.  Resample the envelope
     at f / (ratio^alpha * g_factor) to reproduce that; the g flag is a plain
     manual formant offset on top (+g = formants down, -g = up, factor
     10^(-g/200)), applied per frame from the actual source/target f0 so pitch
     curves and vibrato carry the formants along as an engine would.  g=0 and
     alpha=0 (default) keeps formants at the recorded pitch like Moresampler;
     alpha=1 equals the classic dop waveform-resampling behaviour. */
  double ratio = 1.0;
  if (old_f0 > 0.0 && new_f0 > 0.0)
    ratio = new_f0 / old_f0;
  else if (base_f0 > 0.0 && new_f0 > 0.0)
    ratio = new_f0 / base_f0;
  double g_factor = (fabs(p->g) > 1e-6) ? pow(10.0, -p->g / 200.0) : 1.0;
  double formant_scale = pow(ratio, formant_track_alpha()) * g_factor;

  if (vt && nspec > 0) {
    double fnyq = fs / 2.0;

    if (fabs(formant_scale - 1.0) > 1e-4 || fabs(ratio - 1.0) > 1e-4) {
      FP_TYPE* tmp = malloc(sizeof(FP_TYPE) * (size_t)nspec);
      if (tmp) {
        for (int j = 0; j < nspec; j++) {
          double x = (double)j / formant_scale;
          double v;
          if (x >= nspec - 1) v = vt[nspec - 1];
          else if (x <= 0.0) v = vt[0];
          else {
            int i0 = (int)floor(x);
            double fr = x - i0;
            v = (double)vt[i0] * (1.0 - fr) + (double)vt[i0 + 1] * fr;
          }
          /* LLSM layer-1 synthesis multiplies the envelope by the lip
             radiation |lip(k*f_new)|, while analysis divided it out at
             |lip(k*f_old)|.  Without this ratio a transposed note is tilted
             by |lip(f_new)|/|lip(f_old)|: harmonics below ~6 kHz gain the
             full pitch ratio while those above it stay flat, which made high
             notes dull and low notes boomy relative to a classic resampler.
             Pre-multiplying by |lip(f/ratio)|/|lip(f)| cancels it exactly. */
          v += lip_ratio_db(fnyq * (double)j / (double)(nspec - 1), ratio);
          tmp[j] = (FP_TYPE)v;
        }
        memcpy(vt, tmp, sizeof(FP_TYPE) * (size_t)nspec);
        free(tmp);
      }
    }
    if (old_f0 > 0.0 && new_f0 > 0.0 && ratio > 1.0 + 1e-4 &&
        fabs(formant_scale - ratio) > 1e-4) {
      FP_TYPE* rd = llsm_container_get(frame, LLSM_FRAME_RD);
      if (rd)
        lf_source_tilt_correct(vt, nspec, fnyq, *rd, old_f0, new_f0,
                               formant_scale);
    }
    if (fabs(p->O) > 1e-6) {
      for (int j = 0; j < nspec; j++) {
        double freq = fnyq * j / (double)(nspec - 1);
        vt[j] += (FP_TYPE)opening_db(freq, p->O);
      }
    }
    if (fabs(p->Ao) > 1e-6 && new_f0 > 0.0) {
      for (int j = 0; j < nspec; j++) {
        double freq = fnyq * j / (double)(nspec - 1);
        vt[j] += (FP_TYPE)openness_db(freq, new_f0, p->Ao, fs);
      }
    }

    /* LF source tilt: llsm_frame_tolayer0 applies the LF roll-off per
       harmonic index at the new f0.  lf_source_tilt_correct() swaps that
       tilt back to the recorded absolute-frequency envelope whenever the
       formant mapping differs from 1:1 (alpha != 1).  The old code only
       corrected down-shifts and used absolute-frequency LF values that
       ignored the per-harmonic normalisation, which made notes duller the
       lower they went; the version above is exact for both directions. */
  }

  /* Noise channel: shape edits (Ao/Ab) and the same frequency-axis warp as
     the harmonics, so breath noise keeps its formants and does not stay at
     the source positions on transposed notes. */
  llsm_nmframe* nm = llsm_container_get(frame, LLSM_FRAME_NM);
  if (nm && nm->psd && nfreq && npsd > 0) {
    int m = nm->npsd < npsd ? nm->npsd : npsd;
    if (m > 1 && fabs(formant_scale - 1.0) > 1e-4) {
      FP_TYPE* tmp = malloc(sizeof(FP_TYPE) * (size_t)m);
      if (tmp) {
        for (int j = 0; j < m; j++) {
          double f = (double)nfreq[j] / formant_scale;
          if (f <= (double)nfreq[0]) tmp[j] = nm->psd[0];
          else if (f >= (double)nfreq[m - 1]) tmp[j] = nm->psd[m - 1];
          else {
            int lo = 0, hi = m - 1;
            while (hi - lo > 1) {
              int mid = (lo + hi) / 2;
              if ((double)nfreq[mid] <= f) lo = mid;
              else hi = mid;
            }
            double span = (double)nfreq[hi] - (double)nfreq[lo];
            double fr = span > 1e-9 ? (f - (double)nfreq[lo]) / span : 0.0;
            tmp[j] = (FP_TYPE)(nm->psd[lo] * (1.0 - fr) + nm->psd[hi] * fr);
          }
        }
        memcpy(nm->psd, tmp, sizeof(FP_TYPE) * (size_t)m);
        free(tmp);
      }
    }
    if (fabs(p->Ao) > 1e-6 && new_f0 > 0.0) {
      for (int j = 0; j < m; j++)
        nm->psd[j] += (FP_TYPE)openness_db((double)nfreq[j], new_f0, p->Ao, fs);
    }
    if (p->Ab > 1e-6) {
      /* MORESampler Mb > 0: progressive low-frequency roll-off below 3 kHz
       * (noise PSD multiplied by rest + (1-rest)*f/3000). The overall Mb gain
       * is applied after synthesis, so this is shape only. */
      double rest = 1.0 - clampd(p->Ab, 0.0, 100.0) * 0.01;
      for (int j = 0; j < m; j++) {
        double f = (double)nfreq[j];
        if (f < 3000.0) {
          double factor = rest + (1.0 - rest) * (f / 3000.0);
          if (factor < 1e-4) factor = 1e-4;
          nm->psd[j] += (FP_TYPE)(20.0 * log10(factor));
        }
      }
    }
  }

  if (fabs(p->At) > 1e-6)
    apply_tension(frame, new_f0, p->At, fs, nfreq, npsd);

  /* No per-frame gain compensation here: overall level is matched once per
     note from voiced RMS in render_vocal(). */
}

/* Keep the harmonic count consistent with the new f0.
 * - new f0 higher: drop harmonics above Nyquist (prevents aliasing).
 * - new f0 lower: extend VSPHSE with LF-model source phases so the vowel keeps
 *   its high-frequency harmonics instead of becoming dull.
 * Returns -1 if not even the fundamental fits below Nyquist. */
static int fit_harmonics(llsm_container* frame, double f0, int fs) {
  FP_TYPE* vsp = llsm_container_get(frame, LLSM_FRAME_VSPHSE);
  if (!vsp || f0 <= 0.0) return 0;
  int nh = llsm_fparray_length(vsp);
  if (nh <= 0) return 0;
  int maxh = (int)floor((fs / 2.0) / f0);
  if (maxh > MAXNHAR) maxh = MAXNHAR;
  if (maxh < 1) return -1;

  if (maxh < nh) {
    FP_TYPE* nv = llsm_create_fparray(maxh);
    memcpy(nv, vsp, sizeof(FP_TYPE) * (size_t)maxh);
    llsm_container_attach(frame, LLSM_FRAME_VSPHSE, nv,
                          llsm_delete_fparray, llsm_copy_fparray);
  } else if (maxh > nh) {
    FP_TYPE* nv = llsm_create_fparray(maxh);
    memcpy(nv, vsp, sizeof(FP_TYPE) * (size_t)nh);
    FP_TYPE* rd = llsm_container_get(frame, LLSM_FRAME_RD);
    if (rd) {
      FP_TYPE* freq = malloc(sizeof(FP_TYPE) * (size_t)maxh);
      FP_TYPE* ph = calloc((size_t)maxh, sizeof(FP_TYPE));
      if (freq && ph) {
        for (int i = 0; i < maxh; i++) freq[i] = (FP_TYPE)(f0 * (i + 1));
        lfmodel glott = lfmodel_from_rd(*rd, (FP_TYPE)(1.0 / f0), 1.0);
        lfmodel_spectrum(glott, freq, maxh, ph);
        FP_TYPE p0 = ph[0];
        for (int i = nh; i < maxh; i++)
          nv[i] = wrap(ph[i] - p0 * (FP_TYPE)(i + 1));
      }
      free(freq);
      free(ph);
    }
    llsm_container_attach(frame, LLSM_FRAME_VSPHSE, nv,
                          llsm_delete_fparray, llsm_copy_fparray);
  }
  return 0;
}

int render_vocal(const float* x, int nx, int fs, const RenderParams* p,
                 float** out_ptr, int* nout_ptr, char* err, int errlen) {
  if (fs != 44100) {
    snprintf(err, (size_t)errlen, "internal: render expects 44100 Hz input");
    return -1;
  }
  if (nx < HOP * 8) {
    snprintf(err, (size_t)errlen, "input too short (%d samples)", nx);
    return -1;
  }
  const double dt = (double)HOP / fs;
  const double full_sec = (double)nx / fs;

  /* Crop to the part of the sample that can map into this note, plus a
     margin for the F0/spectral analysis windows. VCV recordings are often
     several seconds long while a note uses only part of them; analysing the
     whole file per note dominated render time. */
  const float* xa = x;
  int nxa = nx;
  double crop_ms = 0.0;
  {
    double full_ms = full_sec * 1000.0;
    double e_ms = (p->cutoff_ms < 0.0) ? (p->offset_ms - p->cutoff_ms)
                                       : (full_ms - p->cutoff_ms);
    if (e_ms > full_ms) e_ms = full_ms;
    double margin = 120.0;
    double s0 = p->offset_ms - margin;
    double s1 = e_ms + margin;
    if (s0 < 0.0) s0 = 0.0;
    if (s1 > full_ms) s1 = full_ms;
    int i0 = (int)floor(s0 * fs / 1000.0);
    int i1 = (int)ceil(s1 * fs / 1000.0);
    if (i0 < 0) i0 = 0;
    if (i1 > nx) i1 = nx;
    if ((i0 > 0 || i1 < nx) && i1 - i0 >= HOP * 8) {
      xa = x + i0;
      nxa = i1 - i0;
      crop_ms = (double)i0 * 1000.0 / fs;
    }
  }
  const double dur_sec = (double)nxa / fs;

  /* 1. F0 (pyin) */
  int nfrm_src = 0;
  pyin_config pc = pyin_init(HOP);
  pc.fmin = 50.0;
  pc.fmax = 1100.0; /* allow high voices / high notes */
  pc.trange = 24;
  pc.bias = 2.0;
  pc.nf = (int)ceil(fs * 0.025);
  FP_TYPE* f0 = pyin_analyze(pc, (FP_TYPE*)xa, nxa, fs, &nfrm_src);
  if (!f0 || nfrm_src < 4) {
    snprintf(err, (size_t)errlen, "F0 analysis failed");
    free(f0);
    return -2;
  }

  /* 2. layer0 + layer1 analysis */
  llsm_aoptions* aopt = llsm_create_aoptions();
  aopt->thop = (FP_TYPE)HOP / fs;
  aopt->maxnhar = MAXNHAR;
  llsm_chunk* src = llsm_analyze(aopt, (FP_TYPE*)xa, nxa, fs, f0, nfrm_src, NULL);
  if (!src) {
    snprintf(err, (size_t)errlen, "LLSM analysis failed");
    llsm_delete_aoptions(aopt);
    free(f0);
    return -3;
  }
  llsm_chunk_tolayer1(src, NFFT);
  llsm_chunk_phasesync_rps(src, 1);
  int npsd = 0;
  FP_TYPE* nfreq = make_noise_axis(src->conf, &npsd);
  /* llsm_layer1 keeps the original layer-0 HM in the frame; synthesis would use
     that stale HM instead of our edited layer-1 parameters. Drop it. */
  for (int i = 0; i < nfrm_src; i++)
    llsm_container_attach(src->frames[i], LLSM_FRAME_HM, NULL, NULL, NULL);

  double base_f0 = median_f0(f0, nfrm_src);

  /* d flag: smooth the source f0 contour used for retained modulation
     (5 ms box average over voiced neighbours). Analysis itself still uses the
     raw pyin f0 so harmonic extraction stays aligned with the recording. */
  double* f0_mod = malloc(sizeof(double) * (size_t)nfrm_src);
  {
    int rad = (int)lround(clampd(p->d, 0.0, 20.0));
    for (int i = 0; i < nfrm_src; i++) {
      if (f0[i] <= 0.0) { f0_mod[i] = 0.0; continue; }
      if (rad <= 0) { f0_mod[i] = (double)f0[i]; continue; }
      double sum = 0.0;
      int cnt = 0;
      for (int k = i - rad; k <= i + rad; k++) {
        if (k >= 0 && k < nfrm_src && f0[k] > 0.0f) {
          sum += (double)f0[k];
          cnt++;
        }
      }
      f0_mod[i] = cnt > 0 ? sum / cnt : (double)f0[i];
    }
  }

  /* 3. Time mapping */
  double vel = pow(2.0, 1.0 - clampd(p->velocity, 0.0, 200.0) / 100.0);
  double start_ms = p->offset_ms;
  double end_ms = (p->cutoff_ms < 0.0) ? (p->offset_ms - p->cutoff_ms)
                                       : (full_sec * 1000.0 - p->cutoff_ms);
  double con_ms = p->offset_ms + p->consonant_ms;
  if (end_ms > full_sec * 1000.0) end_ms = full_sec * 1000.0;
  if (end_ms < start_ms) end_ms = start_ms;
  if (con_ms > end_ms) con_ms = end_ms;
  if (con_ms < start_ms) con_ms = start_ms;
  /* shift into the cropped analysis timeline */
  start_ms -= crop_ms;
  end_ms -= crop_ms;
  con_ms -= crop_ms;

  /* UTAU length is the TOTAL output duration in ms. consonant is the fixed
     (unstretched) onset; the remaining length - vel*consonant is the stretched
     vowel region. MORESampler uses the same convention. */
  int n_total = (int)lround(p->length_ms / (1000.0 * dt));
  if (n_total < 1) n_total = 1;
  double fixed_out_ms = clampd(vel * p->consonant_ms, 0.0, p->length_ms);
  int n_cons = (p->consonant_ms > 0.0)
                   ? (int)lround(fixed_out_ms / (1000.0 * dt))
                   : 0;
  if (n_cons < 0) n_cons = 0;
  if (n_cons > n_total) n_cons = n_total;
  int n_stretch = n_total - n_cons;
  int nfrm_out = n_total;
  double stretch_out_ms = p->length_ms - fixed_out_ms;

  double src_stretch_ms = end_ms - con_ms;
  int src_longer_than_target = (src_stretch_ms > stretch_out_ms + 1e-6);

  llsm_container* conf_new = llsm_copy_container(src->conf);
  llsm_container_attach(conf_new, LLSM_CONF_NFRM, llsm_create_int(nfrm_out),
                        llsm_delete_int, llsm_copy_int);
  llsm_chunk* dst = llsm_create_chunk(conf_new, 0);
  llsm_delete_container(conf_new);

  double* frame_gain = calloc((size_t)nfrm_out, sizeof(double));
  double* f0_final = calloc((size_t)nfrm_out, sizeof(double));
  int src_lo = nfrm_src, src_hi = -1;

  /* First pass: time mapping + raw target pitch for every output frame.
     The pitch track is then smoothed (smooth_pitch_track) before any frame
     is built, so the spectral edits and the synthesis share one smooth f0. */
  int* frm_base = malloc(sizeof(int) * (size_t)nfrm_out);
  double* frm_ratio = malloc(sizeof(double) * (size_t)nfrm_out);
  double* old_f0_arr = calloc((size_t)nfrm_out, sizeof(double));
  double* new_f0_arr = calloc((size_t)nfrm_out, sizeof(double));

  for (int j = 0; j < nfrm_out; j++) {
    double t_ms;
    if (j < n_cons) {
      t_ms = start_ms + (con_ms - start_ms) * ((double)j / (double)n_cons);
    } else {
      int k = j - n_cons;
      if (src_longer_than_target) {
        t_ms = con_ms + k * dt * 1000.0;
      } else {
        t_ms = con_ms + src_stretch_ms * ((double)k / (double)n_stretch);
      }
    }
    t_ms = clampd(t_ms, 0.0, dur_sec * 1000.0);
    double pos = (t_ms / 1000.0) / dt; /* fractional source frame index */
    if (pos < 0) pos = 0;
    if (pos > nfrm_src - 1) pos = nfrm_src - 1;
    int base = (int)floor(pos);
    double ratio = pos - base;
    if (base >= nfrm_src - 1) { base = nfrm_src - 1; ratio = 0.0; }
    if (ratio < 1e-4) ratio = 0.0;
    frm_base[j] = base;
    frm_ratio[j] = ratio;

    double old_f0 = frame_old_f0(f0, nfrm_src, base, ratio);
    old_f0_arr[j] = old_f0;
    double new_f0 = 0.0;
    if (old_f0 > 0.0) {
      double t_out = (double)j * dt;
      double cents = bend_avg_cents(p->bend_cents, p->bend_n, t_out,
                                    p->tempo_bpm, dt);
      double midi = p->note_midi + cents / 100.0 + p->t_cents / 100.0;
      new_f0 = midi_to_hz(midi);
      double mod = p->modulation / 100.0;
      if (mod > 0.0 && base_f0 > 0.0) {
        double old_mod = f0_mod[base];
        if (base + 1 < nfrm_src && f0_mod[base + 1] > 0.0 &&
            f0_mod[base] > 0.0 && ratio > 0.0)
          old_mod = f0_mod[base] * (1.0 - ratio) + f0_mod[base + 1] * ratio;
        /* Preserve relative pitch deviation (cents), not a fixed Hz offset:
           new_f0 = note * (src_f0 / base_f0)^(mod/100), so vibrato depth scales
           with pitch just like transposing the source contour. */
        if (old_mod > 0.0) new_f0 *= pow(old_mod / base_f0, mod);
      }
      if (p->W >= 50.0) new_f0 = p->W;
      if (p->W < 0.0) new_f0 = 0.0;
      if (new_f0 < 1.0) new_f0 = 0.0;
    }
    new_f0_arr[j] = new_f0;
  }
  /* Keep dense pitch data from collapsing the harmonic model (see above). */
  smooth_pitch_track(new_f0_arr, nfrm_out, 2, 150.0);

  for (int j = 0; j < nfrm_out; j++) {
    int base = frm_base[j];
    double ratio = frm_ratio[j];
    double old_f0 = old_f0_arr[j];
    double new_f0 = new_f0_arr[j];

    llsm_container* fr = llsm_copy_container(src->frames[base]);
    if (ratio > 0.0) interp_llsm_frame(fr, src->frames[base + 1], (FP_TYPE)ratio);

    if (new_f0 > 0.0) {
      modify_spectrum(fr, old_f0, new_f0, base_f0, p, fs, nfreq, npsd);
      if (fit_harmonics(fr, new_f0, fs) < 0) new_f0 = 0.0;
    }
    if (new_f0 > 0.0) {
      if (base < src_lo) src_lo = base;
      int hi = (ratio > 0.0 && base + 1 < nfrm_src) ? base + 1 : base;
      if (hi > src_hi) src_hi = hi;
    }
    llsm_container_attach(fr, LLSM_FRAME_F0, llsm_create_fp((FP_TYPE)new_f0),
                          llsm_delete_fp, llsm_copy_fp);
    f0_final[j] = new_f0;
    if (p->use_pbp && new_f0 > 0.0)
      llsm_container_attach(fr, LLSM_FRAME_PBPSYN, llsm_create_int(1),
                            llsm_delete_int, llsm_copy_int);
    dst->frames[j] = fr;
  }
  free(frm_base);
  free(frm_ratio);
  free(old_f0_arr);
  free(new_f0_arr);

  /* consonant emphasis (b flag): boost unvoiced frames */
  if (p->b > 0.0) {
    double ratio_b = p->b / 20.0;
    for (int j = 0; j < nfrm_out; j++) {
      int lo = j - 5, hi = j + 5;
      if (lo < 0) lo = 0;
      if (hi > nfrm_out - 1) hi = nfrm_out - 1;
      int cnt = 0, unv = 0;
      for (int k = lo; k <= hi; k++) {
        cnt++;
        if (f0_final[k] <= 0.0) unv++;
      }
      frame_gain[j] = 1.0 + ratio_b * (cnt > 0 ? (double)unv / cnt : 0.0);
    }
  } else {
    for (int j = 0; j < nfrm_out; j++) frame_gain[j] = 1.0;
  }

  llsm_chunk_phasepropagate(dst, 1);

  /* 4. synthesise */
  llsm_soptions* sopt = llsm_create_soptions((FP_TYPE)fs);
  sopt->use_l1 = 1;
  llsm_output* o = llsm_synthesize(sopt, dst);
  if (!o) {
    snprintf(err, (size_t)errlen, "LLSM synthesis failed");
    llsm_delete_chunk(dst);
    llsm_delete_chunk(src);
    llsm_delete_soptions(sopt);
    llsm_delete_aoptions(aopt);
    free(f0);
    free(f0_mod);
    free(frame_gain);
    free(f0_final);
    free(nfreq);
    return -4;
  }

  int ny = o->ny;
  double* y = malloc(sizeof(double) * (size_t)ny);

  /* Note-level loudness match: keep the voiced RMS of the render equal to the
     voiced RMS of the source frames actually mapped into this note
     (src_lo..src_hi), not the whole input file. Harmonic density drops as f0
     rises, which otherwise makes high notes a few dB quieter (or louder when
     harmonics land on a formant). One scalar per note preserves the vowel's
     internal dynamics and formant envelope. Computed before the B noise delta
     so B still changes the breath/harmony balance. */
  /* Harmonic and noise channels are matched separately: LLSM's harmonic
     synthesis level falls with the target f0 (an octave down is several dB
     quieter, two octaves down ~16 dB), while the noise channel stays roughly
     constant. Boosting both together with one scalar used to turn low notes
     both quiet and hissy. Match the harmonic RMS to the source note and keep
     the analysed noise near its own source level instead. */
  double rms_gain = 1.0;     /* harmonic channel */
  double rms_noise_gain = 1.0;
  {
    double src_ss = 0.0, out_ss = 0.0;
    long src_cnt = 0, out_cnt = 0;
    for (int i = src_lo; i <= src_hi && i < nfrm_src; i++) {
      if (i < 0 || f0[i] <= 0.0f) continue;
      int n0 = i * HOP, n1 = n0 + HOP;
      if (n0 < 0) n0 = 0;
      if (n1 > nxa) n1 = nxa;
      for (int n = n0; n < n1; n++) { double v = xa[n]; src_ss += v * v; }
      if (n1 > n0) src_cnt += (n1 - n0);
    }
    for (int j = 0; j < nfrm_out; j++) {
      if (f0_final[j] <= 0.0) continue;
      int n0 = j * HOP, n1 = n0 + HOP;
      if (n0 < 0) n0 = 0;
      if (n1 > ny) n1 = ny;
      for (int n = n0; n < n1; n++) {
        double v = (double)o->y_sin[n];
        out_ss += v * v;
      }
      if (n1 > n0) out_cnt += (n1 - n0);
    }
    if (src_cnt > 0 && out_cnt > 0) {
      double src_rms = sqrt(src_ss / (double)src_cnt);
      double out_rms = sqrt(out_ss / (double)out_cnt);
      if (src_rms > 1e-6 && out_rms > 1e-6)
        rms_gain = clampd(src_rms / out_rms, 0.1, 16.0); /* -20..+24 dB guard */
      rms_noise_gain = rms_gain > 1.6 ? 1.6 : rms_gain;
    }
  }

  /* B: UTAU breath flag (+/-6 dB around 50), independent of Ab.
     Ab: MORESampler Mb-compatible breathiness, -100..100:
       Ab > 0 : harmonics *(1 - Ab/100), noise *(1 + Ab/100) (no loudness comp);
       Ab < 0 : noise *((Ab+100)*0.008 + 0.2)  (-100 -> x0.2, -50 -> x0.6);
       Ab == 0: unchanged. */
  double b_db = 6.0 * (clampd(p->B, 0.0, 100.0) - 50.0) / 50.0;
  double b_gain = pow(10.0, b_db / 20.0);
  double ab = clampd(p->Ab, -100.0, 100.0);
  double ab_harm_gain = 1.0;
  double ab_noise_gain = 1.0;
  if (ab > 0.0) {
    double h = 1.0 - ab / 100.0;
    if (h < 1e-3) h = 1e-3; /* whisper floor: -60 dB harmonics */
    ab_harm_gain = h;
    ab_noise_gain = 1.0 + ab / 100.0;
  } else if (ab < 0.0) {
    ab_noise_gain = (ab + 100.0) * 0.008 + 0.2;
  }
  double noise_gain = b_gain * ab_noise_gain;
  for (int i = 0; i < ny; i++) {
    double g = 1.0;
    if (p->b > 0.0) {
      double fp = (double)i / (double)HOP;
      int j0 = (int)floor(fp);
      double fr = fp - j0;
      if (j0 >= nfrm_out - 1) g = frame_gain[nfrm_out - 1];
      else g = frame_gain[j0] * (1.0 - fr) + frame_gain[j0 + 1] * fr;
    }
    y[i] = (rms_gain * ab_harm_gain * (double)o->y_sin[i] +
            rms_noise_gain * noise_gain * (double)o->y_noise[i]) * g;
  }

  /* 5. exact UTAU duration: length ms total (consonant included) */
  int n_target = (int)lround(p->length_ms / 1000.0 * fs);
  if (n_target < 1) n_target = 1;
  float* out = calloc((size_t)n_target, sizeof(float));
  int copy_n = ny < n_target ? ny : n_target;
  for (int i = 0; i < copy_n; i++) out[i] = (float)y[i];

  /* Short half-cosine edge fades (2 ms in, 5 ms out) so trimming at note
     boundaries does not click; the interior is untouched. */
  int fade_in = (int)lround(0.002 * fs);
  int fade_out = (int)lround(0.005 * fs);
  if (fade_in > n_target / 4) fade_in = n_target / 4;
  if (fade_out > n_target / 4) fade_out = n_target / 4;
  for (int i = 0; i < fade_in; i++)
    out[i] = (float)(out[i] * (0.5 - 0.5 * cos(M_PI * i / (double)fade_in)));
  for (int k = 0; k < fade_out; k++)
    out[n_target - 1 - k] = (float)(out[n_target - 1 - k] *
                                    (0.5 - 0.5 * cos(M_PI * k / (double)fade_out)));

  /* 6a. per-note loudness normalise -- ON by default: the whole note is
   *     uniformly scaled so its overall RMS hits a fixed target, evening out
   *     note-to-note level differences from unevenly recorded banks while
   *     keeping the dynamics inside each note.  Runs BEFORE the host volume
   *     argument so per-note vol automation still works as a relative trim.
   *     AOTHERSSAMPLE_LN=<dB> changes the target (default -18);
   *     AOTHERSSAMPLE_LN=off disables it (keep source dynamics verbatim). */
  {
    double ln_target = -18.0;
    int ln_on = 1;
    const char* ln = getenv("AOTHERSSAMPLE_LN");
    if (ln && *ln) {
      if (strcmp(ln, "off") == 0) ln_on = 0;
      else ln_target = atof(ln);
    }
    if (ln_on && n_target > 0) {
      double acc = 0.0;
      for (int i = 0; i < n_target; i++) acc += (double)out[i] * (double)out[i];
      double rms = sqrt(acc / (double)n_target);
      if (rms > 1e-9) {
        double g = pow(10.0, ln_target / 20.0) / rms;
        for (int i = 0; i < n_target; i++) out[i] = (float)(out[i] * g);
      }
    }
  }
  /* 6b. moresampler-style P normalisation (default degree 86, hosts pass
   *     e.g. "P86").  P100 forces the peak to half full scale (the classic
   *     "intensity 100 -> -6 dBFS peak" convention); P0 leaves the waveform
   *     untouched; the degree interpolates between the two gains so that
   *     loudness stays consistent across notes without hard-clipping. */
  if (p->P >= 0.0 && n_target > 0) {
    double k = clampd(p->P, 0.0, 100.0) / 100.0;
    if (k > 1e-9) {
      double peak = 0.0;
      for (int i = 0; i < n_target; i++) {
        double a = fabs(out[i]);
        if (a > peak) peak = a;
      }
      if (peak > 1e-9) {
        double g = (1.0 - k) + k * (0.5 / peak);
        for (int i = 0; i < n_target; i++) out[i] = (float)(out[i] * g);
      }
    }
  }
  /* 6. peak normalise (p flag) then volume */
  if (p->has_p) {
    double peak = 0.0;
    for (int i = 0; i < n_target; i++) {
      double a = fabs(out[i]);
      if (a > peak) peak = a;
    }
    if (peak > 1e-9) {
      double g = pow(10.0, -p->p_db / 20.0) / peak;
      for (int i = 0; i < n_target; i++) out[i] = (float)(out[i] * g);
    }
  }
  double vol = p->volume / 100.0;
  if (fabs(vol - 1.0) > 1e-6)
    for (int i = 0; i < n_target; i++) out[i] = (float)(out[i] * vol);
  /* Peak protection: if the volume boost exceeds full scale, scale the whole
     note down uniformly instead of hard-clipping individual samples. */
  {
    double peak = 0.0;
    for (int i = 0; i < n_target; i++) {
      double a = fabs(out[i]);
      if (a > peak) peak = a;
    }
    if (peak > 1.0) {
      double g = 1.0 / peak;
      for (int i = 0; i < n_target; i++) out[i] = (float)(out[i] * g);
    }
  }

  /* 6c. legacy AOTHERSSAMPLE_LN block removed -- normalisation now runs
   *     before the p flag / volume stages (see 6b above). */

  /* cleanup */
  llsm_delete_output(o);
  llsm_delete_chunk(dst);
  llsm_delete_chunk(src);
  llsm_delete_soptions(sopt);
  llsm_delete_aoptions(aopt);
  free(f0);
  free(f0_mod);
  free(frame_gain);
  free(f0_final);
  free(nfreq);
  free(y);

  *out_ptr = out;
  *nout_ptr = n_target;
  return 0;
}
