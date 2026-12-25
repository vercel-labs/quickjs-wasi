---
"quickjs-wasi": minor
---

Handle stack overflows predictably. `maxStackSize` now defaults to 256 KiB, so recursive guest code gets a catchable `RangeError`. This now also covers deeply nested source, `JSON.parse()`, `JSON.stringify()`, `Array.prototype.flat()` and `structuredClone()`, which used to exhaust the host's stack. As a result, source that nests more than about 100 function expressions, or JSON that nests more than about 3,000 arrays, is rejected by default.

If the host still runs out of stack inside the VM, or another exception escapes from WebAssembly, the VM is disposed and later calls throw the same error. Previously it kept running with corrupted native state. An error thrown by `interruptHandler`, `onUnhandledRejection`, `timezoneOffset` or a WASI override is rethrown to the caller, and the VM stays usable.

Pass a larger `maxStackSize`, up to 512 KiB, to allow deeper nesting. `0` turns the limit off.
