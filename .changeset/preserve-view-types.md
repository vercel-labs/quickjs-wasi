---
"quickjs-wasi": patch
---

`dump()` now returns a host `DataView` for a guest `DataView` and preserves typed array types, including signed, floating-point, clamped and BigInt arrays. On hosts without `Float16Array`, it returns the raw bits as a `Uint16Array`.
