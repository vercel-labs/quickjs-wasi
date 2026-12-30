---
title: QuickJS API
description: Create and configure VMs, evaluate code and manage guest values.
---

Import `QuickJS` from `quickjs-wasi`. Pass `QuickJS.create()` either the [WASM module](/getting-started/) or an options object with a `wasm` property.

## `QuickJSOptions`

| Option | Description |
|--------|-------------|
| `wasm` | WASM module bytes or pre-compiled `WebAssembly.Module` |
| `wasi` | WASI override factory: `(memory) => ({ random_get, clock_time_get, ... })`. Applies to main module and all extensions |
| `memoryLimit` | Maximum memory the QuickJS runtime can allocate (bytes) |
| `maxStackSize` | Stack limit in bytes (default 256 KiB) |
| `moduleLoader` | Resolve and load [ES modules](/modules/) |
| `intrinsics` | Bitmask of built-in features to enable |
| `onUnhandledRejection` | Receive the promise, rejection reason and whether the rejection has since been handled |
| `interruptHandler` | Callback to interrupt execution (return `true` to stop) |
| `extensions` | Array of `ExtensionDescriptor` objects (native WASM extensions to load) |
| `timezoneOffset` | Timezone for `Date` inside the VM: `'host'` (default), fixed offset in minutes, or `(timeSecs) => minutes` callback |

## `QuickJS` (VM instance)

| Method | Description |
|--------|-------------|
| `QuickJS.create(options?)` | Create a fresh VM instance |
| `QuickJS.restore(snapshot, options?)` | Restore a VM from a snapshot |
| `QuickJS.serializeSnapshot(snapshot)` | Serialize a snapshot to a versioned binary `Uint8Array` |
| `QuickJS.deserializeSnapshot(data)` | Deserialize a snapshot from a binary `Uint8Array` |
| `vm.evalCode(code, filename?, flags?)` | Evaluate JS code, returns `JSValueHandle` (throws `JSException` on error) |
| `vm.callFunction(fn, this, ...args)` | Call a QuickJS function (throws `JSException` on error) |
| `vm.executePendingJobs()` | Drain the promise microtask queue |
| `vm.newString(str)` | Create a string value |
| `vm.newNumber(num)` | Create a number value |
| `vm.newBigInt(val)` | Create a BigInt value |
| `vm.newObject()` | Create an empty object |
| `vm.newArray()` | Create an empty array |
| `vm.newSymbolFor(description)` | Create a global symbol (`Symbol.for(description)`) |
| `vm.newArrayBuffer(data)` | Create an ArrayBuffer from host `ArrayBuffer` or `Uint8Array` |
| `vm.newUint8Array(data)` | Create a Uint8Array from host `Uint8Array` |
| `vm.newFunction(name, callback)` | Create a function backed by a host callback |
| `vm.newPromise()` | Create a `Deferred` (promise + resolve/reject) |
| `vm.newError(messageOrError)` | Create an Error from a string or native `Error` |
| `vm.resolvePromise(handle)` | Await a QuickJS promise from the host side |
| `vm.setProp(obj, key, value)` | Set a property (key: string or handle, including symbols) |
| `vm.getProp(obj, key)` | Get a property using a handle key (including symbols) |
| `vm.typeof(handle)` | Get the `typeof` as a string |
| `vm.dump(handle)` | Convert a QuickJS value to a host value |
| `vm.hostToHandle(value)` | Convert a host value to a QuickJS handle |
| `vm.snapshot()` | Capture the entire VM state (including extension metadata) |
| `vm.snapshotBytes()` | Capture a serialized snapshot with one linear memory copy |
| `vm.experimental_prepareCheckpoint(options?)` | Prepare or reopen a [compact checkpoint](/checkpoints/) context |
| `vm.getLinearMemorySize()` | Get the current linear memory size in bytes, excluding snapshot metadata |
| `vm.registerHostCallback(name, fn)` | Re-register a host callback by name after restore |
| `vm.dispose()` | Free the VM |
| `vm[Symbol.dispose]()` | Same as `dispose()`, enables `using vm = ...` |

## Cached properties

These are singleton handles. Do **not** dispose them:

| Property | Value |
|----------|-------|
| `vm.global` | The global object |
| `vm.undefined` | `undefined` |
| `vm.null` | `null` |
| `vm.true` | `true` |
| `vm.false` | `false` |

## `Deferred` (from `vm.newPromise()`)

| Property / Method | Description |
|--------------------|-------------|
| `deferred.handle` | The QuickJS promise object |
| `deferred.settled` | Host `Promise<void>` that resolves on settlement, or rejects if the VM terminates first |
| `deferred.resolve(handle)` | Resolve the promise with a QuickJS value |
| `deferred.reject(handle)` | Reject the promise with a QuickJS value |
