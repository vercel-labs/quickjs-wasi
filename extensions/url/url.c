/*
 * QuickJS Extension: URL and URLSearchParams
 *
 * Implements the WHATWG URL Standard API (https://url.spec.whatwg.org/) on top
 * of the ada-url library (https://github.com/ada-url/ada). Compiled as a WASM
 * shared library (.so) that links against the QuickJS C API exported by the
 * main quickjs.wasm module.
 */

#include "../webidl.h"
#include "ada_params.h"
#include <stdio.h>
#include <string.h>

#define countof(x) (sizeof(x) / sizeof((x)[0]))

static JSClassID js_url_class_id;
static JSClassID js_search_params_class_id;

/* A URL and its searchParams refer to each other. The URL's object is created
 * on first use, since most URLs never need one. */
typedef struct {
    ada_url url;
    JSValue search_params; /* undefined until first used */
} URLData;

typedef struct {
    ada_url_search_params params;
    JSValue url; /* undefined unless this belongs to a URL */
} SearchParamsData;

static JSValue new_string(JSContext *ctx, ada_string string) {
    return JS_NewStringLen(ctx, string.data ? string.data : "", string.length);
}

/* Consumes `string`. */
static JSValue new_owned_string(JSContext *ctx, ada_owned_string string) {
    JSValue result = JS_NewStringLen(ctx, string.data ? string.data : "", string.length);
    ada_free_owned_string(string);
    return result;
}

/* ================================================================
 * URLSearchParams
 * ================================================================ */

static void js_search_params_finalizer(JSRuntime *rt, JSValue val) {
    SearchParamsData *data = JS_GetOpaque(val, js_search_params_class_id);
    if (!data) return;
    ada_free_search_params(data->params);
    JS_FreeValueRT(rt, data->url);
    js_free_rt(rt, data);
}

static void js_search_params_mark(JSRuntime *rt, JSValueConst val, JS_MarkFunc *mark_func) {
    SearchParamsData *data = JS_GetOpaque(val, js_search_params_class_id);
    if (data) JS_MarkValue(rt, data->url, mark_func);
}

static JSClassDef js_search_params_class = {
    "URLSearchParams",
    .finalizer = js_search_params_finalizer,
    .gc_mark = js_search_params_mark,
};

/* Attach new state, parsed from `query`, to an object. */
static SearchParamsData *search_params_init(JSContext *ctx, JSValueConst obj, const char *query,
                                            size_t size) {
    SearchParamsData *data = js_mallocz(ctx, sizeof(*data));
    if (!data) return NULL;
    data->url = JS_UNDEFINED;
    data->params = ada_parse_search_params(query, size);
    JS_SetOpaque(obj, data);
    return data;
}

static SearchParamsData *get_search_params(JSContext *ctx, JSValueConst this_val) {
    return JS_GetOpaque2(ctx, this_val, js_search_params_class_id);
}

/* The update steps: write the list back to the URL it belongs to. */
static void search_params_update(SearchParamsData *data) {
    if (JS_IsUndefined(data->url)) return;
    URLData *url = JS_GetOpaque(data->url, js_url_class_id);
    ada_owned_string query = ada_search_params_to_string(data->params);
    ada_set_search(url->url, query.data ? query.data : "", query.length);
    ada_free_owned_string(query);
}

/* Convert up to two USVString arguments. The second may be optional. Returns
 * the number converted, or -1 on exception. */
typedef struct { const char *strings[2]; size_t sizes[2]; } StringArguments;

static void free_strings(JSContext *ctx, StringArguments *args) {
    for (int i = 0; i < 2; i++)
        if (args->strings[i]) JS_FreeCString(ctx, args->strings[i]);
}

static int get_strings(JSContext *ctx, int argc, JSValueConst *argv, int required,
                       StringArguments *out) {
    memset(out, 0, sizeof(*out));
    if (webidl_require_arguments(ctx, argc, required) < 0) return -1;
    int count = 0;
    for (; count < 2 && count < argc; count++) {
        if (count >= required && JS_IsUndefined(argv[count])) break;
        out->strings[count] = webidl_to_usvstring(ctx, argv[count], &out->sizes[count]);
        if (!out->strings[count]) {
            free_strings(ctx, out);
            return -1;
        }
    }
    return count;
}

static JSValue js_search_params_constructor(JSContext *ctx, JSValueConst new_target, int argc,
                                            JSValueConst *argv) {
    JSValueConst init = argc > 0 ? argv[0] : JS_UNDEFINED;
    JSValue obj = webidl_new_object(ctx, new_target, js_search_params_class_id);
    if (JS_IsException(obj)) return obj;
    int status = 0;
    if (JS_IsObject(init)) {
        WebIDLPairs list = { webidl_to_usvstring };
        status = webidl_convert_pairs(ctx, init, &list);
        SearchParamsData *data = status == 0 ? search_params_init(ctx, obj, "", 0) : NULL;
        if (!data) status = -1;
        for (uint32_t i = 0; i < list.count && data; i++) {
            const WebIDLPair *pair = &list.pairs[i];
            ada_search_params_append(data->params, pair->strings[0], pair->sizes[0],
                                     pair->strings[1], pair->sizes[1]);
        }
        webidl_free_pairs(ctx, &list);
    } else {
        size_t size = 0;
        const char *query = JS_IsUndefined(init) ? NULL : webidl_to_usvstring(ctx, init, &size);
        if (!query && !JS_IsUndefined(init)) status = -1;
        /* Parsing strips one leading "?". */
        else if (!search_params_init(ctx, obj, query ? query : "", size)) status = -1;
        if (query) JS_FreeCString(ctx, query);
    }
    if (status == 0) return obj;
    JS_FreeValue(ctx, obj);
    return JS_EXCEPTION;
}

static JSValue js_search_params_get_size(JSContext *ctx, JSValueConst this_val) {
    SearchParamsData *data = get_search_params(ctx, this_val);
    return data ? JS_NewUint32(ctx, ada_search_params_size(data->params)) : JS_EXCEPTION;
}

enum { PARAMS_APPEND, PARAMS_DELETE, PARAMS_GET, PARAMS_GET_ALL, PARAMS_HAS, PARAMS_SET };

static JSValue js_search_params_method(JSContext *ctx, JSValueConst this_val, int argc,
                                       JSValueConst *argv, int method) {
    SearchParamsData *data = get_search_params(ctx, this_val);
    if (!data) return JS_EXCEPTION;
    StringArguments args;
    int takes_value = method != PARAMS_GET && method != PARAMS_GET_ALL;
    int count = get_strings(ctx, !takes_value && argc > 1 ? 1 : argc, argv,
                            method == PARAMS_APPEND || method == PARAMS_SET ? 2 : 1, &args);
    if (count < 0) return JS_EXCEPTION;
    const char *name = args.strings[0], *value = args.strings[1];
    size_t name_size = args.sizes[0], value_size = args.sizes[1];
    JSValue result = JS_UNDEFINED;
    switch (method) {
    case PARAMS_APPEND:
        ada_search_params_append(data->params, name, name_size, value, value_size);
        search_params_update(data);
        break;
    case PARAMS_SET:
        ada_search_params_set(data->params, name, name_size, value, value_size);
        search_params_update(data);
        break;
    case PARAMS_DELETE:
        if (count == 2)
            ada_search_params_remove_value(data->params, name, name_size, value, value_size);
        else
            ada_search_params_remove(data->params, name, name_size);
        search_params_update(data);
        break;
    case PARAMS_HAS:
        result = JS_NewBool(ctx, count == 2
            ? ada_search_params_has_value(data->params, name, name_size, value, value_size)
            : ada_search_params_has(data->params, name, name_size));
        break;
    case PARAMS_GET:
        result = ada_search_params_has(data->params, name, name_size)
            ? new_string(ctx, ada_search_params_get(data->params, name, name_size)) : JS_NULL;
        break;
    case PARAMS_GET_ALL: {
        ada_strings strings = ada_search_params_get_all(data->params, name, name_size);
        result = JS_NewArray(ctx);
        for (size_t i = 0; i < ada_strings_size(strings) && !JS_IsException(result); i++)
            JS_DefinePropertyValueUint32(ctx, result, i, new_string(ctx, ada_strings_get(strings, i)),
                                         JS_PROP_C_W_E);
        ada_free_strings(strings);
        break;
    }
    }
    free_strings(ctx, &args);
    return result;
}

static JSValue js_search_params_sort(JSContext *ctx, JSValueConst this_val, int argc,
                                     JSValueConst *argv) {
    SearchParamsData *data = get_search_params(ctx, this_val);
    if (!data) return JS_EXCEPTION;
    ada_search_params_sort(data->params);
    search_params_update(data);
    return JS_UNDEFINED;
}

static JSValue js_search_params_toString(JSContext *ctx, JSValueConst this_val, int argc,
                                         JSValueConst *argv) {
    SearchParamsData *data = get_search_params(ctx, this_val);
    return data ? new_owned_string(ctx, ada_search_params_to_string(data->params)) : JS_EXCEPTION;
}

static int search_params_pair_at(JSContext *ctx, JSValueConst target, uint32_t index,
                                 JSValue *name, JSValue *value) {
    SearchParamsData *data = JS_GetOpaque(target, js_search_params_class_id);
    ada_string_pair pair;
    if (!ada_search_params_at(data->params, index, &pair)) return 0;
    *name = new_string(ctx, pair.key);
    *value = new_string(ctx, pair.value);
    if (!JS_IsException(*name) && !JS_IsException(*value)) return 1;
    JS_FreeValue(ctx, *name);
    JS_FreeValue(ctx, *value);
    return -1;
}

static const JSCFunctionListEntry js_search_params_proto_funcs[] = {
    WEBIDL_ATTRIBUTE("size", js_search_params_get_size, NULL),
    WEBIDL_METHOD_MAGIC("append", 2, js_search_params_method, PARAMS_APPEND),
    WEBIDL_METHOD_MAGIC("delete", 1, js_search_params_method, PARAMS_DELETE),
    WEBIDL_METHOD_MAGIC("get", 1, js_search_params_method, PARAMS_GET),
    WEBIDL_METHOD_MAGIC("getAll", 1, js_search_params_method, PARAMS_GET_ALL),
    WEBIDL_METHOD_MAGIC("has", 1, js_search_params_method, PARAMS_HAS),
    WEBIDL_METHOD_MAGIC("set", 2, js_search_params_method, PARAMS_SET),
    WEBIDL_METHOD("sort", 0, js_search_params_sort),
    WEBIDL_METHOD("toString", 0, js_search_params_toString),
};

/* ================================================================
 * URL
 * ================================================================ */

static void js_url_finalizer(JSRuntime *rt, JSValue val) {
    URLData *data = JS_GetOpaque(val, js_url_class_id);
    if (!data) return;
    ada_free(data->url);
    JS_FreeValueRT(rt, data->search_params);
    js_free_rt(rt, data);
}

static void js_url_mark(JSRuntime *rt, JSValueConst val, JS_MarkFunc *mark_func) {
    URLData *data = JS_GetOpaque(val, js_url_class_id);
    if (data) JS_MarkValue(rt, data->search_params, mark_func);
}

static JSClassDef js_url_class = {
    "URL",
    .finalizer = js_url_finalizer,
    .gc_mark = js_url_mark,
};

/* Attach new state to an object. Consumes `url`. */
static URLData *url_init(JSContext *ctx, JSValueConst obj, ada_url url) {
    URLData *data = js_mallocz(ctx, sizeof(*data));
    if (!data) {
        ada_free(url);
        return NULL;
    }
    data->url = url;
    data->search_params = JS_UNDEFINED;
    JS_SetOpaque(obj, data);
    return data;
}

static ada_url parse_url(const StringArguments *args, int count) {
    return count == 2 ? ada_parse_with_base(args->strings[0], args->sizes[0], args->strings[1],
                                            args->sizes[1])
                      : ada_parse(args->strings[0], args->sizes[0]);
}

/* The constructor, or URL.parse() if new_target is undefined */
static JSValue new_url(JSContext *ctx, JSValueConst new_target, int argc, JSValueConst *argv) {
    StringArguments args;
    int count = get_strings(ctx, argc, argv, 1, &args);
    if (count < 0) return JS_EXCEPTION;
    ada_url url = parse_url(&args, count);
    free_strings(ctx, &args);
    if (!ada_is_valid(url)) {
        ada_free(url);
        return JS_IsUndefined(new_target) ? JS_NULL : JS_ThrowTypeError(ctx, "Invalid URL");
    }
    JSValue obj = webidl_new_object(ctx, new_target, js_url_class_id);
    if (JS_IsException(obj)) {
        ada_free(url);
        return obj;
    }
    if (url_init(ctx, obj, url)) return obj;
    JS_FreeValue(ctx, obj);
    return JS_EXCEPTION;
}

static JSValue js_url_constructor(JSContext *ctx, JSValueConst new_target, int argc,
                                  JSValueConst *argv) {
    return new_url(ctx, new_target, argc, argv);
}

static JSValue js_url_parse(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    return new_url(ctx, JS_UNDEFINED, argc, argv);
}

static JSValue js_url_canParse(JSContext *ctx, JSValueConst this_val, int argc,
                               JSValueConst *argv) {
    StringArguments args;
    int count = get_strings(ctx, argc, argv, 1, &args);
    if (count < 0) return JS_EXCEPTION;
    ada_url url = parse_url(&args, count);
    int valid = ada_is_valid(url);
    ada_free(url);
    free_strings(ctx, &args);
    return JS_NewBool(ctx, valid);
}

enum {
    URL_HREF, URL_PROTOCOL, URL_USERNAME, URL_PASSWORD, URL_HOST, URL_HOSTNAME, URL_PORT,
    URL_PATHNAME, URL_SEARCH, URL_HASH, URL_PART_COUNT,
};

static ada_string (*const url_getters[URL_PART_COUNT])(ada_url) = {
    ada_get_href, ada_get_protocol, ada_get_username, ada_get_password, ada_get_host,
    ada_get_hostname, ada_get_port, ada_get_pathname, ada_get_search, ada_get_hash,
};

/* The parts that can be set without affecting searchParams, except hash */
static bool (*const url_setters[URL_PART_COUNT])(ada_url, const char *, size_t) = {
    [URL_PROTOCOL] = ada_set_protocol, [URL_USERNAME] = ada_set_username,
    [URL_PASSWORD] = ada_set_password, [URL_HOST] = ada_set_host,
    [URL_HOSTNAME] = ada_set_hostname, [URL_PORT] = ada_set_port,
    [URL_PATHNAME] = ada_set_pathname,
};

static JSValue js_url_get(JSContext *ctx, JSValueConst this_val, int part) {
    URLData *data = JS_GetOpaque2(ctx, this_val, js_url_class_id);
    return data ? new_string(ctx, url_getters[part](data->url)) : JS_EXCEPTION;
}

static JSValue js_url_set(JSContext *ctx, JSValueConst this_val, JSValueConst val, int part) {
    URLData *data = JS_GetOpaque2(ctx, this_val, js_url_class_id);
    if (!data) return JS_EXCEPTION;
    size_t size;
    const char *string = webidl_to_usvstring(ctx, val, &size);
    if (!string) return JS_EXCEPTION;
    int valid = 1;
    if (part == URL_HREF) valid = ada_set_href(data->url, string, size);
    else if (part == URL_SEARCH) ada_set_search(data->url, string, size);
    else if (part == URL_HASH) ada_set_hash(data->url, string, size);
    else url_setters[part](data->url, string, size);
    JS_FreeCString(ctx, string);
    if (!valid) return JS_ThrowTypeError(ctx, "Invalid URL");

    if ((part == URL_HREF || part == URL_SEARCH) && !JS_IsUndefined(data->search_params)) {
        SearchParamsData *params = JS_GetOpaque(data->search_params, js_search_params_class_id);
        ada_string search = ada_get_search(data->url);
        ada_search_params_reset(params->params, search.data ? search.data : "", search.length);
    }
    return JS_UNDEFINED;
}

static JSValue js_url_get_origin(JSContext *ctx, JSValueConst this_val) {
    URLData *data = JS_GetOpaque2(ctx, this_val, js_url_class_id);
    return data ? new_owned_string(ctx, ada_get_origin(data->url)) : JS_EXCEPTION;
}

static JSValue js_url_get_searchParams(JSContext *ctx, JSValueConst this_val) {
    URLData *data = JS_GetOpaque2(ctx, this_val, js_url_class_id);
    if (!data) return JS_EXCEPTION;
    if (JS_IsUndefined(data->search_params)) {
        JSValue obj = webidl_new_object(ctx, JS_UNDEFINED, js_search_params_class_id);
        if (JS_IsException(obj)) return obj;
        ada_string search = ada_get_search(data->url);
        SearchParamsData *params =
            search_params_init(ctx, obj, search.data ? search.data : "", search.length);
        if (!params) {
            JS_FreeValue(ctx, obj);
            return JS_EXCEPTION;
        }
        params->url = JS_DupValue(ctx, this_val);
        data->search_params = obj;
    }
    return JS_DupValue(ctx, data->search_params);
}

/* toString() and toJSON() */
static JSValue js_url_toString(JSContext *ctx, JSValueConst this_val, int argc,
                               JSValueConst *argv) {
    return js_url_get(ctx, this_val, URL_HREF);
}

#define URL_PART(name, part) WEBIDL_ATTRIBUTE_MAGIC(name, js_url_get, js_url_set, part)

static const JSCFunctionListEntry js_url_proto_funcs[] = {
    URL_PART("href", URL_HREF),
    WEBIDL_ATTRIBUTE("origin", js_url_get_origin, NULL),
    URL_PART("protocol", URL_PROTOCOL),
    URL_PART("username", URL_USERNAME),
    URL_PART("password", URL_PASSWORD),
    URL_PART("host", URL_HOST),
    URL_PART("hostname", URL_HOSTNAME),
    URL_PART("port", URL_PORT),
    URL_PART("pathname", URL_PATHNAME),
    URL_PART("search", URL_SEARCH),
    WEBIDL_ATTRIBUTE("searchParams", js_url_get_searchParams, NULL),
    URL_PART("hash", URL_HASH),
    WEBIDL_METHOD("toString", 0, js_url_toString),
    WEBIDL_METHOD("toJSON", 0, js_url_toString),
};

static const JSCFunctionListEntry js_url_static_funcs[] = {
    WEBIDL_METHOD("parse", 1, js_url_parse),
    WEBIDL_METHOD("canParse", 1, js_url_canParse),
};

/* ================================================================
 * Compact checkpoints. State is [string, the object it is linked to].
 * ================================================================ */

static JSValue checkpoint_state(JSContext *ctx, JSValue string, JSValueConst linked) {
    if (JS_IsException(string)) return string;
    return webidl_new_pair(ctx, string, JS_DupValue(ctx, linked));
}

/* Returns the string to free with JS_FreeCString, or NULL on exception. */
static const char *read_checkpoint_state(JSContext *ctx, JSValueConst state, JSClassID linked_class,
                                         size_t *size, JSValue *linked) {
    JSValue string = JS_IsArray(state) ? JS_GetPropertyUint32(ctx, state, 0) : JS_UNDEFINED;
    *linked = JS_IsArray(state) ? JS_GetPropertyUint32(ctx, state, 1) : JS_UNDEFINED;
    const char *result = NULL;
    if (JS_IsString(string) &&
        (JS_IsUndefined(*linked) || JS_GetClassID(*linked) == linked_class))
        result = JS_ToCStringLen(ctx, size, string);
    else
        JS_ThrowTypeError(ctx, "invalid URL checkpoint");
    JS_FreeValue(ctx, string);
    if (!result) JS_FreeValue(ctx, *linked);
    return result;
}

static JSValue url_checkpoint_write(JSContext *ctx, JSValueConst obj) {
    URLData *data = JS_GetOpaque2(ctx, obj, js_url_class_id);
    if (!data) return JS_EXCEPTION;
    return checkpoint_state(ctx, new_string(ctx, ada_get_href(data->url)), data->search_params);
}

static int url_checkpoint_read(JSContext *ctx, JSValueConst obj, JSValueConst state) {
    size_t size;
    JSValue linked;
    const char *href = read_checkpoint_state(ctx, state, js_search_params_class_id, &size, &linked);
    if (!href) return -1;
    ada_url url = ada_parse(href, size);
    JS_FreeCString(ctx, href);
    URLData *data = NULL;
    if (ada_is_valid(url)) {
        data = url_init(ctx, obj, url);
    } else {
        ada_free(url);
        JS_ThrowTypeError(ctx, "invalid URL checkpoint");
    }
    if (data) data->search_params = linked;
    else JS_FreeValue(ctx, linked);
    return data ? 0 : -1;
}

static JSValue search_params_checkpoint_write(JSContext *ctx, JSValueConst obj) {
    SearchParamsData *data = get_search_params(ctx, obj);
    if (!data) return JS_EXCEPTION;
    return checkpoint_state(ctx, new_owned_string(ctx, ada_search_params_to_string(data->params)),
                            data->url);
}

static int search_params_checkpoint_read(JSContext *ctx, JSValueConst obj, JSValueConst state) {
    size_t size;
    JSValue linked;
    const char *query = read_checkpoint_state(ctx, state, js_url_class_id, &size, &linked);
    if (!query) return -1;
    SearchParamsData *data = search_params_init(ctx, obj, query, size);
    JS_FreeCString(ctx, query);
    if (data) data->url = linked;
    else JS_FreeValue(ctx, linked);
    return data ? 0 : -1;
}

/* ================================================================
 * Extension entry point
 * ================================================================ */

__attribute__((visibility("default")))
int qjs_ext_url_init(JSContext *ctx, JSRuntime *rt) {
    webidl_init(ctx);
    QJS_EXTENSION_NEW_CLASS_ID(rt, &js_url_class_id);
    QJS_EXTENSION_NEW_CLASS_ID(rt, &js_search_params_class_id);
    if (JS_NewClass(rt, js_url_class_id, &js_url_class) < 0 ||
        JS_NewClass(rt, js_search_params_class_id, &js_search_params_class) < 0 ||
        JS_RegisterContinuationClass(ctx, "quickjs-wasi:url:v2", js_url_class_id,
                                     url_checkpoint_write, url_checkpoint_read) < 0 ||
        JS_RegisterContinuationClass(ctx, "quickjs-wasi:search-params:v2", js_search_params_class_id,
                                     search_params_checkpoint_write,
                                     search_params_checkpoint_read) < 0)
        return -1;

    JSValue url = webidl_define_interface(ctx, js_url_class_id, "URL", js_url_constructor, 1,
                                          js_url_proto_funcs, countof(js_url_proto_funcs));
    JS_SetPropertyFunctionList(ctx, url, js_url_static_funcs, countof(js_url_static_funcs));
    JS_FreeValue(ctx, url);
    JS_FreeValue(ctx, webidl_define_interface(
        ctx, js_search_params_class_id, "URLSearchParams", js_search_params_constructor, 0,
        js_search_params_proto_funcs, countof(js_search_params_proto_funcs)));
    return webidl_define_iterable(ctx, rt, js_search_params_class_id, "URLSearchParams Iterator",
                                  "quickjs-wasi:search-params-iterator:v1", search_params_pair_at);
}

/*
 * Version reporting: returns a null-terminated string of key=value pairs
 * (separated by newlines) describing native library versions bundled
 * by this extension. Surfaced via vm.versions on the host side.
 */
__attribute__((visibility("default")))
const char *qjs_ext_url_versions(void) {
    /* ada_get_version() returns a static string like "4.1.1" */
    static char buf[64];
    snprintf(buf, sizeof(buf), "ada=%s", ada_get_version());
    return buf;
}
