---
"quickjs-wasi": minor
---

Update QuickJS-NG from v0.18.0 to [v0.19.0](https://github.com/quickjs-ng/quickjs/releases/tag/v0.19.0). This release includes security fixes, improved exception messages, faster `String.prototype.indexOf` and `includes`, and fixes for `Date` setters and length-tracking typed arrays.

For deterministic tests, override WASI `random_get` to seed `Math.random()`. Overriding `clock_time_get` alone no longer controls the seed. Custom clocks now need to fit in signed 64-bit nanoseconds.

The experimental checkpoint format now stores the wall-clock origin in nanoseconds. Checkpoints from earlier versions must be recreated.
