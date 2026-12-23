/*
 * Web IDL conversions and classes shared by the native extensions.
 * https://webidl.spec.whatwg.org/
 *
 * Functions that return int signal failure with -1 and a pending exception.
 */
#ifndef QUICKJS_WASI_EXTENSION_WEBIDL_H
#define QUICKJS_WASI_EXTENSION_WEBIDL_H

#include "intrinsics.h"
#include <string.h>

static JSAtom webidl_iterator_atom;
static JSAtom webidl_to_string_tag_atom;

/* Call from the extension's init function before anything else here. */
static inline void webidl_init(JSContext *ctx) {
    JSValue symbol = ext_capture_global(ctx, "Symbol");
    JSValue iterator = JS_GetPropertyStr(ctx, symbol, "iterator");
    JSValue tag = JS_GetPropertyStr(ctx, symbol, "toStringTag");
    webidl_iterator_atom = JS_ValueToAtom(ctx, iterator);
    webidl_to_string_tag_atom = JS_ValueToAtom(ctx, tag);
    JS_FreeValue(ctx, tag);
    JS_FreeValue(ctx, iterator);
    JS_FreeValue(ctx, symbol);
}

/* ---- Conversions ---- */

/* USVString. Free with JS_FreeCString. */
static inline const char *webidl_to_usvstring(JSContext *ctx, JSValueConst value, size_t *size) {
    const char *string = JS_ToCStringLen(ctx, size, value);
    if (!string) return NULL;
    /* A lone surrogate is encoded as ED A0..BF xx. U+FFFD has the same size, so
     * replace it in place. The buffer is only shared with the guest's string if
     * that is pure ASCII, and then nothing is written. */
    uint8_t *bytes = (uint8_t *)string;
    for (size_t i = 0; i + 2 < *size; i++) {
        if (bytes[i] == 0xed && bytes[i + 1] >= 0xa0) {
            bytes[i] = 0xef;
            bytes[i + 1] = 0xbf;
            bytes[i + 2] = 0xbd;
        }
    }
    return string;
}

/* ByteString, encoded as UTF-8. Free with JS_FreeCString. */
static inline const char *webidl_to_bytestring(JSContext *ctx, JSValueConst value, size_t *size) {
    const char *string = JS_ToCStringLen(ctx, size, value);
    if (!string) return NULL;
    for (size_t i = 0; i < *size; i++) {
        /* U+0100 and above start with C4 or higher. */
        if ((uint8_t)string[i] < 0xc4) continue;
        JS_FreeCString(ctx, string);
        JS_ThrowTypeError(ctx, "Cannot convert a string with a character above U+00FF to bytes");
        return NULL;
    }
    return string;
}

typedef int WebIDLItemCallback(JSContext *ctx, JSValueConst item, void *opaque);

/* Convert an iterable whose @@iterator method has already been read. */
static inline int webidl_iterate(JSContext *ctx, JSValueConst value, JSValueConst method,
                                 WebIDLItemCallback *callback, void *opaque) {
    JSValue iterator = JS_Call(ctx, method, value, 0, NULL);
    if (JS_IsException(iterator)) return -1;
    int status = -1;
    JSValue next = JS_UNDEFINED;
    if (!JS_IsObject(iterator)) {
        JS_ThrowTypeError(ctx, "Iterator is not an object");
        goto done;
    }
    next = JS_GetPropertyStr(ctx, iterator, "next");
    if (JS_IsException(next)) goto done;
    for (;;) {
        JSValue result = JS_Call(ctx, next, iterator, 0, NULL);
        if (JS_IsException(result)) goto done;
        if (!JS_IsObject(result)) {
            JS_FreeValue(ctx, result);
            JS_ThrowTypeError(ctx, "Iterator result is not an object");
            goto done;
        }
        JSValue is_done = JS_GetPropertyStr(ctx, result, "done");
        int finished = JS_IsException(is_done) ? -1 : JS_ToBool(ctx, is_done);
        JS_FreeValue(ctx, is_done);
        JSValue item = finished == 0 ? JS_GetPropertyStr(ctx, result, "value") : JS_UNDEFINED;
        JS_FreeValue(ctx, result);
        if (finished != 0) {
            status = finished < 0 ? -1 : 0;
            goto done;
        }
        int item_status = JS_IsException(item) ? -1 : callback(ctx, item, opaque);
        JS_FreeValue(ctx, item);
        if (item_status < 0) goto done;
    }
done:
    JS_FreeValue(ctx, next);
    JS_FreeValue(ctx, iterator);
    return status;
}

/* sequence<T> */
static inline int webidl_convert_sequence(JSContext *ctx, JSValueConst value,
                                          WebIDLItemCallback *callback, void *opaque) {
    JSValue method = JS_IsObject(value) ? JS_GetProperty(ctx, value, webidl_iterator_atom)
                                        : JS_UNDEFINED;
    if (JS_IsException(method)) return -1;
    int status = -1;
    if (JS_IsFunction(ctx, method)) status = webidl_iterate(ctx, value, method, callback, opaque);
    else JS_ThrowTypeError(ctx, "Value is not a sequence");
    JS_FreeValue(ctx, method);
    return status;
}

/* Either webidl_to_usvstring or webidl_to_bytestring */
typedef const char *WebIDLStringConverter(JSContext *ctx, JSValueConst value, size_t *size);

typedef struct { const char *strings[2]; size_t sizes[2]; } WebIDLPair;

typedef struct {
    WebIDLStringConverter *convert;
    WebIDLPair *pairs;
    uint32_t count, capacity;
    int item_count; /* items in the inner sequence being converted */
} WebIDLPairs;

static inline void webidl_free_pairs(JSContext *ctx, WebIDLPairs *list) {
    for (uint32_t i = 0; i < list->count; i++)
        for (int j = 0; j < 2; j++) JS_FreeCString(ctx, list->pairs[i].strings[j]);
    js_free(ctx, list->pairs);
}

/* Add a pair without strings, which webidl_free_pairs() accepts. */
static inline int webidl_add_pair(JSContext *ctx, WebIDLPairs *list) {
    if (list->count == list->capacity) {
        uint32_t capacity = list->capacity ? list->capacity * 2 : 8;
        WebIDLPair *pairs = js_realloc(ctx, list->pairs, capacity * sizeof(*pairs));
        if (!pairs) return -1;
        list->pairs = pairs;
        list->capacity = capacity;
    }
    memset(&list->pairs[list->count++], 0, sizeof(WebIDLPair));
    return 0;
}

static inline int webidl_convert_pair_item(JSContext *ctx, JSValueConst item, void *opaque) {
    WebIDLPairs *list = opaque;
    size_t size;
    const char *string = list->convert(ctx, item, &size);
    if (!string) return -1;
    if (list->item_count < 2) {
        list->pairs[list->count - 1].strings[list->item_count] = string;
        list->pairs[list->count - 1].sizes[list->item_count] = size;
        list->item_count++;
        return 0;
    }
    JS_FreeCString(ctx, string);
    list->item_count = 3;
    return 0;
}

static inline int webidl_convert_pair(JSContext *ctx, JSValueConst item, void *opaque) {
    WebIDLPairs *list = opaque;
    list->item_count = 0;
    if (webidl_add_pair(ctx, list) < 0 ||
        webidl_convert_sequence(ctx, item, webidl_convert_pair_item, list) < 0)
        return -1;
    if (list->item_count == 2) return 0;
    JS_ThrowTypeError(ctx, "Each pair must have a name and a value");
    return -1;
}

static inline int webidl_convert_record_entry(JSContext *ctx, JSValueConst value, JSAtom atom,
                                              WebIDLPairs *list) {
    JSPropertyDescriptor desc;
    int found = JS_GetOwnProperty(ctx, &desc, value, atom);
    if (found <= 0) return found;
    JS_FreeValue(ctx, desc.value);
    if (desc.flags & JS_PROP_GETSET) {
        JS_FreeValue(ctx, desc.getter);
        JS_FreeValue(ctx, desc.setter);
    }
    if (!(desc.flags & JS_PROP_ENUMERABLE)) return 0;

    if (webidl_add_pair(ctx, list) < 0) return -1;
    WebIDLPair *pair = &list->pairs[list->count - 1];
    JSValue name = JS_AtomToValue(ctx, atom); /* converting a symbol throws */
    pair->strings[0] = list->convert(ctx, name, &pair->sizes[0]);
    JS_FreeValue(ctx, name);
    if (!pair->strings[0]) return -1;
    JSValue item = JS_GetProperty(ctx, value, atom);
    if (JS_IsException(item)) return -1;
    pair->strings[1] = list->convert(ctx, item, &pair->sizes[1]);
    JS_FreeValue(ctx, item);
    if (!pair->strings[1]) return -1;

    /* Names that only differed in lone surrogates are now equal. The last
     * value wins, in the position of the first. */
    if (!memchr(pair->strings[0], 0xef, pair->sizes[0])) return 0; /* no U+FFFD */
    for (uint32_t i = 0; i + 1 < list->count; i++) {
        WebIDLPair *other = &list->pairs[i];
        if (other->sizes[0] != pair->sizes[0] ||
            memcmp(other->strings[0], pair->strings[0], pair->sizes[0]) != 0)
            continue;
        JS_FreeCString(ctx, other->strings[0]);
        JS_FreeCString(ctx, other->strings[1]);
        *other = *pair;
        list->count--;
        break;
    }
    return 0;
}

/* (sequence<sequence<T>> or record<T, T>). Set list->convert, and call
 * webidl_free_pairs() even on failure. */
static inline int webidl_convert_pairs(JSContext *ctx, JSValueConst value, WebIDLPairs *list) {
    if (!JS_IsObject(value)) {
        JS_ThrowTypeError(ctx, "Value is not an object");
        return -1;
    }
    JSValue method = JS_GetProperty(ctx, value, webidl_iterator_atom);
    if (JS_IsException(method)) return -1;
    if (!JS_IsUndefined(method) && !JS_IsNull(method)) {
        int status = -1;
        if (JS_IsFunction(ctx, method))
            status = webidl_iterate(ctx, value, method, webidl_convert_pair, list);
        else
            JS_ThrowTypeError(ctx, "Symbol.iterator is not a function");
        JS_FreeValue(ctx, method);
        return status;
    }

    JSPropertyEnum *keys;
    uint32_t count;
    if (JS_GetOwnPropertyNames(ctx, &keys, &count, value,
                               JS_GPN_STRING_MASK | JS_GPN_SYMBOL_MASK) < 0)
        return -1;
    int status = 0;
    for (uint32_t i = 0; i < count && status == 0; i++)
        status = webidl_convert_record_entry(ctx, value, keys[i].atom, list);
    JS_FreePropertyEnum(ctx, keys, count);
    return status;
}

/* ---- Classes ---- */

/* Methods and attributes are enumerable. */
#define WEBIDL_METHOD(name, length, func) JS_CFUNC_DEF2(name, length, func, JS_PROP_C_W_E)
#define WEBIDL_METHOD_MAGIC(name, length, method, magic) \
    { name, JS_PROP_C_W_E, JS_DEF_CFUNC, magic, \
      { .func = { length, JS_CFUNC_generic_magic, { .generic_magic = method } } } }
#define WEBIDL_ATTRIBUTE(name, getter, setter) \
    JS_CGETSET_DEF2(name, getter, setter, JS_PROP_CONFIGURABLE | JS_PROP_ENUMERABLE)
#define WEBIDL_ATTRIBUTE_MAGIC(name, getter, setter, magic) \
    JS_CGETSET_MAGIC_DEF2(name, getter, setter, magic, JS_PROP_CONFIGURABLE | JS_PROP_ENUMERABLE)

/* Returns 0, or -1 with a TypeError if there are too few arguments. */
static inline int webidl_require_arguments(JSContext *ctx, int argc, int required) {
    if (argc >= required) return 0;
    JS_ThrowTypeError(ctx, "%d argument%s required, but only %d present", required,
                      required == 1 ? "" : "s", argc);
    return -1;
}

static inline void webidl_set_to_string_tag(JSContext *ctx, JSValueConst proto, const char *name) {
    JS_DefinePropertyValue(ctx, proto, webidl_to_string_tag_atom, JS_NewString(ctx, name),
                           JS_PROP_CONFIGURABLE);
}

/* Create an interface's constructor and prototype and expose it as a global.
 * Returns the constructor, which the caller must free. */
static inline JSValue webidl_define_interface(JSContext *ctx, JSClassID class_id, const char *name,
                                              JSCFunction *constructor, int length,
                                              const JSCFunctionListEntry *funcs, int count) {
    JSValue proto = JS_NewObject(ctx);
    JS_SetPropertyFunctionList(ctx, proto, funcs, count);
    webidl_set_to_string_tag(ctx, proto, name);
    JSValue ctor = JS_NewCFunction2(ctx, constructor, name, length, JS_CFUNC_constructor, 0);
    JS_DefinePropertyValueStr(ctx, proto, "constructor", JS_DupValue(ctx, ctor),
                              JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE);
    JS_DefinePropertyValueStr(ctx, ctor, "prototype", JS_DupValue(ctx, proto), 0);
    JSValue global = JS_GetGlobalObject(ctx);
    JS_DefinePropertyValueStr(ctx, global, name, JS_DupValue(ctx, ctor),
                              JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE);
    JS_FreeValue(ctx, global);
    JS_SetClassProto(ctx, class_id, proto);
    return ctor;
}

/* Internally create a new object for a constructor. The opaque value is not set. */
static inline JSValue webidl_new_object(JSContext *ctx, JSValueConst new_target,
                                        JSClassID class_id) {
    JSValue proto = JS_IsUndefined(new_target) ? JS_UNDEFINED
                                               : JS_GetPropertyStr(ctx, new_target, "prototype");
    if (JS_IsException(proto)) return proto;
    if (!JS_IsObject(proto)) {
        JS_FreeValue(ctx, proto);
        proto = JS_GetClassProto(ctx, class_id);
    }
    JSValue obj = JS_NewObjectProtoClass(ctx, proto, class_id);
    JS_FreeValue(ctx, proto);
    return obj;
}

/* ---- iterable<name, value> (at most one per extension) ---- */

/* Get the pair at `index`. Returns 1, 0 if there is none, or -1 on exception. */
typedef int WebIDLPairAt(JSContext *ctx, JSValueConst target, uint32_t index, JSValue *name,
                         JSValue *value);

enum { WEBIDL_ENTRIES, WEBIDL_KEYS, WEBIDL_VALUES };

typedef struct { JSValue target; int kind; uint32_t index; } WebIDLIterator;

static JSClassID webidl_iterator_class_id;
static JSClassID webidl_iterable_class_id;
static WebIDLPairAt *webidl_pair_at;

static inline void webidl_iterator_finalizer(JSRuntime *rt, JSValue val) {
    WebIDLIterator *it = JS_GetOpaque(val, webidl_iterator_class_id);
    if (!it) return;
    JS_FreeValueRT(rt, it->target);
    js_free_rt(rt, it);
}

static inline void webidl_iterator_mark(JSRuntime *rt, JSValueConst val, JS_MarkFunc *mark_func) {
    WebIDLIterator *it = JS_GetOpaque(val, webidl_iterator_class_id);
    if (it) JS_MarkValue(rt, it->target, mark_func);
}

static inline JSValue webidl_new_pair(JSContext *ctx, JSValue name, JSValue value) {
    JSValue pair = JS_NewArray(ctx);
    if (JS_IsException(pair)) {
        JS_FreeValue(ctx, name);
        JS_FreeValue(ctx, value);
        return pair;
    }
    JS_DefinePropertyValueUint32(ctx, pair, 0, name, JS_PROP_C_W_E);
    JS_DefinePropertyValueUint32(ctx, pair, 1, value, JS_PROP_C_W_E);
    return pair;
}

/* The iterator is live: it reads the current pairs on every call. */
static inline JSValue webidl_iterator_next(JSContext *ctx, JSValueConst this_val, int argc,
                                           JSValueConst *argv) {
    WebIDLIterator *it = JS_GetOpaque2(ctx, this_val, webidl_iterator_class_id);
    if (!it) return JS_EXCEPTION;
    JSValue name, value, item = JS_UNDEFINED;
    int found = webidl_pair_at(ctx, it->target, it->index, &name, &value);
    if (found < 0) return JS_EXCEPTION;
    if (found) {
        it->index++;
        if (it->kind == WEBIDL_ENTRIES) {
            item = webidl_new_pair(ctx, name, value);
            if (JS_IsException(item)) return item;
        } else {
            item = it->kind == WEBIDL_KEYS ? name : value;
            JS_FreeValue(ctx, it->kind == WEBIDL_KEYS ? value : name);
        }
    }
    JSValue result = JS_NewObject(ctx);
    if (JS_IsException(result)) {
        JS_FreeValue(ctx, item);
        return result;
    }
    JS_DefinePropertyValueStr(ctx, result, "value", item, JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, result, "done", JS_NewBool(ctx, !found), JS_PROP_C_W_E);
    return result;
}

/* entries(), keys() and values(), selected by `kind` */
static inline JSValue webidl_new_iterator(JSContext *ctx, JSValueConst this_val, int argc,
                                          JSValueConst *argv, int kind) {
    if (!JS_GetOpaque2(ctx, this_val, webidl_iterable_class_id)) return JS_EXCEPTION;
    WebIDLIterator *it = js_mallocz(ctx, sizeof(*it));
    if (!it) return JS_EXCEPTION;
    JSValue obj = webidl_new_object(ctx, JS_UNDEFINED, webidl_iterator_class_id);
    if (JS_IsException(obj)) {
        js_free(ctx, it);
        return obj;
    }
    it->target = JS_DupValue(ctx, this_val);
    it->kind = kind;
    JS_SetOpaque(obj, it);
    return obj;
}

static inline JSValue webidl_for_each(JSContext *ctx, JSValueConst this_val, int argc,
                                      JSValueConst *argv) {
    if (!JS_GetOpaque2(ctx, this_val, webidl_iterable_class_id) ||
        webidl_require_arguments(ctx, argc, 1) < 0)
        return JS_EXCEPTION;
    if (!JS_IsFunction(ctx, argv[0])) return JS_ThrowTypeError(ctx, "Callback is not a function");
    JSValue name, value;
    int found;
    for (uint32_t i = 0; (found = webidl_pair_at(ctx, this_val, i, &name, &value)) > 0; i++) {
        JSValueConst args[3] = { value, name, this_val };
        JSValue result = JS_Call(ctx, argv[0], argc > 1 ? argv[1] : JS_UNDEFINED, 3, args);
        JS_FreeValue(ctx, name);
        JS_FreeValue(ctx, value);
        if (JS_IsException(result)) return result;
        JS_FreeValue(ctx, result);
    }
    return found < 0 ? JS_EXCEPTION : JS_UNDEFINED;
}

/* Compact checkpoints store [target, kind, index]. */
static inline JSValue webidl_iterator_write(JSContext *ctx, JSValueConst obj) {
    WebIDLIterator *it = JS_GetOpaque2(ctx, obj, webidl_iterator_class_id);
    if (!it) return JS_EXCEPTION;
    JSValue state = JS_NewArray(ctx);
    if (JS_IsException(state)) return state;
    JS_DefinePropertyValueUint32(ctx, state, 0, JS_DupValue(ctx, it->target), JS_PROP_C_W_E);
    JS_DefinePropertyValueUint32(ctx, state, 1, JS_NewInt32(ctx, it->kind), JS_PROP_C_W_E);
    JS_DefinePropertyValueUint32(ctx, state, 2, JS_NewUint32(ctx, it->index), JS_PROP_C_W_E);
    return state;
}

static inline int webidl_iterator_read(JSContext *ctx, JSValueConst obj, JSValueConst state) {
    JSValue target = JS_IsArray(state) ? JS_GetPropertyUint32(ctx, state, 0) : JS_UNDEFINED;
    JSValue kind = JS_IsArray(state) ? JS_GetPropertyUint32(ctx, state, 1) : JS_UNDEFINED;
    JSValue index = JS_IsArray(state) ? JS_GetPropertyUint32(ctx, state, 2) : JS_UNDEFINED;
    int32_t kind_value = -1;
    uint32_t index_value = 0;
    WebIDLIterator *it = NULL;
    if (JS_GetClassID(target) == webidl_iterable_class_id && JS_IsNumber(kind) &&
        JS_IsNumber(index) && JS_ToInt32(ctx, &kind_value, kind) == 0 &&
        JS_ToUint32(ctx, &index_value, index) == 0 && kind_value >= WEBIDL_ENTRIES &&
        kind_value <= WEBIDL_VALUES)
        it = js_mallocz(ctx, sizeof(*it));
    else
        JS_ThrowTypeError(ctx, "invalid iterator checkpoint");
    if (it) {
        it->target = JS_DupValue(ctx, target);
        it->kind = kind_value;
        it->index = index_value;
        JS_SetOpaque(obj, it);
    }
    JS_FreeValue(ctx, target);
    JS_FreeValue(ctx, kind);
    JS_FreeValue(ctx, index);
    return it ? 0 : -1;
}

/* Add the iterable members to the prototype of `class_id`. `name` is the
 * class name of its iterators, such as "Headers Iterator". */
static inline int webidl_define_iterable(JSContext *ctx, JSRuntime *rt, JSClassID class_id,
                                         const char *name, const char *checkpoint_name,
                                         WebIDLPairAt *pair_at) {
    static const JSCFunctionListEntry iterable_funcs[] = {
        WEBIDL_METHOD_MAGIC("entries", 0, webidl_new_iterator, WEBIDL_ENTRIES),
        WEBIDL_METHOD_MAGIC("keys", 0, webidl_new_iterator, WEBIDL_KEYS),
        WEBIDL_METHOD_MAGIC("values", 0, webidl_new_iterator, WEBIDL_VALUES),
        WEBIDL_METHOD("forEach", 1, webidl_for_each),
    };
    static const JSCFunctionListEntry iterator_funcs[] = {
        WEBIDL_METHOD("next", 0, webidl_iterator_next),
    };
    JSClassDef def = { name, .finalizer = webidl_iterator_finalizer,
                       .gc_mark = webidl_iterator_mark };
    webidl_iterable_class_id = class_id;
    webidl_pair_at = pair_at;
    QJS_EXTENSION_NEW_CLASS_ID(rt, &webidl_iterator_class_id);
    if (JS_NewClass(rt, webidl_iterator_class_id, &def) < 0 ||
        JS_RegisterContinuationClass(ctx, checkpoint_name, webidl_iterator_class_id,
                                     webidl_iterator_write, webidl_iterator_read) < 0)
        return -1;

    JSValue proto = JS_GetClassProto(ctx, class_id);
    JS_SetPropertyFunctionList(ctx, proto, iterable_funcs,
                               sizeof(iterable_funcs) / sizeof(iterable_funcs[0]));
    JS_DefinePropertyValue(ctx, proto, webidl_iterator_atom,
                           JS_GetPropertyStr(ctx, proto, "entries"),
                           JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE);
    JS_FreeValue(ctx, proto);

    /* The prototype of array iterators inherits from %Iterator.prototype%. */
    JSValue array = JS_NewArray(ctx);
    JSValue values = ext_capture_method(ctx, "Array", "values");
    JSValue array_iterator = JS_Call(ctx, values, array, 0, NULL);
    JSValue array_iterator_proto = JS_GetPrototype(ctx, array_iterator);
    JSValue iterator_proto = JS_GetPrototype(ctx, array_iterator_proto);
    proto = JS_NewObjectProto(ctx, iterator_proto);
    JS_SetPropertyFunctionList(ctx, proto, iterator_funcs, 1);
    webidl_set_to_string_tag(ctx, proto, name);
    JS_SetClassProto(ctx, webidl_iterator_class_id, proto);
    JS_FreeValue(ctx, iterator_proto);
    JS_FreeValue(ctx, array_iterator_proto);
    JS_FreeValue(ctx, array_iterator);
    JS_FreeValue(ctx, values);
    JS_FreeValue(ctx, array);
    return 0;
}

#endif
