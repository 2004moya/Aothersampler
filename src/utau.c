/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "utau.h"

#include <ctype.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

double utau_velocity_factor(double velocity) {
  /* Mirrors straycat: convel is more of a multiplier. 100 -> 1.0, 0 -> 2.0, 200 -> 0.5 */
  double v = velocity;
  if (v < 0) v = 0;
  if (v > 200) v = 200;
  return pow(2.0, 1.0 - v / 100.0);
}

int utau_note_to_midi(const char* note, double* midi_out) {
  if (!note || !*note) return -1;
  const char* p = note;
  while (*p && isspace((unsigned char)*p)) p++;
  char c = (char)toupper((unsigned char)*p);
  int base = -1;
  switch (c) {
    case 'C': base = 0; break;
    case 'D': base = 2; break;
    case 'E': base = 4; break;
    case 'F': base = 5; break;
    case 'G': base = 7; break;
    case 'A': base = 9; break;
    case 'B': base = 11; break;
    default: break;
  }
  if (base < 0) return -1;
  p++;
  if (*p == '#') { base += 1; p++; }
  else if (*p == 'b' || *p == 'B') { base -= 1; p++; }
  char* end = NULL;
  long oct = strtol(p, &end, 10);
  if (end == p) return -1;
  *midi_out = (double)((oct + 1) * 12 + base);
  return 0;
}

static int b64_to_u6(char ch) {
  int c = (unsigned char)ch;
  if (c >= 'a' && c <= 'z') return c - 71;
  if (c >= 'A' && c <= 'Z') return c - 65;
  if (c >= '0' && c <= '9') return c + 4;
  if (c == '+') return 62;
  if (c == '/') return 63;
  return -1;
}

/* Decode every 2 chars to one signed 12-bit int, appended to a dynamic array. */
static int append_stream(const char* s, int len, int** arr, int* n, int* cap) {
  for (int i = 0; i < len; i += 2) {
    if (i + 1 >= len) break;
    int u = (b64_to_u6(s[i]) << 6) | b64_to_u6(s[i + 1]);
    if (u < 0) continue;
    int v = (u & 0x800) ? (u - 4096) : u;
    if (*n >= *cap) {
      *cap = *cap < 16 ? 16 : (*cap * 2);
      *arr = realloc(*arr, sizeof(int) * (size_t)(*cap));
    }
    (*arr)[(*n)++] = v;
  }
  return 0;
}

int utau_decode_pitchbend(const char* s, double** cents_out, int* n_out) {
  int* arr = NULL;
  int n = 0, cap = 0;
  if (!s || !*s) s = "AA";
  const char* p = s;
  while (*p) {
    const char* hash = strchr(p, '#');
    const char* seg_end = hash ? hash : p + strlen(p);
    int seg_len = (int)(seg_end - p);
    if (seg_len > 0) append_stream(p, seg_len, &arr, &n, &cap);
    if (!hash) break;
    /* RLE: repeat last value rle times */
    const char* rle_start = hash + 1;
    char* end = NULL;
    long rle = strtol(rle_start, &end, 10);
    if (end == rle_start) rle = 0;
    if (rle > 0 && n > 0) {
      if ((long)n + rle > cap) {
        while (cap < (long)n + rle) cap = cap < 16 ? 16 : cap * 2;
        arr = realloc(arr, sizeof(int) * (size_t)cap);
      }
      for (long k = 0; k < rle; k++) arr[n + (int)k] = arr[n - 1];
      n += (int)rle;
    }
    p = (end > rle_start) ? end : rle_start;
    if (*p == '#') p++;
  }
  if (n == 0) {
    arr = realloc(arr, sizeof(int));
    arr[0] = 0;
    n = 1;
  }
  /* Keep the decoded curve. If it does not end at zero, append one zero so the
     pitch returns to the note pitch after the data (UTAU semantics). */
  double* out;
  if (arr[n - 1] == 0) {
    out = calloc((size_t)n, sizeof(double));
    for (int i = 0; i < n; i++) out[i] = (double)arr[i];
  } else {
    out = calloc((size_t)n + 1, sizeof(double));
    for (int i = 0; i < n; i++) out[i] = (double)arr[i];
    out[n] = 0.0;
    n += 1;
  }
  free(arr);
  *cents_out = out;
  *n_out = n;
  return 0;
}

/* Parse a number starting at *pp, return 1 if present. Leaves *pp after number. */
static int take_number(const char** pp, double* out) {
  const char* p = *pp;
  char* end = NULL;
  double v = strtod(p, &end);
  if (end == p) return 0;
  *out = v;
  *pp = end;
  return 1;
}

void utau_parse_flags(const char* s, utau_flags_t* f) {
  memset(f, 0, sizeof(*f));
  f->B = 50.0;
  f->P = 86.0;   /* moresampler flag default */
  f->d = 5.0;
  if (!s) return;
  const char* p = s;
  while (*p) {
    char c = *p;
    /* long form gen<N> / genc<N>: same as g<N> (some hosts pass the USTX
       expression abbr "gen" or UTAU's "genc" verbatim into the flags string
       instead of the plain letter g).  Must be matched before the
       single-letter switch, otherwise "gen25" would be parsed as g(0) + e +
       unknown n25 and silently do nothing. */
    if ((c == 'g' || c == 'G') &&
        (p[1] == 'e' || p[1] == 'E') &&
        (p[2] == 'n' || p[2] == 'N')) {
      p += (p[3] == 'c' || p[3] == 'C') ? 4 : 3; /* genc<N> or gen<N> */
      double vg = 0.0;
      const char* qg = p;
      int hasg = take_number(&qg, &vg);
      f->has_g = 1;
      f->g = hasg ? vg : 0.0;
      if (f->g > 100.0) f->g = 100.0;
      if (f->g < -100.0) f->g = -100.0;
      p = qg;
      while (*p && !isalpha((unsigned char)*p)) p++;
      continue;
    }
    /* multi-letter flags used by some WORLD resamplers: skip them whole so
       their trailing letters are not mistaken for our single-letter flags. */
    if ((c == 'f' || c == 'v' || c == 'V') && p[1]) {
      char n1 = p[1];
      if (n1 == 'e' || n1 == 'l' || n1 == 'o' || n1 == 'v' || n1 == 'p' ||
          n1 == 'r' || n1 == 'u' || n1 == 'a' || n1 == 'i') {
        p += 2;
        double dummy;
        const char* q = p;
        take_number(&q, &dummy);
        p = q;
        continue;
      }
    }
    if (c == 'T' && strncmp(p, "Tnr", 3) == 0) {
      p += 3;
      double dummy;
      const char* q = p;
      take_number(&q, &dummy);
      p = q;
      continue;
    }
    /* Two-letter tags starting with A/M/H are consumed whole (including
       their number) so the second letter is never mistaken for a single
       flag. Only the native Ab/At/Ao names are recognised; other tags are
       ignored. */
    if ((c == 'A' || c == 'M' || c == 'H') && p[1] &&
        isalpha((unsigned char)p[1])) {
      char c2 = p[1];
      const char* q2 = p + 2;
      double v2 = 0.0;
      int hasnum2 = take_number(&q2, &v2);
      if (c == 'A' && c2 == 'b') {
        f->Ab = hasnum2 ? v2 : 0.0;
      } else if (c == 'A' && c2 == 't') {
        f->At = hasnum2 ? v2 : 0.0;
      } else if (c == 'A' && c2 == 'o') {
        f->Ao = hasnum2 ? v2 : 0.0;
      }
      p = q2;
      while (*p && !isalpha((unsigned char)*p)) p++;
      continue;
    }
    const char* q = p + 1;
    double v = 0.0;
    int hasnum = take_number(&q, &v);
    switch (c) {
      case 'g':
        f->has_g = 1;
        f->g = hasnum ? v : 0.0;
        if (f->g > 100.0) f->g = 100.0;
        if (f->g < -100.0) f->g = -100.0;
        break;
      case 't': f->t = hasnum ? v : 0.0; break;
      case 'b': f->b = hasnum ? v : 0.0; if (f->b < 0) f->b = 0; if (f->b > 100) f->b = 100; break;
      case 'B': f->B = hasnum ? v : 50.0; if (f->B < 0) f->B = 0; if (f->B > 100) f->B = 100; break;
      case 'A': f->A = hasnum ? v : 0.0; break;
      case 'O': f->O = hasnum ? v : 0.0; if (f->O > 100) f->O = 100; if (f->O < -100) f->O = -100; break;
      case 'W': f->W = hasnum ? v : 0.0; break;
      case 'd': f->d = hasnum ? v : 5.0; break;
      case 'e': f->e = 1; break;
      case 'p':
        f->has_p = 1;
        f->p = hasnum ? v : 6.0;
        break;
      case 'P':
        /* moresampler-style normalisation degree: P100 = full (peak to half
           scale), P0 = off, interpolated between. */
        f->P = hasnum ? v : 100.0;
        if (f->P > 100.0) f->P = 100.0;
        if (f->P < 0.0) f->P = 0.0;
        break;
      default:
        /* unknown single-letter flag: consume the letter and optional number */
        break;
    }
    p = q;
    /* some flag strings have separators; skip anything that is not a letter */
    while (*p && !isalpha((unsigned char)*p)) p++;
  }
  if (f->Ab > 100.0) f->Ab = 100.0;
  if (f->Ab < -100.0) f->Ab = -100.0;
  if (f->At > 100.0) f->At = 100.0;
  if (f->At < -100.0) f->At = -100.0;
  if (f->Ao > 100.0) f->Ao = 100.0;
  if (f->Ao < -100.0) f->Ao = -100.0;
  /* Host-side global formant offset (e.g. making a VB sound more mature
     without retuning the ustx): AOTHERSSAMPLE_G=25 == adding g25 to every
     note's flags.  Positive = darker / more adult, negative = brighter. */
  {
    const char* eg = getenv("AOTHERSSAMPLE_G");
    if (eg && *eg) {
      double dg = atof(eg);
      f->has_g = 1;
      f->g += dg;
      if (f->g > 100.0) f->g = 100.0;
      if (f->g < -100.0) f->g = -100.0;
    }
  }
}
