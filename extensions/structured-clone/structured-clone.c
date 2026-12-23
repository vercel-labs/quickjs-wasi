/*
 * QuickJS Extension: structuredClone
 *
 * WHATWG HTML Standard compliant implementation of structuredClone().
 * Performs a deep clone following the Structured Clone algorithm with
 * circular reference detection.
 *
 * Supported types:
 *   - Primitives: undefined, null, boolean, number, bigint, string
 *   - Date, RegExp
 *   - ArrayBuffer, SharedArrayBuffer
 *   - TypedArrays (Uint8Array, Int32Array, Float64Array, etc.)
 *   - DataView
 *   - Map, Set
 *   - Array
 *   - Error (Error, TypeError, RangeError, etc.)
 *   - Plain objects
 *
 * NOT supported (throw DataCloneError):
 *   - Functions, Symbols, Proxies, Promises, WeakMap, WeakSet, generators
 *   - DOM objects (not applicable in QuickJS)
 *
 * Transfer semantics are NOT supported (QuickJS has no Transferable concept).
 *
 * References:
 *   - https://html.spec.whatwg.org/multipage/structured-data.html#structured-cloning
 */

#include "../intrinsics.h"
#include <string.h>
#include <stdlib.h>

/* ---- Circular reference tracking ---- */

/* Dynamic array mapping original values to their clones.
   We store pairs of (original JSValue tag+ptr, clone JSValue).
   For cycle detection, we only care about object-type values. */

typedef struct {
    JSValue *originals;
    JSValue *clones;
    int count;
    int capacity;
} CloneMemory;

static void memory_init(CloneMemory *m) {
    m->originals = NULL;
    m->clones = NULL;
    m->count = 0;
    m->capacity = 0;
}

static void memory_free(JSContext *ctx, CloneMemory *m) {
    /* Free all cloned values that are still in memory
       (they should have been returned to the caller) */
    js_free(ctx, m->originals);
    js_free(ctx, m->clones);
    m->count = 0;
    m->capacity = 0;
}

/* Check if we've already cloned this exact object.
   Returns the clone if found (caller must DupValue), or JS_UNDEFINED. */
static JSValue memory_find(CloneMemory *m, JSValue original) {
    void *ptr = JS_VALUE_GET_PTR(original);
    int tag = JS_VALUE_GET_TAG(original);
    for (int i = 0; i < m->count; i++) {
        /* Compare by pointer and tag: same object identity */
        if (JS_VALUE_GET_PTR(m->originals[i]) == ptr &&
            JS_VALUE_GET_TAG(m->originals[i]) == tag) {
            return m->clones[i];
        }
    }
    return JS_UNDEFINED;
}

static int memory_add(JSContext *ctx, CloneMemory *m, JSValue original, JSValue clone) {
    if (m->count >= m->capacity) {
        int new_cap = m->capacity ? m->capacity * 2 : 16;
        JSValue *new_orig = js_realloc(ctx, m->originals, new_cap * sizeof(JSValue));
        JSValue *new_clon = js_realloc(ctx, m->clones, new_cap * sizeof(JSValue));
        if (!new_orig || !new_clon) return -1;
        m->originals = new_orig;
        m->clones = new_clon;
        m->capacity = new_cap;
    }
    m->originals[m->count] = original;
    m->clones[m->count] = clone;
    m->count++;
    return 0;
}

/* ---- Built-ins captured at init, before guest code can replace them ---- */

enum { ERROR_CTOR_COUNT = 7, REGEXP_FLAG_COUNT = 8 };

static const char *const error_names[ERROR_CTOR_COUNT] = {
    "Error", "EvalError", "RangeError", "ReferenceError",
    "SyntaxError", "TypeError", "URIError",
};

static const struct { const char *name; char flag; } regexp_flags[REGEXP_FLAG_COUNT] = {
    { "hasIndices", 'd' }, { "global", 'g' }, { "ignoreCase", 'i' },
    { "multiline", 'm' }, { "dotAll", 's' }, { "unicode", 'u' },
    { "unicodeSets", 'v' }, { "sticky", 'y' },
};

static struct {
    JSValue map, map_set, map_entries, map_next;
    JSValue set, set_add, set_values, set_next;
    JSValue regexp, regexp_source, regexp_flags[REGEXP_FLAG_COUNT];
    JSValue data_view, dv_buffer, dv_offset, dv_length;
    JSValue date_get_time;
    JSValue errors[ERROR_CTOR_COUNT];
    int has_dom_exception;
} intrinsics;

/* The `next` method shared by every iterator that `method` returns. */
static JSValue capture_next(JSContext *ctx, JSValue ctor, JSValue method) {
    if (!JS_IsFunction(ctx, ctor)) return JS_UNDEFINED;
    JSValue collection = JS_CallConstructor(ctx, ctor, 0, NULL);
    JSValue iter = JS_Call(ctx, method, collection, 0, NULL);
    JSValue next = JS_GetPropertyStr(ctx, iter, "next");
    JS_FreeValue(ctx, iter);
    JS_FreeValue(ctx, collection);
    return next;
}

static void capture_intrinsics(JSContext *ctx) {
    intrinsics.map = ext_capture_global(ctx, "Map");
    intrinsics.map_set = ext_capture_method(ctx, "Map", "set");
    intrinsics.map_entries = ext_capture_method(ctx, "Map", "entries");
    intrinsics.map_next = capture_next(ctx, intrinsics.map, intrinsics.map_entries);

    intrinsics.set = ext_capture_global(ctx, "Set");
    intrinsics.set_add = ext_capture_method(ctx, "Set", "add");
    intrinsics.set_values = ext_capture_method(ctx, "Set", "values");
    intrinsics.set_next = capture_next(ctx, intrinsics.set, intrinsics.set_values);

    intrinsics.regexp = ext_capture_global(ctx, "RegExp");
    intrinsics.regexp_source = ext_capture_method(ctx, "RegExp", "source");
    for (int i = 0; i < REGEXP_FLAG_COUNT; i++)
        intrinsics.regexp_flags[i] = ext_capture_method(ctx, "RegExp", regexp_flags[i].name);

    intrinsics.data_view = ext_capture_global(ctx, "DataView");
    intrinsics.dv_buffer = ext_capture_method(ctx, "DataView", "buffer");
    intrinsics.dv_offset = ext_capture_method(ctx, "DataView", "byteOffset");
    intrinsics.dv_length = ext_capture_method(ctx, "DataView", "byteLength");

    intrinsics.date_get_time = ext_capture_method(ctx, "Date", "getTime");

    for (int i = 0; i < ERROR_CTOR_COUNT; i++)
        intrinsics.errors[i] = ext_capture_global(ctx, error_names[i]);

    JSValue dom_exception = ext_capture_global(ctx, "DOMException");
    intrinsics.has_dom_exception = JS_IsFunction(ctx, dom_exception);
    JS_FreeValue(ctx, dom_exception);
}

/* ---- Helper: throw DataCloneError ---- */

static JSValue throw_data_clone_error(JSContext *ctx, const char *detail) {
    if (intrinsics.has_dom_exception) {
        return JS_ThrowDOMException(ctx, "DataCloneError",
            "Failed to execute 'structuredClone': %s could not be cloned.", detail);
    }
    return JS_ThrowTypeError(ctx, "The object could not be cloned: %s", detail);
}

/* ---- Forward declaration ---- */

static JSValue structured_clone_internal(JSContext *ctx, JSValue value, CloneMemory *mem);

/* ---- Clone helpers for specific types ---- */

static JSValue clone_date(JSContext *ctx, JSValue value) {
    JSValue time_val = JS_Call(ctx, intrinsics.date_get_time, value, 0, NULL);

    if (JS_IsException(time_val)) return JS_EXCEPTION;

    double ms;
    JS_ToFloat64(ctx, &ms, time_val);
    JS_FreeValue(ctx, time_val);

    return JS_NewDate(ctx, ms);
}

static JSValue clone_regexp(JSContext *ctx, JSValue value) {
    char flags[REGEXP_FLAG_COUNT + 1];
    int count = 0;
    for (int i = 0; i < REGEXP_FLAG_COUNT; i++) {
        if (JS_IsUndefined(intrinsics.regexp_flags[i])) continue;
        JSValue set = JS_Call(ctx, intrinsics.regexp_flags[i], value, 0, NULL);
        if (JS_IsException(set)) return JS_EXCEPTION;
        if (JS_ToBool(ctx, set)) flags[count++] = regexp_flags[i].flag;
        JS_FreeValue(ctx, set);
    }

    JSValue source = JS_Call(ctx, intrinsics.regexp_source, value, 0, NULL);
    if (JS_IsException(source)) return JS_EXCEPTION;

    /* Construct new RegExp(source, flags) */
    JSValue args[2] = { source, JS_NewStringLen(ctx, flags, count) };
    JSValue result = JS_CallConstructor(ctx, intrinsics.regexp, 2, args);
    JS_FreeValue(ctx, args[0]);
    JS_FreeValue(ctx, args[1]);
    return result;
}

static JSValue clone_arraybuffer(JSContext *ctx, JSValue value) {
    size_t size;
    uint8_t *data = JS_GetArrayBuffer(ctx, &size, value);
    if (!data && size > 0) {
        return throw_data_clone_error(ctx, "A detached ArrayBuffer");
    }
    /* Copy the data */
    JSValue result = JS_NewArrayBufferCopy(ctx, data, size);
    return result;
}

static JSValue clone_typed_array(JSContext *ctx, JSValue value, CloneMemory *mem) {
    /* Get the underlying buffer */
    size_t byte_offset, byte_length, bpe;
    JSValue ab = JS_GetTypedArrayBuffer(ctx, value, &byte_offset, &byte_length, &bpe);
    if (JS_IsException(ab)) return JS_EXCEPTION;

    /* Clone the buffer */
    JSValue cloned_ab = clone_arraybuffer(ctx, ab);
    JS_FreeValue(ctx, ab);
    if (JS_IsException(cloned_ab)) return JS_EXCEPTION;

    /* Construct a typed array of the same type over the cloned buffer */
    size_t length = bpe > 0 ? byte_length / bpe : 0;
    JSValue args[3] = {
        cloned_ab,
        JS_NewInt64(ctx, (int64_t)byte_offset),
        JS_NewInt64(ctx, (int64_t)length),
    };
    JSValue result = JS_NewTypedArray(ctx, 3, args, JS_GetTypedArrayType(value));

    JS_FreeValue(ctx, args[1]);
    JS_FreeValue(ctx, args[2]);
    JS_FreeValue(ctx, cloned_ab);
    return result;
}

static JSValue clone_dataview(JSContext *ctx, JSValue value) {
    JSValue buf_val = JS_Call(ctx, intrinsics.dv_buffer, value, 0, NULL);
    JSValue off_val = JS_Call(ctx, intrinsics.dv_offset, value, 0, NULL);
    JSValue len_val = JS_Call(ctx, intrinsics.dv_length, value, 0, NULL);
    if (JS_IsException(buf_val) || JS_IsException(off_val) || JS_IsException(len_val)) {
        JS_FreeValue(ctx, buf_val);
        JS_FreeValue(ctx, off_val);
        JS_FreeValue(ctx, len_val);
        return JS_EXCEPTION;
    }

    JSValue cloned_buf = clone_arraybuffer(ctx, buf_val);
    JS_FreeValue(ctx, buf_val);
    if (JS_IsException(cloned_buf)) {
        JS_FreeValue(ctx, off_val);
        JS_FreeValue(ctx, len_val);
        return JS_EXCEPTION;
    }

    /* new DataView(buffer, byteOffset, byteLength) */
    JSValue args[3] = { cloned_buf, off_val, len_val };
    JSValue result = JS_CallConstructor(ctx, intrinsics.data_view, 3, args);

    JS_FreeValue(ctx, cloned_buf);
    JS_FreeValue(ctx, off_val);
    JS_FreeValue(ctx, len_val);
    return result;
}

static JSValue clone_error(JSContext *ctx, JSValue value) {
    /* Get the error's constructor name */
    JSValue ctor = JS_GetPropertyStr(ctx, value, "constructor");
    JSValue name_val = JS_GetPropertyStr(ctx, ctor, "name");
    const char *name = JS_ToCString(ctx, name_val);
    JS_FreeValue(ctx, name_val);

    /* Determine which error constructor to use */
    JSValue err_ctor = intrinsics.errors[0];
    if (name) {
        for (int i = 0; i < ERROR_CTOR_COUNT; i++) {
            if (strcmp(name, error_names[i]) == 0) {
                err_ctor = intrinsics.errors[i];
                break;
            }
        }
    }
    if (name) JS_FreeCString(ctx, name);

    /* Get message */
    JSValue msg_val = JS_GetPropertyStr(ctx, value, "message");

    /* Construct new Error(message) using the correct constructor */
    JSValue args[1] = { msg_val };
    JSValue result = JS_CallConstructor(ctx, err_ctor, 1, args);
    JS_FreeValue(ctx, msg_val);
    JS_FreeValue(ctx, ctor);

    if (JS_IsException(result)) return JS_EXCEPTION;

    /* Copy cause if present */
    JSValue cause = JS_GetPropertyStr(ctx, value, "cause");
    if (!JS_IsUndefined(cause) && !JS_IsException(cause)) {
        JS_DefinePropertyValueStr(ctx, result, "cause", cause, JS_PROP_C_W_E);
    } else {
        JS_FreeValue(ctx, cause);
    }

    return result;
}

static JSValue clone_map(JSContext *ctx, JSValue value, CloneMemory *mem) {
    /* Create new Map */
    JSValue result = JS_CallConstructor(ctx, intrinsics.map, 0, NULL);
    if (JS_IsException(result)) return JS_EXCEPTION;

    /* Register in memory BEFORE recursing (for circular refs) */
    if (memory_add(ctx, mem, value, result) < 0) {
        JS_FreeValue(ctx, result);
        return JS_EXCEPTION;
    }

    JSValue iter = JS_Call(ctx, intrinsics.map_entries, value, 0, NULL);
    if (JS_IsException(iter)) return JS_EXCEPTION;

    while (1) {
        JSValue item = JS_Call(ctx, intrinsics.map_next, iter, 0, NULL);
        if (JS_IsException(item)) {
            JS_FreeValue(ctx, iter);
            return JS_EXCEPTION;
        }

        JSValue done = JS_GetPropertyStr(ctx, item, "done");
        int is_done = JS_ToBool(ctx, done);
        JS_FreeValue(ctx, done);

        if (is_done) {
            JS_FreeValue(ctx, item);
            break;
        }

        JSValue entry_val = JS_GetPropertyStr(ctx, item, "value");
        JS_FreeValue(ctx, item);

        JSValue key = JS_GetPropertyUint32(ctx, entry_val, 0);
        JSValue val = JS_GetPropertyUint32(ctx, entry_val, 1);
        JS_FreeValue(ctx, entry_val);

        JSValue cloned_key = structured_clone_internal(ctx, key, mem);
        JS_FreeValue(ctx, key);
        if (JS_IsException(cloned_key)) {
            JS_FreeValue(ctx, val);
            JS_FreeValue(ctx, iter);
            return JS_EXCEPTION;
        }

        JSValue cloned_val = structured_clone_internal(ctx, val, mem);
        JS_FreeValue(ctx, val);
        if (JS_IsException(cloned_val)) {
            JS_FreeValue(ctx, cloned_key);
            JS_FreeValue(ctx, iter);
            return JS_EXCEPTION;
        }

        JSValue set_args[2] = { cloned_key, cloned_val };
        JSValue r = JS_Call(ctx, intrinsics.map_set, result, 2, set_args);
        JS_FreeValue(ctx, cloned_key);
        JS_FreeValue(ctx, cloned_val);
        JS_FreeValue(ctx, r);
    }

    JS_FreeValue(ctx, iter);
    return result;
}

static JSValue clone_set(JSContext *ctx, JSValue value, CloneMemory *mem) {
    JSValue result = JS_CallConstructor(ctx, intrinsics.set, 0, NULL);
    if (JS_IsException(result)) return JS_EXCEPTION;

    /* Register in memory BEFORE recursing */
    if (memory_add(ctx, mem, value, result) < 0) {
        JS_FreeValue(ctx, result);
        return JS_EXCEPTION;
    }

    JSValue iter = JS_Call(ctx, intrinsics.set_values, value, 0, NULL);
    if (JS_IsException(iter)) return JS_EXCEPTION;

    while (1) {
        JSValue item = JS_Call(ctx, intrinsics.set_next, iter, 0, NULL);
        if (JS_IsException(item)) {
            JS_FreeValue(ctx, iter);
            return JS_EXCEPTION;
        }

        JSValue done = JS_GetPropertyStr(ctx, item, "done");
        int is_done = JS_ToBool(ctx, done);
        JS_FreeValue(ctx, done);

        if (is_done) {
            JS_FreeValue(ctx, item);
            break;
        }

        JSValue val = JS_GetPropertyStr(ctx, item, "value");
        JS_FreeValue(ctx, item);

        JSValue cloned_val = structured_clone_internal(ctx, val, mem);
        JS_FreeValue(ctx, val);
        if (JS_IsException(cloned_val)) {
            JS_FreeValue(ctx, iter);
            return JS_EXCEPTION;
        }

        JSValue r = JS_Call(ctx, intrinsics.set_add, result, 1, &cloned_val);
        JS_FreeValue(ctx, cloned_val);
        JS_FreeValue(ctx, r);
    }

    JS_FreeValue(ctx, iter);
    return result;
}

/* Clone enumerable own properties from src to dst */
static int clone_properties(JSContext *ctx, JSValue dst, JSValue src, CloneMemory *mem) {
    JSPropertyEnum *tab;
    uint32_t len;

    if (JS_GetOwnPropertyNames(ctx, &tab, &len, src,
                                JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY) < 0) {
        return -1;
    }

    for (uint32_t i = 0; i < len; i++) {
        JSValue val = JS_GetProperty(ctx, src, tab[i].atom);
        if (JS_IsException(val)) {
            JS_FreePropertyEnum(ctx, tab, len);
            return -1;
        }

        JSValue cloned_val = structured_clone_internal(ctx, val, mem);
        JS_FreeValue(ctx, val);
        if (JS_IsException(cloned_val)) {
            JS_FreePropertyEnum(ctx, tab, len);
            return -1;
        }

        /* Takes ownership. Defined, so "__proto__" stays an own data property. */
        if (JS_DefinePropertyValue(ctx, dst, tab[i].atom, cloned_val, JS_PROP_C_W_E) < 0) {
            JS_FreePropertyEnum(ctx, tab, len);
            return -1;
        }
    }

    JS_FreePropertyEnum(ctx, tab, len);
    return 0;
}

/* ---- Core algorithm ---- */

static JSValue structured_clone_internal(JSContext *ctx, JSValue value, CloneMemory *mem) {
    if (qjs_is_stack_overflow())
        return JS_ThrowRangeError(ctx, "Maximum call stack size exceeded");

    /* Primitives: return as-is (they're immutable) */
    if (JS_IsUndefined(value) || JS_IsNull(value))
        return JS_DupValue(ctx, value);

    /* Boolean */
    if (JS_IsBool(value))
        return JS_DupValue(ctx, value);

    /* Number (int or float64, handles NaN, Infinity, -0) */
    if (JS_IsNumber(value))
        return JS_DupValue(ctx, value);

    /* String */
    if (JS_IsString(value))
        return JS_DupValue(ctx, value);

    int tag = JS_VALUE_GET_TAG(value);

    /* BigInt */
    if (QJS_EXTENSION_IS_BIG_INT(ctx, value))
        return JS_DupValue(ctx, value);

    /* Symbol -> error */
    if (JS_IsSymbol(value))
        return throw_data_clone_error(ctx, "A Symbol value");

    /* Now it must be an object. Check circular refs. */
    if (tag == JS_TAG_OBJECT) {
        JSValue existing = memory_find(mem, value);
        if (!JS_IsUndefined(existing)) {
            return JS_DupValue(ctx, existing);
        }
    }

    /* Function -> error */
    if (JS_IsFunction(ctx, value))
        return throw_data_clone_error(ctx, "A function");

    /* Promise -> error */
    if (JS_IsPromise(value))
        return throw_data_clone_error(ctx, "A Promise");

    /* Proxy -> error */
    if (JS_IsProxy(value))
        return throw_data_clone_error(ctx, "A Proxy");

    /* Date */
    if (JS_IsDate(value)) {
        JSValue result = clone_date(ctx, value);
        if (!JS_IsException(result))
            memory_add(ctx, mem, value, result);
        return result;
    }

    /* RegExp */
    if (JS_IsRegExp(value)) {
        JSValue result = clone_regexp(ctx, value);
        if (!JS_IsException(result))
            memory_add(ctx, mem, value, result);
        return result;
    }

    /* ArrayBuffer */
    if (JS_IsArrayBuffer(value)) {
        JSValue result = clone_arraybuffer(ctx, value);
        if (!JS_IsException(result))
            memory_add(ctx, mem, value, result);
        return result;
    }

    /* DataView: check before TypedArray since DataView is not a typed array */
    if (JS_IsDataView(value)) {
        JSValue result = clone_dataview(ctx, value);
        if (!JS_IsException(result))
            memory_add(ctx, mem, value, result);
        return result;
    }

    /* TypedArray */
    if (JS_GetTypedArrayType(value) >= 0) {
        JSValue result = clone_typed_array(ctx, value, mem);
        if (!JS_IsException(result))
            memory_add(ctx, mem, value, result);
        return result;
    }

    /* Map */
    if (JS_IsMap(value)) {
        return clone_map(ctx, value, mem);
        /* memory_add is done inside clone_map before recursing */
    }

    /* Set */
    if (JS_IsSet(value)) {
        return clone_set(ctx, value, mem);
    }

    /* Error */
    if (QJS_EXTENSION_IS_ERROR(ctx, value)) {
        JSValue result = clone_error(ctx, value);
        if (!JS_IsException(result))
            memory_add(ctx, mem, value, result);
        return result;
    }

    /* Objects that other extensions made serializable */
    {
        JSValue result;
        qjs_clone_object(&result, &value);
        if (JS_IsException(result)) return JS_EXCEPTION;
        if (!JS_IsUndefined(result)) {
            memory_add(ctx, mem, value, result);
            return result;
        }
    }

    /* Array */
    if (QJS_EXTENSION_IS_ARRAY(ctx, value)) {
        JSValue result = JS_NewArray(ctx);
        if (JS_IsException(result)) return JS_EXCEPTION;

        /* Register before recursing for circular refs */
        if (memory_add(ctx, mem, value, result) < 0) {
            JS_FreeValue(ctx, result);
            return JS_EXCEPTION;
        }

        /* Get length */
        JSValue len_val = JS_GetPropertyStr(ctx, value, "length");
        uint32_t len;
        JS_ToUint32(ctx, &len, len_val);
        JS_FreeValue(ctx, len_val);

        for (uint32_t i = 0; i < len; i++) {
            JSAtom atom = JS_NewAtomUInt32(ctx, i);
            int has = JS_HasProperty(ctx, value, atom);
            JS_FreeAtom(ctx, atom);
            if (has > 0) {
                JSValue elem = JS_GetPropertyUint32(ctx, value, i);
                if (JS_IsException(elem)) {
                    JS_FreeValue(ctx, result);
                    return JS_EXCEPTION;
                }
                JSValue cloned = structured_clone_internal(ctx, elem, mem);
                JS_FreeValue(ctx, elem);
                if (JS_IsException(cloned)) {
                    JS_FreeValue(ctx, result);
                    return JS_EXCEPTION;
                }
                if (JS_DefinePropertyValueUint32(ctx, result, i, cloned, JS_PROP_C_W_E) < 0) {
                    JS_FreeValue(ctx, result);
                    return JS_EXCEPTION;
                }
            }
        }

        return result;
    }

    /* Plain object */
    if (tag == JS_TAG_OBJECT) {
        JSValue result = JS_NewObject(ctx);
        if (JS_IsException(result)) return JS_EXCEPTION;

        /* Register before recursing for circular refs */
        if (memory_add(ctx, mem, value, result) < 0) {
            JS_FreeValue(ctx, result);
            return JS_EXCEPTION;
        }

        if (clone_properties(ctx, result, value, mem) < 0) {
            /* Don't free result; it's in the memory table and may be referenced */
            return JS_EXCEPTION;
        }

        return result;
    }

    return throw_data_clone_error(ctx, "The value");
}

/* ---- structuredClone(value, options?) ---- */

static JSValue js_structured_clone(JSContext *ctx, JSValueConst this_val,
                                    int argc, JSValueConst *argv)
{
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "structuredClone requires at least 1 argument");

    /* We don't support the transfer option */
    if (argc >= 2 && !JS_IsUndefined(argv[1]) && !JS_IsNull(argv[1])) {
        JSValue transfer = JS_GetPropertyStr(ctx, argv[1], "transfer");
        if (!JS_IsUndefined(transfer) && !JS_IsNull(transfer)) {
            /* Check if it's a non-empty array */
            JSValue len_val = JS_GetPropertyStr(ctx, transfer, "length");
            uint32_t len = 0;
            JS_ToUint32(ctx, &len, len_val);
            JS_FreeValue(ctx, len_val);
            JS_FreeValue(ctx, transfer);
            if (len > 0) {
                return throw_data_clone_error(ctx, "Transfer is not supported");
            }
        } else {
            JS_FreeValue(ctx, transfer);
        }
    }

    CloneMemory mem;
    memory_init(&mem);

    JSValue result = structured_clone_internal(ctx, argv[0], &mem);

    memory_free(ctx, &mem);
    return result;
}

/* ---- Extension entry point ---- */

__attribute__((visibility("default")))
int qjs_ext_structured_clone_init(JSContext *ctx, JSRuntime *rt) {
    capture_intrinsics(ctx);

    JSValue global = JS_GetGlobalObject(ctx);

    JS_SetPropertyStr(ctx, global, "structuredClone",
        JS_NewCFunction(ctx, js_structured_clone, "structuredClone", 1));

    JS_FreeValue(ctx, global);
    return 0;
}
