---
"quickjs-wasi": patch
---

Use native `String.prototype.isWellFormed()` (with regex fallback) in `encodeWtf8` and `stringKeyNeedsValuePath`, and `Uint8Array.prototype.indexOf(0xed)` in `decodeWtf8`, for faster host↔guest string conversion
