# AD4
Simple 4-bit-per-sample ADPCM codec with exact 4:1 compression from PCM16.

## Overview
* Basic technique is to use 2nd-order linear prediction, and a pre-/post-filter pair to reduce tearing artifacts towards Nyquist.
  * This was very important for OpenLara, as the audio is sampled at ~10kHz, meaning Nyquist is at around 5kHz - a very "delicate" band of hearing.
* Sample data is stored as bytes, in LSB-first nybble order.
  * Each nybble is stored as a 2's complement signed value (-8..+7).
* Initial state consists of `y[-2] = 0`, `y[-1] = 0`, `tap[-1] = 0`, `quant[0] = 800h`.
  * `y[n]` is the raw output of the decoded samples, before filtering
  * `quant` is the residuals quantizer (updated per-sample)
  * `tap[n]` is the output of the post-filter: Hpost(z) = 1 / (1 - (7/8)z^-1)
* Decoding goes as:
  * Predict: `p[n] = y[n-1] - y[n-2]`
  * Add residual: `y[n] = p[n] + r[n]*quant[n]` (where `r[n]` comes from the nybble stream)
  * Adapt quantizer: `quant[n+1] = (quant[n] * (27 + 2*abs(r)) + 31) >> 5`
    * Rounding up guarantees the quantizer never collapses to 0.
  * Apply post-filter: `tap[n] = y[n-2] + (tap[n-1] - (tap[n-1] >> 3))`
    * This has an intentional 2-sample delay, as this simplified the assembly GBA decoder.
  * Output: `tap[n]` is 32-bit value that nominally represents a 16-bit PCM sample.
