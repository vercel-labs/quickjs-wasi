---
title: Dynamic linking
description: Understand how the loader resolves imports and how snapshots preserve extension state.
---

Extensions use the [WebAssembly dynamic linking convention](https://github.com/WebAssembly/tool-conventions/blob/main/DynamicLinking.md). The main `quickjs.wasm` module is a statically-linked WASI reactor that exports:

- **Memory** (`memory`): the shared linear memory
- **Function table** (`__indirect_function_table`): shared across all modules
- **Stack pointer** (`__stack_pointer`): shared mutable global
- **QuickJS C API**: 200+ functions (`JS_NewClass`, `JS_SetPropertyStr`, `JS_Eval`, etc.)
- **libc**: `malloc`/`free`, string functions, math functions, formatting, etc.
- **Heap allocator**: `malloc`, `free`, `calloc`, `realloc`

Extensions are compiled as WASM shared libraries (`.so` files) with `-fPIC --shared`. They contain a `dylink.0` custom section that declares their memory and table requirements. When loaded, the extension loader:

1. **Parses `dylink.0`** to determine how much memory and table space the extension needs
2. **Allocates memory** for the extension's static data using `malloc` from the main module
3. **Grows the function table** to accommodate the extension's function pointers
4. **Resolves imports**: maps `env.*` imports to the main module's exports
5. **Instantiates** the extension WASM module with the shared memory and table
6. **Applies data relocations** (`__wasm_apply_data_relocs`) and calls constructors (`__wasm_call_ctors`)
7. **Calls the init function** (e.g., `qjs_ext_url_init(ctx, rt)`)

Because all modules share the same linear memory, a `JSContext*` pointer in the extension points to the same struct that QuickJS is using, so there is no serialization or copying when calling QuickJS APIs.

## WASI override layering

Extensions that import `wasi_snapshot_preview1` functions (like the crypto extension importing `random_get`) receive WASI implementations from a three-layer merge:

1. **Built-in defaults** (lowest priority): the implementations in `wasi-shim.ts`
2. **Extension-provided**: via `ExtensionDescriptor.wasi` factory
3. **User overrides** (highest priority): via `QuickJSOptions.wasi` factory

This means an extension can ship its own WASI implementations, and users can still override them:

```typescript
// Extension ships its own random_get
const myExtension: ExtensionDescriptor = {
  name: 'my-ext',
  wasm: extensionBytes,
  wasi: (memory) => ({
    random_get(bufPtr, bufLen) {
      crypto.getRandomValues(new Uint8Array(memory.buffer, bufPtr, bufLen));
      return 0;
    },
  }),
};

// User overrides random_get for deterministic testing
using vm = await QuickJS.create({
  wasm: wasmBytes,
  wasi: (memory) => ({
    random_get(bufPtr, bufLen) {
      new Uint8Array(memory.buffer, bufPtr, bufLen).fill(0x42);
      return 0;
    },
  }),
  extensions: [myExtension],
});
```

## Restore extension state

Extensions are fully compatible with the snapshot/restore system. The snapshot includes:

- **All linear memory**: this contains extension-allocated objects, class instances, prototypes, and the extension's static data
- **Extension metadata**: name, `memoryBase`, `tableBase`, and init function name for each loaded extension

When restoring from a snapshot:

1. **Memory is grown** to match the snapshot size
2. **Extensions are re-instantiated** with the **exact same** `memoryBase` and `tableBase` values, which reconstructs the function table identically
3. **Linear memory is overwritten** with the snapshot data, which restores all state, including extension objects
4. **Init functions are NOT called**: the state is already in the memory

This means:
- Objects created by extensions before the snapshot still work after restore
- New objects can be created after restore (the classes and prototypes are in memory)
- Extension code (the function table entries) is reconstructed deterministically

## Known limitations

### Unstable ABI

The WASM dynamic linking convention is **not finalized**. Both `wasm-ld --shared` and `wasm-ld --pie` emit warnings:

```
wasm-ld: warning: creating shared libraries, with -shared, is not yet stable
```

The `dylink.0` section format and GOT conventions could change in a future wasi-sdk release. In practice, the convention has been stable since ~2020 (Emscripten uses the same format), but there is no formal stability guarantee.

### Same toolchain requirement

The main module and all extensions **must be compiled with the same wasi-sdk version**. If you upgrade wasi-sdk and rebuild `quickjs.wasm`, you must also rebuild all extensions. There is no versioning mechanism to detect mismatches: struct layouts, calling conventions, and symbol mangling could silently differ between toolchain versions.

The current build uses **wasi-sdk 32** (clang 22.1.0).

### No LTO for extensions

The main module uses link-time optimization (`-flto`), but extensions cannot, because LTO is incompatible with `-fPIC --shared` in wasi-sdk. Extension code will not be as aggressively optimized. For most extensions this is irrelevant, but compute-heavy extensions may notice a difference.

### Limited GOT resolution

The loader resolves `GOT.func.*` entries by looking up functions in the main module's exports and adding them to the indirect function table. This allows extensions to call main-module functions via function pointers (e.g. `memset` used by mbedTLS). `GOT.mem.*` entries are zero-initialized, so extensions that take the address of an external global variable may not work correctly.

### Snapshot portability

A snapshot taken with extensions can **only** be restored with the exact same extensions, in the exact same order, compiled from the exact same source with the exact same toolchain. The snapshot stores raw memory addresses and function table indices. If any of these change (e.g., because an extension was recompiled), the restored snapshot will be corrupted.

### No hot-swapping

Extensions are loaded once at `QuickJS.create()` time and cannot be added, removed, or replaced on a running VM.

### Extensions must be ordered consistently

If you load extensions `[A, B]`, you must restore with `[A, B]` in the same order. The function table layout depends on loading order.

## Snapshot format (version 2)

Version 2 of the snapshot format adds extension metadata:

```
Offset  Size     Field
------  ----     -----
0       4        Magic: "QJSS" (0x514A5353, big-endian)
4       1        Version: 2
5       3        Reserved (zero)
8       4        Memory size in bytes (u32 LE)
12      4        Stack pointer (u32 LE)
16      4        Runtime pointer (u32 LE)
20      4        Context pointer (u32 LE)
24      4        Extension count (u32 LE)
28      ...      Extension entries (variable length):
                   nameLen (u32 LE)
                   name (UTF-8 bytes)
                   memoryBase (u32 LE)
                   tableBase (u32 LE)
                   initFnLen (u32 LE)
                   initFn (UTF-8 bytes)
N       memSize  Memory data
```

Version 1 snapshots (no extensions) are still supported for deserialization.
