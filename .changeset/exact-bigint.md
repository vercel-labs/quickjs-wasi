---
"quickjs-wasi": patch
---

Make `vm.newBigInt()` and `handle.toBigInt()` exact for values outside the signed 64-bit range instead of silently wrapping.
