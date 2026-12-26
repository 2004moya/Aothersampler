/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "wavio.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
static FILE* path_fopen(const char* path, const wchar_t* mode) {
  int n = MultiByteToWideChar(CP_UTF8, 0, path, -1, NULL, 0);
  if (n <= 0) return NULL;
  wchar_t* wp = malloc(sizeof(wchar_t) * (size_t)n);
  if (!wp) return NULL;
  MultiByteToWideChar(CP_UTF8, 0, path, -1, wp, n);
  FILE* f = _wfopen(wp, mode);
  free(wp);
  return f;
}
#define FOPEN_READ(p) path_fopen((p), L"rb")
#define FOPEN_WRITE(p) path_fopen((p), L"wb")
#else
#define FOPEN_READ(p) fopen((p), "rb")
#define FOPEN_WRITE(p) fopen((p), "wb")
#endif

static uint16_t rd16(const uint8_t* p) {
  return (uint16_t)(p[0] | (p[1] << 8));
}
static uint32_t rd32(const uint8_t* p) {
  return (uint32_t)(p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24));
}
static void wr16(FILE* f, uint16_t v) {
  uint8_t b[2] = {(uint8_t)(v & 0xff), (uint8_t)(v >> 8)};
  fwrite(b, 1, 2, f);
}
static void wr32(FILE* f, uint32_t v) {
  uint8_t b[4] = {(uint8_t)(v & 0xff), (uint8_t)((v >> 8) & 0xff),
                  (uint8_t)((v >> 16) & 0xff), (uint8_t)(v >> 24)};
  fwrite(b, 1, 4, f);
}

int wav_read_mono(const char* path, float** out, int* fs_out, int* n_out) {
  FILE* f = FOPEN_READ(path);
  if (!f) {
    fprintf(stderr, "wav: cannot open %s\n", path);
    return -1;
  }
  fseek(f, 0, SEEK_END);
  long sz = ftell(f);
  fseek(f, 0, SEEK_SET);
  if (sz < 44) {
    fclose(f);
    return -2;
  }
  uint8_t* buf = malloc((size_t)sz);
  if (!buf || fread(buf, 1, (size_t)sz, f) != (size_t)sz) {
    free(buf);
    fclose(f);
    return -2;
  }
  fclose(f);

  if (memcmp(buf, "RIFF", 4) != 0 || memcmp(buf + 8, "WAVE", 4) != 0) {
    free(buf);
    fprintf(stderr, "wav: %s is not a RIFF/WAVE file\n", path);
    return -3;
  }

  int fmt_tag = 0, channels = 0, bits = 0, fs = 0;
  long data_off = -1, data_len = 0;
  size_t pos = 12;
  while (pos + 8 <= (size_t)sz) {
    const uint8_t* id = buf + pos;
    uint32_t len = rd32(buf + pos + 4);
    size_t body = pos + 8;
    if (body + len > (size_t)sz) len = (uint32_t)((size_t)sz - body);
    if (memcmp(id, "fmt ", 4) == 0 && len >= 16) {
      fmt_tag = rd16(buf + body);
      channels = rd16(buf + body + 2);
      fs = (int)rd32(buf + body + 4);
      bits = rd16(buf + body + 14);
      if (fmt_tag == 0xFFFE && len >= 40) {
        fmt_tag = rd16(buf + body + 24); /* first two bytes of SubFormat GUID */
      }
    } else if (memcmp(id, "data", 4) == 0) {
      data_off = (long)body;
      data_len = (long)len;
      break;
    }
    pos = body + len + (len & 1);
  }

  if (data_off < 0 || channels <= 0 || fs <= 0 || bits <= 0) {
    free(buf);
    fprintf(stderr, "wav: %s is missing fmt/data chunks\n", path);
    return -4;
  }
  int bytes = bits / 8;
  if (bits % 8 != 0 || bytes <= 0) {
    free(buf);
    fprintf(stderr, "wav: unsupported bit depth %d\n", bits);
    return -5;
  }
  long block_align = (long)channels * bytes;
  long nframes = data_len / block_align;
  if (nframes <= 0) {
    free(buf);
    fprintf(stderr, "wav: no audio frames in %s\n", path);
    return -6;
  }
  float* y = calloc((size_t)nframes, sizeof(float));
  const uint8_t* d = buf + data_off;
  for (long i = 0; i < nframes; i++) {
    double acc = 0.0;
    for (int c = 0; c < channels; c++) {
      const uint8_t* p = d + i * block_align + (long)c * bytes;
      double v = 0.0;
      if (fmt_tag == 3) {
        if (bits == 32) {
          float fv;
          memcpy(&fv, p, 4);
          v = (double)fv;
        } else if (bits == 64) {
          double dv;
          memcpy(&dv, p, 8);
          v = dv;
        }
      } else if (fmt_tag == 1) {
        if (bits == 8) {
          v = ((double)p[0] - 128.0) / 128.0;
        } else if (bits == 16) {
          int16_t s = (int16_t)rd16(p);
          v = (double)s / 32768.0;
        } else if (bits == 24) {
          int32_t s = (int32_t)p[0] | ((int32_t)p[1] << 8) | ((int32_t)p[2] << 16);
          if (s & 0x800000) s |= ~0xFFFFFF;
          v = (double)s / 8388608.0;
        } else if (bits == 32) {
          int32_t s = (int32_t)rd32(p);
          v = (double)s / 2147483648.0;
        }
      }
      acc += v;
    }
    y[i] = (float)(acc / channels);
  }
  free(buf);
  *out = y;
  *fs_out = fs;
  *n_out = (int)nframes;
  return 0;
}

int wav_write_pcm16(const char* path, const float* x, int n, int fs) {
  FILE* f = FOPEN_WRITE(path);
  if (!f) {
    fprintf(stderr, "wav: cannot write %s\n", path);
    return -1;
  }
  uint32_t data_bytes = (uint32_t)n * 2u;
  fwrite("RIFF", 1, 4, f);
  wr32(f, 36 + data_bytes);
  fwrite("WAVE", 1, 4, f);
  fwrite("fmt ", 1, 4, f);
  wr32(f, 16);
  wr16(f, 1);                  /* PCM */
  wr16(f, 1);                  /* mono */
  wr32(f, (uint32_t)fs);
  wr32(f, (uint32_t)fs * 2);   /* byte rate */
  wr16(f, 2);                  /* block align */
  wr16(f, 16);                 /* bits per sample */
  fwrite("data", 1, 4, f);
  wr32(f, data_bytes);
  for (int i = 0; i < n; i++) {
    float v = x[i];
    if (v > 1.0f) v = 1.0f;
    if (v < -1.0f) v = -1.0f;
    long s = lrintf(v * 32767.0f);
    if (s > 32767) s = 32767;
    if (s < -32768) s = -32768;
    wr16(f, (uint16_t)(int16_t)s);
  }
  fclose(f);
  return 0;
}
