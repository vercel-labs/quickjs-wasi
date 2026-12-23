/*
 * QuickJS WASM Interface Layer
 *
 * Thin C wrapper around the QuickJS API that exports WASM-friendly functions.
 * All JSValue types are heap-allocated and passed as pointers (i32 in WASM).
 *
 * This is compiled as a WASI reactor - no main(), exports are called by the host.
 */

#include "quickjs.h"
#include <malloc.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#define BRIDGE_IS_ARRAY(value) JS_IsArray(value)
#define BRIDGE_IS_ERROR(value) JS_IsError(value)
#define BRIDGE_IS_BIGINT(value) JS_IsBigInt(value)

/* ---- Module-level state ---- */

static JSRuntime *rt = NULL;
static JSContext *ctx = NULL;

/* ---- Helper: heap-allocate a JSValue so it can cross the WASM boundary ---- */

static JSValue *jsvalue_to_heap(JSValue val) {
    JSValue *ptr = (JSValue *)malloc(sizeof(JSValue));
    if (ptr) {
        *ptr = val;
    }
    return ptr;
}

/* ---- Host callback support ---- */

/*
 * Imported from the host environment. When QuickJS calls a host function,
 * this import is invoked with:
 *   name_ptr - pointer to the UTF-8 function name string in WASM memory
 *   name_len - byte length of the function name
 *   this_ptr - pointer to heap-allocated JSValue for 'this'
 *   argc     - argument count
 *   argv_ptr - pointer to array of JSValue* pointers in WASM memory
 *
 * Returns a pointer to a heap-allocated JSValue (the return value).
 */
__attribute__((import_module("env"), import_name("host_call")))
extern JSValue *host_call(const char *name_ptr, int name_len, JSValue *this_ptr, int argc, JSValue **argv_ptr,
                          void *frame, void *stack_pointer);

void *JS_GetCurrentStackFrame(JSRuntime *rt);

static inline void *get_stack_pointer(void) {
    void *pointer;
    __asm__(".globaltype __stack_pointer, i32\n"
            "global.get __stack_pointer\n"
            "local.set %0" : "=r"(pointer));
    return pointer;
}

/*
 * Imported from the host environment. Called periodically during JS execution
 * when an interrupt handler is enabled. Returns non-zero to interrupt execution.
 */
__attribute__((import_module("env"), import_name("host_interrupt")))
extern int host_interrupt(void);

/*
 * Interrupt handler trampoline: dispatches to the host_interrupt import.
 */
static int interrupt_handler_trampoline(JSContext *ctx, void *opaque)
{
    (void)ctx;
    (void)opaque;
    return host_interrupt();
}

/*
 * Imported from the host environment. Called to normalize a module specifier
 * (e.g. resolve "./foo" relative to a base module name).
 *
 * Returns a pointer to a null-terminated string in WASM memory (allocated
 * with malloc). The caller frees it with js_free(). Returns NULL on error.
 */
__attribute__((import_module("env"), import_name("host_module_normalize")))
extern char *host_module_normalize(const char *base_name, const char *name);

/*
 * Imported from the host environment. Called to load module source code.
 * The host writes the source code into WASM memory and returns a pointer
 * to a null-terminated source string (allocated with malloc).
 * The caller frees it. Returns NULL on error.
 */
__attribute__((import_module("env"), import_name("host_module_load")))
extern char *host_module_load(const char *module_name, size_t *out_len);

/*
 * Module normalizer trampoline: dispatches to the host_module_normalize import.
 * Returns a js_malloc'd string with the normalized module name.
 */
static char *module_normalizer_trampoline(JSContext *ctx,
                                           const char *module_base_name,
                                           const char *module_name, void *opaque)
{
    (void)opaque;
    char *result = host_module_normalize(module_base_name, module_name);
    if (!result) {
        /* The host may have already thrown a more specific error via
           qjs_throw; only throw the generic error if the host has not
           thrown one already. */
        if (!JS_HasException(ctx))
            JS_ThrowReferenceError(ctx, "could not normalize module '%s'", module_name);
        return NULL;
    }
    /* The host allocated with plain malloc, but QuickJS frees the returned
       name with js_free. Since quickjs-ng 0.16 the js_* allocator is an
       arena that stores a block header BEFORE each pointer, so handing it
       a foreign pointer reads a garbage header and corrupts the heap;
       the two allocators can no longer be mixed. Copy into js_malloc'd
       memory and free the host buffer. */
    size_t len = strlen(result);
    char *copy = js_malloc(ctx, len + 1);
    if (copy)
        memcpy(copy, result, len + 1);
    free(result);
    return copy; /* NULL on OOM: js_malloc already threw */
}

/*
 * Module loader trampoline: dispatches to the host_module_load import.
 * Receives source code from the host, compiles it, and returns the JSModuleDef.
 */
static JSModuleDef *module_loader_trampoline(JSContext *ctx,
                                              const char *module_name, void *opaque)
{
    (void)opaque;
    size_t source_len = 0;
    char *source = host_module_load(module_name, &source_len);
    if (!source) {
        /* The host may have already thrown a more specific error via
           qjs_throw; only throw the generic error if the host has not
           thrown one already. */
        if (!JS_HasException(ctx))
            JS_ThrowReferenceError(ctx, "could not load module '%s'", module_name);
        return NULL;
    }

    /* Compile the module source (COMPILE_ONLY so it returns the module def) */
    JSValue func_val = JS_Eval(ctx, source, source_len, module_name,
                                JS_EVAL_TYPE_MODULE | JS_EVAL_FLAG_COMPILE_ONLY);
    free(source);

    if (JS_IsException(func_val)) {
        return NULL;
    }

    /* Extract the JSModuleDef from the compiled module function */
    JSModuleDef *m = (JSModuleDef *)JS_VALUE_GET_PTR(func_val);
    /* Don't free func_val; the module is owned by the runtime */
    return m;
}

/*
 * Imported from the host environment. Called when a promise is rejected
 * without a handler, or when a handler is attached to a previously
 * unhandled rejection.
 *   promise_ptr - pointer to heap-allocated JSValue for the promise
 *   reason_ptr  - pointer to heap-allocated JSValue for the rejection reason
 *   is_handled  - 1 if a handler was just attached, 0 if newly unhandled
 */
__attribute__((import_module("env"), import_name("host_promise_rejection")))
extern void host_promise_rejection(JSValue *promise_ptr, JSValue *reason_ptr, int is_handled);

/*
 * Promise rejection tracker trampoline: heap-allocates the promise and reason
 * values and dispatches to the host_promise_rejection import.
 */
static void promise_rejection_trampoline(JSContext *ctx, JSValueConst promise,
                                          JSValueConst reason,
                                          bool is_handled, void *opaque)
{
    (void)opaque;
    JSValue *promise_ptr = jsvalue_to_heap(JS_DupValue(ctx, promise));
    JSValue *reason_ptr = jsvalue_to_heap(JS_DupValue(ctx, reason));
    host_promise_rejection(promise_ptr, reason_ptr, is_handled ? 1 : 0);
    /* The host is responsible for freeing these via qjs_free_value */
}

/*
 * Trampoline: a JSCFunctionData callback that dispatches to the host.
 * The function name is stored in func_data[0] as a JS string.
 */
static JSValue host_callback_trampoline(JSContext *ctx, JSValueConst this_val,
                                         int argc, JSValueConst *argv,
                                         int magic, JSValueConst *func_data)
{
    (void)magic;

    /* Extract the function name from func_data[0] */
    size_t name_len;
    const char *name = JS_ToCStringLen(ctx, &name_len, func_data[0]);
    /* Failed encoding leaves an exception, not an empty callback name. */
    if (!name)
        return JS_EXCEPTION;

    /* Heap-allocate this_val for the host */
    JSValue *this_ptr = jsvalue_to_heap(JS_DupValue(ctx, this_val));

    /* Heap-allocate each argument for the host */
    JSValue **argv_ptrs = NULL;
    if (argc > 0) {
        argv_ptrs = (JSValue **)malloc(sizeof(JSValue *) * argc);
        for (int i = 0; i < argc; i++) {
            argv_ptrs[i] = jsvalue_to_heap(JS_DupValue(ctx, argv[i]));
        }
    }

    /* Call into the host. It needs the frame and the stack pointer to recover
     * from an exception. Passing them is cheaper than having it ask. */
    JSValue *result_ptr = host_call(name, (int)name_len, this_ptr, argc, argv_ptrs,
                                    JS_GetCurrentStackFrame(rt), get_stack_pointer());

    JS_FreeCString(ctx, name);

    /* Extract and dup the result, then free the pointer.
       NULL means the host threw an exception (via qjs_throw). */
    JSValue result;
    if (result_ptr) {
        result = JS_DupValue(ctx, *result_ptr);
        JS_FreeValue(ctx, *result_ptr);
        free(result_ptr);
    } else {
        result = JS_EXCEPTION;
    }

    /* Free the this_ptr (was dup'd for host) */
    JS_FreeValue(ctx, *this_ptr);
    free(this_ptr);

    /* Free the argv pointers (were dup'd for host) */
    if (argv_ptrs) {
        for (int i = 0; i < argc; i++) {
            JS_FreeValue(ctx, *argv_ptrs[i]);
            free(argv_ptrs[i]);
        }
        free(argv_ptrs);
    }

    return result;
}

/* ---- Timezone support ---- */

/*
 * Imported from the host environment. Called when the WASI libc needs to
 * convert a time to local time. Receives seconds since epoch (split into
 * hi/lo i32 halves), returns the timezone offset in seconds (e.g. -28800
 * for UTC-8).
 *
 * This overrides the WASI libc stub `__secs_to_zone()` via the linker
 * --wrap flag. Calls to `__secs_to_zone` are redirected here.
 */
__attribute__((import_module("env"), import_name("host_get_timezone_offset")))
extern int host_get_timezone_offset(int hi, unsigned int lo);

extern const char __utc[];

void __wrap___secs_to_zone(long long t, int local, int *isdst, int *offset,
                           long *oppoff, const char **zonename)
{
    int off = host_get_timezone_offset((int)(t >> 32), (unsigned int)t);
    if (isdst) *isdst = 0;
    if (offset) *offset = off;
    if (oppoff) *oppoff = 0;
    if (zonename) *zonename = off == 0 ? __utc : "LMT";
}

/* ---- Version ---- */

__attribute__((export_name("qjs_get_quickjs_version")))
const char *qjs_get_quickjs_version(void) {
    return JS_GetVersion();
}

/* ---- Lifecycle ---- */

/* Intrinsic bitmask flags; must match the TypeScript Intrinsics constants */
#define QJS_INTRINSIC_DATE           (1 << 0)
#define QJS_INTRINSIC_EVAL           (1 << 1)
#define QJS_INTRINSIC_REGEXP         (1 << 2)
#define QJS_INTRINSIC_JSON           (1 << 3)
#define QJS_INTRINSIC_PROXY          (1 << 4)
#define QJS_INTRINSIC_MAP_SET        (1 << 5)
#define QJS_INTRINSIC_TYPED_ARRAYS   (1 << 6)
#define QJS_INTRINSIC_PROMISE        (1 << 7)
#define QJS_INTRINSIC_BIG_INT        (1 << 8)
#define QJS_INTRINSIC_WEAK_REF       (1 << 9)
#define QJS_INTRINSIC_PERFORMANCE    (1 << 10)
#define QJS_INTRINSIC_DOM_EXCEPTION  (1 << 11)
#define QJS_INTRINSIC_ATOB_BTOA      (1 << 12)

/* All intrinsics enabled (same as JS_NewContext) */
#define QJS_INTRINSIC_ALL 0xFFFFFFFF

/*
 * Malloc functions with a WORKING usable-size on wasm32-wasi.
 *
 * quickjs-ng's default `js__malloc_usable_size` (cutils.h) has no branch
 * for WASI and falls through to `return 0;`. The memory accounting adds
 * `usable_size(ptr) + MALLOC_OVERHEAD` per allocation, so with a zero
 * usable-size every allocation is recorded as overhead only: the actual
 * bytes never count against `JS_SetMemoryLimit`, and `mallocSize` stays
 * near zero while real memory grows without bound (retained ArrayBuffers
 * reach GiB under an 8 MiB limit; see issue #30). The per-allocation
 * limit check still sees each incoming request's size, which is why one
 * oversized allocation is refused while many sub-limit ones accumulate
 * freely.
 *
 * wasi-libc's dlmalloc exports `malloc_usable_size`, so wiring it in
 * makes the accounting, and therefore `memoryLimit`, actually work.
 *
 * ---- Why the limit is enforced HERE and not via JS_SetMemoryLimit ----
 *
 * The engine's limit check (js_malloc_rt et al.) runs BEFORE the malloc
 * functions are called and refuses at exactly malloc_limit. When a guest
 * exhausts the limit with many small allocations, JS_ThrowOutOfMemory's
 * own allocation of the "out of memory" InternalError object is refused
 * too, and quickjs falls back to throwing a bare JS_NULL (issue #38):
 * in-guest `catch (e)` sees `null`, indistinguishable from `throw null`,
 * and the host gets a nameless, messageless exception.
 *
 * So the engine-level malloc_limit is left unlimited, and the limit is
 * enforced in these malloc functions instead: normal allocations are
 * refused at a SOFT limit that sits QJS_OOM_HEADROOM below the
 * configured memoryLimit. Once a refusal happens, allocations may dip
 * into the reserved headroom (up to the full memoryLimit) so that the
 * InternalError object, and the host code that inspects it, can
 * allocate. The reserve re-arms as soon as usage drops back below the
 * soft limit, and the configured memoryLimit remains a hard ceiling at
 * all times.
 */

#define QJS_OOM_HEADROOM (64 * 1024)

static size_t qjs_mem_limit = 0; /* 0 = unlimited */
static size_t qjs_mem_used = 0;  /* sum of malloc_usable_size of live allocs */
static int qjs_mem_in_oom = 0;   /* a refusal happened; headroom is open */

/* The limit normal allocations are held to: memoryLimit minus the OOM
   headroom (or half the limit when the limit is tiny). */
static size_t qjs_mem_soft_limit(void) {
    if (qjs_mem_limit > 2 * QJS_OOM_HEADROOM)
        return qjs_mem_limit - QJS_OOM_HEADROOM;
    return qjs_mem_limit / 2;
}

/* Overflow-safe: would qjs_mem_used + size exceed cap? */
static int qjs_mem_exceeds(size_t size, size_t cap) {
    return size > cap || qjs_mem_used > cap - size;
}

/*
 * Returns non-zero if an allocation of `size` additional bytes must be
 * refused. Opens the OOM headroom on refusal; re-arms it once usage fits
 * under the soft limit again.
 */
static int qjs_mem_refuse(size_t size) {
    if (qjs_mem_limit == 0)
        return 0; /* unlimited */
    if (!qjs_mem_exceeds(size, qjs_mem_soft_limit())) {
        qjs_mem_in_oom = 0; /* healthy again: re-arm the reserve */
        return 0;
    }
    if (qjs_mem_in_oom && !qjs_mem_exceeds(size, qjs_mem_limit))
        return 0; /* constructing/handling the OOM error: use the reserve */
    qjs_mem_in_oom = 1;
    return 1;
}

static void *qjs_wasi_calloc(void *opaque, size_t count, size_t size) {
    (void)opaque;
    /* quickjs checks count*size for overflow before calling us */
    if (qjs_mem_refuse(count * size)) return NULL;
    void *ptr = calloc(count, size);
    if (ptr) qjs_mem_used += malloc_usable_size(ptr);
    return ptr;
}

static void *qjs_wasi_malloc(void *opaque, size_t size) {
    (void)opaque;
    if (qjs_mem_refuse(size)) return NULL;
    void *ptr = malloc(size);
    if (ptr) qjs_mem_used += malloc_usable_size(ptr);
    return ptr;
}

static void qjs_wasi_free(void *opaque, void *ptr) {
    (void)opaque;
    if (!ptr) return;
    size_t usable = malloc_usable_size(ptr);
    qjs_mem_used -= usable <= qjs_mem_used ? usable : qjs_mem_used;
    free(ptr);
}

static void *qjs_wasi_realloc(void *opaque, void *ptr, size_t size) {
    (void)opaque;
    size_t old_usable = ptr ? malloc_usable_size(ptr) : 0;
    /* Only consult the limiter when the block grows: a shrinking or
       same-size realloc releases (or keeps) memory and must never be
       refused: usage can legitimately sit above the soft limit, e.g.
       right after qjs_set_memory_limit applies a tighter limit to a
       restored snapshot, and refusing would turn a memory-RELEASING
       operation into a spurious OOM. */
    size_t growth = size > old_usable ? size - old_usable : 0;
    if (growth > 0 && qjs_mem_refuse(growth)) return NULL;
    void *new_ptr = realloc(ptr, size);
    if (new_ptr) {
        qjs_mem_used -= old_usable <= qjs_mem_used ? old_usable : qjs_mem_used;
        qjs_mem_used += malloc_usable_size(new_ptr);
    } else if (ptr && size == 0) {
        /* Unreachable via quickjs (js_realloc_rt routes size==0 to
           js_free_rt), but defensive: a libc whose realloc(ptr, 0) frees
           and returns NULL must not leave the freed block accounted. */
        qjs_mem_used -= old_usable <= qjs_mem_used ? old_usable : qjs_mem_used;
    }
    return new_ptr;
}

static size_t qjs_wasi_malloc_usable_size(const void *ptr) {
    return malloc_usable_size((void *)ptr);
}

static const JSMallocFunctions qjs_wasi_malloc_funcs = {
    qjs_wasi_calloc,
    qjs_wasi_malloc,
    qjs_wasi_free,
    qjs_wasi_realloc,
    qjs_wasi_malloc_usable_size,
};

static JSRuntime *qjs_new_runtime(void) {
    return JS_NewRuntime2(&qjs_wasi_malloc_funcs, NULL);
}

/* Keep native accessors in snapshot memory, independent of guest mutations. */
static JSValue dv_buffer = JS_UNDEFINED, dv_offset = JS_UNDEFINED, dv_length = JS_UNDEFINED;
static JSValue ta_buffer = JS_UNDEFINED, ta_length = JS_UNDEFINED;
/* Private to the embedding. A snapshot of a prepared VM carries the
 * helper and its pristine references along with the compiled script. */
static JSValue checkpoint_helper = JS_UNDEFINED;
/* A heap clone must obey the same preparation boundary as its original.
 * After guest execution, a global may hold e.g. a Map or a closure whose
 * mutable slots would be mistaken for immutable baseline references. */
static bool guest_started;
static JSClassID shared_buffer_class;

static JSValue get_native_getter(JSValue proto, const char *name) {
    JSPropertyDescriptor desc;
    JSAtom key = JS_NewAtom(ctx, name);
    if (key == JS_ATOM_NULL) return JS_EXCEPTION;
    int found = JS_GetOwnProperty(ctx, &desc, proto, key);
    JS_FreeAtom(ctx, key);
    if (found != 1) return JS_EXCEPTION;
    JS_FreeValue(ctx, desc.value);
    JS_FreeValue(ctx, desc.setter);
    return desc.getter; /* JS_GetOwnProperty already duplicated the getter */
}

void qjs_destroy(void);

static int qjs_finish_init(void) {
    if (JS_RegisterContinuationFunction(ctx, "quickjs-wasi:host-callback:v1",
                                        host_callback_trampoline) < 0) {
        qjs_destroy();
        return -1;
    }
    return 0;
}

static JSValue builtin_prototype(const char *name) {
    JSValue global = JS_GetGlobalObject(ctx);
    JSValue ctor = JS_GetPropertyStr(ctx, global, name);
    JS_FreeValue(ctx, global);
    if (JS_IsException(ctor)) return JS_EXCEPTION;
    JSValue proto = JS_GetPropertyStr(ctx, ctor, "prototype");
    JS_FreeValue(ctx, ctor);
    return proto;
}

static bool capture_binary_intrinsics(void) {
    JSValue dv = builtin_prototype("DataView");
    if (JS_IsException(dv)) return false;
    dv_buffer = get_native_getter(dv, "buffer");
    dv_offset = get_native_getter(dv, "byteOffset");
    dv_length = get_native_getter(dv, "byteLength");
    JS_FreeValue(ctx, dv);

    JSValue u8 = builtin_prototype("Uint8Array");
    if (JS_IsException(u8)) return false;
    JSValue ta = JS_GetPrototype(ctx, u8);
    JS_FreeValue(ctx, u8);
    if (JS_IsException(ta)) return false;
    ta_buffer = get_native_getter(ta, "buffer");
    ta_length = get_native_getter(ta, "byteLength");
    JS_FreeValue(ctx, ta);

    /* JS_IsArrayBuffer excludes shared buffers, but JS_GetArrayBuffer accepts both. */
    JSValue shared = JS_NewArrayBuffer(ctx, NULL, 0, 0, NULL, NULL, true);
    if (JS_IsException(shared)) return false;
    shared_buffer_class = JS_GetClassID(shared);
    JS_FreeValue(ctx, shared);
    return JS_IsFunction(ctx, dv_buffer) && JS_IsFunction(ctx, dv_offset) &&
           JS_IsFunction(ctx, dv_length) && JS_IsFunction(ctx, ta_buffer) &&
           JS_IsFunction(ctx, ta_length);
}

/*
 * Initialize with selective intrinsics. Pass QJS_INTRINSIC_ALL for all
 * intrinsics (same as qjs_init), or a bitmask of QJS_INTRINSIC_* flags
 * to create a minimal context.
 *
 * Note: BaseObjects is always included; it provides fundamental types
 * (Object, Array, Number, String, etc.) without which nothing works.
 */
__attribute__((export_name("qjs_init2")))
int qjs_init2(unsigned int intrinsics) {
    if (rt) return -1; /* already initialized */

    rt = qjs_new_runtime();
    if (!rt) return -1;

    if (intrinsics == QJS_INTRINSIC_ALL) {
        ctx = JS_NewContext(rt);
    } else {
        ctx = JS_NewContextRaw(rt);
        if (!ctx) {
            JS_FreeRuntime(rt);
            rt = NULL;
            return -1;
        }
        /* BaseObjects is always required */
        JS_AddIntrinsicBaseObjects(ctx);
        if (intrinsics & QJS_INTRINSIC_DATE)          JS_AddIntrinsicDate(ctx);
        if (intrinsics & QJS_INTRINSIC_EVAL)          JS_AddIntrinsicEval(ctx);
        if (intrinsics & QJS_INTRINSIC_REGEXP) {
            JS_AddIntrinsicRegExpCompiler(ctx);
            JS_AddIntrinsicRegExp(ctx);
        }
        if (intrinsics & QJS_INTRINSIC_JSON)          JS_AddIntrinsicJSON(ctx);
        if (intrinsics & QJS_INTRINSIC_PROXY)         JS_AddIntrinsicProxy(ctx);
        if (intrinsics & QJS_INTRINSIC_MAP_SET)        JS_AddIntrinsicMapSet(ctx);
        if (intrinsics & QJS_INTRINSIC_TYPED_ARRAYS)   JS_AddIntrinsicTypedArrays(ctx);
        if (intrinsics & QJS_INTRINSIC_PROMISE)        JS_AddIntrinsicPromise(ctx);
        if (intrinsics & QJS_INTRINSIC_BIG_INT)        JS_AddIntrinsicBigInt(ctx);
        if (intrinsics & QJS_INTRINSIC_WEAK_REF)       JS_AddIntrinsicWeakRef(ctx);
        if (intrinsics & QJS_INTRINSIC_PERFORMANCE)    JS_AddPerformance(ctx);
        if (intrinsics & QJS_INTRINSIC_DOM_EXCEPTION)  JS_AddIntrinsicDOMException(ctx);
        /* JS_AddIntrinsicAToB also adds DOMException if not already present. */
        if (intrinsics & QJS_INTRINSIC_ATOB_BTOA)      JS_AddIntrinsicAToB(ctx);
    }

    if (!ctx) {
        JS_FreeRuntime(rt);
        rt = NULL;
        return -1;
    }

    if ((intrinsics & QJS_INTRINSIC_TYPED_ARRAYS) && !capture_binary_intrinsics()) {
        qjs_destroy();
        return -1;
    }
    return qjs_finish_init();
}

__attribute__((export_name("qjs_init")))
int qjs_init(void) {
    return qjs_init2(QJS_INTRINSIC_ALL);
}

/* ---- Runtime Limits ---- */

__attribute__((export_name("qjs_set_interrupt_handler")))
void qjs_set_interrupt_handler(int enable) {
    if (rt) {
        if (enable) {
            JS_SetInterruptHandler(rt, interrupt_handler_trampoline, NULL);
        } else {
            JS_SetInterruptHandler(rt, NULL, NULL);
        }
    }
}

__attribute__((export_name("qjs_set_promise_rejection_handler")))
void qjs_set_promise_rejection_handler(int enable) {
    if (rt) {
        if (enable) {
            JS_SetHostPromiseRejectionTracker(rt, promise_rejection_trampoline, NULL);
        } else {
            JS_SetHostPromiseRejectionTracker(rt, NULL, NULL);
        }
    }
}

__attribute__((export_name("qjs_set_module_loader")))
void qjs_set_module_loader(int enable) {
    if (rt) {
        if (enable) {
            JS_SetModuleLoaderFunc(rt, module_normalizer_trampoline,
                                    module_loader_trampoline, NULL);
        } else {
            JS_SetModuleLoaderFunc(rt, NULL, NULL, NULL);
        }
    }
}

__attribute__((export_name("qjs_set_memory_limit")))
void qjs_set_memory_limit(size_t limit) {
    qjs_mem_limit = limit;
    qjs_mem_in_oom = 0;
    /* The limit is enforced by our malloc functions (see the comment above
       qjs_wasi_malloc): the engine-level check refuses at exactly the limit
       and leaves no headroom to construct the "out of memory" InternalError,
       so a bare `null` gets thrown instead (issue #38). Keep the engine
       limit unlimited, and explicitly reset it, since a runtime restored
       from a snapshot may carry a persisted engine-level limit. */
    if (rt) JS_SetMemoryLimit(rt, 0);
}

__attribute__((export_name("qjs_set_max_stack_size")))
void qjs_set_max_stack_size(size_t size) {
    if (rt) JS_SetMaxStackSize(rt, size);
}

/* Defined in quickjs-checkpoint.c */
int JS_UnwindStack(JSRuntime *rt, void *frame);
bool JS_IsStackOverflow(JSRuntime *rt);
bool JS_IsLengthTracking(JSValueConst view);

/* When a host exception passes through WebAssembly, for example because the
 * host ran out of stack, no native cleanup runs. The host remembers the frame
 * it was called from and restores it with qjs_unwind(). */
__attribute__((export_name("qjs_get_stack_frame")))
void *qjs_get_stack_frame(void) {
    return rt ? JS_GetCurrentStackFrame(rt) : NULL;
}

__attribute__((export_name("qjs_unwind")))
int qjs_unwind(void *frame) {
    return rt ? JS_UnwindStack(rt, frame) : 0;
}

__attribute__((export_name("qjs_is_stack_overflow")))
int qjs_is_stack_overflow(void) {
    return rt && JS_IsStackOverflow(rt);
}

__attribute__((export_name("qjs_is_length_tracking")))
int qjs_is_length_tracking(JSValue *view) {
    return JS_IsLengthTracking(*view);
}

__attribute__((export_name("qjs_run_gc")))
void qjs_run_gc(void) {
    if (rt) JS_RunGC(rt);
}

__attribute__((export_name("qjs_set_gc_threshold")))
void qjs_set_gc_threshold(size_t threshold) {
    if (rt) JS_SetGCThreshold(rt, threshold);
}

__attribute__((export_name("qjs_get_gc_threshold")))
size_t qjs_get_gc_threshold(void) {
    if (!rt) return 0;
    return JS_GetGCThreshold(rt);
}

/*
 * Bytes currently allocated by the runtime, as tracked by our malloc
 * functions (the counter memoryLimit is enforced against). O(1), unlike
 * qjs_compute_memory_usage, which walks the whole heap.
 */
__attribute__((export_name("qjs_get_allocated_size")))
size_t qjs_get_allocated_size(void) {
    return qjs_mem_used;
}

/*
 * Compute memory usage statistics and write them into a caller-provided
 * buffer as an array of int64_t values. The buffer must hold at least
 * QJS_MEMORY_USAGE_FIELD_COUNT int64_t values (currently 27 fields).
 *
 * Fields (in order):
 *   0: malloc_size       1: malloc_limit      2: memory_used_size
 *   3: malloc_count      4: memory_used_count  5: atom_count
 *   6: atom_size         7: str_count          8: str_size
 *   9: obj_count        10: obj_size          11: prop_count
 *  12: prop_size        13: shape_count       14: shape_size
 *  15: js_func_count    16: js_func_size      17: js_func_code_size
 *  18: js_func_pc2line_count  19: js_func_pc2line_size
 *  20: c_func_count     21: array_count       22: fast_array_count
 *  23: fast_array_elements
 *  24: binary_object_count  25: binary_object_size
 *  26: allocated_size (qjs_mem_used; see qjs_get_allocated_size)
 */
__attribute__((export_name("qjs_compute_memory_usage")))
void qjs_compute_memory_usage(int64_t *out) {
    if (!rt) return;
    JSMemoryUsage s;
    JS_ComputeMemoryUsage(rt, &s);
    out[0]  = s.malloc_size;
    /* The engine-level malloc_limit is intentionally left unlimited (see
       qjs_set_memory_limit); report the limit we actually enforce. */
    out[1]  = (int64_t)qjs_mem_limit;
    out[2]  = s.memory_used_size;
    out[3]  = s.malloc_count;
    out[4]  = s.memory_used_count;
    out[5]  = s.atom_count;
    out[6]  = s.atom_size;
    out[7]  = s.str_count;
    out[8]  = s.str_size;
    out[9]  = s.obj_count;
    out[10] = s.obj_size;
    out[11] = s.prop_count;
    out[12] = s.prop_size;
    out[13] = s.shape_count;
    out[14] = s.shape_size;
    out[15] = s.js_func_count;
    out[16] = s.js_func_size;
    out[17] = s.js_func_code_size;
    out[18] = s.js_func_pc2line_count;
    out[19] = s.js_func_pc2line_size;
    out[20] = s.c_func_count;
    out[21] = s.array_count;
    out[22] = s.fast_array_count;
    out[23] = s.fast_array_elements;
    out[24] = s.binary_object_count;
    out[25] = s.binary_object_size;
    out[26] = (int64_t)qjs_mem_used;
}

__attribute__((export_name("qjs_destroy")))
void qjs_destroy(void) {
    if (ctx) {
        JS_FreeValue(ctx, dv_buffer);
        JS_FreeValue(ctx, dv_offset);
        JS_FreeValue(ctx, dv_length);
        JS_FreeValue(ctx, ta_buffer);
        JS_FreeValue(ctx, ta_length);
        JS_FreeValue(ctx, checkpoint_helper);
        checkpoint_helper = JS_UNDEFINED;
        guest_started = false;
        dv_buffer = dv_offset = dv_length = ta_buffer = ta_length = JS_UNDEFINED;
        shared_buffer_class = 0;
        /* Run GC to collect any cycles before freeing the context */
        if (rt) JS_RunGC(rt);
        JS_FreeContext(ctx);
        ctx = NULL;
    }
    if (rt) {
        JS_FreeRuntime(rt);
        rt = NULL;
    }
}

/* ---- Evaluation ---- */

/*
 * JSCFunctionData callback that ignores its arguments and returns
 * func_data[0]. Used to map the module evaluation promise to the
 * module namespace object.
 */
static JSValue resolve_to_func_data(JSContext *ctx, JSValueConst this_val,
                                    int argc, JSValueConst *argv,
                                    int magic, JSValueConst *func_data)
{
    (void)this_val;
    (void)argc;
    (void)argv;
    (void)magic;
    return JS_DupValue(ctx, func_data[0]);
}

/*
 * Evaluate a compiled module (a JS_TAG_MODULE value from a COMPILE_ONLY
 * eval) and return a promise that resolves to the module's namespace
 * object (its exports) instead of undefined.
 *
 * Module evaluation resolves to undefined. Already-settled evaluations
 * expose their namespace or rejection without adding a job; pending ones
 * chain eval_promise.then(() => namespace). Namespaces exporting "then"
 * retain the chain so queued jobs can update that binding before assimilation.
 *
 * Both paths use engine intrinsics, so patched Promise.prototype.then or
 * Symbol.species cannot intercept namespace resolution.
 *
 * Consumes func_obj.
 */
static JSValue eval_module_to_namespace(JSValue func_obj)
{
    JSModuleDef *m = (JSModuleDef *)JS_VALUE_GET_PTR(func_obj);

    /* Resolve module dependencies before evaluation. JS_Eval with
       COMPILE_ONLY already resolves the graph, and quickjs-ng's
       js_resolve_module early-returns for already-resolved modules, so
       this is a no-op for that caller, but it is required for modules
       deserialized from bytecode and keeps this helper self-contained. */
    if (JS_ResolveModule(ctx, func_obj) < 0) {
        JS_FreeValue(ctx, func_obj);
        return JS_EXCEPTION;
    }

    JSValue eval_result = JS_EvalFunction(ctx, func_obj); /* consumes func_obj */
    if (JS_IsException(eval_result) ||
        JS_PromiseState(ctx, eval_result) == JS_PROMISE_REJECTED)
        return eval_result;

    JSValue ns = JS_GetModuleNamespace(ctx, m);
    if (JS_IsException(ns)) {
        JS_FreeValue(ctx, eval_result);
        return ns;
    }

    if (JS_PromiseState(ctx, eval_result) == JS_PROMISE_FULFILLED) {
        JSAtom then_atom = JS_NewAtom(ctx, "then");
        int has_then = JS_HasProperty(ctx, ns, then_atom);
        JS_FreeAtom(ctx, then_atom);
        if (has_then == 0) {
            JSValue result = JS_NewSettledPromise(ctx, false, ns);
            JS_FreeValue(ctx, ns);
            JS_FreeValue(ctx, eval_result);
            return result;
        }
    }

    JSValue then_fn = JS_NewCFunctionData(ctx, resolve_to_func_data, 0, 0, 1, &ns);
    JS_FreeValue(ctx, ns); /* dup'd into func_data */
    if (JS_IsException(then_fn)) {
        JS_FreeValue(ctx, eval_result);
        return then_fn;
    }

    JSValue result = JS_PromiseThen(ctx, eval_result, then_fn, JS_UNDEFINED);
    JS_FreeValue(ctx, then_fn);
    JS_FreeValue(ctx, eval_result);
    return result;
}

__attribute__((export_name("qjs_eval")))
JSValue *qjs_eval(const char *code, size_t len, const char *filename, int eval_flags) {
    if (!(eval_flags & JS_EVAL_FLAG_COMPILE_ONLY))
        guest_started = true;
    /* For module evaluation (without COMPILE_ONLY), compile first so we
       can access the JSModuleDef, then evaluate and return a promise that
       resolves to the module namespace (the module's exports) rather than
       undefined. */
    if ((eval_flags & JS_EVAL_TYPE_MASK) == JS_EVAL_TYPE_MODULE &&
        !(eval_flags & JS_EVAL_FLAG_COMPILE_ONLY)) {
        JSValue func_obj = JS_Eval(ctx, code, len, filename,
                                   eval_flags | JS_EVAL_FLAG_COMPILE_ONLY);
        if (JS_IsException(func_obj))
            return jsvalue_to_heap(func_obj);
        return jsvalue_to_heap(eval_module_to_namespace(func_obj));
    }
    JSValue result = JS_Eval(ctx, code, len, filename, eval_flags);
    return jsvalue_to_heap(result);
}

/* ---- Bytecode compilation ---- */

/*
 * Compile JS source to bytecode without executing it.
 * Returns a pointer to the serialized bytecode buffer, and writes the
 * buffer length to *out_len. The caller must free the returned pointer
 * with wasm_free().
 *
 * Returns NULL on compilation error (exception is set on the context).
 *
 * write_flags controls what is included in the bytecode:
 *   JS_WRITE_OBJ_BYTECODE (1)  - allow function/module (required)
 *   JS_WRITE_OBJ_STRIP_SOURCE (16) - omit source code
 *   JS_WRITE_OBJ_STRIP_DEBUG (32)  - omit debug info
 */
__attribute__((export_name("qjs_compile")))
uint8_t *qjs_compile(const char *code, size_t code_len, const char *filename,
                      int eval_flags, int write_flags, size_t *out_len) {
    JSValue obj = JS_Eval(ctx, code, code_len, filename,
                          eval_flags | JS_EVAL_FLAG_COMPILE_ONLY);
    if (JS_IsException(obj)) {
        *out_len = 0;
        return NULL;
    }
    uint8_t *buf = JS_WriteObject(ctx, out_len, obj, write_flags | JS_WRITE_OBJ_BYTECODE);
    JS_FreeValue(ctx, obj);
    if (!buf) {
        *out_len = 0;
        return NULL;
    }
    /* JS_WriteObject's buffer is js_malloc'd; the host frees the returned
       pointer with wasm_free (plain free). Since quickjs-ng 0.16 the js_*
       allocator is an arena whose pointers are NOT plain-malloc pointers,
       so hand out a plain-malloc copy and js_free the original. */
    uint8_t *copy = malloc(*out_len);
    if (copy) {
        memcpy(copy, buf, *out_len);
    } else {
        /* The host reports a NULL return via the pending QuickJS
           exception, so make sure there is one, or it would surface a
           stale/unset exception as the compile error. */
        JS_ThrowOutOfMemory(ctx);
        *out_len = 0;
    }
    js_free(ctx, buf);
    return copy; /* caller frees with wasm_free() */
}

/*
 * Load and evaluate previously compiled bytecode.
 * buf/buf_len is the serialized bytecode from qjs_compile.
 * Returns a heap-allocated JSValue* with the evaluation result.
 */
__attribute__((export_name("qjs_eval_bytecode")))
JSValue *qjs_eval_bytecode(const uint8_t *buf, size_t buf_len) {
    guest_started = true;
    JSValue obj = JS_ReadObject(ctx, buf, buf_len, JS_READ_OBJ_BYTECODE);
    if (JS_IsException(obj)) {
        return jsvalue_to_heap(obj);
    }
    /* For modules, evaluate (resolving dependencies first) and return a
       promise that resolves to the module namespace (the exports) */
    if (JS_VALUE_GET_TAG(obj) == JS_TAG_MODULE) {
        return jsvalue_to_heap(eval_module_to_namespace(obj));
    }
    JSValue result = JS_EvalFunction(ctx, obj);
    /* JS_EvalFunction consumes obj, no need to free it */
    return jsvalue_to_heap(result);
}

/* ---- Value Creation ---- */

__attribute__((export_name("qjs_new_string")))
JSValue *qjs_new_string(const char *str, size_t len) {
    JSValue val = JS_NewStringLen(ctx, str, len);
    return jsvalue_to_heap(val);
}

__attribute__((export_name("qjs_new_number")))
JSValue *qjs_new_number(double num) {
    JSValue val = JS_NewFloat64(ctx, num);
    return jsvalue_to_heap(val);
}

__attribute__((export_name("qjs_new_object")))
JSValue *qjs_new_object(void) {
    JSValue val = JS_NewObject(ctx);
    return jsvalue_to_heap(val);
}

__attribute__((export_name("qjs_new_array")))
JSValue *qjs_new_array(void) {
    JSValue val = JS_NewArray(ctx);
    return jsvalue_to_heap(val);
}

__attribute__((export_name("qjs_get_undefined")))
JSValue *qjs_get_undefined(void) {
    return jsvalue_to_heap(JS_UNDEFINED);
}

__attribute__((export_name("qjs_get_null")))
JSValue *qjs_get_null(void) {
    return jsvalue_to_heap(JS_NULL);
}

__attribute__((export_name("qjs_get_true")))
JSValue *qjs_get_true(void) {
    return jsvalue_to_heap(JS_TRUE);
}

__attribute__((export_name("qjs_get_false")))
JSValue *qjs_get_false(void) {
    return jsvalue_to_heap(JS_FALSE);
}

__attribute__((export_name("qjs_new_symbol")))
JSValue *qjs_new_symbol(const char *description, size_t len, int is_global) {
    (void)len;
    return jsvalue_to_heap(JS_NewSymbol(ctx, description, is_global != 0));
}

/*
 * Get the description of a symbol. For global symbols (Symbol.for()),
 * returns the key via Symbol.keyFor(). For local symbols, returns
 * the description property.
 *
 * Returns:
 *   0 = not a symbol
 *   1 = global symbol (description written to out)
 *   2 = local symbol (description written to out)
 */
__attribute__((export_name("qjs_get_symbol_description")))
int qjs_get_symbol_description(JSValue *val, JSValue **desc_out) {
    if (!JS_IsSymbol(*val)) return 0;

    /* Try Symbol.keyFor(sym) to detect global symbols */
    JSValue global = JS_GetGlobalObject(ctx);
    JSValue symbol_obj = JS_GetPropertyStr(ctx, global, "Symbol");
    JSValue key_for_fn = JS_GetPropertyStr(ctx, symbol_obj, "keyFor");
    JSValue key_for_result = JS_Call(ctx, key_for_fn, symbol_obj, 1, val);
    JS_FreeValue(ctx, key_for_fn);
    JS_FreeValue(ctx, symbol_obj);
    JS_FreeValue(ctx, global);

    if (!JS_IsUndefined(key_for_result)) {
        /* Global symbol: keyFor returned the description string */
        *desc_out = jsvalue_to_heap(key_for_result);
        return 1;
    }
    JS_FreeValue(ctx, key_for_result);

    /* Local symbol: get the .description property */
    JSValue desc = JS_GetPropertyStr(ctx, *val, "description");
    *desc_out = jsvalue_to_heap(desc);
    return 2;
}

/* ---- Value Extraction ---- */

__attribute__((export_name("qjs_get_float64")))
double qjs_get_float64(JSValue *val) {
    double d;
    JS_ToFloat64(ctx, &d, *val);
    return d;
}

__attribute__((export_name("qjs_get_string")))
const char *qjs_get_string(JSValue *val) {
    /* Returns a pointer into WASM memory. Caller must call qjs_free_cstring. */
    return JS_ToCString(ctx, JS_IsUninitialized(*val) ? JS_UNDEFINED : *val);
}

/*
 * Length-aware string conversion. Unlike qjs_get_string (JS_ToCString),
 * the result is NOT consumed via NUL-terminated reads: the byte length is
 * written to *plen, so embedded U+0000 code units survive. Lone
 * surrogates survive too: JS_ToCStringLen2 keeps unmatched surrogate
 * code points, encoding them as 3-byte sequences (WTF-8). The host
 * decodes WTF-8 (standard UTF-8 plus surrogate-range sequences) to
 * recover the exact JS string. Free with qjs_free_cstring.
 */
__attribute__((export_name("qjs_get_string_len")))
const char *qjs_get_string_len(JSValue *val, size_t *plen) {
    if (!ctx) return NULL;
    return JS_ToCStringLen2(ctx, plen, JS_IsUninitialized(*val) ? JS_UNDEFINED : *val, false);
}

__attribute__((export_name("qjs_free_cstring")))
void qjs_free_cstring(const char *str) {
    JS_FreeCString(ctx, str);
}

__attribute__((export_name("qjs_typeof")))
int qjs_typeof(JSValue *val) {
    /* Returns JS_TAG values: 0=int, 7=float64, -1=object, -7=string, etc. */
    return JS_VALUE_GET_TAG(*val);
}

__attribute__((export_name("qjs_is_exception")))
int qjs_is_exception(JSValue *val) {
    return JS_IsException(*val);
}

/* Only interrupt-handler errors are uncatchable in QuickJS-NG. */
__attribute__((export_name("qjs_is_uncatchable_error")))
int qjs_is_uncatchable_error(JSValue *val) {
    return JS_IsUncatchableError(*val);
}

__attribute__((export_name("qjs_is_undefined")))
int qjs_is_undefined(JSValue *val) {
    /* Expose "no exception" as undefined while preserving the raw tag for
     * callers that distinguish it from an explicit `throw undefined`. */
    return JS_IsUndefined(*val) || JS_IsUninitialized(*val);
}

__attribute__((export_name("qjs_is_null")))
int qjs_is_null(JSValue *val) {
    return JS_IsNull(*val);
}

__attribute__((export_name("qjs_is_bool")))
int qjs_is_bool(JSValue *val) {
    return JS_IsBool(*val);
}

__attribute__((export_name("qjs_is_number")))
int qjs_is_number(JSValue *val) {
    return JS_IsNumber(*val);
}

__attribute__((export_name("qjs_is_string")))
int qjs_is_string(JSValue *val) {
    return JS_IsString(*val);
}

__attribute__((export_name("qjs_is_object")))
int qjs_is_object(JSValue *val) {
    return JS_IsObject(*val);
}

__attribute__((export_name("qjs_is_array")))
int qjs_is_array(JSValue *val) {
    return BRIDGE_IS_ARRAY(*val);
}

__attribute__((export_name("qjs_is_function")))
int qjs_is_function(JSValue *val) {
    return JS_IsFunction(ctx, *val);
}

__attribute__((export_name("qjs_is_error")))
int qjs_is_error(JSValue *val) {
    return BRIDGE_IS_ERROR(*val);
}

__attribute__((export_name("qjs_is_promise")))
int qjs_is_promise(JSValue *val) {
    return JS_IsPromise(*val);
}

__attribute__((export_name("qjs_is_symbol")))
int qjs_is_symbol(JSValue *val) {
    return JS_IsSymbol(*val);
}

__attribute__((export_name("qjs_is_big_int")))
int qjs_is_big_int(JSValue *val) {
    return BRIDGE_IS_BIGINT(*val);
}

/* ---- Brand checks (engine-level, trap-free) ----
 *
 * These inspect the internal class of a value directly, so they:
 *   - never execute guest code (no Symbol.hasInstance, no proxy traps,
 *     no prototype-chain walks), and
 *   - cannot be spoofed by reassigning constructors/prototypes.
 *
 * Note that a Proxy wrapping a Map/Set/Date/etc. is NOT that brand:
 * use qjs_is_proxy + qjs_get_proxy_target to unwrap first.
 */

__attribute__((export_name("qjs_is_proxy")))
int qjs_is_proxy(JSValue *val) {
    return JS_IsProxy(*val);
}

__attribute__((export_name("qjs_is_map")))
int qjs_is_map(JSValue *val) {
    return JS_IsMap(*val);
}

__attribute__((export_name("qjs_is_set")))
int qjs_is_set(JSValue *val) {
    return JS_IsSet(*val);
}

__attribute__((export_name("qjs_is_date")))
int qjs_is_date(JSValue *val) {
    return JS_IsDate(*val);
}

__attribute__((export_name("qjs_is_regexp")))
int qjs_is_regexp(JSValue *val) {
    return JS_IsRegExp(*val);
}

__attribute__((export_name("qjs_is_weak_ref")))
int qjs_is_weak_ref(JSValue *val) {
    return JS_IsWeakRef(*val);
}

__attribute__((export_name("qjs_is_weak_map")))
int qjs_is_weak_map(JSValue *val) {
    return JS_IsWeakMap(*val);
}

__attribute__((export_name("qjs_is_weak_set")))
int qjs_is_weak_set(JSValue *val) {
    return JS_IsWeakSet(*val);
}

__attribute__((export_name("qjs_is_data_view")))
int qjs_is_data_view(JSValue *val) {
    return JS_IsDataView(*val);
}

/*
 * Get the internal JSClassID of a value.
 * Returns 0 (JS_INVALID_CLASS_ID) for non-objects.
 */
__attribute__((export_name("qjs_get_class_id")))
int qjs_get_class_id(JSValue *val) {
    return (int)JS_GetClassID(*val);
}

/*
 * Get the engine-level class name of a value as a JS string, e.g.
 * "Object", "Map", "Date", or the registered name of a class defined by
 * an extension. Like the brand checks above this is trap-free: it reads
 * the class table, so no Symbol.toStringTag lookups, constructor/name
 * property reads, proxy traps, or prototype-chain walks, and it cannot
 * be spoofed by guest code. Note the engine registers the Proxy class
 * under the name "Object" (mirroring Object.prototype.toString); use
 * qjs_is_proxy to detect proxies.
 *
 * Returns a heap-allocated JSValue*: a string, or JS_UNDEFINED for
 * non-objects and for internal classes with no name.
 *
 * Requires quickjs-ng >= 0.16.2: earlier versions' JS_GetClassName
 * returned the class id reinterpreted as an atom (garbage).
 */
__attribute__((export_name("qjs_get_class_name")))
JSValue *qjs_get_class_name(JSValue *val) {
    JSClassID class_id = JS_GetClassID(*val);
    if (class_id == JS_INVALID_CLASS_ID)
        return jsvalue_to_heap(JS_UNDEFINED);
    JSAtom atom = JS_GetClassName(rt, class_id);
    if (atom == JS_ATOM_NULL)
        return jsvalue_to_heap(JS_UNDEFINED);
    JSValue name = JS_AtomToString(ctx, atom);
    JS_FreeAtom(ctx, atom);
    return jsvalue_to_heap(name);
}

/*
 * Get the [[ProxyTarget]] of a Proxy, without firing any traps.
 * Returns a heap-allocated JSValue*, or JS_EXCEPTION if the value
 * is not a Proxy.
 */
__attribute__((export_name("qjs_get_proxy_target")))
JSValue *qjs_get_proxy_target(JSValue *val) {
    return jsvalue_to_heap(JS_GetProxyTarget(ctx, *val));
}

/*
 * Get the [[ProxyHandler]] of a Proxy, without firing any traps.
 * Returns a heap-allocated JSValue*, or JS_EXCEPTION if the value
 * is not a Proxy.
 */
__attribute__((export_name("qjs_get_proxy_handler")))
JSValue *qjs_get_proxy_handler(JSValue *val) {
    return jsvalue_to_heap(JS_GetProxyHandler(ctx, *val));
}

__attribute__((export_name("qjs_get_bool")))
int qjs_get_bool(JSValue *val) {
    return JS_ToBool(ctx, *val);
}

/* ---- Value Management ---- */

__attribute__((export_name("qjs_dup_value")))
JSValue *qjs_dup_value(JSValue *val) {
    return jsvalue_to_heap(JS_DupValue(ctx, *val));
}

__attribute__((export_name("qjs_free_value")))
void qjs_free_value(JSValue *val) {
    JS_FreeValue(ctx, *val);
    free(val);
}

/* ---- Property Operations ---- */

__attribute__((export_name("qjs_get_global")))
JSValue *qjs_get_global(void) {
    return jsvalue_to_heap(JS_GetGlobalObject(ctx));
}

__attribute__((export_name("qjs_get_prop_string")))
JSValue *qjs_get_prop_string(JSValue *obj, const char *name) {
    JSValue val = JS_GetPropertyStr(ctx, *obj, name);
    return jsvalue_to_heap(val);
}

__attribute__((export_name("qjs_set_prop_string")))
int qjs_set_prop_string(JSValue *obj, const char *name, JSValue *val) {
    /* JS_SetPropertyStr takes ownership of val, so we dup it first since
       the caller still owns their handle */
    return JS_SetPropertyStr(ctx, *obj, name, JS_DupValue(ctx, *val));
}

__attribute__((export_name("qjs_define_prop_string")))
int qjs_define_prop_string(JSValue *obj, const char *name, JSValue *val, int flags) {
    /* JS_DefinePropertyValueStr takes ownership of val, so we dup it first
       since the caller still owns their handle */
    return JS_DefinePropertyValueStr(ctx, *obj, name, JS_DupValue(ctx, *val), flags);
}

__attribute__((export_name("qjs_define_prop_value")))
int qjs_define_prop_value(JSValue *obj, JSValue *key, JSValue *val, int flags) {
    JSAtom atom = JS_ValueToAtom(ctx, *key);
    if (atom == JS_ATOM_NULL) return -1;
    /* JS_DefinePropertyValue takes ownership of val, so we dup it first
       since the caller still owns their handle */
    int ret = JS_DefinePropertyValue(ctx, *obj, atom, JS_DupValue(ctx, *val), flags);
    JS_FreeAtom(ctx, atom);
    return ret;
}

/*
 * Get/set a property using a JSValue as the key (works for symbol keys).
 * The key is converted to an atom via JS_ValueToAtom.
 */
__attribute__((export_name("qjs_get_prop_value")))
JSValue *qjs_get_prop_value(JSValue *obj, JSValue *key) {
    JSAtom atom = JS_ValueToAtom(ctx, *key);
    if (atom == JS_ATOM_NULL) return jsvalue_to_heap(JS_EXCEPTION);
    JSValue val = JS_GetProperty(ctx, *obj, atom);
    JS_FreeAtom(ctx, atom);
    return jsvalue_to_heap(val);
}

__attribute__((export_name("qjs_set_prop_value")))
int qjs_set_prop_value(JSValue *obj, JSValue *key, JSValue *val) {
    JSAtom atom = JS_ValueToAtom(ctx, *key);
    if (atom == JS_ATOM_NULL) return -1;
    int ret = JS_SetProperty(ctx, *obj, atom, JS_DupValue(ctx, *val));
    JS_FreeAtom(ctx, atom);
    return ret;
}

__attribute__((export_name("qjs_get_prop_uint32")))
JSValue *qjs_get_prop_uint32(JSValue *obj, unsigned int idx) {
    JSValue val = JS_GetPropertyUint32(ctx, *obj, idx);
    return jsvalue_to_heap(val);
}

__attribute__((export_name("qjs_define_prop_uint32")))
int qjs_define_prop_uint32(JSValue *obj, unsigned int idx, JSValue *val, int flags) {
    return JS_DefinePropertyValueUint32(ctx, *obj, idx, JS_DupValue(ctx, *val), flags);
}

/* ---- Function Calls ---- */

/*
 * Invoke a constructor with `new`, i.e. `new func(...argv)`.
 * Returns a heap-allocated JSValue* holding the constructed object, or
 * JS_EXCEPTION if the call threw (including when `func` is not a
 * constructor).
 */
__attribute__((export_name("qjs_call_constructor")))
JSValue *qjs_call_constructor(JSValue *func, int argc, JSValue **argv) {
    guest_started = true;
    /* Convert pointer-to-pointer argv to array of JSValues */
    JSValue *args = NULL;
    if (argc > 0) {
        args = (JSValue *)malloc(sizeof(JSValue) * argc);
        for (int i = 0; i < argc; i++) {
            args[i] = *argv[i];
        }
    }
    JSValue result = JS_CallConstructor(ctx, *func, argc, args);
    free(args);
    return jsvalue_to_heap(result);
}

__attribute__((export_name("qjs_call")))
JSValue *qjs_call(JSValue *func, JSValue *this_val, int argc, JSValue **argv) {
    guest_started = true;
    /* Convert pointer-to-pointer argv to array of JSValues */
    JSValue *args = NULL;
    if (argc > 0) {
        args = (JSValue *)malloc(sizeof(JSValue) * argc);
        for (int i = 0; i < argc; i++) {
            args[i] = *argv[i];
        }
    }
    JSValue result = JS_Call(ctx, *func, *this_val, argc, args);
    free(args);
    return jsvalue_to_heap(result);
}

/* ---- Host Function Registration ---- */

/*
 * Create a new QuickJS function that dispatches to the host callback
 * identified by name. When called from QuickJS code, this function
 * will invoke the host_call import with the function name string.
 * The name is stored as a JS string in func_data[0] so it survives
 * snapshot/restore.
 */
__attribute__((export_name("qjs_new_host_function")))
JSValue *qjs_new_host_function(const char *name, int name_len, int arg_count) {
    /* Isolate new construction errors from an earlier pending exception.
       Successful construction preserves that earlier state, including throw null. */
    JSValue previous_exception = JS_GetException(ctx);
    JSValue name_val = JS_NewStringLen(ctx, name, name_len);
    if (JS_IsException(name_val)) {
        JS_FreeValue(ctx, previous_exception);
        return jsvalue_to_heap(name_val);
    }
    JSValue func = JS_NewCFunctionData2(ctx, host_callback_trampoline,
                                         name, arg_count, 0, 1, &name_val);
    JS_FreeValue(ctx, name_val);
    /* Function-property initialization can leave an exception while returning
       a function. Do not publish that partially initialized result. */
    if (JS_HasException(ctx)) {
        JS_FreeValue(ctx, func);
        func = JS_EXCEPTION;
    }
    if (JS_IsException(func))
        JS_FreeValue(ctx, previous_exception);
    else
        JS_Throw(ctx, previous_exception); /* Transfers ownership, even if uninitialized. */
    return jsvalue_to_heap(func);
}

/* ---- Promise Operations ---- */

__attribute__((export_name("qjs_new_promise")))
JSValue *qjs_new_promise(JSValue **resolve_out, JSValue **reject_out) {
    /* Early capability failures need not initialize the resolver outputs. */
    JSValue resolving_funcs[2] = { JS_UNDEFINED, JS_UNDEFINED };
    *resolve_out = NULL;
    *reject_out = NULL;
    JSValue previous_exception = JS_GetException(ctx);
    JSValue promise = JS_NewPromiseCapability(ctx, resolving_funcs);
    /* Resolver-property initialization can return a promise with a fresh
       pending exception. Release all partial ownership before publishing. */
    if (JS_IsException(promise) || JS_HasException(ctx)) {
        JS_FreeValue(ctx, promise);
        JS_FreeValue(ctx, resolving_funcs[0]);
        JS_FreeValue(ctx, resolving_funcs[1]);
        JS_FreeValue(ctx, previous_exception);
        return jsvalue_to_heap(JS_EXCEPTION);
    }
    JS_Throw(ctx, previous_exception); /* Successful creation preserves earlier state. */
    *resolve_out = jsvalue_to_heap(resolving_funcs[0]);
    *reject_out  = jsvalue_to_heap(resolving_funcs[1]);

    return jsvalue_to_heap(promise);
}

__attribute__((export_name("qjs_promise_state")))
int qjs_promise_state(JSValue *promise) {
    return (int)JS_PromiseState(ctx, *promise);
}

__attribute__((export_name("qjs_promise_result")))
JSValue *qjs_promise_result(JSValue *promise) {
    return jsvalue_to_heap(JS_PromiseResult(ctx, *promise));
}

/*
 * Subscribe to a promise via the engine-level primitive: JS_PromiseThen
 * does not consult Promise.prototype.then or Symbol.species, so guest
 * code that patches either cannot intercept the subscription or swap in
 * a foreign "promise". Returns a heap-allocated JSValue* holding the
 * chained promise, or JS_EXCEPTION if the value is not a promise.
 *
 * Pass a JS_UNDEFINED handle for an absent on_fulfilled/on_rejected
 * handler (spec pass-through behavior).
 */
__attribute__((export_name("qjs_promise_then")))
JSValue *qjs_promise_then(JSValue *promise, JSValue *on_fulfilled, JSValue *on_rejected) {
    return jsvalue_to_heap(JS_PromiseThen(ctx, *promise, *on_fulfilled, *on_rejected));
}

/*
 * Mark a promise as handled: an eventual (or past) rejection will not be
 * reported to the host promise-rejection tracker. No-op for non-promises.
 */
__attribute__((export_name("qjs_promise_mark_as_handled")))
void qjs_promise_mark_as_handled(JSValue *promise) {
    if (!JS_IsPromise(*promise)) return;
    JS_PromiseMarkAsHandled(ctx, *promise);
}

/* ---- Job Queue ---- */

__attribute__((export_name("qjs_is_job_pending")))
int qjs_is_job_pending(void) {
    return JS_IsJobPending(rt);
}

__attribute__((export_name("qjs_execute_pending_job")))
int qjs_execute_pending_job(void) {
    JSContext *pctx;
    return JS_ExecutePendingJob(rt, &pctx);
}

/* ---- Error Handling ---- */

__attribute__((export_name("qjs_get_exception")))
JSValue *qjs_get_exception(void) {
    return jsvalue_to_heap(JS_GetException(ctx));
}

__attribute__((export_name("qjs_throw")))
JSValue *qjs_throw(JSValue *val) {
    return jsvalue_to_heap(JS_Throw(ctx, JS_DupValue(ctx, *val)));
}

__attribute__((export_name("qjs_new_error")))
JSValue *qjs_new_error(void) {
    return jsvalue_to_heap(JS_NewError(ctx));
}

/* ---- BigInt ---- */

/*
 * Create a BigInt from two 32-bit halves (lo, hi) representing a signed 64-bit integer.
 * This avoids the need to pass 64-bit values across the WASM boundary.
 */
__attribute__((export_name("qjs_new_big_int64")))
JSValue *qjs_new_big_int64(int lo, int hi) {
    int64_t val = ((int64_t)(unsigned int)hi << 32) | (int64_t)(unsigned int)lo;
    return jsvalue_to_heap(JS_NewBigInt64(ctx, val));
}

/*
 * Extract a BigInt as two 32-bit halves written to output pointers.
 * Returns 0 on success, -1 on failure.
 */
__attribute__((export_name("qjs_get_big_int64")))
int qjs_get_big_int64(JSValue *val, int *lo_out, int *hi_out) {
    int64_t result;
    int ret = JS_ToBigInt64(ctx, &result, *val);
    if (ret == 0) {
        *lo_out = (int)(unsigned int)(result & 0xFFFFFFFF);
        *hi_out = (int)(unsigned int)((result >> 32) & 0xFFFFFFFF);
    }
    return ret;
}

/*
 * Arbitrary-precision BigInt transfer.
 *
 * quickjs-ng has no public API to build a BigInt wider than 64 bits (or to
 * read one back), so we go through its binary object format, which encodes
 * a BigInt exactly:
 *
 *   u8      BC_VERSION
 *   u32     checksum (UINT32_MAX = skip verification)
 *   leb128  atom count (0)
 *   u8      BC_TAG_BIG_INT
 *   leb128  byte length (0 for 0n)
 *   bytes   little-endian two's complement value
 *
 * This avoids JS_Eval (which fails when the EVAL intrinsic is omitted) and
 * the BigInt constructor (which guest code can replace). BC_VERSION and
 * BC_TAG_BIG_INT are internal to quickjs.c, so they are read at runtime
 * from the serialization of 0n rather than hard-coded.
 */

static size_t read_leb128(const uint8_t *p, const uint8_t *end, uint32_t *out) {
    uint32_t v = 0;
    size_t i;
    for (i = 0; i < 5 && p + i < end; i++) {
        v |= (uint32_t)(p[i] & 0x7f) << (i * 7);
        if (!(p[i] & 0x80)) {
            *out = v;
            return i + 1;
        }
    }
    return 0;
}

#define BIGINT_BYTECODE_HEADER_SIZE 5

/* Parse a JS_WriteObject() serialization of a single BigInt, returning a
   pointer to its two's complement payload and writing its length. */
static const uint8_t *bigint_payload(const uint8_t *buf, size_t size,
                                     uint8_t *version_out, uint8_t *tag_out,
                                     uint32_t *len_out) {
    const uint8_t *p = buf, *end = buf + size;
    uint32_t atom_count;
    size_t n;
    if (size < BIGINT_BYTECODE_HEADER_SIZE) return NULL;
    if (version_out) *version_out = p[0];
    p += BIGINT_BYTECODE_HEADER_SIZE;
    n = read_leb128(p, end, &atom_count);
    if (!n || atom_count != 0) return NULL;
    p += n;
    if (p >= end) return NULL;
    if (tag_out) *tag_out = *p;
    p++;
    n = read_leb128(p, end, len_out);
    if (!n) return NULL;
    p += n;
    if ((size_t)(end - p) < *len_out) return NULL;
    return p;
}

/*
 * Create a BigInt of any size from its little-endian two's complement
 * bytes. Returns an exception value (e.g. RangeError for a BigInt that is
 * too large) on failure.
 */
__attribute__((export_name("qjs_new_big_int_bytes")))
JSValue *qjs_new_big_int_bytes(const uint8_t *bytes, size_t len) {
    uint8_t version, tag;
    uint32_t zero_len;
    size_t size;
    JSValue zero = JS_NewBigInt64(ctx, 0);
    uint8_t *tmpl = JS_WriteObject(ctx, &size, zero, 0);
    JS_FreeValue(ctx, zero);
    if (!tmpl) return jsvalue_to_heap(JS_EXCEPTION);
    const uint8_t *ok = bigint_payload(tmpl, size, &version, &tag, &zero_len);
    js_free(ctx, tmpl);
    if (!ok || len > UINT32_MAX || len > SIZE_MAX - (BIGINT_BYTECODE_HEADER_SIZE + 7)) {
        return jsvalue_to_heap(JS_ThrowInternalError(ctx, "unsupported BigInt serialization"));
    }

    /* Version header, atom count, tag, leb128 length, payload. */
    uint8_t *buf = malloc(BIGINT_BYTECODE_HEADER_SIZE + 7 + len);
    if (!buf) return jsvalue_to_heap(JS_ThrowOutOfMemory(ctx));
    size_t pos = 0;
    buf[pos++] = version;
    memset(buf + pos, 0xff, 4); /* checksum: UINT32_MAX skips verification */
    pos += 4;
    buf[pos++] = 0; /* no atoms */
    buf[pos++] = tag;
    uint32_t v = (uint32_t)len;
    do {
        uint8_t b = v & 0x7f;
        v >>= 7;
        buf[pos++] = v ? (b | 0x80) : b;
    } while (v);
    if (len) memcpy(buf + pos, bytes, len);
    pos += len;

    JSValue result = JS_ReadObject(ctx, buf, pos, 0);
    free(buf);
    if (!JS_IsException(result) && !BRIDGE_IS_BIGINT(result)) {
        JS_FreeValue(ctx, result);
        result = JS_ThrowInternalError(ctx, "unsupported BigInt serialization");
    }
    return jsvalue_to_heap(result);
}

/*
 * Read a BigInt of any size as little-endian two's complement bytes.
 * Returns a malloc'd buffer (free with wasm_free) and writes its length to
 * *len_out (0 for 0n). Returns NULL if the value is not a BigInt or on
 * failure (with an exception pending on failure).
 */
__attribute__((export_name("qjs_get_big_int_bytes")))
uint8_t *qjs_get_big_int_bytes(JSValue *val, size_t *len_out) {
    size_t size;
    uint32_t len;
    *len_out = 0;
    if (!BRIDGE_IS_BIGINT(*val)) return NULL;
    uint8_t *buf = JS_WriteObject(ctx, &size, *val, 0);
    if (!buf) return NULL;
    const uint8_t *payload = bigint_payload(buf, size, NULL, NULL, &len);
    if (!payload) {
        js_free(ctx, buf);
        JS_ThrowInternalError(ctx, "unsupported BigInt serialization");
        return NULL;
    }
    /* js_malloc'd memory is arena-backed; hand the host a plain-malloc copy */
    uint8_t *copy = malloc(len ? len : 1);
    if (copy) {
        if (len) memcpy(copy, payload, len);
        *len_out = len;
    } else {
        JS_ThrowOutOfMemory(ctx);
    }
    js_free(ctx, buf);
    return copy;
}

/*
 * Get the underlying object pointer from a JSValue.
 * Returns 0 for non-object/non-string values.
 * This is used for identity comparison (cycle detection in dump()).
 */
__attribute__((export_name("qjs_get_value_ptr")))
void *qjs_get_value_ptr(JSValue *val) {
    /* Use the normalized tag: with NaN boxing (wasm32) a float64's raw tag
       is derived from its high word and can be negative, which would make
       a double look like a pointer. JS_TAG_FLOAT64 is non-negative. */
    if (JS_VALUE_GET_NORM_TAG(*val) >= 0) return NULL; /* not a pointer type */
    return JS_VALUE_GET_PTR(*val);
}

/* ---- Property Enumeration ---- */

/*
 * Collect the own property keys selected by the JS_GPN_* flags into a
 * QuickJS Array. Elements are defined rather than set, so accessors on
 * Array.prototype cannot run guest code or drop keys.
 */
static JSValue *own_property_keys_to_array(JSValue *obj, int flags) {
    JSPropertyEnum *tab;
    uint32_t len;

    if (JS_GetOwnPropertyNames(ctx, &tab, &len, *obj, flags) < 0) {
        return jsvalue_to_heap(JS_EXCEPTION);
    }

    JSValue arr = JS_NewArray(ctx);
    for (uint32_t i = 0; i < len && !JS_IsException(arr); i++) {
        JSValue key = JS_AtomToValue(ctx, tab[i].atom);
        if (JS_IsException(key) ||
            JS_DefinePropertyValueUint32(ctx, arr, i, key, JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, arr);
            arr = JS_EXCEPTION;
        }
    }

    JS_FreePropertyEnum(ctx, tab, len);
    return jsvalue_to_heap(arr);
}

/*
 * Get the own enumerable string property names of an object as a QuickJS Array.
 * Returns a heap-allocated JSValue* pointing to the array, or JS_EXCEPTION on failure.
 */
__attribute__((export_name("qjs_get_own_property_names")))
JSValue *qjs_get_own_property_names(JSValue *obj) {
    return own_property_keys_to_array(obj, JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY);
}

/*
 * Get ALL own property names (including non-enumerable) as a QuickJS Array.
 * Returns a heap-allocated JSValue* pointing to the array, or JS_EXCEPTION on failure.
 */
__attribute__((export_name("qjs_get_own_property_names_all")))
JSValue *qjs_get_own_property_names_all(JSValue *obj) {
    return own_property_keys_to_array(obj, JS_GPN_STRING_MASK);
}

/*
 * Get ALL own property keys (strings AND symbols, including
 * non-enumerable) as a QuickJS Array (Reflect.ownKeys semantics).
 * String keys are returned as strings, symbol keys as symbols.
 * Returns a heap-allocated JSValue* pointing to the array, or
 * JS_EXCEPTION on failure.
 *
 * For ordinary objects this is trap-free; for a Proxy it fires the
 * ownKeys trap (check qjs_is_proxy first if that matters).
 */
__attribute__((export_name("qjs_get_own_property_keys")))
JSValue *qjs_get_own_property_keys(JSValue *obj) {
    return own_property_keys_to_array(obj, JS_GPN_STRING_MASK | JS_GPN_SYMBOL_MASK);
}

/*
 * Get the own property descriptor for a key (string or symbol JSValue)
 * WITHOUT invoking getters (Object.getOwnPropertyDescriptor semantics,
 * but performed engine-side so no guest code can intercept it on
 * ordinary objects).
 *
 * Returns a heap-allocated JSValue* pointing to a fresh plain object:
 *   data property:     { value, writable, enumerable, configurable }
 *   accessor property: { get, set, enumerable, configurable }
 * Returns NULL if the object has no such own property, or JS_EXCEPTION
 * on error.
 *
 * For a Proxy this fires the getOwnPropertyDescriptor trap (check
 * qjs_is_proxy first if that matters).
 */
__attribute__((export_name("qjs_get_own_property_descriptor")))
JSValue *qjs_get_own_property_descriptor(JSValue *obj, JSValue *key) {
    JSAtom atom = JS_ValueToAtom(ctx, *key);
    if (atom == JS_ATOM_NULL) return jsvalue_to_heap(JS_EXCEPTION);

    JSPropertyDescriptor desc;
    int ret = JS_GetOwnProperty(ctx, &desc, *obj, atom);
    JS_FreeAtom(ctx, atom);
    if (ret < 0) return jsvalue_to_heap(JS_EXCEPTION);
    if (ret == 0) return NULL; /* no such own property */

    JSValue result = JS_NewObject(ctx);
    if (desc.flags & JS_PROP_GETSET) {
        /* Accessor property: transfer getter/setter ownership to result */
        JS_DefinePropertyValueStr(ctx, result, "get", desc.getter, JS_PROP_C_W_E);
        JS_DefinePropertyValueStr(ctx, result, "set", desc.setter, JS_PROP_C_W_E);
        JS_FreeValue(ctx, desc.value);
    } else {
        /* Data property: transfer value ownership to result */
        JS_DefinePropertyValueStr(ctx, result, "value", desc.value, JS_PROP_C_W_E);
        JS_DefinePropertyValueStr(ctx, result, "writable",
                                  JS_NewBool(ctx, (desc.flags & JS_PROP_WRITABLE) != 0),
                                  JS_PROP_C_W_E);
    }
    JS_DefinePropertyValueStr(ctx, result, "enumerable",
                              JS_NewBool(ctx, (desc.flags & JS_PROP_ENUMERABLE) != 0),
                              JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, result, "configurable",
                              JS_NewBool(ctx, (desc.flags & JS_PROP_CONFIGURABLE) != 0),
                              JS_PROP_C_W_E);
    return jsvalue_to_heap(result);
}

/*
 * Check if a property name is an own property of an object.
 * Returns 1 if the property exists, 0 if not, -1 on error.
 */
__attribute__((export_name("qjs_has_own_property")))
int qjs_has_own_property(JSValue *obj, const char *name) {
    JSAtom atom = JS_NewAtom(ctx, name);
    if (atom == JS_ATOM_NULL) return -1;
    JSPropertyDescriptor desc;
    int ret = JS_GetOwnProperty(ctx, &desc, *obj, atom);
    JS_FreeAtom(ctx, atom);
    if (ret > 0) {
        /* Free the descriptor fields to avoid leaks */
        JS_FreeValue(ctx, desc.value);
        if (desc.flags & JS_PROP_GETSET) {
            JS_FreeValue(ctx, desc.getter);
            JS_FreeValue(ctx, desc.setter);
        }
        return 1;
    }
    return ret; /* 0 = not found, -1 = error */
}

/*
 * qjs_has_own_property with a JSValue key instead of a C string. C-string
 * keys cannot express embedded NULs or lone surrogates; a JSValue key
 * (from qjs_new_string, which is length-aware) can, and it also supports
 * symbols.
 */
__attribute__((export_name("qjs_has_own_property_value")))
int qjs_has_own_property_value(JSValue *obj, JSValue *key) {
    JSAtom atom = JS_ValueToAtom(ctx, *key);
    if (atom == JS_ATOM_NULL) return -1;
    JSPropertyDescriptor desc;
    int ret = JS_GetOwnProperty(ctx, &desc, *obj, atom);
    JS_FreeAtom(ctx, atom);
    if (ret > 0) {
        JS_FreeValue(ctx, desc.value);
        if (desc.flags & JS_PROP_GETSET) {
            JS_FreeValue(ctx, desc.getter);
            JS_FreeValue(ctx, desc.setter);
        }
        return 1;
    }
    return ret;
}

/*
 * Check if a property is enumerable.
 * Returns 1 if the property is own and enumerable, 0 otherwise, -1 on error.
 */
__attribute__((export_name("qjs_property_is_enumerable")))
int qjs_property_is_enumerable(JSValue *obj, const char *name) {
    JSAtom atom = JS_NewAtom(ctx, name);
    if (atom == JS_ATOM_NULL) return -1;
    JSPropertyDescriptor desc;
    int ret = JS_GetOwnProperty(ctx, &desc, *obj, atom);
    JS_FreeAtom(ctx, atom);
    if (ret > 0) {
        int enumerable = (desc.flags & JS_PROP_ENUMERABLE) ? 1 : 0;
        JS_FreeValue(ctx, desc.value);
        if (desc.flags & JS_PROP_GETSET) {
            JS_FreeValue(ctx, desc.getter);
            JS_FreeValue(ctx, desc.setter);
        }
        return enumerable;
    }
    return ret; /* 0 = not found, -1 = error */
}

/* qjs_property_is_enumerable with a JSValue key; see
 * qjs_has_own_property_value for why. */
__attribute__((export_name("qjs_property_is_enumerable_value")))
int qjs_property_is_enumerable_value(JSValue *obj, JSValue *key) {
    JSAtom atom = JS_ValueToAtom(ctx, *key);
    if (atom == JS_ATOM_NULL) return -1;
    JSPropertyDescriptor desc;
    int ret = JS_GetOwnProperty(ctx, &desc, *obj, atom);
    JS_FreeAtom(ctx, atom);
    if (ret > 0) {
        int enumerable = (desc.flags & JS_PROP_ENUMERABLE) ? 1 : 0;
        JS_FreeValue(ctx, desc.value);
        if (desc.flags & JS_PROP_GETSET) {
            JS_FreeValue(ctx, desc.getter);
            JS_FreeValue(ctx, desc.setter);
        }
        return enumerable;
    }
    return ret;
}

/*
 * Get the prototype of an object. Returns a heap-allocated JSValue*.
 */
__attribute__((export_name("qjs_get_prototype_of")))
JSValue *qjs_get_prototype_of(JSValue *obj) {
    return jsvalue_to_heap(JS_GetPrototype(ctx, *obj));
}

/* ---- ArrayBuffer / TypedArray ---- */

/*
 * Create a new ArrayBuffer by copying data from the given pointer.
 */
__attribute__((export_name("qjs_new_array_buffer")))
JSValue *qjs_new_array_buffer(const uint8_t *data, size_t len) {
    return jsvalue_to_heap(JS_NewArrayBufferCopy(ctx, data, len));
}

/*
 * Get a pointer to the ArrayBuffer's data and its length.
 * Returns the data pointer (into WASM memory), writes length to *len_out.
 * Returns NULL if the value is not an ArrayBuffer.
 */
__attribute__((export_name("qjs_get_array_buffer")))
uint8_t *qjs_get_array_buffer(JSValue *val, size_t *len_out) {
    return JS_GetArrayBuffer(ctx, len_out, *val);
}

/*
 * Check if a value is an ArrayBuffer.
 */
__attribute__((export_name("qjs_is_array_buffer")))
int qjs_is_array_buffer(JSValue *val) {
    return JS_IsArrayBuffer(*val);
}

__attribute__((export_name("qjs_get_typed_array_type")))
int qjs_get_typed_array_type(JSValue *val) {
    return JS_GetTypedArrayType(*val);
}

static bool read_view_size(JSValue getter, JSValue view, size_t *out) {
    JSValue result = JS_Call(ctx, getter, view, 0, NULL);
    if (JS_IsException(result)) return false;
    uint32_t size;
    int status = JS_ToUint32(ctx, &size, result);
    JS_FreeValue(ctx, result);
    if (status < 0) return false;
    *out = size;
    return true;
}

enum { NOT_BINARY = 1, DETACHED, OUT_OF_BOUNDS };

/* Both view checks throw the same TypeError for detached and out-of-bounds
 * views. The native buffer getters still work in either case. */
static int view_error(JSValue getter, JSValue view) {
    JS_FreeValue(ctx, JS_GetException(ctx));
    JSValue buffer = JS_Call(ctx, getter, view, 0, NULL);
    size_t len;
    if (!JS_IsException(buffer)) {
        JS_GetArrayBuffer(ctx, &len, buffer);
        JS_FreeValue(ctx, buffer);
        if (!JS_HasException(ctx)) return OUT_OF_BOUNDS;
    }
    JS_FreeValue(ctx, JS_GetException(ctx));
    return DETACHED;
}

/* Borrow the bytes of a buffer or view until the next VM call. Copy immediately.
 * On failure return NULL and set err_out, consuming any exception we raised. */
__attribute__((export_name("qjs_get_bytes")))
uint8_t *qjs_get_bytes(JSValue *val, size_t *len_out, int *err_out) {
    JSValue buffer;
    size_t offset = 0, size;
    *err_out = 0;
    *len_out = 0;
    if (JS_IsArrayBuffer(*val) ||
        (shared_buffer_class && JS_GetClassID(*val) == shared_buffer_class)) {
        uint8_t *data = JS_GetArrayBuffer(ctx, len_out, *val);
        if (!data && JS_HasException(ctx)) goto failed;
        return data;
    } else if (JS_GetTypedArrayType(*val) >= 0) {
        buffer = JS_GetTypedArrayBuffer(ctx, *val, &offset, len_out, NULL);
        if (JS_IsException(buffer)) {
            *err_out = view_error(ta_buffer, *val);
            return NULL;
        }
        /* QuickJS returns the initial length for length-tracking typed arrays. */
        if (!JS_IsUndefined(ta_length) && !read_view_size(ta_length, *val, len_out)) {
            JS_FreeValue(ctx, buffer);
            goto failed;
        }
    } else if (JS_IsDataView(*val)) {
        if (!read_view_size(dv_length, *val, len_out) ||
            !read_view_size(dv_offset, *val, &offset)) {
            *err_out = view_error(dv_buffer, *val);
            return NULL;
        }
        buffer = JS_Call(ctx, dv_buffer, *val, 0, NULL);
        if (JS_IsException(buffer)) goto failed;
    } else {
        *err_out = NOT_BINARY;
        return NULL;
    }

    uint8_t *data = JS_GetArrayBuffer(ctx, &size, buffer);
    JS_FreeValue(ctx, buffer);
    if (!data && JS_HasException(ctx)) goto failed;
    if (offset > size || *len_out > size - offset) {
        *err_out = OUT_OF_BOUNDS;
        return NULL;
    }
    return data ? data + offset : NULL;

failed:
    JS_FreeValue(ctx, JS_GetException(ctx));
    *err_out = DETACHED;
    return NULL;
}

/* Clone functions for extension classes, declared in extensions/intrinsics.h */
typedef JSValue QJSCloneFunc(JSContext *ctx, JSValueConst value);
static struct { JSClassID class_id; QJSCloneFunc *clone; } clone_functions[16];
static int clone_function_count;

__attribute__((export_name("qjs_register_clone")))
int qjs_register_clone(JSClassID class_id, QJSCloneFunc *clone) {
    if (clone_function_count == sizeof(clone_functions) / sizeof(clone_functions[0])) return -1;
    clone_functions[clone_function_count].class_id = class_id;
    clone_functions[clone_function_count++].clone = clone;
    return 0;
}

__attribute__((export_name("qjs_clone_object")))
void qjs_clone_object(JSValue *result, JSValue *value) {
    JSClassID class_id = JS_GetClassID(*value);
    *result = JS_UNDEFINED;
    for (int i = 0; i < clone_function_count; i++) {
        if (clone_functions[i].class_id == class_id) *result = clone_functions[i].clone(ctx, *value);
    }
}

/*
 * Create a new Uint8Array by copying data from the given pointer.
 */
__attribute__((export_name("qjs_new_uint8_array")))
JSValue *qjs_new_uint8_array(const uint8_t *data, size_t len) {
    return jsvalue_to_heap(JS_NewUint8ArrayCopy(ctx, data, len));
}

/*
 * Get the underlying ArrayBuffer from a typed array, along with byte offset,
 * byte length, and bytes per element.
 * Returns a heap-allocated JSValue* for the ArrayBuffer.
 */
__attribute__((export_name("qjs_get_typed_array_buffer")))
JSValue *qjs_get_typed_array_buffer(JSValue *val, size_t *byte_offset_out,
                                     size_t *byte_length_out,
                                     size_t *bytes_per_element_out) {
    return jsvalue_to_heap(JS_GetTypedArrayBuffer(ctx, *val,
                                                   byte_offset_out,
                                                   byte_length_out,
                                                   bytes_per_element_out));
}

/* ---- Snapshot support helpers ---- */

/* Returns the pointer to the JSRuntime (for introspection only) */
__attribute__((export_name("qjs_get_runtime_ptr")))
void *qjs_get_runtime_ptr(void) {
    return (void *)rt;
}

/* Returns the pointer to the JSContext (for introspection only) */
__attribute__((export_name("qjs_get_context_ptr")))
void *qjs_get_context_ptr(void) {
    return (void *)ctx;
}

/* Sets the runtime and context pointers after a memory restore.
   This allows the host to bypass qjs_init() and directly set the
   pointers that were recovered from the snapshotted memory. */
__attribute__((export_name("qjs_set_runtime_and_context")))
void qjs_set_runtime_and_context(void *runtime_ptr, void *context_ptr) {
    rt = (JSRuntime *)runtime_ptr;
    ctx = (JSContext *)context_ptr;
}

/* ---- Memory management exports (for host to allocate in WASM memory) ---- */

__attribute__((export_name("wasm_malloc")))
void *wasm_malloc(size_t size) {
    return malloc(size);
}

__attribute__((export_name("wasm_free")))
void wasm_free(void *ptr) {
    free(ptr);
}

/* Checkpoints contain trusted executable bytecode. The caller is responsible
 * for authenticating persisted bytes and selecting the matching engine build. */
__attribute__((export_name("qjs_get_checkpoint_helper")))
JSValue *qjs_get_checkpoint_helper(void)
{
    if (guest_started && JS_IsUndefined(checkpoint_helper))
        return jsvalue_to_heap(JS_ThrowTypeError(ctx, "prepare checkpoints before running guest code"));
    return jsvalue_to_heap(JS_DupValue(ctx, checkpoint_helper));
}

__attribute__((export_name("qjs_set_checkpoint_helper")))
void qjs_set_checkpoint_helper(JSValue *helper)
{
    JS_FreeValue(ctx, checkpoint_helper);
    checkpoint_helper = JS_DupValue(ctx, *helper);
}

__attribute__((export_name("qjs_set_continuation_realm_references")))
JSValue *qjs_set_continuation_realm_references(JSValue *values)
{
    if (!JS_IsUndefined(checkpoint_helper))
        return jsvalue_to_heap(JS_ThrowTypeError(ctx, "checkpoint already prepared"));
    if (JS_SetContinuationRealmReferences(ctx, *values) < 0)
        return jsvalue_to_heap(JS_EXCEPTION);
    return jsvalue_to_heap(JS_UNDEFINED);
}

__attribute__((export_name("qjs_get_changed_continuation_realm_references")))
JSValue *qjs_get_changed_continuation_realm_references(void)
{
    return jsvalue_to_heap(JS_GetChangedContinuationRealmReferences(ctx));
}

__attribute__((export_name("qjs_load_continuation_code")))
JSValue *qjs_load_continuation_code(const char *code, size_t len, const char *filename)
{
    if (!JS_IsUndefined(checkpoint_helper))
        return jsvalue_to_heap(JS_ThrowTypeError(ctx, "checkpoint already prepared"));
    if (JS_LoadContinuationCode(ctx, code, len, filename) < 0)
        return jsvalue_to_heap(JS_EXCEPTION);
    return jsvalue_to_heap(JS_UNDEFINED);
}

__attribute__((export_name("qjs_run_continuation_code")))
JSValue *qjs_run_continuation_code(void)
{
    guest_started = true;
    return jsvalue_to_heap(JS_RunContinuationCode(ctx));
}

__attribute__((export_name("qjs_get_global_lexical_object")))
JSValue *qjs_get_global_lexical_object(void)
{
    return jsvalue_to_heap(JS_GetGlobalLexicalObject(ctx));
}

__attribute__((export_name("qjs_restore_global_lexical_object")))
JSValue *qjs_restore_global_lexical_object(JSValue *value)
{
    if (JS_RestoreGlobalLexicalObject(ctx, *value) < 0)
        return jsvalue_to_heap(JS_EXCEPTION);
    return jsvalue_to_heap(JS_UNDEFINED);
}

__attribute__((export_name("qjs_write_continuation")))
JSValue *qjs_write_continuation(JSValue *root)
{
    size_t size;
    uint8_t *bytes = JS_WriteContinuation(ctx, &size, *root);
    if (!bytes)
        return jsvalue_to_heap(JS_EXCEPTION);
    JSValue result = JS_NewArrayBufferCopy(ctx, bytes, size);
    js_free(ctx, bytes);
    return jsvalue_to_heap(result);
}

__attribute__((export_name("qjs_read_continuation")))
JSValue *qjs_read_continuation(JSValue *buffer)
{
    guest_started = true;
    size_t size;
    uint8_t *bytes = JS_GetArrayBuffer(ctx, &size, *buffer);
    if (!bytes)
        return jsvalue_to_heap(JS_EXCEPTION);
    return jsvalue_to_heap(JS_ReadContinuation(ctx, bytes, size));
}
