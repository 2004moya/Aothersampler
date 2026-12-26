/* Minimal WAV reader/writer for the resampler.
 *
 * Supports reading: PCM 8/16/24/32-bit and IEEE float 32/64-bit, any channel
 * count (mixed down to mono), WAVE_FORMAT_EXTENSIBLE. Writes 16-bit PCM mono.
 */
/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef AOTHERSSAMPLE_WAVIO_H
#define AOTHERSSAMPLE_WAVIO_H

int wav_read_mono(const char* path, float** out, int* fs, int* n);
int wav_write_pcm16(const char* path, const float* x, int n, int fs);

#endif
