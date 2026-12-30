---
title: Runtime configuration
description: Limit memory and execution time, override WASI and set the time zone.
---

Pass runtime options to `QuickJS.create()` alongside [the WASM bytes](/getting-started/).

## Memory limits

Restrict how much memory the QuickJS runtime can allocate. When exceeded, allocation fails with an `InternalError: out of memory` exception. Guest `try`/`catch` cannot intercept it, so it propagates to the host as a `JSException` and the VM stays usable afterwards:

```typescript
using vm = await QuickJS.create({
  wasm: wasmBytes,
  memoryLimit: 4 * 1024 * 1024, // 4 MB
});

try {
  vm.evalCode(`
    try {
      const huge = new Array(10000000).fill("x".repeat(1000));
    } catch (e) {
      // not reached: out-of-memory errors are uncatchable in the guest
    }
  `);
} catch (err) {
  console.log((err as JSException).message); // "out of memory"
}
```

The limit is re-applied after `QuickJS.restore()`, so you can use a different limit for restored VMs than the original.

To read how much memory the runtime has allocated, use `vm.getAllocatedSize()`: it returns the bytes counted against `memoryLimit` in constant time, so it's cheap enough to sample on every host call. `vm.getMemoryUsage()` returns a full breakdown (objects, strings, shapes, functions) but walks the whole heap, so its cost grows with heap size.

## Interrupt handler

Prevent infinite loops and enforce execution timeouts:

```typescript
const start = Date.now();
using vm = await QuickJS.create({
  wasm: wasmBytes,
  interruptHandler: () => {
    // Return true to interrupt. Called periodically during JS execution
    return Date.now() - start > 5000; // 5 second timeout
  },
});

try {
  vm.evalCode('while (true) {}');
} catch (err) {
  // JSException: interrupted
  err.dispose();
}

// VM is still usable after an interrupt
vm.evalCode('1 + 2').consume(h => h.toNumber()); // 3
```

QuickJS checks the handler periodically during guest execution and compact checkpoint capture. Keep it fast. Returning `true` throws a `JSException`. An interrupted capture returns no bytes. You can reset the deadline and retry on the same VM.

## Timezone offset

By default, `Date` inside the sandbox mirrors the host environment's timezone. You can override this with a fixed offset or a dynamic callback:

```typescript
// Fixed offset: UTC-8 (480 minutes west of UTC)
using vm = await QuickJS.create({
  wasm: wasmBytes,
  timezoneOffset: 480,
});
vm.evalCode('new Date().getTimezoneOffset()').consume(h => h.toNumber()); // 480
```

```typescript
// Force UTC (offset 0)
using vm = await QuickJS.create({
  wasm: wasmBytes,
  timezoneOffset: 0,
});
```

```typescript
// Dynamic callback for custom DST-aware logic
using vm = await QuickJS.create({
  wasm: wasmBytes,
  timezoneOffset: (timeSecs) => {
    // Return offset in minutes (getTimezoneOffset convention: positive = west of UTC)
    return new Date(timeSecs * 1000).getTimezoneOffset();
  },
});
```

The `timezoneOffset` option accepts:

- **`'host'`** (default): mirrors the host's timezone, including DST transitions.
- **A number**: fixed UTC offset in minutes using the `getTimezoneOffset()` sign convention (positive values are west of UTC, e.g. `480` for UTC-8).
- **A callback `(timeSecs: number) => number`**: called with seconds since epoch, must return the offset in minutes. Useful for custom timezone logic. The callback is invoked whenever QuickJS needs to convert between UTC and local time (e.g. `getHours()`, `toString()`, `new Date(year, month, ...)`, `getTimezoneOffset()`), so it may be called multiple times per Date operation.

## WASI overrides

The `wasi` option lets you override any WebAssembly System Interface (WASI) `wasi_snapshot_preview1` host function. It's a factory that receives the WASM linear memory and returns an object of override functions. Overrides apply to both the main module and all loaded extensions.

For deterministic tests, override `clock_time_get` to control `Date.now()` and `random_get` to seed `Math.random()`. Starting with QuickJS-NG v0.19.0, a fixed clock alone no longer produces a repeatable random sequence. QuickJS reads both clocks in signed 64-bit nanoseconds.

```typescript
const wasi = (memory: WebAssembly.Memory) => ({
  clock_time_get(_clockId: number, _precision: bigint, resultPtr: number) {
    new DataView(memory.buffer).setBigUint64(resultPtr, 1700000000000n * 1_000_000n, true);
    return 0;
  },
  random_get(ptr: number, len: number) {
    new Uint8Array(memory.buffer, ptr, len).fill(0x42);
    return 0;
  },
});

using vm1 = await QuickJS.create({ wasm: wasmBytes, wasi });
using vm2 = await QuickJS.create({ wasm: wasmBytes, wasi });

const first = vm1.evalCode('Math.random()').consume(h => h.toNumber());
const second = vm2.evalCode('Math.random()').consume(h => h.toNumber());
console.log(first === second); // true
```

The same `random_get` override also controls QuickJS hash seeds and the crypto extension's RNG. Use fixed bytes only in tests:

```typescript
using vm = await QuickJS.create({
  wasm: wasmBytes,
  wasi: (memory) => ({
    random_get(bufPtr: number, bufLen: number) {
      new Uint8Array(memory.buffer, bufPtr, bufLen).fill(0x42); // deterministic
      return 0;
    },
  }),
  extensions: [cryptoExtension],
});
```

The time can also be advanced between calls for realistic behavior:

```typescript
let currentTime = 1700000000000n;
using vm = await QuickJS.create({
  wasm: wasmBytes,
  wasi: (memory) => ({
    clock_time_get(_clockId: number, _precision: bigint, resultPtr: number) {
      new DataView(memory.buffer).setBigUint64(resultPtr, currentTime * 1_000_000n, true);
      return 0;
    },
  }),
});

vm.evalCode('Date.now()').consume(h => h.toNumber()); // 1700000000000
currentTime += 1000n; // advance 1 second
vm.evalCode('Date.now()').consume(h => h.toNumber()); // 1700000001000
```
