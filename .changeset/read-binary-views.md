---
"quickjs-wasi": minor
---

- `toUint8Array()` and `toArrayBuffer()` now copy just the bytes of a `DataView` and support `SharedArrayBuffer`. Detached buffers and out-of-bounds views get distinct errors. Failed extraction and `dump()` no longer leave a pending exception from binary type checks.
- `dump()` now returns a host `DataView` for a guest `DataView` and preserves typed array types, including signed, floating-point, clamped and BigInt arrays. On hosts without `Float16Array`, it returns the raw bits as a `Uint16Array`.
