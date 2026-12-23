---
"quickjs-wasi": minor
---

Keep the VM usable after a stack overflow. `maxStackSize` now defaults to 256 KiB, so recursive guest code gets a catchable `RangeError`. If the host runs out of stack first, for example while parsing deeply nested source, the VM recovers its native state instead of losing stack space until it breaks. `structuredClone()` of a deeply nested value throws a `RangeError`.

Pass `maxStackSize: 0` for the previous behavior.
