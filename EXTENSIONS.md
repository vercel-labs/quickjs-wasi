# Native WASM extensions

quickjs-wasi supports loading native C extensions compiled as WebAssembly shared libraries. Extensions link directly against the QuickJS C API through WASM dynamic linking: they share the same linear memory, function table, and heap allocator as the main QuickJS module, so there is zero marshaling overhead when calling QuickJS APIs.

This enables implementing Web API polyfills (URL, FormData, Blob, etc.) and other performance-critical functionality in C rather than JavaScript, while keeping them loadable at runtime as separate `.so` files.

## Get started

### Using a built-in extension

Each pre-built extension's compiled `.so` is exposed as a package sub-export. The caller is responsible for loading the bytes; quickjs-wasi never reads from disk or fetches over the network on your behalf:

```typescript
import { readFile } from 'node:fs/promises';
import { QuickJS } from 'quickjs-wasi';

const wasm = await readFile(
  new URL(import.meta.resolve('quickjs-wasi/quickjs.wasm')),
);
const urlSo = await readFile(
  new URL(import.meta.resolve('quickjs-wasi/url.so')),
);

const vm = await QuickJS.create({
  wasm,
  extensions: [{ name: 'url', wasm: urlSo }],
});

vm.evalCode(`
  const url = new URL('https://example.com:8080/api?key=value');
  console.log(url.hostname); // 'example.com'
  console.log(url.port);     // '8080'

  const params = new URLSearchParams('a=1&b=2');
  console.log(params.get('a')); // '1'
`).dispose();
```

In bundlers that support a `?url` import suffix (Vite, etc.), use that to get a URL you can `fetch()`:

```typescript
import wasmUrl from 'quickjs-wasi/quickjs.wasm?url';
import urlSoUrl from 'quickjs-wasi/url.so?url';

const wasm = await WebAssembly.compileStreaming(fetch(wasmUrl));
const urlSo = await fetch(urlSoUrl).then((r) => r.arrayBuffer());
```

You can also load extensions manually from WASM bytes:

```typescript
import { QuickJS } from 'quickjs-wasi';
import { readFileSync } from 'fs';

const urlExt = readFileSync('./extensions/url/url.so');

const vm = await QuickJS.create({
  extensions: [{ name: 'url', wasm: urlExt }],
});
```

### Building an extension

Extensions are C files that use the QuickJS C API, compiled with wasi-sdk as shared libraries:

```c
// my_extension.c
#include "quickjs.h"
#include <stdlib.h>

static JSValue js_hello(JSContext *ctx, JSValueConst this_val,
                         int argc, JSValueConst *argv)
{
    return JS_NewString(ctx, "Hello from a native extension!");
}

__attribute__((visibility("default")))
int qjs_ext_myext_init(JSContext *ctx, JSRuntime *rt) {
    JSValue global = JS_GetGlobalObject(ctx);
    JSValue fn = JS_NewCFunction(ctx, js_hello, "hello", 0);
    JS_SetPropertyStr(ctx, global, "hello", fn);
    JS_FreeValue(ctx, global);
    return 0;
}
```

Compile with wasi-sdk:

```bash
# Compile with position-independent code
/tmp/wasi-sdk/bin/clang \
  --target=wasm32-wasip1 \
  --sysroot=/tmp/wasi-sdk/share/wasi-sysroot \
  -fPIC -O2 \
  -I path/to/quickjs-ng \
  -c my_extension.c -o my_extension.o

# Link as a shared library
/tmp/wasi-sdk/bin/wasm-ld \
  --shared \
  --no-entry \
  --export-dynamic \
  --allow-undefined \
  -o my_extension.so my_extension.o
```

Load it:

```typescript
const vm = await QuickJS.create({
  extensions: [{ name: 'myext', wasm: readFileSync('./my_extension.so') }],
});

vm.evalCode('hello()').consume(h => h.toString()); // "Hello from a native extension!"
```

## How it works

### WASM dynamic linking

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

### Extension init function

Each extension must export an init function. The default naming convention is `qjs_ext_<name>_init`, where `<name>` matches the `name` field in the `ExtensionDescriptor`. You can override this with the `initFn` option.

The init function receives the `JSContext*` and `JSRuntime*` pointers and should:

1. Register custom classes (`JS_NewClassID`, `JS_NewClass`)
2. Create prototypes and set property lists (`JS_SetClassProto`, `JS_SetPropertyFunctionList`)
3. Create constructors and set their `.prototype` property
4. Attach constructors/functions to the global object
5. Return `0` on success

```c
__attribute__((visibility("default")))
int qjs_ext_myext_init(JSContext *ctx, JSRuntime *rt) {
    // Register class, create prototype, attach to global...
    return 0;  // 0 = success
}
```

### Version reporting

Extensions can optionally export a `qjs_ext_<name>_versions` function to report version information for native libraries they bundle. This information is surfaced via `vm.versions` on the host side.

The function takes no arguments and returns a pointer to a static null-terminated string containing `key=value` pairs separated by newlines:

```c
__attribute__((visibility("default")))
const char *qjs_ext_myext_versions(void) {
    return "some_lib=2.3.4\n"
           "another_lib=1.0.0";
}
```

The naming convention follows `qjs_ext_<name>_versions`, matching the init function pattern (with `-` replaced by `_`). If the export is not found, the extension contributes no version entries to `vm.versions`.

On the host side, version entries from all loaded extensions are merged into the `vm.versions` object alongside the always-present `quickjs-wasi` and `quickjs` entries:

```typescript
import { readFile } from 'node:fs/promises';
import { QuickJS } from 'quickjs-wasi';

const wasm = await readFile(new URL(import.meta.resolve('quickjs-wasi/quickjs.wasm')));
const urlSo = await readFile(new URL(import.meta.resolve('quickjs-wasi/url.so')));
const cryptoSo = await readFile(new URL(import.meta.resolve('quickjs-wasi/crypto.so')));

const vm = await QuickJS.create({
  wasm,
  extensions: [
    { name: 'url', wasm: urlSo },
    { name: 'crypto', wasm: cryptoSo },
  ],
});

console.log(vm.versions);
// {
//   'quickjs-wasi': '2.1.0',
//   quickjs: '0.15.1',
//   ada: '3.4.3',
//   mbedtls: '4.0.0',
// }
```

### Snapshot/restore with extensions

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

```typescript
// Create with extension, build state
const vm1 = await QuickJS.create({
  extensions: [{ name: 'url', wasm: urlExtBytes }],
});
vm1.evalCode(`
  globalThis.myUrl = new URL('https://example.com/api');
`).dispose();

// Snapshot
const bytes = QuickJS.serializeSnapshot(vm1.snapshot());
vm1.dispose();

// Restore: must provide same extensions in same order
const vm2 = await QuickJS.restore(QuickJS.deserializeSnapshot(bytes), {
  extensions: [{ name: 'url', wasm: urlExtBytes }],
});

// myUrl survived the snapshot
vm2.evalCode('myUrl.hostname').consume(h => h.toString()); // 'example.com'

// Can also create new URL objects
vm2.evalCode('new URL("https://other.com").hostname')
  .consume(h => h.toString()); // 'other.com'
```

## Writing extensions

### Available APIs

Extensions can call any function exported by the main module. This includes:

**QuickJS C API** (200+ functions):
- Runtime/context: `JS_NewRuntime`, `JS_NewContext`, `JS_FreeValue`, `JS_DupValue`
- Values: `JS_NewString`, `JS_NewInt32`, `JS_NewFloat64`, `JS_NewObject`, `JS_NewArray`
- Properties: `JS_GetPropertyStr`, `JS_SetPropertyStr`, `JS_DefinePropertyValue`
- Classes: `JS_NewClassID`, `JS_NewClass`, `JS_SetClassProto`, `JS_GetClassProto`, `JS_NewObjectProtoClass`, `JS_SetOpaque`, `JS_GetOpaque`
- Functions: `JS_NewCFunction`, `JS_NewCFunction2`, `JS_NewCFunctionData`, `JS_Call`
- Errors: `JS_ThrowTypeError`, `JS_ThrowRangeError`, `JS_ThrowOutOfMemory`
- Type checking: `JS_IsString`, `JS_IsObject`, `JS_IsArray`, `JS_IsFunction`, etc.
- And many more; see [`quickjs.h`](https://github.com/quickjs-ng/quickjs/blob/master/quickjs.h) for the full API

**libc functions**:
- Memory: `malloc`, `free`, `calloc`, `realloc`, `memcpy`, `memset`, `memmove`, `memcmp`, `memchr`
- Strings: `strlen`, `strcmp`, `strncmp`, `strchr`, `strrchr`, `strstr`, `strcpy`, `strncpy`, `strcat`, `strncat`, `strdup`, `strtol`, `strtoul`, `strtod`, `atoi`, `atof`
- Characters: `isalpha`, `isalnum`, `isdigit`, `isxdigit`, `isspace`, `isprint`, `isupper`, `islower`, `toupper`, `tolower`
- Formatting: `snprintf`, `sprintf`, `vsnprintf`, `sscanf`
- Math: `sin`, `cos`, `tan`, `asin`, `acos`, `atan`, `atan2`, `sqrt`, `pow`, `exp`, `log`, `log2`, `log10`, `fabs`, `floor`, `ceil`, `round`, `trunc`, `fmod`, `fmin`, `fmax`, `cbrt`, `exp2`, `sinh`, `cosh`, `tanh`, `asinh`, `acosh`, `atanh`, `copysign`, `ldexp`, `frexp`, `modf`, `remainder`
- Sorting: `qsort`, `bsearch`
- Other: `strerror`, `abort`

### Using built-ins safely

Guest code can replace any global or prototype method, so don't look built-ins up while handling a call. A guest that replaces `Promise.resolve` or defines its own `byteLength` would otherwise control what your extension does.

- Use the C API where it exists: `JS_FreezeObject`, `JS_NewSettledPromise`, `JS_NewTypedArray`, `JS_NewDate`, `JS_ThrowDOMException`.
- Capture anything else in your init function, which runs before guest code. `extensions/intrinsics.h` has `ext_capture_global()` and `ext_capture_method()` for this. Snapshots preserve captured references.
- Read binary data with `qjs_get_bytes()`, also declared in `extensions/intrinsics.h`. It checks bounds without calling guest code. The pointer is valid until the next VM call.
- Fill new objects with `JS_DefinePropertyValue*` rather than `JS_SetProperty*`, which runs setters on built-in prototypes.

### Registering a class

The typical pattern for registering a custom class with opaque C data:

```c
static JSClassID my_class_id;

static void my_class_finalizer(JSRuntime *rt, JSValue val) {
    MyData *data = JS_GetOpaque(val, my_class_id);
    if (data) {
        // Clean up your data
        free(data);
    }
}

static JSClassDef my_class_def = {
    "MyClass",
    .finalizer = my_class_finalizer,
};

static JSValue my_class_constructor(JSContext *ctx, JSValueConst new_target,
                                     int argc, JSValueConst *argv) {
    MyData *data = calloc(1, sizeof(MyData));
    if (!data) return JS_ThrowOutOfMemory(ctx);

    // Initialize data from arguments...

    JSValue proto = JS_GetPropertyStr(ctx, new_target, "prototype");
    JSValue obj = JS_NewObjectProtoClass(ctx, proto, my_class_id);
    JS_FreeValue(ctx, proto);

    if (JS_IsException(obj)) {
        free(data);
        return obj;
    }

    JS_SetOpaque(obj, data);
    return obj;
}

static JSValue my_getter(JSContext *ctx, JSValueConst this_val) {
    MyData *data = JS_GetOpaque(this_val, my_class_id);
    if (!data) return JS_EXCEPTION;
    return JS_NewString(ctx, data->some_field);
}

static const JSCFunctionListEntry my_proto_funcs[] = {
    JS_CGETSET_DEF("someField", my_getter, NULL),
};

// In your init function:
int qjs_ext_myext_init(JSContext *ctx, JSRuntime *rt) {
    JS_NewClassID(rt, &my_class_id);
    JS_NewClass(rt, my_class_id, &my_class_def);

    JSValue proto = JS_NewObject(ctx);
    JS_SetPropertyFunctionList(ctx, proto, my_proto_funcs,
                               sizeof(my_proto_funcs) / sizeof(my_proto_funcs[0]));
    JS_SetClassProto(ctx, my_class_id, proto);

    JSValue ctor = JS_NewCFunction2(ctx, my_class_constructor, "MyClass", 1,
                                     JS_CFUNC_constructor, 0);
    // Important: set constructor.prototype so `new MyClass()` works
    JSValue proto_ref = JS_GetClassProto(ctx, my_class_id);
    JS_SetPropertyStr(ctx, ctor, "prototype", proto_ref);

    JSValue global = JS_GetGlobalObject(ctx);
    JS_SetPropertyStr(ctx, global, "MyClass", ctor);
    JS_FreeValue(ctx, global);

    return 0;
}
```

### Compact checkpoints for native classes

Full snapshots copy the extension's linear memory. Compact checkpoints need a way to recreate opaque C state in a different instance. For each class, call `JS_RegisterContinuationClass` after `JS_NewClass` in the extension's init function. Compile against the patched `quickjs.h` in `build/quickjs-ng` (put `-Ibuild/quickjs-ng` before `-Iquickjs-ng`).

```c
static JSValue write_state(JSContext *ctx, JSValueConst obj);
static int read_state(JSContext *ctx, JSValueConst obj, JSValueConst state);

// In qjs_ext_myext_init:
if (JS_RegisterContinuationClass(ctx, "myext:MyClass:v1", my_class_id,
                                  write_state, read_state) < 0)
    return -1;
```

- `write_state` returns an owned guest value describing the native state, or `JS_EXCEPTION`. Save data, not pointers. The engine handles JavaScript properties and shared references.
- `read_state` receives the allocated instance and borrowed state after the graph has been rebuilt. Reconstruct the native payload, attach it with `JS_SetOpaque`, and return `0`. On failure, throw a QuickJS exception and return `-1`. The finalizer must tolerate a partially initialized object.
- For stateless native classes or realm singletons with no opaque C state and no `finalizer`, `gc_mark`, `call`, or `exotic` hooks (such as `Crypto` and `SubtleCrypto` in [crypto.c](./extensions/crypto/crypto.c)), pass `NULL, NULL` for `write` and `read`. Passing only one `NULL` callback or registering a class with those hooks as stateless is rejected.
- Use a stable, versioned name in both VMs. Change the version if the representation becomes incompatible. A reachable unregistered native class prevents checkpointing.

See [encoding.c](./extensions/encoding/encoding.c) for a `TextDecoder` that preserves a partially decoded character, [url.c](./extensions/url/url.c) for `URL` and `URLSearchParams`, and [crypto.c](./extensions/crypto/crypto.c) for stateless singletons.

### Compiler flags

| Flag | Purpose |
|------|---------|
| `-fPIC` | **Required.** Position-independent code for shared libraries |
| `-O2` | Recommended optimization level |
| `-I path/to/quickjs-ng` | Include path for `quickjs.h` |
| `--target=wasm32-wasip1` | WASI target |
| `--sysroot=...` | wasi-sdk sysroot |

### Linker flags

| Flag | Purpose |
|------|---------|
| `--shared` | **Required.** Produce a shared library with `dylink.0` section |
| `--no-entry` | No `main()` function |
| `--export-dynamic` | Export all non-hidden symbols |
| `--allow-undefined` | Allow unresolved symbols (resolved at load time against the main module) |

## Built-in extensions

| Extension | Subpath | Provides |
|-----------|---------|----------|
| [URL](extensions/url/README.md) | `quickjs-wasi/url.so` | `URL`, `URLSearchParams` |
| [Encoding](extensions/encoding/README.md) | `quickjs-wasi/encoding.so` | `TextEncoder`, `TextDecoder` |
| [Structured Clone](extensions/structured-clone/README.md) | `quickjs-wasi/structured-clone.so` | `structuredClone()` |
| [Crypto](extensions/crypto/README.md) | `quickjs-wasi/crypto.so` | `crypto`, `SubtleCrypto`, `CryptoKey` |
| [Headers](extensions/headers/README.md) | `quickjs-wasi/headers.so` | `Headers` |

> **Note:** `atob()`, `btoa()`, and the `Uint8Array` base64/hex methods (`.toBase64()`, `.fromBase64()`, `.toHex()`, `.fromHex()`, `.setFromBase64()`, `.setFromHex()`) are built into QuickJS-NG as of v0.15.0 and no longer need an extension. They are controlled by the `Intrinsics.ATOB_BTOA` and `Intrinsics.TYPED_ARRAYS` flags respectively, both enabled by default.

See each extension's README for full API documentation.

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
  wasm: wasmBytes,
  wasi: (memory) => ({
    random_get(bufPtr, bufLen) {
      crypto.getRandomValues(new Uint8Array(memory.buffer, bufPtr, bufLen));
      return 0;
    },
  }),
};

// User overrides random_get for deterministic testing
const vm = await QuickJS.create({
  wasi: (memory) => ({
    random_get(bufPtr, bufLen) {
      new Uint8Array(memory.buffer, bufPtr, bufLen).fill(0x42);
      return 0;
    },
  }),
  extensions: [myExtension],
});
```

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
