---
title: How it works
description: Understand WebAssembly isolation, snapshot contents and runtime limits.
---

WebAssembly linear memory is a flat byte array. Everything QuickJS allocates (the runtime struct, all contexts, all JS objects, the GC heap, the atom table, the promise job queue, pending promises) lives in this linear memory. There are no external pointers, file handles, or OS resources. When you copy the memory wholesale to a new WASM instance, all internal pointer relationships are preserved because they reference the same linear address space.

## Each VM has its own memory

Each `QuickJS.create()` call creates a WebAssembly instance with its own linear memory, runtime, and context. You can reuse the compiled module across VMs without sharing guest state.

## Architecture

```
Host (Node.js / Deno / Bun / Browser)
 |
 +-- QuickJS class (src/index.ts)
 |    |-- evalCode(), callFunction(), newFunction(), ...
 |    |-- snapshot() -> Snapshot { memory, stackPointer, runtimePtr, contextPtr }
 |    +-- restore(snapshot) -> QuickJS
 |
 +-- WASI Shim (src/wasi-shim.ts)
 |    |-- clock_time_get, fd_write, random_get
 |    +-- fd_close, fd_fdstat_get, fd_seek (stubs)
 |
 +-- quickjs.wasm
      |-- QuickJS-NG engine
      +-- C interface layer (c/interface.c)
           |-- Lifecycle, eval, value creation/extraction
           |-- Host callback trampoline (imported host_call)
           +-- Snapshot support (get/set runtime and context pointers)
```

## Host callback mechanism

When `vm.newFunction(name, fn)` is called, a QuickJS C function is created via `JS_NewCFunctionData2` with the function name stored as a JS string in `func_data[0]`. When QuickJS code calls the function, the C trampoline extracts the name and calls the imported `host_call(name_ptr, name_len, this_ptr, argc, argv_ptr)` function, which dispatches to the registered host callback by name.

This design survives snapshot/restore: the name string is stored in QuickJS's heap (part of the snapshot), and after restore, `registerHostCallback(name, fn)` re-maps the name to a new host function. Because callbacks are keyed by name rather than sequential integer IDs, the registration order doesn't matter and adding or removing host functions won't silently break restore.

## What gets snapshotted

The snapshot captures the entire WASM linear memory, which contains:

- The `JSRuntime` struct (GC state, job queue, module loader state)
- The `JSContext` struct (global object, intrinsics, atom table)
- All JS objects (via QuickJS's GC heap)
- The promise job queue (pending `.then` callbacks)
- The string intern table (atoms)
- The `dlmalloc` heap metadata
- The C interface's `static JSRuntime *rt` and `static JSContext *ctx` globals
- Host callback names stored in function data

Plus the `__stack_pointer` WASM global (a single i32).

## Limitations and future work

- **Snapshot size**: Snapshots capture the entire WASM linear memory (~256 KB baseline, grows with heap). Use `serializeSnapshot()` to get a binary buffer, then apply your own compression (gzip/zstd). The memory compresses well due to its large zero regions.
- **Stack size limit**: Recursive guest code gets a catchable `RangeError` at `maxStackSize` (256 KiB by default). This also limits how deeply source and JSON can nest: about 100 function expressions or 3,000 arrays in `JSON.parse()`. The host can still run out of stack first if its own stack is small, `maxStackSize` is raised or `0`, or a value nests very deeply. The host then gets its own `RangeError`, which guest code cannot catch, and the VM is disposed, because its native state is unreliable after being interrupted.
- **ES modules**: Supported via `EvalFlags.TYPE_MODULE` and the `moduleLoader` option (see [ES modules](/modules/)). Dynamic `import()` resolves through the same loader.
- **Extension ABI**: Compile all extensions with the same wasi-sdk version as the main module. See [Dynamic linking](/extensions/linking/#known-limitations) for details about the experimental ABI.
