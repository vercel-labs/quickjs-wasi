/*
 * QuickJS Extension: structuredClone
 *
 * Implements structuredClone() from the HTML Standard:
 * https://html.spec.whatwg.org/multipage/structured-data.html
 *
 * The standard serializes a value to an intermediate form and then
 * deserializes it. This copies directly, which has the same observable result
 * because the source and target realms are the same. ArrayBuffers are the only
 * transferable objects. Extensions can make their own objects serializable
 * with qjs_register_clone().
 */

#include "../webidl.h"
#include <stdlib.h>
#include <string.h>

/* ---- Built-ins captured at init, before guest code can replace them ---- */

enum { ERROR_COUNT = 7, REGEXP_FLAG_COUNT = 8 };

static const char *const error_names[ERROR_COUNT] = {
    "Error", "EvalError", "RangeError", "ReferenceError",
    "SyntaxError", "TypeError", "URIError",
};

static const struct { const char *name; char flag; } regexp_flags[REGEXP_FLAG_COUNT] = {
    { "hasIndices", 'd' }, { "global", 'g' }, { "ignoreCase", 'i' },
    { "multiline", 'm' }, { "dotAll", 's' }, { "unicode", 'u' },
    { "unicodeSets", 'v' }, { "sticky", 'y' },
};

static struct {
    JSValue object;
    JSValue map, map_set, map_entries, map_next;
    JSValue set, set_add, set_values, set_next;
    JSValue regexp, regexp_source, regexp_flags[REGEXP_FLAG_COUNT];
    JSValue array_buffer, buffer_resizable, buffer_max_size, buffer_detached;
    JSValue data_view, dv_buffer, dv_offset, dv_length;
    JSValue date_get_time;
    JSValue number_value_of, string_value_of, boolean_value_of, bigint_value_of;
    JSValue errors[ERROR_COUNT];
    JSValue dom_exception, dom_exception_name, dom_exception_message;
    /* Class names */
    JSAtom object_class, arguments_class, number_class, string_class, boolean_class, bigint_class,
        dom_exception_class;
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
    intrinsics.object = ext_capture_global(ctx, "Object");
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

    intrinsics.array_buffer = ext_capture_global(ctx, "ArrayBuffer");
    intrinsics.buffer_resizable = ext_capture_method(ctx, "ArrayBuffer", "resizable");
    intrinsics.buffer_max_size = ext_capture_method(ctx, "ArrayBuffer", "maxByteLength");
    intrinsics.buffer_detached = ext_capture_method(ctx, "ArrayBuffer", "detached");
    intrinsics.data_view = ext_capture_global(ctx, "DataView");
    intrinsics.dv_buffer = ext_capture_method(ctx, "DataView", "buffer");
    intrinsics.dv_offset = ext_capture_method(ctx, "DataView", "byteOffset");
    intrinsics.dv_length = ext_capture_method(ctx, "DataView", "byteLength");

    intrinsics.date_get_time = ext_capture_method(ctx, "Date", "getTime");
    intrinsics.number_value_of = ext_capture_method(ctx, "Number", "valueOf");
    intrinsics.string_value_of = ext_capture_method(ctx, "String", "valueOf");
    intrinsics.boolean_value_of = ext_capture_method(ctx, "Boolean", "valueOf");
    intrinsics.bigint_value_of = ext_capture_method(ctx, "BigInt", "valueOf");
    for (int i = 0; i < ERROR_COUNT; i++)
        intrinsics.errors[i] = ext_capture_global(ctx, error_names[i]);
    intrinsics.dom_exception = ext_capture_global(ctx, "DOMException");
    intrinsics.dom_exception_name = ext_capture_method(ctx, "DOMException", "name");
    intrinsics.dom_exception_message = ext_capture_method(ctx, "DOMException", "message");

    intrinsics.object_class = JS_NewAtom(ctx, "Object");
    intrinsics.arguments_class = JS_NewAtom(ctx, "Arguments");
    intrinsics.number_class = JS_NewAtom(ctx, "Number");
    intrinsics.string_class = JS_NewAtom(ctx, "String");
    intrinsics.boolean_class = JS_NewAtom(ctx, "Boolean");
    intrinsics.bigint_class = JS_NewAtom(ctx, "BigInt");
    intrinsics.dom_exception_class = JS_NewAtom(ctx, "DOMException");
}

static JSValue data_clone_error(JSContext *ctx, const char *what) {
    if (JS_IsFunction(ctx, intrinsics.dom_exception)) {
        return JS_ThrowDOMException(ctx, "DataCloneError",
            "Failed to execute 'structuredClone': %s could not be cloned.", what);
    }
    return JS_ThrowTypeError(ctx, "The object could not be cloned: %s", what);
}

/* ---- Memory: a hash table from objects to their clones ---- */

typedef struct { JSValue original, clone; } MemoryEntry;

typedef struct {
    MemoryEntry *entries; /* in insertion order; owns both values */
    uint32_t *slots;      /* index into entries plus one, or zero */
    uint32_t count, capacity;
} Memory;

static uint32_t memory_slot(const Memory *memory, JSValueConst value) {
    uint32_t mask = memory->capacity * 2 - 1;
    uint32_t slot = ((uint32_t)(uintptr_t)JS_VALUE_GET_PTR(value) >> 3) * 2654435761u & mask;
    while (memory->slots[slot] &&
           JS_VALUE_GET_PTR(memory->entries[memory->slots[slot] - 1].original) !=
               JS_VALUE_GET_PTR(value))
        slot = (slot + 1) & mask;
    return slot;
}

/* Returns the entry for an object, or NULL. */
static MemoryEntry *memory_find(const Memory *memory, JSValueConst value) {
    if (memory->capacity == 0) return NULL;
    uint32_t index = memory->slots[memory_slot(memory, value)];
    return index ? &memory->entries[index - 1] : NULL;
}

static int memory_add(JSContext *ctx, Memory *memory, JSValueConst original, JSValueConst clone) {
    if (memory->count == memory->capacity) {
        uint32_t capacity = memory->capacity ? memory->capacity * 2 : 16;
        MemoryEntry *entries = js_realloc(ctx, memory->entries, capacity * sizeof(*entries));
        if (!entries) return -1;
        memory->entries = entries;
        uint32_t *slots = js_mallocz(ctx, capacity * 2 * sizeof(*slots));
        if (!slots) return -1;
        js_free(ctx, memory->slots);
        memory->slots = slots;
        memory->capacity = capacity;
        for (uint32_t i = 0; i < memory->count; i++)
            slots[memory_slot(memory, entries[i].original)] = i + 1;
    }
    uint32_t slot = memory_slot(memory, original);
    memory->entries[memory->count++] =
        (MemoryEntry){ JS_DupValue(ctx, original), JS_DupValue(ctx, clone) };
    memory->slots[slot] = memory->count;
    return 0;
}

static void memory_free(JSContext *ctx, Memory *memory) {
    for (uint32_t i = 0; i < memory->count; i++) {
        JS_FreeValue(ctx, memory->entries[i].original);
        JS_FreeValue(ctx, memory->entries[i].clone);
    }
    js_free(ctx, memory->entries);
    js_free(ctx, memory->slots);
}

/* ---- Cloning ---- */

static JSValue clone_value(JSContext *ctx, JSValueConst value, Memory *memory);

/* Call a captured getter or method without arguments. */
static JSValue get(JSContext *ctx, JSValueConst getter, JSValueConst value) {
    return JS_Call(ctx, getter, value, 0, NULL);
}

/* Returns 1, 0 or -1 on exception. False if the engine has no such getter. */
static int get_flag(JSContext *ctx, JSValueConst getter, JSValueConst value) {
    if (JS_IsUndefined(getter)) return 0;
    JSValue flag = get(ctx, getter, value);
    int result = JS_IsException(flag) ? -1 : JS_ToBool(ctx, flag);
    JS_FreeValue(ctx, flag);
    return result;
}

static JSValue clone_wrapper(JSContext *ctx, JSValueConst value, JSValueConst value_of) {
    JSValue primitive = get(ctx, value_of, value);
    if (JS_IsException(primitive)) return primitive;
    JSValue result = JS_Call(ctx, intrinsics.object, JS_UNDEFINED, 1, &primitive);
    JS_FreeValue(ctx, primitive);
    return result;
}

static JSValue clone_date(JSContext *ctx, JSValueConst value) {
    JSValue time = get(ctx, intrinsics.date_get_time, value);
    if (JS_IsException(time)) return time;
    double ms;
    JS_ToFloat64(ctx, &ms, time);
    JS_FreeValue(ctx, time);
    return JS_NewDate(ctx, ms);
}

static JSValue clone_regexp(JSContext *ctx, JSValueConst value) {
    char flags[REGEXP_FLAG_COUNT];
    int count = 0;
    for (int i = 0; i < REGEXP_FLAG_COUNT; i++) {
        int set = get_flag(ctx, intrinsics.regexp_flags[i], value);
        if (set < 0) return JS_EXCEPTION;
        if (set) flags[count++] = regexp_flags[i].flag;
    }
    JSValue source = get(ctx, intrinsics.regexp_source, value);
    if (JS_IsException(source)) return source;
    JSValue args[2] = { source, JS_NewStringLen(ctx, flags, count) };
    JSValue result = JS_CallConstructor(ctx, intrinsics.regexp, 2, args);
    JS_FreeValue(ctx, args[0]);
    JS_FreeValue(ctx, args[1]);
    return result;
}

static JSValue clone_array_buffer(JSContext *ctx, JSValueConst value) {
    size_t size;
    int err;
    JSValue source = value;
    int resizable = get_flag(ctx, intrinsics.buffer_resizable, value);
    if (resizable < 0) return JS_EXCEPTION;
    if (!resizable) {
        uint8_t *data = qjs_get_bytes(&source, &size, &err);
        if (err) return data_clone_error(ctx, "A detached ArrayBuffer");
        return JS_NewArrayBufferCopy(ctx, data, size);
    }

    /* new ArrayBuffer(byteLength, { maxByteLength }) */
    JSValue options = JS_NewObjectProto(ctx, JS_NULL);
    if (JS_IsException(options)) return options;
    JS_DefinePropertyValueStr(ctx, options, "maxByteLength",
                              get(ctx, intrinsics.buffer_max_size, value), JS_PROP_C_W_E);
    qjs_get_bytes(&source, &size, &err);
    JSValue args[2] = { JS_NewUint32(ctx, err ? 0 : size), options };
    JSValue result = err ? data_clone_error(ctx, "A detached ArrayBuffer")
                         : JS_CallConstructor(ctx, intrinsics.array_buffer, 2, args);
    JS_FreeValue(ctx, options);
    if (JS_IsException(result) || size == 0) return result;
    /* Allocating may have moved the source, so get its address again. */
    size_t target_size;
    uint8_t *target = qjs_get_bytes(&result, &target_size, &err);
    uint8_t *data = qjs_get_bytes(&source, &size, &err);
    if (target && data && target_size == size) memcpy(target, data, size);
    return result;
}

/* Typed arrays and DataViews share the clone of their buffer. */
static JSValue clone_view(JSContext *ctx, JSValueConst value, Memory *memory) {
    int type = JS_GetTypedArrayType(value);
    JSValue source = value;
    size_t size, offset = 0, element_size = 1;
    int err;
    qjs_get_bytes(&source, &size, &err);
    if (err) return data_clone_error(ctx, "A detached or out-of-bounds view");

    JSValue buffer;
    if (type >= 0) {
        buffer = JS_GetTypedArrayBuffer(ctx, value, &offset, NULL, &element_size);
    } else {
        JSValue offset_value = get(ctx, intrinsics.dv_offset, value);
        uint32_t offset32 = 0;
        if (JS_IsException(offset_value)) return offset_value;
        JS_ToUint32(ctx, &offset32, offset_value);
        offset = offset32;
        buffer = get(ctx, intrinsics.dv_buffer, value);
    }
    if (JS_IsException(buffer)) return buffer;
    JSValue cloned = clone_value(ctx, buffer, memory);
    JS_FreeValue(ctx, buffer);
    if (JS_IsException(cloned)) return cloned;
    JSValue args[3] = { cloned, JS_NewUint32(ctx, offset), JS_NewUint32(ctx, size / element_size) };
    int count = qjs_is_length_tracking(&source) ? 2 : 3;
    JSValue result = type >= 0 ? JS_NewTypedArray(ctx, count, args, type)
                               : JS_CallConstructor(ctx, intrinsics.data_view, count, args);
    JS_FreeValue(ctx, cloned);
    return result;
}

/* Get an own data property, or undefined. */
static JSValue get_own_data_property(JSContext *ctx, JSValueConst value, const char *name) {
    JSPropertyDescriptor desc;
    JSAtom atom = JS_NewAtom(ctx, name);
    int found = JS_GetOwnProperty(ctx, &desc, value, atom);
    JS_FreeAtom(ctx, atom);
    if (found < 0) return JS_EXCEPTION;
    if (found == 0) return JS_UNDEFINED;
    if (!(desc.flags & JS_PROP_GETSET)) return desc.value;
    JS_FreeValue(ctx, desc.getter);
    JS_FreeValue(ctx, desc.setter);
    JS_FreeValue(ctx, desc.value);
    return JS_UNDEFINED;
}

static JSValue clone_error(JSContext *ctx, JSValueConst value, Memory *memory) {
    JSValue ctor = intrinsics.errors[0];
    JSValue name_value = JS_GetPropertyStr(ctx, value, "name");
    if (JS_IsException(name_value)) return name_value;
    if (!JS_IsUndefined(name_value)) {
        const char *name = JS_ToCString(ctx, name_value);
        JS_FreeValue(ctx, name_value);
        if (!name) return JS_EXCEPTION;
        for (int i = 0; i < ERROR_COUNT; i++)
            if (strcmp(name, error_names[i]) == 0) ctor = intrinsics.errors[i];
        JS_FreeCString(ctx, name);
    }

    JSValue args[2] = { get_own_data_property(ctx, value, "message"), JS_UNDEFINED };
    if (JS_IsException(args[0])) return JS_EXCEPTION;
    if (!JS_IsUndefined(args[0])) {
        JSValue message = JS_ToString(ctx, args[0]);
        JS_FreeValue(ctx, args[0]);
        if (JS_IsException(message)) return message;
        args[0] = message;
    }
    JSValue result = JS_EXCEPTION;
    JSAtom cause_atom = JS_NewAtom(ctx, "cause");
    int has_cause = JS_GetOwnProperty(ctx, NULL, value, cause_atom);
    if (has_cause >= 0) result = JS_CallConstructor(ctx, ctor, 1, args);
    if (has_cause > 0 && !JS_IsException(result)) {
        /* Register first, because the cause may refer back to the error. */
        JSValue cause = JS_EXCEPTION;
        if (memory_add(ctx, memory, value, result) == 0) {
            JSValue source = get_own_data_property(ctx, value, "cause");
            if (!JS_IsException(source)) cause = clone_value(ctx, source, memory);
            JS_FreeValue(ctx, source);
        }
        if (JS_IsException(cause) ||
            JS_DefinePropertyValue(ctx, result, cause_atom, cause,
                                   JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE) < 0) {
            JS_FreeValue(ctx, result);
            result = JS_EXCEPTION;
        }
    }
    JS_FreeAtom(ctx, cause_atom);
    JS_FreeValue(ctx, args[0]);
    return result;
}

static JSValue clone_dom_exception(JSContext *ctx, JSValueConst value) {
    JSValue args[2] = { get(ctx, intrinsics.dom_exception_message, value),
                        get(ctx, intrinsics.dom_exception_name, value) };
    JSValue result = JS_IsException(args[0]) || JS_IsException(args[1])
        ? JS_EXCEPTION : JS_CallConstructor(ctx, intrinsics.dom_exception, 2, args);
    JS_FreeValue(ctx, args[0]);
    JS_FreeValue(ctx, args[1]);
    return result;
}

/* Copy the entries of a Map or the values of a Set into an array first, since
 * cloning them can run getters that change the collection. */
static JSValue list_collection(JSContext *ctx, JSValueConst value, int is_map) {
    JSValue iterator = get(ctx, is_map ? intrinsics.map_entries : intrinsics.set_values, value);
    if (JS_IsException(iterator)) return iterator;
    JSValue list = JS_NewArray(ctx);
    for (uint32_t i = 0; !JS_IsException(list); i++) {
        JSValue item = get(ctx, is_map ? intrinsics.map_next : intrinsics.set_next, iterator);
        JSValue done = JS_IsException(item) ? JS_EXCEPTION : JS_GetPropertyStr(ctx, item, "done");
        int finished = JS_IsException(done) ? -1 : JS_ToBool(ctx, done);
        JS_FreeValue(ctx, done);
        if (finished == 0 &&
            JS_DefinePropertyValueUint32(ctx, list, i, JS_GetPropertyStr(ctx, item, "value"),
                                         JS_PROP_C_W_E) < 0)
            finished = -1;
        JS_FreeValue(ctx, item);
        if (finished < 0) {
            JS_FreeValue(ctx, list);
            list = JS_EXCEPTION;
        }
        if (finished > 0) break;
    }
    JS_FreeValue(ctx, iterator);
    return list;
}

static int clone_collection(JSContext *ctx, JSValueConst target, JSValueConst value, int is_map,
                            Memory *memory) {
    JSValue list = list_collection(ctx, value, is_map);
    if (JS_IsException(list)) return -1;
    int64_t count;
    int status = JS_GetLength(ctx, list, &count);
    for (int64_t i = 0; i < count && status >= 0; i++) {
        JSValue item = JS_GetPropertyUint32(ctx, list, (uint32_t)i);
        JSValue args[2] = { JS_UNDEFINED, JS_UNDEFINED };
        for (int j = 0; j < (is_map ? 2 : 1) && status >= 0; j++) {
            JSValue part = is_map ? JS_GetPropertyUint32(ctx, item, j) : JS_DupValue(ctx, item);
            args[j] = clone_value(ctx, part, memory);
            JS_FreeValue(ctx, part);
            if (JS_IsException(args[j])) status = -1;
        }
        if (status >= 0) {
            JSValue result = JS_Call(ctx, is_map ? intrinsics.map_set : intrinsics.set_add, target,
                                     is_map ? 2 : 1, args);
            if (JS_IsException(result)) status = -1;
            JS_FreeValue(ctx, result);
        }
        JS_FreeValue(ctx, args[0]);
        JS_FreeValue(ctx, args[1]);
        JS_FreeValue(ctx, item);
    }
    JS_FreeValue(ctx, list);
    return status < 0 ? -1 : 0;
}

/* Own enumerable string-keyed properties */
static int clone_properties(JSContext *ctx, JSValueConst target, JSValueConst value,
                            Memory *memory) {
    JSPropertyEnum *keys;
    uint32_t count;
    if (JS_GetOwnPropertyNames(ctx, &keys, &count, value, JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY) < 0)
        return -1;
    int status = 0;
    for (uint32_t i = 0; i < count && status >= 0; i++) {
        /* An earlier getter may have deleted it. */
        status = JS_GetOwnProperty(ctx, NULL, value, keys[i].atom);
        if (status <= 0) continue;
        JSValue item = JS_GetProperty(ctx, value, keys[i].atom);
        JSValue clone = JS_IsException(item) ? JS_EXCEPTION : clone_value(ctx, item, memory);
        JS_FreeValue(ctx, item);
        /* Defined, so "__proto__" stays an own data property. */
        status = JS_IsException(clone)
            ? -1 : JS_DefinePropertyValue(ctx, target, keys[i].atom, clone, JS_PROP_C_W_E);
    }
    JS_FreePropertyEnum(ctx, keys, count);
    return status < 0 ? -1 : 0;
}

static JSValue clone_object(JSContext *ctx, JSValueConst value, Memory *memory) {
    JSValue result, source = value;
    int is_map = JS_IsMap(value), is_set = JS_IsSet(value), is_array = JS_IsArray(value);
    if (JS_IsProxy(value)) return data_clone_error(ctx, "A Proxy");
    if (JS_IsPromise(value)) return data_clone_error(ctx, "A Promise");
    if (JS_IsDate(value)) return clone_date(ctx, value);
    if (JS_IsRegExp(value)) return clone_regexp(ctx, value);
    if (JS_IsArrayBuffer(value)) return clone_array_buffer(ctx, value);
    if (JS_IsDataView(value) || JS_GetTypedArrayType(value) >= 0)
        return clone_view(ctx, value, memory);
    if (JS_IsError(value)) return clone_error(ctx, value, memory);
    qjs_clone_object(&result, &source);
    if (!JS_IsUndefined(result)) return result;

    if (is_map || is_set) {
        result = JS_CallConstructor(ctx, is_map ? intrinsics.map : intrinsics.set, 0, NULL);
    } else if (is_array) {
        int64_t length;
        if (JS_GetLength(ctx, value, &length) < 0) return JS_EXCEPTION;
        result = JS_NewArray(ctx);
        if (!JS_IsException(result) && JS_SetLength(ctx, result, length) < 0) {
            JS_FreeValue(ctx, result);
            return JS_EXCEPTION;
        }
    } else {
        JSAtom name = JS_GetClassName(JS_GetRuntime(ctx), JS_GetClassID(value));
        JS_FreeAtom(ctx, name); /* the class keeps it alive */
        if (name == intrinsics.number_class)
            return clone_wrapper(ctx, value, intrinsics.number_value_of);
        if (name == intrinsics.string_class)
            return clone_wrapper(ctx, value, intrinsics.string_value_of);
        if (name == intrinsics.boolean_class)
            return clone_wrapper(ctx, value, intrinsics.boolean_value_of);
        if (name == intrinsics.bigint_class)
            return clone_wrapper(ctx, value, intrinsics.bigint_value_of);
        if (name == intrinsics.dom_exception_class) return clone_dom_exception(ctx, value);
        /* Anything else has internal state that cannot be copied. */
        if (name != intrinsics.object_class && name != intrinsics.arguments_class) {
            const char *string = JS_AtomToCString(ctx, name);
            data_clone_error(ctx, string ? string : "The object");
            JS_FreeCString(ctx, string);
            return JS_EXCEPTION;
        }
        result = JS_NewObject(ctx);
    }
    if (JS_IsException(result)) return result;
    /* Register before going deeper, for circular references. */
    int status = memory_add(ctx, memory, value, result);
    if (status == 0) {
        status = is_map || is_set ? clone_collection(ctx, result, value, is_map, memory)
                                  : clone_properties(ctx, result, value, memory);
    }
    if (status == 0) return result;
    JS_FreeValue(ctx, result);
    return JS_EXCEPTION;
}

static JSValue clone_value(JSContext *ctx, JSValueConst value, Memory *memory) {
    if (JS_IsSymbol(value)) return data_clone_error(ctx, "A Symbol value");
    if (!JS_IsObject(value)) return JS_DupValue(ctx, value);
    if (qjs_is_stack_overflow())
        return JS_ThrowRangeError(ctx, "Maximum call stack size exceeded");
    MemoryEntry *entry = memory_find(memory, value);
    if (entry) return JS_DupValue(ctx, entry->clone);
    if (JS_IsFunction(ctx, value)) return data_clone_error(ctx, "A function");
    JSValue result = clone_object(ctx, value, memory);
    if (JS_IsException(result) || memory_find(memory, value)) return result;
    if (memory_add(ctx, memory, value, result) == 0) return result;
    JS_FreeValue(ctx, result);
    return JS_EXCEPTION;
}

/* ---- structuredClone(value, options) ---- */

/* Returns 0 if a value is a detached buffer or no transferable, with an exception. */
static int check_transferable(JSContext *ctx, JSValueConst value) {
    int detached = JS_IsArrayBuffer(value) ? get_flag(ctx, intrinsics.buffer_detached, value) : 1;
    if (detached > 0) data_clone_error(ctx, "A value in the transfer list");
    return detached == 0;
}

typedef struct { JSValue *values; int count; } TransferList;

static int add_transfer(JSContext *ctx, JSValueConst item, void *opaque) {
    TransferList *list = opaque;
    /* sequence<object> */
    if (!JS_IsObject(item)) {
        JS_ThrowTypeError(ctx, "A value in the transfer list is not an object");
        return -1;
    }
    JSValue *values = js_realloc(ctx, list->values, (size_t)(list->count + 1) * sizeof(*values));
    if (!values) return -1;
    list->values = values;
    values[list->count++] = JS_DupValue(ctx, item);
    return 0;
}

static int get_transfer_list(JSContext *ctx, JSValueConst options, TransferList *list) {
    if (JS_IsUndefined(options) || JS_IsNull(options)) return 0;
    if (!JS_IsObject(options)) {
        JS_ThrowTypeError(ctx, "Options is not an object");
        return -1;
    }
    JSValue transfer = JS_GetPropertyStr(ctx, options, "transfer");
    if (JS_IsException(transfer)) return -1;
    int status = JS_IsUndefined(transfer) ? 0
        : webidl_convert_sequence(ctx, transfer, add_transfer, list);
    JS_FreeValue(ctx, transfer);
    return status;
}

static JSValue js_structured_clone(JSContext *ctx, JSValueConst this_val, int argc,
                                   JSValueConst *argv) {
    if (webidl_require_arguments(ctx, argc, 1) < 0) return JS_EXCEPTION;
    Memory memory = { 0 };
    TransferList list = { 0 };
    JSValue result = JS_EXCEPTION;
    if (argc > 1 && get_transfer_list(ctx, argv[1], &list) < 0) goto done;
    for (int i = 0; i < list.count; i++) {
        if (!check_transferable(ctx, list.values[i])) goto done;
        for (int j = 0; j < i; j++) {
            if (JS_VALUE_GET_PTR(list.values[i]) != JS_VALUE_GET_PTR(list.values[j])) continue;
            data_clone_error(ctx, "A duplicate value in the transfer list");
            goto done;
        }
    }
    result = clone_value(ctx, argv[0], &memory);
    if (JS_IsException(result)) goto done;
    /* Cloning can run getters, so check again before detaching anything. */
    int transferable = 1;
    for (int i = 0; i < list.count && transferable; i++)
        transferable = check_transferable(ctx, list.values[i]);
    if (transferable) {
        for (int i = 0; i < list.count; i++) JS_DetachArrayBuffer(ctx, list.values[i]);
    } else {
        JS_FreeValue(ctx, result);
        result = JS_EXCEPTION;
    }
done:
    for (int i = 0; i < list.count; i++) JS_FreeValue(ctx, list.values[i]);
    js_free(ctx, list.values);
    memory_free(ctx, &memory);
    return result;
}

/* ---- Extension entry point ---- */

__attribute__((visibility("default")))
int qjs_ext_structured_clone_init(JSContext *ctx, JSRuntime *rt) {
    webidl_init(ctx);
    capture_intrinsics(ctx);
    JSValue global = JS_GetGlobalObject(ctx);
    JS_DefinePropertyValueStr(ctx, global, "structuredClone",
                              JS_NewCFunction(ctx, js_structured_clone, "structuredClone", 1),
                              JS_PROP_C_W_E);
    JS_FreeValue(ctx, global);
    return 0;
}
