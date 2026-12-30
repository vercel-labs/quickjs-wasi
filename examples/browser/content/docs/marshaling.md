---
title: Data marshaling
description: Convert between host and guest JavaScript values.
---

`dump()` and `hostToHandle()` automatically convert values between the host and the QuickJS VM. The following types are supported:

| Host Type | QuickJS Type | `dump()` returns | `hostToHandle()` accepts |
|-----------|-------------|-----------------|------------------------|
| `undefined` | undefined | `undefined` | `undefined` |
| `null` | null | `null` | `null` |
| `boolean` | boolean | `boolean` | `boolean` |
| `number` | number | `number` | `number` |
| `string` | string | `string` | `string` |
| `bigint` | BigInt | `bigint` | `bigint` |
| `Symbol.for()` | global Symbol | `Symbol.for(description)` | `Symbol.for(description)` |
| `Error` | Error | `Error` (with name, message, stack) | `Error` |
| `Array` | Array | `Array` (recursive) | `Array` (recursive) |
| `ArrayBuffer` | ArrayBuffer | `ArrayBuffer` (copy) | `ArrayBuffer` |
| `Uint8Array` | Uint8Array | `Uint8Array` (copy) | `Uint8Array` |
| Other typed arrays | typed array | Corresponding typed array (copy) | `ArrayBuffer` (via view) |
| `Promise` | Promise | — | QuickJS Promise (bridged via `Deferred`) |
| Plain object | Object | `Record<string, unknown>` (recursive, own enumerable keys) | Object (recursive) |

Host Promises settle their guest Promise and drain jobs automatically. Ordinary guest
rejection still resolves `vm.resolvePromise()` to `{ error }`. If conversion cannot
be translated to guest rejection, or settlement/draining throws, the bridge
terminates the VM and rejects its pending host observers with the original failure.
Successful observations commit after the synchronous drain, so a later job failure
cannot publish an unusable success handle. Create a fresh VM after this failure.

An `interruptHandler` interrupt during automatic draining is not a terminal failure.
It stops that drain like a synchronous interrupt: the VM stays usable, observations
already delivered still commit, and remaining jobs stay queued for the next drain.

Manual disposal also rejects pending `resolvePromise()` and `deferred.settled`
observers. Later host completions are ignored without reading their payloads.
A terminal `JSException` retains its cached `name`, `message` and `stack`; disposal
ends the lifetime of its guest `handle`. This does not change recovery after a
synchronous public-API failure or successfully translated conversion failures.

**Notes:**

- Global symbols (`Symbol.for()`) round-trip as real host `Symbol` values via `Symbol.for(description)`
- Local (anonymous) symbols dump as `undefined` and throw if passed to `hostToHandle()`
- Functions dump as `undefined` (cannot be meaningfully serialized)
- Circular and shared references are preserved: `dump()` returns the same host object for the same QuickJS object pointer
- Only own enumerable string properties are included when dumping objects
- Binary data is always **copied** between host and WASM memory; there is no zero-copy view API
- `dump()` for typed arrays determines the host constructor from bytes-per-element (1 → `Uint8Array`, 2 → `Uint16Array`, 4 → `Uint32Array`, 8 → `Float64Array`)
