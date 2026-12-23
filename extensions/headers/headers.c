/*
 * QuickJS Extension: Headers
 *
 * Implements the Headers class from the Fetch Standard:
 * https://fetch.spec.whatwg.org/#headers-class
 *
 * Compiled as a WASM shared library (.so) that links against the QuickJS C API
 * exported by the main quickjs.wasm module. The guard is always "none", since
 * there are no Request or Response objects.
 */

#include "../webidl.h"
#include <string.h>

#define countof(x) (sizeof(x) / sizeof((x)[0]))

static JSClassID js_headers_class_id;

/*
 * The header list, kept in the form that iteration needs ("sort and combine"):
 * names are lowercase and sorted, and values with the same name are joined as
 * they are added. Only Set-Cookie can have several entries, in insertion order.
 * Nothing else in the API can tell this from the list in the standard.
 */
typedef struct {
    char *name;
    char *value; /* UTF-8, with code points up to U+00FF */
    uint32_t name_size, value_size, value_capacity;
} Header;

typedef struct {
    Header *entries;
    uint32_t count, capacity;
} HeaderList;

/* ---- Header list ---- */

static void free_header(JSRuntime *rt, Header *header) {
    js_free_rt(rt, header->name);
    js_free_rt(rt, header->value);
}

static int compare_names(const Header *header, const char *name, size_t size) {
    size_t common = header->name_size < size ? header->name_size : size;
    int order = memcmp(header->name, name, common);
    return order ? order : (header->name_size > size) - (header->name_size < size);
}

/* The index of the first entry whose name is not before `name` */
static uint32_t find_header(const HeaderList *list, const char *name, size_t size) {
    uint32_t low = 0, high = list->count;
    while (low < high) {
        uint32_t middle = low + (high - low) / 2;
        if (compare_names(&list->entries[middle], name, size) < 0) low = middle + 1;
        else high = middle;
    }
    return low;
}

/* The end of the entries named `name` that start at `index` */
static uint32_t find_end(const HeaderList *list, uint32_t index, const char *name, size_t size) {
    while (index < list->count && compare_names(&list->entries[index], name, size) == 0) index++;
    return index;
}

static void remove_headers(JSContext *ctx, HeaderList *list, uint32_t start, uint32_t end) {
    for (uint32_t i = start; i < end; i++) free_header(JS_GetRuntime(ctx), &list->entries[i]);
    memmove(&list->entries[start], &list->entries[end],
            (list->count - end) * sizeof(*list->entries));
    list->count -= end - start;
}

/* Write `size` bytes at `offset` of the value, and end it there. */
static int write_value(JSContext *ctx, Header *header, uint32_t offset, const char *data,
                       size_t size) {
    size_t needed = (size_t)offset + size;
    if (needed > header->value_capacity || !header->value) {
        /* Grow by half only when appending, since most values never change. */
        size_t capacity = offset ? needed + needed / 2 : needed;
        char *value = js_realloc(ctx, header->value, capacity ? capacity : 1);
        if (!value) return -1;
        header->value = value;
        header->value_capacity = capacity;
    }
    memcpy(header->value + offset, data, size);
    header->value_size = needed;
    return 0;
}

static int insert_header(JSContext *ctx, HeaderList *list, uint32_t index, const char *name,
                         size_t name_size, const char *value, size_t value_size) {
    if (list->count == list->capacity) {
        uint32_t capacity = list->capacity ? list->capacity * 2 : 8;
        Header *entries = js_realloc(ctx, list->entries, capacity * sizeof(*entries));
        if (!entries) return -1;
        list->entries = entries;
        list->capacity = capacity;
    }
    Header header = { .name = js_malloc(ctx, name_size), .name_size = name_size };
    if (!header.name) return -1;
    memcpy(header.name, name, name_size);
    if (write_value(ctx, &header, 0, value, value_size) < 0) {
        js_free(ctx, header.name);
        return -1;
    }
    memmove(&list->entries[index + 1], &list->entries[index],
            (list->count - index) * sizeof(*list->entries));
    list->entries[index] = header;
    list->count++;
    return 0;
}

static int is_set_cookie(const char *name, size_t size) {
    return size == 10 && memcmp(name, "set-cookie", 10) == 0;
}

static int append_header(JSContext *ctx, HeaderList *list, const char *name, size_t name_size,
                         const char *value, size_t value_size) {
    uint32_t index = find_header(list, name, name_size);
    if (is_set_cookie(name, name_size))
        index = find_end(list, index, name, name_size);
    else if (index < list->count && compare_names(&list->entries[index], name, name_size) == 0) {
        Header *header = &list->entries[index];
        uint32_t size = header->value_size;
        if (write_value(ctx, header, size, ", ", 2) < 0) return -1;
        if (write_value(ctx, header, size + 2, value, value_size) == 0) return 0;
        header->value_size = size;
        return -1;
    }
    return insert_header(ctx, list, index, name, name_size, value, value_size);
}

/* ---- Names and values ---- */

/* Lowercase a name. Returns NULL with a TypeError if it is not a field-name
 * token (RFC 9110, 5.6.2). Free with js_free. */
static char *normalize_name(JSContext *ctx, const char *name, size_t size) {
    int valid = size > 0;
    for (size_t i = 0; i < size && valid; i++)
        valid = name[i] > 0x20 && name[i] < 0x7f && !strchr("\"(),/:;<=>?@[\\]{}", name[i]);
    if (!valid) {
        JS_ThrowTypeError(ctx, "Invalid header name");
        return NULL;
    }
    char *result = js_malloc(ctx, size);
    for (size_t i = 0; i < size && result; i++)
        result[i] = name[i] >= 'A' && name[i] <= 'Z' ? name[i] + 32 : name[i];
    return result;
}

static int is_http_whitespace(char c) {
    return c == '\t' || c == '\n' || c == '\r' || c == ' ';
}

/* Strip whitespace from both ends. Returns -1 with a TypeError if invalid. */
static int normalize_value(JSContext *ctx, const char **value, size_t *size) {
    while (*size > 0 && is_http_whitespace(**value)) {
        (*value)++;
        (*size)--;
    }
    while (*size > 0 && is_http_whitespace((*value)[*size - 1])) (*size)--;
    if (!memchr(*value, '\0', *size) && !memchr(*value, '\n', *size) &&
        !memchr(*value, '\r', *size))
        return 0;
    JS_ThrowTypeError(ctx, "Invalid header value");
    return -1;
}

/* ---- Headers ---- */

static void js_headers_finalizer(JSRuntime *rt, JSValue val) {
    HeaderList *list = JS_GetOpaque(val, js_headers_class_id);
    if (!list) return;
    for (uint32_t i = 0; i < list->count; i++) free_header(rt, &list->entries[i]);
    js_free_rt(rt, list->entries);
    js_free_rt(rt, list);
}

static JSClassDef js_headers_class = {
    "Headers",
    .finalizer = js_headers_finalizer,
};

enum { HEADERS_APPEND, HEADERS_DELETE, HEADERS_GET, HEADERS_HAS, HEADERS_SET };

/* `value` is only used to append and set. */
static JSValue headers_operation(JSContext *ctx, HeaderList *list, int operation,
                                 const char *name, size_t size, const char *value,
                                 size_t value_size) {
    if (value && normalize_value(ctx, &value, &value_size) < 0) return JS_EXCEPTION;
    char *key = normalize_name(ctx, name, size);
    if (!key) return JS_EXCEPTION;
    uint32_t index = find_header(list, key, size), end = find_end(list, index, key, size);
    JSValue result = JS_UNDEFINED;
    switch (operation) {
    case HEADERS_APPEND:
        if (append_header(ctx, list, key, size, value, value_size) < 0) result = JS_EXCEPTION;
        break;
    case HEADERS_SET:
        if (index == end) {
            if (insert_header(ctx, list, index, key, size, value, value_size) < 0)
                result = JS_EXCEPTION;
        } else if (write_value(ctx, &list->entries[index], 0, value, value_size) < 0) {
            result = JS_EXCEPTION;
        } else {
            remove_headers(ctx, list, index + 1, end);
        }
        break;
    case HEADERS_DELETE:
        remove_headers(ctx, list, index, end);
        break;
    case HEADERS_HAS:
        result = JS_NewBool(ctx, index < end);
        break;
    case HEADERS_GET: {
        if (index == end) {
            result = JS_NULL;
            break;
        }
        if (index + 1 == end) {
            result = JS_NewStringLen(ctx, list->entries[index].value,
                                     list->entries[index].value_size);
            break;
        }
        /* Several Set-Cookie headers */
        size_t total = 0;
        for (uint32_t i = index; i < end; i++) total += list->entries[i].value_size + 2;
        char *joined = js_malloc(ctx, total), *p = joined;
        for (uint32_t i = index; i < end && joined; i++) {
            memcpy(p, list->entries[i].value, list->entries[i].value_size);
            p += list->entries[i].value_size;
            memcpy(p, ", ", 2);
            p += 2;
        }
        result = joined ? JS_NewStringLen(ctx, joined, total - 2) : JS_EXCEPTION;
        js_free(ctx, joined);
        break;
    }
    }
    js_free(ctx, key);
    return result;
}

static JSValue js_headers_method(JSContext *ctx, JSValueConst this_val, int argc,
                                 JSValueConst *argv, int operation) {
    HeaderList *list = JS_GetOpaque2(ctx, this_val, js_headers_class_id);
    int takes_value = operation == HEADERS_APPEND || operation == HEADERS_SET;
    if (!list || webidl_require_arguments(ctx, argc, takes_value ? 2 : 1) < 0) return JS_EXCEPTION;
    size_t name_size, value_size = 0;
    const char *name = webidl_to_bytestring(ctx, argv[0], &name_size);
    if (!name) return JS_EXCEPTION;
    const char *value = takes_value ? webidl_to_bytestring(ctx, argv[1], &value_size) : NULL;
    JSValue result = takes_value && !value ? JS_EXCEPTION
        : headers_operation(ctx, list, operation, name, name_size, value, value_size);
    JS_FreeCString(ctx, name);
    JS_FreeCString(ctx, value);
    return result;
}

static JSValue js_headers_getSetCookie(JSContext *ctx, JSValueConst this_val, int argc,
                                       JSValueConst *argv) {
    HeaderList *list = JS_GetOpaque2(ctx, this_val, js_headers_class_id);
    if (!list) return JS_EXCEPTION;
    JSValue result = JS_NewArray(ctx);
    uint32_t start = find_header(list, "set-cookie", 10);
    uint32_t end = find_end(list, start, "set-cookie", 10);
    for (uint32_t i = start; i < end && !JS_IsException(result); i++)
        JS_DefinePropertyValueUint32(ctx, result, i - start,
                                     JS_NewStringLen(ctx, list->entries[i].value,
                                                     list->entries[i].value_size),
                                     JS_PROP_C_W_E);
    return result;
}

static int headers_pair_at(JSContext *ctx, JSValueConst target, uint32_t index, JSValue *name,
                           JSValue *value) {
    const HeaderList *list = JS_GetOpaque(target, js_headers_class_id);
    if (index >= list->count) return 0;
    const Header *header = &list->entries[index];
    *name = JS_NewStringLen(ctx, header->name, header->name_size);
    *value = JS_NewStringLen(ctx, header->value, header->value_size);
    if (!JS_IsException(*name) && !JS_IsException(*value)) return 1;
    JS_FreeValue(ctx, *name);
    JS_FreeValue(ctx, *value);
    return -1;
}

static JSValue js_headers_constructor(JSContext *ctx, JSValueConst new_target, int argc,
                                      JSValueConst *argv) {
    WebIDLPairs init = { webidl_to_bytestring };
    JSValue obj = JS_EXCEPTION;
    if (argc > 0 && !JS_IsUndefined(argv[0]) && webidl_convert_pairs(ctx, argv[0], &init) < 0)
        goto done;
    obj = webidl_new_object(ctx, new_target, js_headers_class_id);
    if (JS_IsException(obj)) goto done;
    HeaderList *list = js_mallocz(ctx, sizeof(*list));
    JSValue result = list ? JS_UNDEFINED : JS_EXCEPTION;
    if (list) JS_SetOpaque(obj, list);
    for (uint32_t i = 0; i < init.count && !JS_IsException(result); i++) {
        const WebIDLPair *pair = &init.pairs[i];
        result = headers_operation(ctx, list, HEADERS_APPEND, pair->strings[0], pair->sizes[0],
                                   pair->strings[1], pair->sizes[1]);
    }
    if (JS_IsException(result)) {
        JS_FreeValue(ctx, obj);
        obj = JS_EXCEPTION;
    }
done:
    webidl_free_pairs(ctx, &init);
    return obj;
}

static const JSCFunctionListEntry js_headers_proto_funcs[] = {
    WEBIDL_METHOD_MAGIC("append", 2, js_headers_method, HEADERS_APPEND),
    WEBIDL_METHOD_MAGIC("delete", 1, js_headers_method, HEADERS_DELETE),
    WEBIDL_METHOD_MAGIC("get", 1, js_headers_method, HEADERS_GET),
    WEBIDL_METHOD("getSetCookie", 0, js_headers_getSetCookie),
    WEBIDL_METHOD_MAGIC("has", 1, js_headers_method, HEADERS_HAS),
    WEBIDL_METHOD_MAGIC("set", 2, js_headers_method, HEADERS_SET),
};

/* ---- Compact checkpoints. State is [name, value, name, value, ...]. ---- */

static JSValue headers_checkpoint_write(JSContext *ctx, JSValueConst obj) {
    HeaderList *list = JS_GetOpaque2(ctx, obj, js_headers_class_id);
    if (!list) return JS_EXCEPTION;
    JSValue fields = JS_NewArray(ctx);
    for (uint32_t i = 0; i < list->count && !JS_IsException(fields); i++) {
        JSValue name, value;
        if (headers_pair_at(ctx, obj, i, &name, &value) > 0) {
            if (JS_DefinePropertyValueUint32(ctx, fields, 2 * i, name, JS_PROP_C_W_E) >= 0) {
                if (JS_DefinePropertyValueUint32(ctx, fields, 2 * i + 1, value, JS_PROP_C_W_E) >= 0)
                    continue;
            } else {
                JS_FreeValue(ctx, value);
            }
        }
        JS_FreeValue(ctx, fields);
        fields = JS_EXCEPTION;
    }
    return fields;
}

static int headers_checkpoint_read(JSContext *ctx, JSValueConst obj, JSValueConst fields) {
    int64_t length = 1;
    if (JS_IsArray(fields) && JS_GetLength(ctx, fields, &length) < 0) return -1;
    if (length % 2) {
        JS_ThrowTypeError(ctx, "invalid Headers checkpoint");
        return -1;
    }
    HeaderList *list = js_mallocz(ctx, sizeof(*list));
    if (!list) return -1;
    JS_SetOpaque(obj, list);
    for (int64_t i = 0; i < length; i += 2) {
        JSValue args[2] = { JS_GetPropertyInt64(ctx, fields, i),
                            JS_GetPropertyInt64(ctx, fields, i + 1) };
        JSValue result = JS_IsString(args[0]) && JS_IsString(args[1])
            ? js_headers_method(ctx, obj, 2, args, HEADERS_APPEND)
            : JS_ThrowTypeError(ctx, "invalid Headers checkpoint");
        JS_FreeValue(ctx, args[0]);
        JS_FreeValue(ctx, args[1]);
        if (JS_IsException(result)) return -1;
    }
    return 0;
}

/* ---- Extension entry point ---- */

__attribute__((visibility("default")))
int qjs_ext_headers_init(JSContext *ctx, JSRuntime *rt) {
    webidl_init(ctx);
    QJS_EXTENSION_NEW_CLASS_ID(rt, &js_headers_class_id);
    if (JS_NewClass(rt, js_headers_class_id, &js_headers_class) < 0 ||
        JS_RegisterContinuationClass(ctx, "quickjs-wasi:headers:v1", js_headers_class_id,
                                     headers_checkpoint_write, headers_checkpoint_read) < 0)
        return -1;
    JS_FreeValue(ctx, webidl_define_interface(ctx, js_headers_class_id, "Headers",
                                              js_headers_constructor, 0, js_headers_proto_funcs,
                                              countof(js_headers_proto_funcs)));
    return webidl_define_iterable(ctx, rt, js_headers_class_id, "Headers Iterator",
                                  "quickjs-wasi:headers-iterator:v1", headers_pair_at);
}
