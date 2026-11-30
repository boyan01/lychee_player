import 'dart:math' as math;
import 'dart:typed_data';

/// The magnitude spectrum of [samples] (a power of two long): half as many
/// bands from 0 to half the sample rate, each its share of full scale (a
/// full-scale sine reads about 1 in its band), from a Hann-windowed FFT.
Float32List audioSpectrum(Float32List samples) {
  final n = samples.length;
  if (n < 2 || n & (n - 1) != 0) {
    throw ArgumentError.value(n, 'samples.length', 'not a power of two');
  }
  final re = Float64List(n);
  final im = Float64List(n);
  // Hann window; its mean gain is 1/2.
  for (var i = 0; i < n; i++) {
    re[i] = samples[i] * (0.5 - 0.5 * math.cos(2 * math.pi * i / n));
  }
  // Iterative radix-2 FFT: bit-reversed order, then butterflies.
  for (var i = 1, j = 0; i < n; i++) {
    var bit = n >> 1;
    for (; j & bit != 0; bit >>= 1) {
      j ^= bit;
    }
    j ^= bit;
    if (i < j) {
      final t = re[i];
      re[i] = re[j];
      re[j] = t;
    }
  }
  for (var size = 2; size <= n; size <<= 1) {
    final angle = -2 * math.pi / size;
    for (var start = 0; start < n; start += size) {
      for (var k = 0; k < size >> 1; k++) {
        final wr = math.cos(angle * k);
        final wi = math.sin(angle * k);
        final a = start + k;
        final b = a + (size >> 1);
        final xr = re[b] * wr - im[b] * wi;
        final xi = re[b] * wi + im[b] * wr;
        re[b] = re[a] - xr;
        im[b] = im[a] - xi;
        re[a] += xr;
        im[a] += xi;
      }
    }
  }
  final bins = Float32List(n >> 1);
  // A sine of amplitude A peaks at A * n / 4 with the window.
  final scale = 4 / n;
  for (var i = 0; i < bins.length; i++) {
    bins[i] = math.sqrt(re[i] * re[i] + im[i] * im[i]) * scale;
  }
  return bins;
}
