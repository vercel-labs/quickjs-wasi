---
"quickjs-wasi": minor
---

`toUint8Array()` and `toArrayBuffer()` now copy just the bytes of a `DataView` and support `SharedArrayBuffer`. Detached buffers and out-of-bounds views get distinct errors. Failed extraction and `dump()` no longer leave a pending exception from binary type checks.
