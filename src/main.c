/* UTAU-compatible resampler CLI backed by LLSM2.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Usage:
 *   resampler <in.wav> <out.wav> <pitch> <velocity> [flags] [offset]
 *             [length] [consonant] [cutoff] [volume] [modulation]
 *             [tempo] [pitch_string]
 */
#include <ciglet/ciglet.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "llsm_render.h"
#include "utau.h"
#include "wavio.h"

#ifdef _WIN32
#include <windows.h>
#endif

static void usage(void) {
  fprintf(stderr,
          "usage: resampler in.wav out.wav pitch velocity [flags] [offset] [length]\n"
          "                 [consonant] [cutoff] [volume] [modulation] [tempo] [pitch_string]\n"
          "  pitch       : note name (e.g. C4, A#3) or frequency in Hz\n"
          "  velocity    : consonant velocity (0..200)\n"
          "  flags       : g t b B O A W p e d Ab At Ao\n"
          "                (only Ab/At/Ao are accepted; unknown flags ignored)\n"
          "  offset      : ms from sample start\n"
          "  length      : total output duration in ms (stretched part = length - vel*consonant)\n"
          "  consonant   : ms of the unstretched onset\n"
          "  cutoff      : ms; negative = end relative to offset\n"
          "  volume      : percent (100 = unchanged)\n"
          "  modulation  : percent of source pitch contour to keep (ratio/cents)\n"
          "  tempo       : e.g. !120\n"
          "  pitch_string: UTAU base64/RLE pitchbend (default AA)\n");
}

static int run_app(int argc, char** argv) {
  if (argc < 2) { usage(); return 1; }
  if (strcmp(argv[1], "-h") == 0 || strcmp(argv[1], "--help") == 0) {
    usage();
    return 0;
  }
  if (argc < 5) { usage(); return 1; }

  const char* in_path = argv[1];
  const char* out_path = argv[2];
  const char* pitch_str = argv[3];
  double velocity = argc > 4 ? atof(argv[4]) : 100.0;
  const char* flags = argc > 5 ? argv[5] : "";
  double offset_ms = argc > 6 ? atof(argv[6]) : 0.0;
  double length_ms = argc > 7 ? atof(argv[7]) : 1000.0;
  double consonant_ms = argc > 8 ? atof(argv[8]) : 0.0;
  double cutoff_ms = argc > 9 ? atof(argv[9]) : 0.0;
  double volume = argc > 10 ? atof(argv[10]) : 100.0;
  double modulation = argc > 11 ? atof(argv[11]) : 0.0;
  const char* tempo_str = argc > 12 ? argv[12] : "!120";
  const char* bend_str = argc > 13 ? argv[13] : "AA";

  if (strcmp(out_path, "nul") == 0 || strcmp(out_path, "/dev/null") == 0) return 0;

  if (length_ms < 0.0) length_ms = 0.0;
  if (consonant_ms < 0.0) consonant_ms = 0.0;

  double note_midi = 60.0;
  if (utau_note_to_midi(pitch_str, &note_midi) != 0) {
    /* fall back: treat as frequency in Hz */
    char* end = NULL;
    double hz = strtod(pitch_str, &end);
    if (end == pitch_str || hz <= 0.0) {
      fprintf(stderr, "error: invalid pitch '%s'\n", pitch_str);
      return 1;
    }
    note_midi = 69.0 + 12.0 * log2(hz / 440.0);
  }

  double tempo_bpm = strtod(tempo_str[0] == '!' ? tempo_str + 1 : tempo_str, NULL);
  if (tempo_bpm <= 0.0) tempo_bpm = 120.0;

  utau_flags_t uf;
  utau_parse_flags(flags, &uf);
  if (getenv("AOTHERSSAMPLE_VERBOSE")) {
    fprintf(stderr, "args: pitch=%s(midi %.2f) vel=%.1f flags='%s' off=%.1f len=%.1f cons=%.1f cut=%.1f vol=%.1f mod=%.1f tempo=%.1f\n",
            pitch_str, note_midi, velocity, flags, offset_ms, length_ms, consonant_ms,
            cutoff_ms, volume, modulation, tempo_bpm);
    fprintf(stderr, "flags parsed: g=%d/%.1f t=%.1f b=%.1f B=%.1f O=%.1f A=%.1f W=%.1f p=%d/%.1f d=%.1f Ab=%.1f At=%.1f Ao=%.1f\n",
            uf.has_g, uf.g, uf.t, uf.b, uf.B, uf.O, uf.A, uf.W, uf.has_p, uf.p, uf.d,
            uf.Ab, uf.At, uf.Ao);
  }

  double* bend = NULL;
  int bend_n = 0;
  utau_decode_pitchbend(bend_str, &bend, &bend_n);

  float* x = NULL;
  int fs = 0, nx = 0;
  if (wav_read_mono(in_path, &x, &fs, &nx) != 0) { free(bend); return 1; }
  if (fs != 44100) {
    int ny = 0;
    double ratio = 44100.0 / (double)fs;
    FP_TYPE* r = cig_rresample((FP_TYPE*)x, nx, (FP_TYPE)ratio, &ny);
    free(x);
    if (!r || ny <= 0) {
      fprintf(stderr, "error: resampling input to 44.1 kHz failed\n");
      free(bend);
      return 1;
    }
    x = (float*)r; /* FP_TYPE is float in this build */
    nx = ny;
    fs = 44100;
  }

  RenderParams p;
  memset(&p, 0, sizeof(p));
  p.fs = 44100;
  p.offset_ms = offset_ms;
  p.length_ms = length_ms;
  p.consonant_ms = consonant_ms;
  p.cutoff_ms = cutoff_ms;
  p.velocity = velocity;
  p.volume = volume;
  p.modulation = modulation;
  p.note_midi = note_midi;
  p.bend_cents = bend;
  p.bend_n = bend_n;
  p.tempo_bpm = tempo_bpm;
  p.g = uf.g; p.has_g = uf.has_g;
  p.t_cents = uf.t;
  p.b = uf.b;
  p.B = uf.B;
  p.Ab = uf.Ab;
  p.At = uf.At;
  p.Ao = uf.Ao;
  p.d = uf.d;
  p.O = uf.O;
  p.A = uf.A;
  p.W = uf.W;
  p.has_p = uf.has_p;
  p.p_db = uf.p;
  p.P = uf.P;
  {
    const char* e = getenv("LLSM_PBP");
    p.use_pbp = (e && atoi(e) != 0) ? 1 : 0;
  }

  float* out = NULL;
  int nout = 0;
  char err[256] = {0};
  int rc = render_vocal(x, nx, fs, &p, &out, &nout, err, (int)sizeof(err));
  free(x);
  free(bend);
  if (rc != 0) {
    fprintf(stderr, "error: %s\n", err[0] ? err : "render failed");
    return 1;
  }
  int wrc = wav_write_pcm16(out_path, out, nout, fs);
  free(out);
  if (wrc != 0) return 1;

  if (getenv("AOTHERSSAMPLE_VERBOSE")) {
    fprintf(stderr, "rendered %s -> %s: %.1f ms, %d frames\n", in_path, out_path,
            (double)nout * 1000.0 / fs, nout);
  }
  return 0;
}

#ifdef _WIN32
/* UTAU / OpenUtau may pass Unicode (e.g. Japanese) file paths. Read the native
 * UTF-16 command line and convert arguments to UTF-8; wavio maps them back to
 * wide paths for file I/O. */
int wmain(int argc, wchar_t** wargv) {
  char** argv = calloc((size_t)argc + 1, sizeof(char*));
  if (!argv) return 1;
  for (int i = 0; i < argc; i++) {
    int n = WideCharToMultiByte(CP_UTF8, 0, wargv[i], -1, NULL, 0, NULL, NULL);
    if (n <= 0) continue;
    argv[i] = malloc((size_t)n);
    if (argv[i]) WideCharToMultiByte(CP_UTF8, 0, wargv[i], -1, argv[i], n, NULL, NULL);
  }
  int rc = run_app(argc, argv);
  for (int i = 0; i < argc; i++) free(argv[i]);
  free(argv);
  return rc;
}
#else
int main(int argc, char** argv) { return run_app(argc, argv); }
#endif
