---
"quickjs-wasi": patch
---

Fix `handle.identity` reporting a non-zero value for doubles (it read the low 32 bits of the double as a pointer under NaN boxing, so distinct numbers could alias each other or a live object), and make `vm.newBigInt()` / `handle.toBigInt()` exact for BigInts outside the signed 64-bit range instead of silently wrapping. `newBigInt()` throws a `RangeError` for values beyond QuickJS's BigInt size limit.
