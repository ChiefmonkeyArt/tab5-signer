# speexdsp (vendored)

- Upstream: https://gitlab.xiph.org/xiph/speexdsp (BSD-3-Clause, see `COPYING`)
- Commit: 7a15878 (2025-07-05)
- Copied: the echo canceller (`mdf.c`), preprocessor (noise suppression and
  AGC, `preprocess.c`, `filterbank.c`) and the KISS FFT they use, plus headers.
- `libspeexdsp/config.h` is ours: floating point, KISS FFT, no resampler.

## T5 patches

None to the library code.
