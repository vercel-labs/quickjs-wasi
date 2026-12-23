/*
 * Tamper-proof access to built-ins for native extensions.
 *
 * Guest code can replace any global or prototype method, so extensions must
 * not look built-ins up while guest code may already have run. Prefer the
 * QuickJS C API. For built-ins it does not cover, capture a reference from
 * the extension's init function, which runs before any guest code. Static
 * references live in linear memory, so snapshots preserve them.
 */
#ifndef QUICKJS_WASI_EXTENSION_INTRINSICS_H
#define QUICKJS_WASI_EXTENSION_INTRINSICS_H

#include "engine-compat.h"

/*
 * Exported by the main module. Borrows the bytes of an ArrayBuffer, typed
 * array or DataView, checking bounds with the engine's own accessors. The
 * pointer is valid until the next VM call. Sets *err to nonzero on failure;
 * an empty buffer may return NULL with *err == 0.
 */
extern uint8_t *qjs_get_bytes(JSValue *val, size_t *len, int *err);

/*
 * Exported by the main module. Extensions whose objects are serializable
 * register a function that copies one, and structuredClone() calls it.
 * qjs_clone_object returns undefined if the object's class has none.
 */
typedef JSValue QJSCloneFunc(JSContext *ctx, JSValueConst value);
extern int qjs_register_clone(JSClassID class_id, QJSCloneFunc *clone);
extern void qjs_clone_object(JSValue *result, JSValue *value);

/* Exported by the main module. Recursive functions must check this and throw. */
extern int qjs_is_stack_overflow(void);

/* Exported by the main module. Whether a typed array or DataView has no fixed
 * length and follows its resizable buffer instead. */
extern int qjs_is_length_tracking(JSValue *view);

/* Init only: the global `name`, or undefined if that intrinsic is disabled. */
static inline JSValue ext_capture_global(JSContext *ctx, const char *name) {
    JSValue global = JS_GetGlobalObject(ctx);
    JSValue value = JS_GetPropertyStr(ctx, global, name);
    JS_FreeValue(ctx, global);
    return value;
}

/* Init only: the own method or getter `key` of `Ctor.prototype`, or undefined. */
static inline JSValue ext_capture_method(JSContext *ctx, const char *ctor_name,
                                         const char *key) {
    JSValue result = JS_UNDEFINED;
    JSValue ctor = ext_capture_global(ctx, ctor_name);
    if (JS_IsFunction(ctx, ctor)) {
        JSValue proto = JS_GetPropertyStr(ctx, ctor, "prototype");
        JSAtom atom = JS_NewAtom(ctx, key);
        JSPropertyDescriptor desc;
        if (JS_GetOwnProperty(ctx, &desc, proto, atom) > 0) {
            if (desc.flags & JS_PROP_GETSET) {
                result = desc.getter;
                JS_FreeValue(ctx, desc.setter);
                JS_FreeValue(ctx, desc.value);
            } else {
                result = desc.value;
            }
        }
        JS_FreeAtom(ctx, atom);
        JS_FreeValue(ctx, proto);
    }
    JS_FreeValue(ctx, ctor);
    return result;
}

#endif
