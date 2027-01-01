# quickjs-wasi

## 4.0.0

### Major Changes

- [#89](https://github.com/vercel-labs/quickjs-wasi/pull/89) [`c0cbc11`](https://github.com/vercel-labs/quickjs-wasi/commit/c0cbc11ea3f01b3a973b9552c74b4b1c98cef3f0) Thanks [@TooTallNate](https://github.com/TooTallNate)! - Throw a `JSException` when guest code throws while the host reads a value. `getProp()`, `getPrototypeOf()`, `keys()`, `getOwnPropertyNames()`, `getOwnPropertyKeys()`, `hasOwnProperty()`, `propertyIsEnumerable()`, `length`, `constructorName`, `toString()` and `toNumber()` used to return a placeholder such as `[]`, `false` or `"<null>"` and leave the exception pending for `vm.getException()`. This includes `getProp()` on `undefined` or `null`.

  `dump()` still does not throw. A value that cannot be enumerated becomes an `Error`, as values with a throwing getter already did, instead of `{}`.

  An exception created during a host function call that then propagates out of it is now released once the guest receives it. Previously each one was kept until the VM was disposed. `dup()` its `handle` to keep the value.

- [#99](https://github.com/vercel-labs/quickjs-wasi/pull/99) [`065536c`](https://github.com/vercel-labs/quickjs-wasi/commit/065536cfd472c378d759ad8a91bf715f9b50e581) Thanks [@TooTallNate](https://github.com/TooTallNate)! - The runtime and bundled extensions now use wasi-sdk 35 (previously 32) and Binaryen 134. If you ship custom native extensions, rebuild them with wasi-sdk 35 before loading them with this runtime. The runtime and extensions must use the same SDK version because the native ABI can change between versions.

### Patch Changes

- [#100](https://github.com/vercel-labs/quickjs-wasi/pull/100) [`80749db`](https://github.com/vercel-labs/quickjs-wasi/commit/80749db27ba13eaa39a333cab449439ccf492950) Thanks [@TooTallNate](https://github.com/TooTallNate)! - Update the Web Crypto extension to Mbed TLS 4.3.0 and TF-PSA-Crypto 1.3.0.

## 3.12.0

### Minor Changes

- [#96](https://github.com/vercel-labs/quickjs-wasi/pull/96) [`e9680bc`](https://github.com/vercel-labs/quickjs-wasi/commit/e9680bc83e4b4e2db65826a1bb52ab5d23f32d1c) Thanks [@TooTallNate](https://github.com/TooTallNate)! - Update QuickJS-NG from v0.18.0 to [v0.19.0](https://github.com/quickjs-ng/quickjs/releases/tag/v0.19.0). This release includes security fixes, improved exception messages, faster `String.prototype.indexOf` and `includes`, and fixes for `Date` setters and length-tracking typed arrays.

  For deterministic tests, override WASI `random_get` to seed `Math.random()`. Overriding `clock_time_get` alone no longer controls the seed. Custom clocks now need to fit in signed 64-bit nanoseconds.

  The experimental checkpoint format now stores the wall-clock origin in nanoseconds. Checkpoints from earlier versions must be recreated.

## 3.11.1

### Patch Changes

- [#94](https://github.com/vercel-labs/quickjs-wasi/pull/94) [`5435690`](https://github.com/vercel-labs/quickjs-wasi/commit/54356904962c55d5339d69dee13af3f2adea1abb) Thanks [@TooTallNate](https://github.com/TooTallNate)! - Release disposed handles from their owning `withScope()` immediately so long-running scopes retain only live handles.

## 3.11.0

### Minor Changes

- [#80](https://github.com/vercel-labs/quickjs-wasi/pull/80) [`552b494`](https://github.com/vercel-labs/quickjs-wasi/commit/552b49469fe10ce2f056101a3c9a4a472c89da3d) Thanks [@TooTallNate](https://github.com/TooTallNate)! - Add `vm.experimental_prepareCheckpoint()` to save suspended JavaScript and restore it in a fresh VM without copying the full heap per run. Share a compiled script across runs, preserve changes to globals and built-ins, and register native extension state with the low-level continuation API.

- [#88](https://github.com/vercel-labs/quickjs-wasi/pull/88) [`98f3f56`](https://github.com/vercel-labs/quickjs-wasi/commit/98f3f568b7482a3b53b27e6de07006c94919d46e) Thanks [@TooTallNate](https://github.com/TooTallNate)! - Handle stack overflows predictably. `maxStackSize` now defaults to 256 KiB, so recursive guest code gets a catchable `RangeError`. This now also covers deeply nested source, `JSON.parse()`, `JSON.stringify()`, `Array.prototype.flat()` and `structuredClone()`, which used to exhaust the host's stack. As a result, source that nests more than about 100 function expressions, or JSON that nests more than about 3,000 arrays, is rejected by default.

  If the host still runs out of stack inside the VM, or another exception escapes from WebAssembly, the VM is disposed and later calls throw the same error. Previously it kept running with corrupted native state. An error thrown by `interruptHandler`, `onUnhandledRejection`, `timezoneOffset` or a WASI override is rethrown to the caller, and the VM stays usable.

  Pass a larger `maxStackSize`, up to 512 KiB, to allow deeper nesting. `0` turns the limit off.

- [#86](https://github.com/vercel-labs/quickjs-wasi/pull/86) [`5a553ce`](https://github.com/vercel-labs/quickjs-wasi/commit/5a553ce6c7bb17d021b1a98d0d77999f544b84ae) Thanks [@TooTallNate](https://github.com/TooTallNate)! - Rewrite the crypto extension to follow the Web Cryptography specification. Add JWK import and export, AES-KW, RSA-PSS salt lengths, RSA-OAEP labels, AES-GCM tag lengths, AES-CTR counter lengths and `structuredClone()` for `CryptoKey`. Enforce key usages and types, and reject with the errors the specification names.

  Some results change:

  - `pkcs8` and `spki` now use the standard encodings. Earlier versions exported raw or PKCS#1 bytes under those names, so elliptic curve and RSA keys saved by them need converting.
  - `raw` imports of elliptic curve keys are public keys. Earlier versions treated them as private keys.
  - Generated HMAC keys default to the block size of the hash, which is 512 bits for SHA-256 instead of 256.
  - `CryptoKey.algorithm` and `CryptoKey.usages` are no longer frozen.
  - Ed25519, which never worked, rejects with `NotSupportedError`.

- [#92](https://github.com/vercel-labs/quickjs-wasi/pull/92) [`79b6967`](https://github.com/vercel-labs/quickjs-wasi/commit/79b696716d2f6612f325a1675c6ba172c58ad3ad) Thanks [@TooTallNate](https://github.com/TooTallNate)! - Fix the `url`, `encoding`, `headers` and `structured-clone` extensions to pass the official web-platform-tests, except where they need APIs that do not exist here or legacy text encodings.

  - `url`: add `URL.searchParams` and `URL.parse()`. `new URLSearchParams()` accepts objects and iterables, which used to give an empty list. Upgrade ada to 4.1.1, which fixes the validation of internationalized domain names.
  - `structured-clone`: add `options.transfer` for ArrayBuffers, and clone resizable buffers, `DOMException` and primitive wrapper objects. Objects that cannot be cloned, such as a `WeakMap` or `URL`, throw a `DataCloneError` instead of becoming `{}`.
  - `headers`: accept any iterable. `null` and characters above U+00FF throw a `TypeError`.
  - `encoding`: fix `TextEncoder.encodeInto()` writing to freed memory when converting the source string detaches the destination. `TextDecoder.decode(null)` throws a `TypeError`.
  - Iterators of `Headers` and `URLSearchParams` are live, class members are enumerable, lone surrogates become U+FFFD, and missing arguments or a wrong `this` throw a `TypeError`.

### Patch Changes

- [#84](https://github.com/vercel-labs/quickjs-wasi/pull/84) [`c786428`](https://github.com/vercel-labs/quickjs-wasi/commit/c78642836198b76ac314671bd6e00cf2408f0107) Thanks [@TooTallNate](https://github.com/TooTallNate)! - Define own properties on the arrays, objects and errors that the host and the bundled extensions create, instead of assigning them. Guest setters on `Array.prototype`, `Object.prototype` and `Error.prototype` no longer run or intercept values, and an own `"__proto__"` key no longer changes the prototype of the result in `dump()`, `hostToHandle()` or `structuredClone()`.

- [#85](https://github.com/vercel-labs/quickjs-wasi/pull/85) [`945eb85`](https://github.com/vercel-labs/quickjs-wasi/commit/945eb85acfc015f3a84435da475009a713d675b1) Thanks [@TooTallNate](https://github.com/TooTallNate)! - Fix out-of-bounds reads in `TextDecoder.decode()` and `crypto.subtle`, and an out-of-bounds write in `crypto.getRandomValues()`, when guest code forged view properties or shrank a resizable buffer. The bundled extensions no longer look up built-ins that guest code can replace, such as `Object.freeze`, `Promise.resolve` and `Map.prototype.set`.

## 3.10.0

### Minor Changes

- [#78](https://github.com/vercel-labs/quickjs-wasi/pull/78) [`7a1af3f`](https://github.com/vercel-labs/quickjs-wasi/commit/7a1af3f044c27d573d636c6a17a9d592ea72147d) Thanks [@TooTallNate](https://github.com/TooTallNate)! - `toUint8Array()` and `toArrayBuffer()` now copy just the bytes of a `DataView` and support `SharedArrayBuffer`. Detached buffers and out-of-bounds views get distinct errors. Failed extraction and `dump()` no longer leave a pending exception from binary type checks.

### Patch Changes

- [#78](https://github.com/vercel-labs/quickjs-wasi/pull/78) [`7a1af3f`](https://github.com/vercel-labs/quickjs-wasi/commit/7a1af3f044c27d573d636c6a17a9d592ea72147d) Thanks [@TooTallNate](https://github.com/TooTallNate)! - `dump()` now returns a host `DataView` for a guest `DataView` and preserves typed array types, including signed, floating-point, clamped and BigInt arrays. On hosts without `Float16Array`, it returns the raw bits as a `Uint16Array`.

## 3.9.0

### Minor Changes

- [#76](https://github.com/vercel-labs/quickjs-wasi/pull/76) [`a8945cf`](https://github.com/vercel-labs/quickjs-wasi/commit/a8945cfbb4e2b66da1c9a9ea6718a8b119ac4739) Thanks [@TooTallNate](https://github.com/TooTallNate)! - Add `vm.snapshotBytes()` for single-copy snapshot serialization and `vm.getLinearMemorySize()` to check the heap size before capture.

## 3.8.0

### Minor Changes

- [#75](https://github.com/vercel-labs/quickjs-wasi/pull/75) [`5a1177d`](https://github.com/vercel-labs/quickjs-wasi/commit/5a1177d3901ea832ef8411e5d79d3286e4af6556) Thanks [@TooTallNate](https://github.com/TooTallNate)! - Add `hasPendingJob()`, `executePendingJob()`, and an optional `maxJobs` limit to `executePendingJobs(maxJobs?)` so hosts can step microtask jobs one at a time

### Patch Changes

- [#72](https://github.com/vercel-labs/quickjs-wasi/pull/72) [`02eab06`](https://github.com/vercel-labs/quickjs-wasi/commit/02eab063c215f405734efe08458d0198f6143742) Thanks [@TooTallNate](https://github.com/TooTallNate)! - Use native `String.prototype.isWellFormed()` in `encodeWtf8` and `stringKeyNeedsValuePath`, and `Uint8Array.prototype.indexOf(0xed)` in `decodeWtf8`, for faster host↔guest string conversion

## 3.7.1

### Patch Changes

- [#69](https://github.com/vercel-labs/quickjs-wasi/pull/69) [`c65c5a3`](https://github.com/vercel-labs/quickjs-wasi/commit/c65c5a3a8b85665db5b86de99a36169f6878df49) Thanks [@TooTallNate](https://github.com/TooTallNate)! - Make `vm.newBigInt()` and `handle.toBigInt()` exact for values outside the signed 64-bit range instead of silently wrapping.

- [#69](https://github.com/vercel-labs/quickjs-wasi/pull/69) [`c65c5a3`](https://github.com/vercel-labs/quickjs-wasi/commit/c65c5a3a8b85665db5b86de99a36169f6878df49) Thanks [@TooTallNate](https://github.com/TooTallNate)! - Fix `handle.identity` returning a non-zero value for doubles.

## 3.7.0

### Minor Changes

- [#67](https://github.com/vercel-labs/quickjs-wasi/pull/67) [`1acb242`](https://github.com/vercel-labs/quickjs-wasi/commit/1acb24256fa2d09e0449bc5baea5e64227de8e13) Thanks [@ethndotsh](https://github.com/ethndotsh)! - Add `vm.getAllocatedSize()`, a constant-time read of the bytes the runtime has allocated: the value `memoryLimit` is enforced against. Unlike `vm.getMemoryUsage()`, which walks the whole heap, its cost doesn't grow with heap size, so it suits frequent sampling. `getMemoryUsage()` also reports the same value as a new `allocatedSize` field.

- [#65](https://github.com/vercel-labs/quickjs-wasi/pull/65) [`13c0813`](https://github.com/vercel-labs/quickjs-wasi/commit/13c0813c31750ddd6983f49e4f0d23c733800c7a) Thanks [@TooTallNate](https://github.com/TooTallNate)! - Update QuickJS-NG from v0.17.0 to v0.18.0. Out-of-memory errors (`InternalError: out of memory`) can no longer be caught by guest code: guest `catch`/`finally` blocks are skipped and the error propagates to the host as a `JSException`, leaving the VM usable. The release also includes fixes for `String.prototype.repeat`, `Reflect.set`, computed property assignment order, template literal conversion, `Date.parse` with Unicode spaces, and several memory leaks.

## 3.6.4

### Patch Changes

- [#59](https://github.com/vercel-labs/quickjs-wasi/pull/59) [`c9cbb11`](https://github.com/vercel-labs/quickjs-wasi/commit/c9cbb11d23dddc1d4478f04788b805a864930f46) Thanks [@vincentkoc](https://github.com/vincentkoc)! - Preserve native exceptions instead of dispatching a host callback when callback-name encoding fails.

- [#62](https://github.com/vercel-labs/quickjs-wasi/pull/62) [`6596aea`](https://github.com/vercel-labs/quickjs-wasi/commit/6596aea5365cb4f597547195f8f981da13e0950c) Thanks [@vincentkoc](https://github.com/vincentkoc)! - Surface native Deferred resolver failures and release both resolvers even when invocation fails, while preserving one-shot settlement.

- [#60](https://github.com/vercel-labs/quickjs-wasi/pull/60) [`9c659ce`](https://github.com/vercel-labs/quickjs-wasi/commit/9c659ce988b84f710014c2464f847c331eaf8879) Thanks [@vincentkoc](https://github.com/vincentkoc)! - Reject failed host-function construction without retaining callbacks, preserve earlier pending exceptions on success, and roll back incomplete Promise subscriptions.

- [#58](https://github.com/vercel-labs/quickjs-wasi/pull/58) [`5adbf50`](https://github.com/vercel-labs/quickjs-wasi/commit/5adbf500332d00aeba808a03e8af269a96b48f10) Thanks [@vincentkoc](https://github.com/vincentkoc)! - Propagate guest allocation and property write exceptions from host data construction instead of returning exception handles or partially populated values. Release partial conversions and preserve native exceptions across host callbacks, module loaders, and handle-scope boundaries.

- [#61](https://github.com/vercel-labs/quickjs-wasi/pull/61) [`1de024c`](https://github.com/vercel-labs/quickjs-wasi/commit/1de024c56320de25fbfd2a096951261e1a5f68a5) Thanks [@vincentkoc](https://github.com/vincentkoc)! - Throw on failed host Promise construction before publishing a Deferred, release partial resolver ownership, and preserve earlier pending exceptions on success.

- [#63](https://github.com/vercel-labs/quickjs-wasi/pull/63) [`6380a3b`](https://github.com/vercel-labs/quickjs-wasi/commit/6380a3bc8f6ea49af07d2ca40a8932aec280c877) Thanks [@vincentkoc](https://github.com/vincentkoc)! - Terminate the VM and reject its host Promise observers when automatic host-Promise settlement or draining fails. Preserve the original host failure, ignore late completions after disposal, and keep private resolver handles alive across scope exit. Ordinary guest rejection remains a resolved error result; synchronous failures and `interruptHandler` interrupts remain recoverable.

  `executePendingJobs()` now throws the job's original exception as a `JSException` (for example, message `interrupted`) instead of a plain `Error` with a `Job execution error: ...` message.

## 3.6.3

### Patch Changes

- [#56](https://github.com/vercel-labs/quickjs-wasi/pull/56) [`2d87476`](https://github.com/vercel-labs/quickjs-wasi/commit/2d87476e631bb37f78e1c852eb9dc1bcb2e2ca70) Thanks [@asafyish](https://github.com/asafyish)! - Release both deferred promise resolvers after the first settlement so the unused resolver does not retain the promise and its payload until VM disposal.

## 3.6.2

### Patch Changes

- [#53](https://github.com/vercel-labs/quickjs-wasi/pull/53) [`1f38685`](https://github.com/vercel-labs/quickjs-wasi/commit/1f3868510c47f34fab2f4784c9dd7aed5257448f) Thanks [@TooTallNate](https://github.com/TooTallNate)! - Update QuickJS-NG to v0.17.0, replacing the unreleased commit pin with an upstream release that includes WASI stack overflow protection.

## 3.6.1

### Patch Changes

- [#50](https://github.com/vercel-labs/quickjs-wasi/pull/50) [`93a7b0b`](https://github.com/vercel-labs/quickjs-wasi/commit/93a7b0b7defdf5dfd1863201f3d068464d7f2ecb) Thanks [@vimeh](https://github.com/vimeh)! - Settle synchronous module namespace promises without draining unrelated guest jobs. Preserve deferred resolution for asynchronous modules and namespaces exporting `then`.

- [#51](https://github.com/vercel-labs/quickjs-wasi/pull/51) [`066475d`](https://github.com/vercel-labs/quickjs-wasi/commit/066475d399936cd40a38cabde6935d5f7b080dec) Thanks [@TooTallNate](https://github.com/TooTallNate)! - Include the wrapper's MIT license and copyright notice in the npm package.

## 3.6.0

### Minor Changes

- [#44](https://github.com/vercel-labs/quickjs-wasi/pull/44) [`28e4b60`](https://github.com/vercel-labs/quickjs-wasi/commit/28e4b6006ff04fdae98fb31e7c44e162f2e9d9ca) Thanks [@aayush-kapoor](https://github.com/aayush-kapoor)! - Add the `maxStackSize` option and `MAX_STACK_SIZE` ceiling so WASI stack
  overflow can be caught by guest JavaScript without exhausting the physical
  WebAssembly stack.

## 3.5.0

### Minor Changes

- [#41](https://github.com/vercel-labs/quickjs-wasi/pull/41) [`a60119c`](https://github.com/vercel-labs/quickjs-wasi/commit/a60119c738ef837ba7398128babb568c68873152) Thanks [@TooTallNate](https://github.com/TooTallNate)! - Add `handle.className`: the engine-level class name of a value (e.g. `"Map"`, `"Date"`, `"URL"`) read trap-free from the class table — unlike `constructorName`, it executes no guest code and cannot be spoofed by prototype/constructor reassignment.

- [#41](https://github.com/vercel-labs/quickjs-wasi/pull/41) [`a60119c`](https://github.com/vercel-labs/quickjs-wasi/commit/a60119c738ef837ba7398128babb568c68873152) Thanks [@TooTallNate](https://github.com/TooTallNate)! - Add `vm.markPromiseHandled(promise)`: suppress the `onUnhandledRejection` callback for a promise whose rejection the host observes through other means.

- [#41](https://github.com/vercel-labs/quickjs-wasi/pull/41) [`a60119c`](https://github.com/vercel-labs/quickjs-wasi/commit/a60119c738ef837ba7398128babb568c68873152) Thanks [@TooTallNate](https://github.com/TooTallNate)! - Update quickjs-ng from v0.15.1 to v0.16.2: brings the iterator chunking/includes/join proposals, the `Error.prototype.stack` accessor proposal, a faster register-based regexp engine, a new arena allocator, and many correctness/security fixes.

### Patch Changes

- [#41](https://github.com/vercel-labs/quickjs-wasi/pull/41) [`a60119c`](https://github.com/vercel-labs/quickjs-wasi/commit/a60119c738ef837ba7398128babb568c68873152) Thanks [@TooTallNate](https://github.com/TooTallNate)! - `resolvePromise()`, `Deferred.settled`, and module namespace resolution now subscribe via quickjs-ng's engine-level `JS_PromiseThen` instead of a captured `Promise.prototype.then`, so guest code that patches `then` or `Symbol.species` can no longer intercept or observe host promise subscriptions.

- [#39](https://github.com/vercel-labs/quickjs-wasi/pull/39) [`8becfe0`](https://github.com/vercel-labs/quickjs-wasi/commit/8becfe05556d103138b8bd2344ab64f66fa83600) Thanks [@TooTallNate](https://github.com/TooTallNate)! - Exceeding `memoryLimit` throws `InternalError: out of memory` again instead of a bare `null` (regression in 3.3.1): the limit is now enforced in the WASI malloc layer, which reserves headroom below the limit so the OOM error object can always be constructed.

## 3.4.0

### Minor Changes

- [#35](https://github.com/vercel-labs/quickjs-wasi/pull/35) [`0b05c98`](https://github.com/vercel-labs/quickjs-wasi/commit/0b05c983938c70d4b7398116bf781bf9085963a2) Thanks [@TooTallNate](https://github.com/TooTallNate)! - Strings now cross the WASM boundary losslessly in both directions — embedded NULs and lone surrogates survive `toString()`, `newString()`, `evalCode()` sources, property keys, and enumeration.

- [#36](https://github.com/vercel-labs/quickjs-wasi/pull/36) [`61eb90f`](https://github.com/vercel-labs/quickjs-wasi/commit/61eb90fb346f1d6172049b2bf42190bb8859dc9c) Thanks [@TooTallNate](https://github.com/TooTallNate)! - Add `vm.exportHandle()` / `vm.importHandle()` for snapshot-portable handle tokens, enabling pre-snapshot captures to be re-materialized in restored VMs without executing guest code.

## 3.3.1

### Patch Changes

- [#31](https://github.com/vercel-labs/quickjs-wasi/pull/31) [`ff79f5c`](https://github.com/vercel-labs/quickjs-wasi/commit/ff79f5cc7f48c68bf0b36292f6a5545f516dd084) Thanks [@TooTallNate](https://github.com/TooTallNate)! - Host-callback `this`/argument handles are now "borrowed": exempt from `withScope()` tracking and `dispose()` is a no-op. Their pointers are owned by the C trampoline (which frees them after the call returns), so a scope active around guest execution — or an explicit dispose inside a callback — previously double-freed the guest values and corrupted the heap. Callbacks retain arguments past their invocation via `dup()`, which takes an owned reference and behaves normally.

- [#34](https://github.com/vercel-labs/quickjs-wasi/pull/34) [`fca5918`](https://github.com/vercel-labs/quickjs-wasi/commit/fca5918bd52ff56f144e7f1ac6ed7c3f327f24aa) Thanks [@TooTallNate](https://github.com/TooTallNate)! - Calling a guest function whose host callback is not registered now throws inside the guest (catchable, or surfaced as a host exception when uncaught), as the `newEphemeralFunction` and `unregisterHostCallback` docs already promised — previously it silently returned `undefined`, masking bugs like un-re-registered callbacks after a snapshot restore.

- [#33](https://github.com/vercel-labs/quickjs-wasi/pull/33) [`4829774`](https://github.com/vercel-labs/quickjs-wasi/commit/4829774bd667965c9f713db2f081484ac41bd66e) Thanks [@TooTallNate](https://github.com/TooTallNate)! - `memoryLimit` now actually bounds retained memory: the runtime is created with malloc functions that use wasi-libc's `malloc_usable_size`, replacing quickjs-ng's default usable-size which returns 0 on wasm32-wasi. Previously every allocation was accounted as overhead only, so retained ArrayBuffers/TypedArrays (and all other allocations) grew real memory without bound under any limit — reaching GiB under an 8 MiB `memoryLimit` — and `getMemoryUsage().mallocSize` stayed near zero. Workloads near their configured limit may now throw where they silently over-allocated before; raise `memoryLimit` to match actual usage.

## 3.3.0

### Minor Changes

- [#26](https://github.com/vercel-labs/quickjs-wasi/pull/26) [`ce955ba`](https://github.com/vercel-labs/quickjs-wasi/commit/ce955ba390f77eb87f6300dac4feca95e1aa5eeb) Thanks [@TooTallNate](https://github.com/TooTallNate)! - Add `handle.disposed`: whether `dispose()` has been called on a handle.

- [#26](https://github.com/vercel-labs/quickjs-wasi/pull/26) [`ce955ba`](https://github.com/vercel-labs/quickjs-wasi/commit/ce955ba390f77eb87f6300dac4feca95e1aa5eeb) Thanks [@TooTallNate](https://github.com/TooTallNate)! - Add `handle.identity`: a numeric identity for the underlying heap value, for deduplication and cycle detection across handles.

- [#26](https://github.com/vercel-labs/quickjs-wasi/pull/26) [`ce955ba`](https://github.com/vercel-labs/quickjs-wasi/commit/ce955ba390f77eb87f6300dac4feca95e1aa5eeb) Thanks [@TooTallNate](https://github.com/TooTallNate)! - Add `handle.toBoolean()`: extract a value as a boolean, applying JavaScript truthiness.

- [#26](https://github.com/vercel-labs/quickjs-wasi/pull/26) [`ce955ba`](https://github.com/vercel-labs/quickjs-wasi/commit/ce955ba390f77eb87f6300dac4feca95e1aa5eeb) Thanks [@TooTallNate](https://github.com/TooTallNate)! - Add `vm.construct(ctor, ...args)`: invoke a QuickJS constructor with `new` from the host.

- [#26](https://github.com/vercel-labs/quickjs-wasi/pull/26) [`ce955ba`](https://github.com/vercel-labs/quickjs-wasi/commit/ce955ba390f77eb87f6300dac4feca95e1aa5eeb) Thanks [@TooTallNate](https://github.com/TooTallNate)! - Add `vm.newEphemeralFunction(fn)`: a host-backed function whose callback registration is unregistered when the handle is disposed, for short-lived callbacks.

- [#26](https://github.com/vercel-labs/quickjs-wasi/pull/26) [`ce955ba`](https://github.com/vercel-labs/quickjs-wasi/commit/ce955ba390f77eb87f6300dac4feca95e1aa5eeb) Thanks [@TooTallNate](https://github.com/TooTallNate)! - Add `vm.unregisterHostCallback(name)`: remove a host callback registered with `newFunction()` or `registerHostCallback()`, freeing the name for reuse.

- [#26](https://github.com/vercel-labs/quickjs-wasi/pull/26) [`ce955ba`](https://github.com/vercel-labs/quickjs-wasi/commit/ce955ba390f77eb87f6300dac4feca95e1aa5eeb) Thanks [@TooTallNate](https://github.com/TooTallNate)! - Add `vm.withScope(fn)`: batch handle disposal for every handle created during the call, with `scope.escape(handle)` to keep specific handles alive.

### Patch Changes

- [#26](https://github.com/vercel-labs/quickjs-wasi/pull/26) [`ce955ba`](https://github.com/vercel-labs/quickjs-wasi/commit/ce955ba390f77eb87f6300dac4feca95e1aa5eeb) Thanks [@TooTallNate](https://github.com/TooTallNate)! - `resolvePromise()` now subscribes via a captured `Promise.prototype.then` instead of reading `.then` off the value, so a proxy trap or shadowed accessor can no longer intercept it.

## 3.2.0

### Minor Changes

- [#24](https://github.com/vercel-labs/quickjs-wasi/pull/24) [`a19f86d`](https://github.com/vercel-labs/quickjs-wasi/commit/a19f86d82e8f787f64b3a07c91150589f3d8bb6e) Thanks [@TooTallNate](https://github.com/TooTallNate)! - Add trap-free introspection primitives: `isProxy`, `isMap`, `isSet`, `isDate`, `isRegExp`, `isWeakRef`, `isWeakMap`, `isWeakSet`, `isDataView`, and `classId` brand checks; `getProxyTarget()`/`getProxyHandler()` for trap-free Proxy internals access; `getOwnPropertyKeys()` (Reflect.ownKeys semantics, string + symbol keys); and `getOwnPropertyDescriptor()` which reads property descriptors without invoking getters. All primitives are engine-level checks that never execute guest code and cannot be spoofed by prototype/constructor mutation.

## 3.1.0

### Minor Changes

- [#23](https://github.com/vercel-labs/quickjs-wasi/pull/23) [`dc6d537`](https://github.com/vercel-labs/quickjs-wasi/commit/dc6d537df0d2a3cc0738e60838051b5b32adb6f5) Thanks [@TooTallNate](https://github.com/TooTallNate)! - Module evaluation now resolves to the module namespace object (its exports).

  Previously, evaluating code with `EvalFlags.TYPE_MODULE` (via `evalCode()` or
  `evalBytecode()`) returned a promise that resolved to `undefined`, making it
  impossible to access a module's exports from the host. The evaluation promise
  is now chained so it resolves to the module's namespace object instead —
  matching quickjs-emscripten's behavior:

  ```typescript
  using promise = vm.evalCode('export default 42', '<eval>', EvalFlags.TYPE_MODULE);
  vm.executePendingJobs();
  const result = await vm.resolvePromise(promise);
  if ('value' in result) {
    result.value.getProp('default').consume(h => h.toNumber()); // 42
  }
  ```

  Rejections (a throw during module evaluation) propagate through the returned
  promise unchanged. Fixes [#22](https://github.com/vercel-labs/quickjs-wasi/issues/22).

### Patch Changes

- [#23](https://github.com/vercel-labs/quickjs-wasi/pull/23) [`dc6d537`](https://github.com/vercel-labs/quickjs-wasi/commit/dc6d537df0d2a3cc0738e60838051b5b32adb6f5) Thanks [@TooTallNate](https://github.com/TooTallNate)! - Improve module loader error handling:

  - Errors thrown by `moduleLoader.load` / `moduleLoader.normalize` now propagate
    to the guest with their real message instead of being swallowed and replaced
    by a generic `could not load module` error.
  - Returning a Promise (an `async` callback) from `load` or `normalize` now
    throws a clear `TypeError` explaining that the callbacks must be synchronous,
    instead of coercing the Promise to source text and failing with a confusing
    `SyntaxError`. For async module sources (e.g. loading over `https://`), see
    the fetch-and-retry pattern documented in the README's "ES Modules" section.

- [#19](https://github.com/vercel-labs/quickjs-wasi/pull/19) [`aee7b81`](https://github.com/vercel-labs/quickjs-wasi/commit/aee7b8102aeaf1f8a1c830a68a92f9ae3a16bfdd) Thanks [@TooTallNate](https://github.com/TooTallNate)! - Resolve Dependabot security advisories by updating dev/demo dependencies and
  adding pnpm `overrides` for transitive packages pinned to vulnerable versions.
  Also move the repo-only pnpm configuration (`overrides`, `onlyBuiltDependencies`)
  out of `package.json` and into `pnpm-workspace.yaml` so it is no longer included
  in the published package. The published artifact has no JS dependencies, so this
  does not affect consumers at runtime.

## 3.0.2

### Patch Changes

- [#17](https://github.com/vercel-labs/quickjs-wasi/pull/17) [`ddcf62b`](https://github.com/vercel-labs/quickjs-wasi/commit/ddcf62b52617c294f4cd17562b43a62442175c60) Thanks [@TooTallNate](https://github.com/TooTallNate)! - Optimize WASM binary sizes. The build now compiles with `-Oz`, strips debug
  info at link time, and runs `binaryen`'s `wasm-opt -Oz` as a post-link pass —
  applied to both `quickjs.wasm` and all extension `.so` files. Total shipped
  binary size drops from 2.61 MB to 1.10 MB (-58%); `quickjs.wasm` specifically
  goes from 1.52 MB to 597 KB (-62%). Override the optimization level with
  `make OPT=-O2` to favor runtime speed over size.

## 3.0.1

### Patch Changes

- [#16](https://github.com/vercel-labs/quickjs-wasi/pull/16) [`5f80c0e`](https://github.com/vercel-labs/quickjs-wasi/commit/5f80c0eb44f521f866bb5ba223b00c1fbfcd4e99) Thanks [@TooTallNate](https://github.com/TooTallNate)! - Fix value corruption when transferring objects/arrays containing `false`, `true`, `null`, or `undefined` into the VM via `hostToHandle`. These primitives resolve to cached singleton handles, and the object/array conversion disposed each value handle after `setProp`, freeing the singleton's shared heap `JSValue` and corrupting later reads (e.g. `false` showing up as `NaN`). Disposing a cached singleton handle is now a no-op.

- [`8944284`](https://github.com/vercel-labs/quickjs-wasi/commit/89442847cb984ee6d1eadc410d391143cba6f6c0) Thanks [@TooTallNate](https://github.com/TooTallNate)! - Update QuickJS-ng from v0.15.0 to v0.15.1. This is an upstream bug-fix release: uncaught error dumps now walk the `cause` chain, and growable `SharedArrayBuffer`s are rejected when no SAB hooks are configured. No public API changes.

## 3.0.0

### Major Changes

- [`0c09620`](https://github.com/vercel-labs/quickjs-wasi/commit/0c0962057c5b25a93f1c8d170aff1992bfcf70bd) Thanks [@TooTallNate](https://github.com/TooTallNate)! - Stop performing implicit filesystem I/O. The caller is now always responsible for providing the WASM bytes (or a pre-compiled `WebAssembly.Module`) for both the main runtime and any native extensions, using whichever loading mechanism is appropriate for their environment (`fetch()`, `node:fs/promises`, bundler imports, etc.).

  **Main runtime**

  The `wasm` option on `QuickJS.create()` / `QuickJS.restore()` is now required — the previous `node:fs/promises` fallback has been removed. A new `quickjs-wasi/quickjs.wasm` subpath export points to the published `.wasm` binary so callers can resolve it through their bundler or runtime.

  **Extensions**

  The Node-only convenience wrappers (`quickjs-wasi/url`, `quickjs-wasi/encoding`, `quickjs-wasi/base64`, `quickjs-wasi/headers`, `quickjs-wasi/crypto`, `quickjs-wasi/structured-clone`) have been removed. Each extension's compiled `.so` is now exposed directly via `quickjs-wasi/<name>.so` (e.g. `quickjs-wasi/url.so`, `quickjs-wasi/crypto.so`) so it can be loaded the same way as the main runtime.

  **Migration**

  ```ts
  // Before
  import { QuickJS } from "quickjs-wasi";
  import { urlExtension } from "quickjs-wasi/url";
  const vm = await QuickJS.create({ extensions: [urlExtension] });

  // After (Node)
  import { readFile } from "node:fs/promises";
  import { QuickJS } from "quickjs-wasi";

  const wasm = await readFile(
    new URL(import.meta.resolve("quickjs-wasi/quickjs.wasm"))
  );
  const urlSo = await readFile(
    new URL(import.meta.resolve("quickjs-wasi/url.so"))
  );

  const vm = await QuickJS.create({
    wasm,
    extensions: [{ name: "url", wasm: urlSo }],
  });

  // After (Vite / bundlers)
  import wasmUrl from "quickjs-wasi/quickjs.wasm?url";
  import urlSoUrl from "quickjs-wasi/url.so?url";

  const wasm = await WebAssembly.compileStreaming(fetch(wasmUrl));
  const urlSo = await fetch(urlSoUrl).then((r) => r.arrayBuffer());

  const vm = await QuickJS.create({
    wasm,
    extensions: [{ name: "url", wasm: urlSo }],
  });
  ```

### Minor Changes

- [`bb940f3`](https://github.com/vercel-labs/quickjs-wasi/commit/bb940f3516de16f26c4b0d42a6ef7d87d8523cb3) Thanks [@TooTallNate](https://github.com/TooTallNate)! - Update QuickJS-ng from v0.13.0 to v0.15.0 (bumps through v0.14.0). Highlights:

  - **`atob()` / `btoa()` are now native built-ins.** They are controlled by a new `Intrinsics.ATOB_BTOA` flag, included in `Intrinsics.ALL` by default. Enabling this intrinsic also pulls in `DOMException` (errors thrown by these functions are `DOMException` instances).
  - **`Uint8Array` base64/hex methods** (`toBase64`, `fromBase64`, `toHex`, `fromHex`, `setFromBase64`, `setFromHex`) are now part of the native `TypedArrays` intrinsic.
  - **Explicit Resource Management** (`using` / `await using` in JavaScript) is now supported in the embedded VM.
  - New C API: `JS_GetPendingJobContext`, `JS_IsAsyncFunction`, `JS_NewUint64`, support for byte imports in modules, `JSON.parse` source text access.
  - Bug fixes for `Iterator.concat` reentrancy, fast array UAF + overflow, property set extensibility checks, atom leaks in `JS_NewSymbol`, big-endian builds, and stack-trace line numbers around `for/of` cleanup.

  **Breaking — `base64` extension removed.** The `quickjs-wasi/base64.so` subpath export has been deleted because every feature it provided is now native in the runtime. To migrate, drop the extension from your `extensions` array — `atob`, `btoa`, and the `Uint8Array` base64/hex methods are available unconditionally (assuming you have not disabled `Intrinsics.ATOB_BTOA` or `Intrinsics.TYPED_ARRAYS`).

  The WASM toolchain also bumps to wasi-sdk 32 (clang 22.1.0).

## 2.2.0

### Minor Changes

- [`4b6f034`](https://github.com/vercel-labs/quickjs-wasi/commit/4b6f034a4689d72d09decaa8e0b35586a28977fe) Thanks [@TooTallNate](https://github.com/TooTallNate)! - Add `vm.compile()` and `vm.evalBytecode()` for bytecode compilation. Compile JavaScript source to a portable `Uint8Array` bytecode without executing it, then execute it later — even in a different VM instance. Also adds `CompileFlags.STRIP_SOURCE` and `CompileFlags.STRIP_DEBUG` for smaller bytecode output.

- [`f3f9556`](https://github.com/vercel-labs/quickjs-wasi/commit/f3f95565314a9119398c4b1dca05ec9f6ebaa075) Thanks [@TooTallNate](https://github.com/TooTallNate)! - Add `timezoneOffset` option to `QuickJS.create()` for configuring the timezone used by `Date` inside the sandbox. Defaults to `'host'` which mirrors the host environment's timezone. Can also be set to a fixed offset in minutes or a callback for DST-aware logic.

- [`c37f38a`](https://github.com/vercel-labs/quickjs-wasi/commit/c37f38a1603cce5f5c4e216347ff73a47cc4fc04) Thanks [@TooTallNate](https://github.com/TooTallNate)! - Expose `Crypto` and `SubtleCrypto` as global constructors in the crypto extension, matching the Web Crypto API spec. All three crypto constructors (`Crypto`, `SubtleCrypto`, `CryptoKey`) now throw `TypeError: Illegal constructor` when called with `new`, and support `instanceof` checks (e.g. `crypto instanceof Crypto`).

- [`6b99128`](https://github.com/vercel-labs/quickjs-wasi/commit/6b99128ff33c1ba26e927b2d48257928b5c4302b) Thanks [@TooTallNate](https://github.com/TooTallNate)! - Add `vm.gcThreshold` getter/setter for controlling when automatic garbage collection triggers. When allocated memory exceeds the threshold, GC runs automatically. Set to 0 to disable.

- [`d82e66d`](https://github.com/vercel-labs/quickjs-wasi/commit/d82e66d6169d7842eb3e5258902ba5862963c9b2) Thanks [@TooTallNate](https://github.com/TooTallNate)! - Add introspection methods to `JSValueHandle` for inspecting QuickJS values without dumping them to host values. New type-checking getters: `isBool`, `isNumber`, `isString`, `isSymbol`, `isBigInt`, `isObject`, `isArray`, `isFunction`, `isError`, `isPromise`, `isArrayBuffer`. New convenience properties: `typeof`, `length`, `constructorName`. New methods: `keys()`, `getOwnPropertyNames()`, `hasOwnProperty()`, `propertyIsEnumerable()`, `getPrototypeOf()`.

- [`4811892`](https://github.com/vercel-labs/quickjs-wasi/commit/4811892474f85b083584129d93a89ba8892d227d) Thanks [@TooTallNate](https://github.com/TooTallNate)! - Add `intrinsics` option to `QuickJS.create()` for controlling which built-in JavaScript features are available in the VM. Pass a bitmask of `Intrinsics.*` flags to create a minimal sandbox — for example, omit `Intrinsics.PROXY` to disallow `Proxy`, or omit `Intrinsics.DATE` to remove `Date`. Useful for security hardening or reducing memory usage. Note: `Intrinsics.EVAL` must be included for `vm.evalCode()` to work; without it, only pre-compiled bytecode via `vm.evalBytecode()` can be executed.

- [`ad61f8b`](https://github.com/vercel-labs/quickjs-wasi/commit/ad61f8b99d5fcb905f37a8761c88ac8c87726090) Thanks [@TooTallNate](https://github.com/TooTallNate)! - Add `vm.getMemoryUsage()` method returning detailed memory statistics from the QuickJS runtime, including counts and sizes for atoms, strings, objects, properties, shapes, functions, arrays, and binary objects.

- [`59bc5b5`](https://github.com/vercel-labs/quickjs-wasi/commit/59bc5b570bc3f37a88dfaa75ffb793d1743f2626) Thanks [@TooTallNate](https://github.com/TooTallNate)! - Add `moduleLoader` option for ES module support. Provides `normalize` and `load` callbacks that enable `import` statements to resolve and load modules. The callbacks are synchronous — for async module resolution, pre-fetch sources before creating the VM. Works with `QuickJS.create()` and `QuickJS.restore()`, and is compatible with snapshots (loaded modules survive, but the loader must be re-provided on restore for future imports).

- [`72d571b`](https://github.com/vercel-labs/quickjs-wasi/commit/72d571bc2895c67c40113d888b60077614be635c) Thanks [@TooTallNate](https://github.com/TooTallNate)! - Add `onUnhandledRejection` option for tracking unhandled promise rejections. The callback receives the promise, rejection reason, and whether a handler was just attached. Works with both `QuickJS.create()` and `QuickJS.restore()`.

- [`f10db4d`](https://github.com/vercel-labs/quickjs-wasi/commit/f10db4d03d3debd12adf7a113e050f9be149c9d8) Thanks [@TooTallNate](https://github.com/TooTallNate)! - Add `vm.runGC()` method for explicitly triggering garbage collection. QuickJS runs GC automatically, but this is useful for reclaiming memory at a known point or before taking a snapshot.

- [`e127479`](https://github.com/vercel-labs/quickjs-wasi/commit/e127479408195cbc2eae9ef699625598f154f070) Thanks [@TooTallNate](https://github.com/TooTallNate)! - Add `vm.versions` property returning version information for the runtime and loaded native libraries. Always includes `quickjs-wasi` (package version) and `quickjs` (engine version). Extensions can contribute additional entries by exporting a `qjs_ext_<name>_versions()` function — the built-in URL extension reports `ada` and the crypto extension reports `mbedtls`.

### Patch Changes

- [`309ec0b`](https://github.com/vercel-labs/quickjs-wasi/commit/309ec0b8b501edbd4c5789933ddd9a57bff037f9) Thanks [@TooTallNate](https://github.com/TooTallNate)! - Make `prototype.constructor` non-enumerable on all extension classes (`URL`, `URLSearchParams`, `Headers`, `TextEncoder`, `TextDecoder`), matching the Web IDL spec. The property remains writable and configurable.

- [`32b1c38`](https://github.com/vercel-labs/quickjs-wasi/commit/32b1c3883e7c0cb2b9b25221a55ee4105c01f54c) Thanks [@TooTallNate](https://github.com/TooTallNate)! - Make `JSValueHandle.vm` a public readonly property, allowing external code to access the QuickJS VM instance from any handle.

- [`7242e5d`](https://github.com/vercel-labs/quickjs-wasi/commit/7242e5d5d52308463097b033418fa46865bf4782) Thanks [@TooTallNate](https://github.com/TooTallNate)! - Make `Constructor.prototype` non-writable, non-enumerable, and non-configurable on all extension constructors (`URL`, `URLSearchParams`, `Headers`, `TextEncoder`, `TextDecoder`, `CryptoKey`), matching the Web IDL spec for built-in interface objects.

- [`fbb40ee`](https://github.com/vercel-labs/quickjs-wasi/commit/fbb40ee87763adec3ee2370970d52c72756f5f21) Thanks [@TooTallNate](https://github.com/TooTallNate)! - Add `Symbol.iterator` to `URLSearchParams.prototype`, aliased to `entries()` per the WHATWG URL spec. This makes `URLSearchParams` instances iterable with `for...of` and spread syntax.

## 2.1.0

### Minor Changes

- [`2cbdb4e`](https://github.com/vercel-labs/quickjs-wasi/commit/2cbdb4ebf4ab6265d80bc91f3f45dfc89e5070b7) Thanks [@TooTallNate](https://github.com/TooTallNate)! - Add `EvalFlags` constants export and an optional `flags` parameter to `evalCode()`. The `EvalFlags.ASYNC` flag enables native top-level `await` support in evaluated scripts — the result is a Promise that resolves to the script's completion value. This is cleaner than wrapping code in an async IIFE, as it preserves last-expression-value semantics and avoids regex-based `await` detection.

- [`7c546ed`](https://github.com/vercel-labs/quickjs-wasi/commit/7c546ed4660a0182f76b4c1d15a55f262b189108) Thanks [@TooTallNate](https://github.com/TooTallNate)! - Add Uint8Array base64/hex methods to the base64 extension per the TC39 proposal-arraybuffer-base64 (Stage 4): `Uint8Array.prototype.toBase64()`, `Uint8Array.prototype.toHex()`, `Uint8Array.fromBase64()`, `Uint8Array.fromHex()`, `Uint8Array.prototype.setFromBase64()`, and `Uint8Array.prototype.setFromHex()`.

- [`3c57e14`](https://github.com/vercel-labs/quickjs-wasi/commit/3c57e1451f9291fb81be7ea35fc76d1a4c4162ed) Thanks [@TooTallNate](https://github.com/TooTallNate)! - Update QuickJS-ng from v0.12.1 to v0.13.0. Includes bug fixes for FinalizationRegistry, async generators, regex engine, Iterator, and TypedArray, as well as performance improvements for String.prototype.concat, Promise creation, regexp operations, and context creation.

## 2.0.1

### Patch Changes

- [`f5261ba`](https://github.com/vercel-labs/quickjs-wasi/commit/f5261baea594415857923be7bc4cfbaf264b257e) Thanks [@TooTallNate](https://github.com/TooTallNate)! - Add `./package.json` sub-export to the exports map

- [`73c323d`](https://github.com/vercel-labs/quickjs-wasi/commit/73c323d73675428b2d8d388295ae229b03be783c) Thanks [@TooTallNate](https://github.com/TooTallNate)! - Replace `-` with `_` in extension name when deriving the default `initFn`, since hyphens are not valid in C function names

## 2.0.0

### Major Changes

- [`d231c61`](https://github.com/vercel-labs/quickjs-wasi/commit/d231c61b843cfd4828c937dcf5316ce0b7ecc857) Thanks [@TooTallNate](https://github.com/TooTallNate)! - Replace opaque integer callback IDs with string names for host callbacks. `registerHostCallback()` now takes the function name instead of a numeric ID, making restore order-independent and self-documenting. `newFunction()` enforces unique names to prevent silent conflicts.

### Patch Changes

- [`0a32dbb`](https://github.com/vercel-labs/quickjs-wasi/commit/0a32dbb27c3bf46413f09a9b3bf11fac270657bc) Thanks [@TooTallNate](https://github.com/TooTallNate)! - Use `new URL(import.meta.url)` pattern in extension files for consistent `@vercel/nft` asset tracing

- [`4f7bcb2`](https://github.com/vercel-labs/quickjs-wasi/commit/4f7bcb2c4ef94e3846926171a3cfe071aed22e77) Thanks [@TooTallNate](https://github.com/TooTallNate)! - Rebuild WASM artifacts with wasi-sdk 32 (clang 22.1.0), upgraded from wasi-sdk 30 (clang 21.1.4).

## 1.3.0

### Minor Changes

- [`a1f46b5`](https://github.com/vercel-labs/quickjs-wasi/commit/a1f46b5c4bae0e00da0140325dfafe901733983f) Thanks [@TooTallNate](https://github.com/TooTallNate)! - Add Web Crypto API extension (`quickjs-wasi/crypto`) backed by mbedTLS 4.0 PSA Crypto

  - **New extension**: `crypto` global with `getRandomValues()`, `randomUUID()`, and full `SubtleCrypto` support

    - Digest: SHA-1, SHA-256, SHA-384, SHA-512
    - Sign/verify: HMAC, ECDSA (P-256/P-384/P-521), Ed25519, RSASSA-PKCS1-v1_5, RSA-PSS
    - Encrypt/decrypt: AES-GCM, AES-CBC, AES-CTR, RSA-OAEP
    - Key generation: all above algorithms plus AES-KW, ECDH, X25519
    - Key import/export: raw, pkcs8, spki formats
    - Key derivation: HKDF, PBKDF2, ECDH, X25519
    - Key wrapping: wrapKey/unwrapKey via encrypt/decrypt
    - CryptoKey class with type, extractable, algorithm, usages properties

  - **WASI override system**: the `wasi` option on `QuickJSOptions` is now a factory function `(memory: WebAssembly.Memory) => Record<string, Function>` that can override any `wasi_snapshot_preview1` host function. Overrides apply to both the main module and all extensions. Extensions can also provide their own WASI implementations via `ExtensionDescriptor.wasi`. Three-layer precedence: built-in defaults < extension-provided < user overrides.

  - **Extension loader improvements**:

    - Extensions that import `wasi_snapshot_preview1` functions now receive the shared WASI shim (no more duplicated implementations)
    - `GOT.func` entries are now resolved by adding main-module functions to the indirect function table, enabling extensions that use function pointers to libc functions (e.g. `memset`)

  - **Browser playground**: added Crypto toggle to the extension toolbar

  - **Breaking change**: `WasiOptions` is now a factory function instead of an object with a `now()` method. Migration: `{ now: () => timeNs }` becomes `(memory) => ({ clock_time_get(_clockId, _precision, resultPtr) { new DataView(memory.buffer).setBigUint64(resultPtr, timeNs, true); return 0; } })`

### Patch Changes

- [`a672f58`](https://github.com/vercel-labs/quickjs-wasi/commit/a672f589215b4255bd520dbee3e1929eafb8ba5a) Thanks [@TooTallNate](https://github.com/TooTallNate)! - Fix `resolveModule()` to use `new URL()` pattern recognized by `@vercel/nft`, ensuring `quickjs.wasm` is included in traced file lists

## 1.2.0

### Minor Changes

- [`79d04f1`](https://github.com/vercel-labs/quickjs-wasi/commit/79d04f1c7cede01d3e5326898b4c210d8de40469) Thanks [@TooTallNate](https://github.com/TooTallNate)! - Add `defineProp()` method on both `QuickJS` and `JSValueHandle` for defining properties with explicit descriptor flags (`writable`, `enumerable`, `configurable`), similar to `Object.defineProperty()`. Accepts string or `JSValueHandle` keys, supporting symbols.

- [`13f0b33`](https://github.com/vercel-labs/quickjs-wasi/commit/13f0b3310e2c4520c4fc1b11f90113e42b469807) Thanks [@TooTallNate](https://github.com/TooTallNate)! - Add native WASM `Headers` extension implementing the WHATWG Fetch Standard Headers API. Supports constructor (record, sequence, or Headers init), `append`, `delete`, `get`, `getSetCookie`, `has`, `set`, `entries`, `keys`, `values`, `forEach`, and `Symbol.iterator` with spec-compliant case-insensitive name matching, value normalization, sorted iteration, and Set-Cookie handling.

### Patch Changes

- [`c2c8009`](https://github.com/vercel-labs/quickjs-wasi/commit/c2c80098dfaeb45250024e62f38141320e3a08d9) Thanks [@TooTallNate](https://github.com/TooTallNate)! - Fix native extension global property descriptors to match web browser behavior. `TextEncoder`, `TextDecoder`, `URL`, and `URLSearchParams` are now defined as writable and configurable but not enumerable on `globalThis`, matching how browsers define them. `btoa`, `atob`, and `structuredClone` were already correct.

## 1.1.0

### Minor Changes

- [`c1e7074`](https://github.com/vercel-labs/quickjs-wasi/commit/c1e7074f53eadd1953887b87578d70d3838ee700) Thanks [@TooTallNate](https://github.com/TooTallNate)! - Add `quickjs-wasi/base64` sub-export with WHATWG-compliant atob and btoa

  - Native WASM extension implementing the HTML Standard's Base64 utility methods
  - `btoa(data)`: encode binary string to base64, throws for characters > U+00FF
  - `atob(data)`: forgiving-base64 decode (strips whitespace, allows missing padding)
  - Throws `InvalidCharacterError` DOMException (built into QuickJS-ng)
  - ~85x faster than core-js-pure polyfill, +41 bytes snapshot vs +512KB

- [`b79b714`](https://github.com/vercel-labs/quickjs-wasi/commit/b79b714d360859c57cf866e3e081cf46bf27d980) Thanks [@TooTallNate](https://github.com/TooTallNate)! - Add `quickjs-wasi/encoding` sub-export with WHATWG-compliant TextEncoder and TextDecoder

  - Native WASM extension implementing the Encoding Standard (pure C, no C++ dependencies)
  - TextEncoder: `encode()`, `encodeInto()`, USVString semantics (lone surrogates → U+FFFD)
  - TextDecoder: UTF-8, UTF-16LE, UTF-16BE decoding with streaming, BOM handling, fatal mode
  - Accepts ArrayBuffer, TypedArray, and DataView inputs
  - `quickjs-wasi/encoding` package sub-export for ergonomic opt-in
  - 231 tests passing (67 unit + 164 WPT-based compliance tests)
  - ~20x faster than fast-text-encoding JS polyfill, +45 bytes snapshot overhead vs +64KB

- [`e5d4ec8`](https://github.com/vercel-labs/quickjs-wasi/commit/e5d4ec8bfc124c3245aa4ad9c4a9b60ef1598fd8) Thanks [@TooTallNate](https://github.com/TooTallNate)! - Add `quickjs-wasi/structured-clone` sub-export with WHATWG-compliant structuredClone

  - Native WASM extension implementing the Structured Clone algorithm
  - Deep clones: primitives, Date, RegExp, ArrayBuffer, TypedArrays, DataView, Map, Set, Array, Error, plain objects
  - Circular reference detection and preservation of shared references
  - Throws DataCloneError for non-cloneable types (functions, symbols, proxies, promises)

- [`29de279`](https://github.com/vercel-labs/quickjs-wasi/commit/29de27994e3f34754f500ee31361688949b69d47) Thanks [@TooTallNate](https://github.com/TooTallNate)! - Add `quickjs-wasi/url` sub-export with WHATWG-compliant URL and URLSearchParams backed by ada-url

  - Replace hand-written URL parser with [ada-url](https://github.com/ada-url/ada) v3.4.3 for full WHATWG URL Standard compliance
  - Add `quickjs-wasi/url` package sub-export for ergonomic opt-in: `import { urlExtension } from 'quickjs-wasi/url'`
  - URL class: constructor with base URL support, all property getters/setters, `toString()`, `toJSON()`, static `URL.canParse()`
  - URLSearchParams class: `get()`, `getAll()`, `set()`, `has()`, `delete()`, `append()`, `sort()`, `toString()`, `forEach()`, `entries()`, `keys()`, `values()`, `size`
  - Extension loader: support C++ shared library self-resolution and graceful handling of unresolved symbols
  - 100% pass rate on 877 Web Platform Tests (urltestdata.json)

## 1.0.0

### Major Changes

- [`4e37d4a`](https://github.com/vercel-labs/quickjs-wasi/commit/4e37d4abdf503adb2a6824a4dc9a9ea99585b5bb) Thanks [@TooTallNate](https://github.com/TooTallNate)! - **Breaking:** `evalCode()` and `callFunction()` now throw a `JSException` directly when the evaluated code or called function throws, matching standard JavaScript semantics. The `unwrapResult()` method and `isException` property have been removed — exceptions propagate naturally via try/catch.

### Minor Changes

- [`f64397e`](https://github.com/vercel-labs/quickjs-wasi/commit/f64397e7e3634818eaee9eb2a08975a179131b6f) Thanks [@TooTallNate](https://github.com/TooTallNate)! - Add `JSException` class that extends `Error` and is thrown by `unwrapResult()`. It exposes a `handle` property — a live `JSValueHandle` to the QuickJS exception value — allowing direct inspection of custom properties on the thrown error. Also fixes a bug where errors thrown from host callbacks were returned as regular values instead of being propagated as QuickJS exceptions.

- [`710c39a`](https://github.com/vercel-labs/quickjs-wasi/commit/710c39a688e70eb6336f8cca4d4a737b82fe97b0) Thanks [@TooTallNate](https://github.com/TooTallNate)! - Add native WASM extension support via dynamic linking. Extensions are C-based WASM shared libraries that link directly against the QuickJS C API with zero marshalling overhead. Extensions are fully compatible with snapshot/restore. Includes a proof-of-concept URL and URLSearchParams extension.

### Patch Changes

- [`3aff089`](https://github.com/vercel-labs/quickjs-wasi/commit/3aff0894fdd5c28faccf1f32bd20857922d486c7) Thanks [@TooTallNate](https://github.com/TooTallNate)! - Increase WASM stack size to 1MB to prevent stack overflow traps. The default wasi-sdk stack (~173KB) was too small for QuickJS, causing hard WASM traps instead of catchable JS exceptions during recursive operations like JSON.stringify or devalue serialization at moderate depths.

## 0.2.0

### Minor Changes

- [`a8f453d`](https://github.com/vercel-labs/quickjs-wasi/commit/a8f453dbc3e5c74e8cf3bd1f81b0510282e6166d) Thanks [@TooTallNate](https://github.com/TooTallNate)! - **Breaking:** `HostFunction` type now uses TypeScript's `this` parameter instead of a leading `_this` argument. The `this` value from QuickJS is bound as the native `this` of the callback.

  Before:

  ```typescript
  vm.newFunction("add", (_this, ...args) => {
    return vm.newNumber(args[0].toNumber() + args[1].toNumber());
  });
  ```

  After:

  ```typescript
  vm.newFunction("add", (...args) => {
    return vm.newNumber(args[0].toNumber() + args[1].toNumber());
  });
  ```

  To access `this`, use a regular function declaration:

  ```typescript
  vm.newFunction("method", function (...args) {
    // `this` is the JSValueHandle for the QuickJS `this` value
    return this.getProp("name");
  });
  ```

- [`0316bfa`](https://github.com/vercel-labs/quickjs-wasi/commit/0316bfaeffdd23c5afe53d9a9246d196ab91b47e) Thanks [@TooTallNate](https://github.com/TooTallNate)! - Add `QuickJS.serializeSnapshot()` and `QuickJS.deserializeSnapshot()` for converting snapshots to/from a versioned binary format suitable for persistent storage (S3, databases, etc.). The format includes a magic header and version number for forward compatibility. Apply your own compression (gzip, zstd) on top for best results.

- [`416a929`](https://github.com/vercel-labs/quickjs-wasi/commit/416a9293e96b43d6480b44315fe967bd12d22d43) Thanks [@TooTallNate](https://github.com/TooTallNate)! - Add Symbol support:

  - `vm.newSymbolFor(description)` — create global symbols (`Symbol.for()`)
  - `vm.setProp(obj, symbolHandle, value)` / `vm.getProp(obj, symbolHandle)` — get/set properties using symbol keys
  - `dump()` returns real host `Symbol.for(description)` for global symbols
  - `hostToHandle()` converts host `Symbol.for()` values to QuickJS global symbols
  - Local (anonymous) symbols dump as the string `"Symbol(description)"` and throw if passed to `hostToHandle()`

  This enables the Workflow SDK `globalThis[Symbol.for("WORKFLOW_USE_STEP")]` pattern.

## 0.1.0

### Minor Changes

- [`ab32b36`](https://github.com/vercel-labs/quickjs-wasi/commit/ab32b3602131eab06b898fa0147afdf50e07cde4) Thanks [@TooTallNate](https://github.com/TooTallNate)! - Add ArrayBuffer and typed array marshalling: `vm.newArrayBuffer()`, `vm.newUint8Array()`, `handle.toArrayBuffer()`, `handle.toUint8Array()`. `dump()` returns proper `ArrayBuffer` / `Uint8Array` / typed array types. `hostToHandle()` converts `ArrayBuffer`, `Uint8Array`, and other typed arrays.

- [`e1b0a2f`](https://github.com/vercel-labs/quickjs-wasi/commit/e1b0a2fcdf9e505b195982fccbe81d0e30ef7fd3) Thanks [@TooTallNate](https://github.com/TooTallNate)! - Add `Promise` support to `hostToHandle()`. Host Promises are automatically bridged to QuickJS promises via `Deferred`, with `executePendingJobs()` called on resolution/rejection.

- [`b5acb7b`](https://github.com/vercel-labs/quickjs-wasi/commit/b5acb7ba85403148a979529cfcadb648302f8f51) Thanks [@TooTallNate](https://github.com/TooTallNate)! - Add `interruptHandler` option to `QuickJSOptions`. Called periodically during JS execution — return `true` to interrupt with an exception. Useful for implementing execution timeouts or step limits to prevent infinite loops. The VM remains usable after an interrupt.

- [`98c78be`](https://github.com/vercel-labs/quickjs-wasi/commit/98c78be76bdbf7c498938a84a285c03282b4f794) Thanks [@TooTallNate](https://github.com/TooTallNate)! - Add `memoryLimit` option to `QuickJSOptions`. Restricts how much memory the QuickJS runtime can allocate — when exceeded, allocations fail and surface as JS exceptions. The limit is re-applied after `QuickJS.restore()`.

- [`d36fd2a`](https://github.com/vercel-labs/quickjs-wasi/commit/d36fd2abb749778ca1369e77bd8d74d0a69997c8) Thanks [@TooTallNate](https://github.com/TooTallNate)! - Add configurable WASI clock via `QuickJSOptions.wasi`. The `wasi.now(clockId)` option controls both `Date.now()` / `new Date()` and the `Math.random()` PRNG seed at the engine level — no need to patch JS globals. QuickJS seeds its internal xorshift64\* PRNG from the clock value during context creation, so two VMs created with the same `now()` value produce identical `Math.random()` sequences.

### Patch Changes

- [`bd73bb6`](https://github.com/vercel-labs/quickjs-wasi/commit/bd73bb6af84f08622830167789cb34ba1b2a8c67) Thanks [@TooTallNate](https://github.com/TooTallNate)! - `dispose()` now releases all references to the WASM module, instance, and internal state so the WASM linear memory can be garbage collected. `JSValueHandle.dispose()` is safe to call after the VM has been disposed (becomes a no-op).

- [`3656ff6`](https://github.com/vercel-labs/quickjs-wasi/commit/3656ff6bb983e80da556d970c9f25bccbecc15c9) Thanks [@TooTallNate](https://github.com/TooTallNate)! - Fix handle leaks on VM dispose: free cached singleton handles and internally-owned handles (unresolved promise resolve/reject functions). Make `Deferred.settled` lazy to avoid unnecessary QuickJS object allocation.

- [`4b4b81e`](https://github.com/vercel-labs/quickjs-wasi/commit/4b4b81ebb0ea8f8b527d53079245b5817eb1e18e) Thanks [@TooTallNate](https://github.com/TooTallNate)! - Replace JSON.stringify hack in `dump()` with native property enumeration via `JS_GetOwnPropertyNames`. Handles circular references gracefully (returns `undefined`). Functions now dump as `undefined` instead of empty objects.

- [`ee7dd65`](https://github.com/vercel-labs/quickjs-wasi/commit/ee7dd65e230a9abf3eacd9fd7390d61b4a0f6ad5) Thanks [@TooTallNate](https://github.com/TooTallNate)! - Preserve circular and shared references in `dump()`. Instead of returning `undefined` for circular references, `dump()` now returns the same host object — preserving the reference structure on the host side.

- [`972f0a4`](https://github.com/vercel-labs/quickjs-wasi/commit/972f0a4ce0783dd7753906952c4a9938288dec02) Thanks [@TooTallNate](https://github.com/TooTallNate)! - Simplify `dispose()` to just mark the VM as unusable. The WASM instance and its linear memory are garbage collected by the host JS engine — no need to explicitly call `JS_FreeRuntime`. Removes `leakCheck` parameter from `dispose()`.
