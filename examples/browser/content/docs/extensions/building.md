---
title: Build an extension
description: Compile a C extension with wasi-sdk and register native functions and classes.
---

Create `my_extension.c` in the repository root. The extension registers a global `hello()` function in each new VM.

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

## Compile and link

[Build the runtime](/development/) first to generate the patched headers. Use the same wasi-sdk version for the extension and runtime.

```bash
# Compile with position-independent code
/tmp/wasi-sdk/bin/clang \
  --target=wasm32-wasip1 \
  --sysroot=/tmp/wasi-sdk/share/wasi-sysroot \
  -fPIC -O2 \
  -I build/quickjs-ng -I quickjs-ng \
  -c my_extension.c -o my_extension.o

# Link as a shared library
/tmp/wasi-sdk/bin/wasm-ld \
  --shared \
  --no-entry \
  --export-dynamic \
  --allow-undefined \
  -o my_extension.so my_extension.o
```

## Load the extension in Node.js

```typescript
import { readFileSync } from 'node:fs';
import { QuickJS } from 'quickjs-wasi';

using vm = await QuickJS.create({
  wasm: readFileSync('./quickjs.wasm'),
  extensions: [{ name: 'myext', wasm: readFileSync('./my_extension.so') }],
});

console.log(vm.evalCode('hello()').consume(h => h.toString())); // "Hello from a native extension!"
```

## Extension init function

Each extension must export an init function. The default naming convention is `qjs_ext_<name>_init`, where `<name>` matches the `name` field (replace hyphens with underscores) in the `ExtensionDescriptor`. You can override this with the `initFn` option.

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

using vm = await QuickJS.create({
  wasm,
  extensions: [
    { name: 'url', wasm: urlSo },
    { name: 'crypto', wasm: cryptoSo },
  ],
});

console.log(vm.versions);
```

## Available APIs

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

## Using built-ins safely

Guest code can replace any global or prototype method, so don't look built-ins up while handling a call. A guest that replaces `Promise.resolve` or defines its own `byteLength` would otherwise control what your extension does.

- Use the C API where it exists: `JS_FreezeObject`, `JS_NewSettledPromise`, `JS_NewTypedArray`, `JS_NewDate`, `JS_ThrowDOMException`.
- Capture anything else in your init function, which runs before guest code. `extensions/intrinsics.h` has `ext_capture_global()` and `ext_capture_method()` for this. Snapshots preserve captured references.
- Read binary data with `qjs_get_bytes()`, also declared in `extensions/intrinsics.h`. It checks bounds without calling guest code. The pointer is valid until the next VM call.
- Fill new objects with `JS_DefinePropertyValue*` rather than `JS_SetProperty*`, which runs setters on built-in prototypes.

## Registering a class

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

## Compact checkpoints for native classes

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
- For stateless native classes or realm singletons with no opaque C state and no `finalizer`, `gc_mark`, `call`, or `exotic` hooks (such as `Crypto` and `SubtleCrypto` in [crypto.c](https://github.com/vercel-labs/quickjs-wasi/blob/main/extensions/crypto/crypto.c)), pass `NULL, NULL` for `write` and `read`. Passing only one `NULL` callback or registering a class with those hooks as stateless is rejected.
- Use a stable, versioned name in both VMs. Change the version if the representation becomes incompatible. A reachable unregistered native class prevents checkpointing.

See [encoding.c](https://github.com/vercel-labs/quickjs-wasi/blob/main/extensions/encoding/encoding.c) for a `TextDecoder` that preserves a partially decoded character, [url.c](https://github.com/vercel-labs/quickjs-wasi/blob/main/extensions/url/url.c) for `URL` and `URLSearchParams`, and [crypto.c](https://github.com/vercel-labs/quickjs-wasi/blob/main/extensions/crypto/crypto.c) for stateless singletons.

## Build flags

### Compiler flags

| Flag | Purpose |
|------|---------|
| `-fPIC` | **Required.** Position-independent code for shared libraries |
| `-O2` | Recommended optimization level |
| `-I build/quickjs-ng -I quickjs-ng` | Include path for `quickjs.h` |
| `--target=wasm32-wasip1` | WASI target |
| `--sysroot=...` | wasi-sdk sysroot |

### Linker flags

| Flag | Purpose |
|------|---------|
| `--shared` | **Required.** Produce a shared library with `dylink.0` section |
| `--no-entry` | No `main()` function |
| `--export-dynamic` | Export all non-hidden symbols |
| `--allow-undefined` | Allow unresolved symbols (resolved at load time against the main module) |

See [Dynamic linking](/extensions/linking/) for loader behavior and ABI limitations.
