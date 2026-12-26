# Third-party components

Aotherssample does not vendor third-party source code in this repository. `scripts/bootstrap_deps.sh`
fetches the following projects from their upstream repositories and builds them into
`external/` and `deps/`:

| Component | Upstream | License | Role |
| --- | --- | --- | --- |
| **libllsm2** | <https://github.com/Dreamtonics/libllsm2> | GPL-3.0 | Low-level speech parametric analysis / synthesis (Layer 0, Layer 1, LF model, phase propagation). |
| **ciglet** | <https://github.com/Sleepwalking/ciglet> | BSD (see upstream `readme.md`) | DSP primitives, FFT, resampling, LF model helpers. |
| **libgvps** | <https://github.com/Sleepwalking/libgvps> | BSD-3-Clause | Viterbi / state-machine helpers used by libpyin. |
| **libpyin** | <https://github.com/Sleepwalking/libpyin> | See upstream repository | Probabilistic YIN F0 estimation used to drive LLSM analysis. |

Notes:

- `libllsm2` is licensed under GPL-3.0 and its README states that the authors' pending
  LLSM-related patent is licensed royalty-free to libllsm2 users under GPL-3.0 terms.
- Because Aotherssample links against `libllsm2`, Aotherssample itself is distributed under
  GPL-3.0-or-later. See `LICENSE`.
- A minimal stub header for `libihnm/ihnm.h` is generated during bootstrap because
  `libllsm2/layer0.c` includes it without using any of its symbols.


## Local modifications

`libllsm2` is vendored with two small local changes for rendering speed:
`dsputils.c` (`llsm_harmonic_analysis`) and `layer1.c` (`llsm_analyze_rd`,
`llsm_chunk_tolayer1`) carry `#pragma omp parallel for` guards (active only
when compiled with `-fopenmp`). Numerical results are unchanged; only the
per-frame loops run in parallel.
