/*
 * Run the cases of test_checkpoint.js: the value returned by the first
 * function of a case is saved, then the second function must accept it both
 * in the same runtime and after it was restored in another one.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "quickjs.h"

#define FILENAME "test_checkpoint.js"

static int failures;
/* Observations from the native test build of the writer. */
bool checkpoint_test_embedded_bytecode;
size_t checkpoint_test_weak_visits;

static void print_exception(JSContext *ctx, const char *name)
{
    JSValue err = JS_GetException(ctx);
    const char *str = JS_ToCString(ctx, err);
    JSValue stack = JS_GetPropertyStr(ctx, err, "stack");
    const char *stack_str = JS_ToCString(ctx, stack);

    printf("FAILED %s: %s\n%s", name, str, stack_str);
    failures++;
    JS_FreeCString(ctx, str);
    JS_FreeCString(ctx, stack_str);
    JS_FreeValue(ctx, stack);
    JS_FreeValue(ctx, err);
}

/* A function and a class of the host */

static JSValue host_add(JSContext *ctx, JSValueConst this_val, int argc,
                        JSValueConst *argv, int magic, JSValue *func_data)
{
    int32_t a, b;
    if (JS_ToInt32(ctx, &a, func_data[0]) || JS_ToInt32(ctx, &b, argv[0]))
        return JS_EXCEPTION;
    return JS_NewInt32(ctx, a + b + magic);
}

static JSValue host_unsaved(JSContext *ctx, JSValueConst this_val, int argc,
                            JSValueConst *argv, int magic, JSValue *func_data)
{
    return JS_UNDEFINED;
}

static JSValue new_host_function(JSContext *ctx, JSValueConst this_val, int argc,
                                 JSValueConst *argv, int magic)
{
    return JS_NewCFunctionData(ctx, magic ? host_unsaved : host_add, 1, 1000, 1, argv);
}

static JSClassID box_class_id;

typedef struct {
    JSValue val;
} Box;

static void box_finalizer(JSRuntime *rt, JSValue obj)
{
    Box *box = JS_GetOpaque(obj, box_class_id);
    if (box) {
        JS_FreeValueRT(rt, box->val);
        js_free_rt(rt, box);
    }
}

static void box_mark(JSRuntime *rt, JSValueConst obj, JS_MarkFunc *mark_func)
{
    Box *box = JS_GetOpaque(obj, box_class_id);
    if (box)
        JS_MarkValue(rt, box->val, mark_func);
}

static int box_set(JSContext *ctx, JSValueConst obj, JSValueConst val)
{
    Box *box = js_malloc(ctx, sizeof(*box));
    if (!box)
        return -1;
    box->val = JS_DupValue(ctx, val);
    JS_SetOpaque((JSValue)obj, box);
    return 0;
}

static JSValue box_new(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    JSValue obj = JS_NewObjectClass(ctx, box_class_id);
    if (!JS_IsException(obj))
        box_set(ctx, obj, argv[0]);
    return obj;
}

static JSValue box_get(JSContext *ctx, JSValueConst this_val)
{
    Box *box = JS_GetOpaque2(ctx, this_val, box_class_id);
    return box ? JS_DupValue(ctx, box->val) : JS_EXCEPTION;
}

/* the state is a new array, to test that it stays alive */
static JSValue box_write(JSContext *ctx, JSValueConst obj)
{
    Box *box = JS_GetOpaque(obj, box_class_id);
    JSValue tab = JS_NewArray(ctx);
    JS_SetPropertyUint32(ctx, tab, 0, JS_DupValue(ctx, box->val));
    return tab;
}

static int box_read(JSContext *ctx, JSValueConst obj, JSValueConst state)
{
    JSValue val = JS_GetPropertyUint32(ctx, state, 0);
    int ret = JS_IsException(val) ? -1 : box_set(ctx, obj, val);
    JS_FreeValue(ctx, val);
    return ret;
}

/* return the error */
static JSValue try_write(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    size_t size;
    uint8_t *buf = JS_WriteContinuation(ctx, &size, argv[0]);
    js_free(ctx, buf);
    return buf ? JS_UNDEFINED : JS_GetException(ctx);
}

static const JSClassDef box_class = {
    "Box", .finalizer = box_finalizer, .gc_mark = box_mark,
};

static const JSCFunctionListEntry box_proto_funcs[] = {
    JS_CGETSET_DEF("value", box_get, NULL),
};

static const JSCFunctionListEntry host_funcs[] = {
    JS_CFUNC_DEF("newBox", 1, box_new),
    JS_CFUNC_DEF("tryWrite", 1, try_write),
    JS_CFUNC_MAGIC_DEF("newHostAdd", 1, new_host_function, 0),
    JS_CFUNC_MAGIC_DEF("newUnsavedFunction", 1, new_host_function, 1),
};

static const char setup_code[] =
    "globalThis.realmState = (() => {\n"
    "    const secret = Symbol('secret'), tag = t => t;\n"
    "    class Stamp { #v; constructor(v) { this.#v = v; } get v() { return this.#v; } }\n"
    "    return { secret, Stamp, counter: () => { let n = 0; return () => ++n; },\n"
    "             template: () => tag`realm`, async later(p) { return 1 + await p; } };\n"
    "})();\n"
    "(() => {\n"
    "    const seen = new Set([globalThis]), list = [];\n"
    "    const add = v => {\n"
    "        if ((typeof v != 'object' && typeof v != 'function') || !v || seen.has(v)) return;\n"
    "        seen.add(v); list.push(v);\n"
    "    };\n"
    "    const walk = v => {\n"
    "        add(Object.getPrototypeOf(v));\n"
    "        for (const k of Reflect.ownKeys(v)) {\n"
    "            const d = Object.getOwnPropertyDescriptor(v, k);\n"
    "            add(d.value); add(d.get); add(d.set);\n"
    "        }\n"
    "    };\n"
    "    walk(globalThis);\n"
    "    for (let i = 0; i < list.length; i++) walk(list[i]);\n"
    "    return list;\n"
    "})()";

static JSContext *new_context(const char *source, int load_code)
{
    JSRuntime *rt = JS_NewRuntime();
    JSContext *ctx = JS_NewContext(rt);
    JSValue proto, global, refs, ret;

    JS_NewClassID(rt, &box_class_id); JS_NewClass(rt, box_class_id, &box_class);
    proto = JS_NewObject(ctx);
    JS_SetPropertyFunctionList(ctx, proto, box_proto_funcs, 1);
    JS_SetClassProto(ctx, box_class_id, proto);
    JS_RegisterContinuationClass(ctx, "box", box_class_id, box_write, box_read);
    JS_RegisterContinuationFunction(ctx, "add", host_add);
    global = JS_GetGlobalObject(ctx);
    JS_SetPropertyFunctionList(ctx, global, host_funcs, 4);
    JS_FreeValue(ctx, global);

    refs = JS_Eval(ctx, setup_code, strlen(setup_code), "setup.js", JS_EVAL_TYPE_GLOBAL);
    if (JS_IsException(refs) || JS_SetContinuationRealmReferences(ctx, refs))
        goto fail;
    JS_FreeValue(ctx, refs);
    if (load_code) {
        if (JS_LoadContinuationCode(ctx, source, strlen(source), FILENAME))
            goto fail;
        ret = JS_RunContinuationCode(ctx);
    } else {
        ret = JS_Eval(ctx, source, strlen(source), FILENAME, JS_EVAL_TYPE_GLOBAL);
    }
    if (JS_IsException(ret))
        goto fail;
    JS_FreeValue(ctx, ret);
    return ctx;
 fail:
    print_exception(ctx, "setup");
    exit(1);
}

static void free_context(JSContext *ctx)
{
    JSRuntime *rt = JS_GetRuntime(ctx);
    JS_FreeContext(ctx);
    JS_FreeRuntime(rt);
}

static int run_jobs(JSContext *ctx)
{
    JSContext *ctx1;
    int ret;
    while ((ret = JS_ExecutePendingJob(JS_GetRuntime(ctx), &ctx1)) > 0)
        continue;
    return ret;
}

static JSValue call(JSContext *ctx, const char *name, int idx, JSValueConst arg)
{
    JSValue global = JS_GetGlobalObject(ctx);
    JSValue func = JS_GetPropertyStr(ctx, global, name);
    JSValueConst args[2] = { JS_NewInt32(ctx, idx), arg };
    JSValue ret = JS_Call(ctx, func, global, 2, args);
    JS_FreeValue(ctx, func);
    JS_FreeValue(ctx, global);
    if (!JS_IsException(ret) && run_jobs(ctx) < 0) {
        JS_FreeValue(ctx, ret);
        ret = JS_EXCEPTION;
    }
    return ret;
}

static void check(JSContext *ctx, int idx, JSValueConst state, const char *name)
{
    JSValue ret = call(ctx, "runCheck", idx, state);

    if (JS_IsException(ret)) {
        print_exception(ctx, name);
        return;
    }
    switch(JS_PromiseState(ctx, ret)) {
    case JS_PROMISE_FULFILLED:
        break;
    case JS_PROMISE_REJECTED:
        JS_Throw(ctx, JS_PromiseResult(ctx, ret));
        print_exception(ctx, name);
        break;
    default:
        JS_ThrowTypeError(ctx, "the check did not finish");
        print_exception(ctx, name);
    }
    JS_FreeValue(ctx, ret);
}

/* Truncated data must be rejected without leaks or invalid accesses. */
static void test_truncated_data(JSContext *ctx, const uint8_t *buf, size_t size, const char *name)
{
    size_t i, step = size < 100000 ? size / 500 + 1 : size / 4;

    for(i = 0; i < size; i += step) {
        uint8_t *copy = malloc(i ? i : 1); /* to detect reads past the end */
        JSValue val;
        memcpy(copy, buf, i);
        val = JS_ReadContinuation(ctx, copy, i);
        if (!JS_IsException(val)) {
            printf("FAILED %s: accepted %zu of %zu bytes\n", name, i, size);
            failures++;
            JS_FreeValue(ctx, val);
        }
        JS_FreeValue(ctx, JS_GetException(ctx));
        free(copy);
    }
}

/* Single-byte bit flips must not leak, crash, or trigger UB in the checkpoint
   codec itself. Upstream JS_ReadFunctionTag() assumes trusted bytecode, so
   only run this on shared-code checkpoints that do not serialize bytecode. */
static void test_mutated_data(JSContext *ctx, const uint8_t *buf, size_t size)
{
    static const uint8_t masks[] = { 0x01, 0x80, 0xff };
    size_t i, step = size / 64 + 1;
    uint8_t *copy = malloc(size ? size : 1);

    if (!copy)
        return;
    for(i = 0; i < size; i += step) {
        size_t m;
        for(m = 0; m < sizeof(masks); m++) {
            JSValue val;
            memcpy(copy, buf, size);
            copy[i] ^= masks[m];
            val = JS_ReadContinuation(ctx, copy, size);
            if (JS_IsException(val))
                JS_FreeValue(ctx, JS_GetException(ctx));
            else
                JS_FreeValue(ctx, val);
        }
    }
    free(copy);
}

static void run_case(const char *source, int load_code, int idx)
{
    JSContext *ctx = new_context(source, load_code), *ctx1;
    JSValue name_val = call(ctx, "caseName", idx, JS_UNDEFINED);
    const char *name = JS_ToCString(ctx, name_val);
    JSValue state, state1, expected;
    uint8_t *buf;
    size_t size;

    state = call(ctx, "runSetup", idx, JS_UNDEFINED);
    if (JS_IsException(state)) {
        print_exception(ctx, name);
        goto done;
    }
    checkpoint_test_embedded_bytecode = false;
    buf = JS_WriteContinuation(ctx, &size, state);
    const bool embedded_bytecode = checkpoint_test_embedded_bytecode;
    expected = call(ctx, "expectedError", idx, JS_UNDEFINED);
    if (!JS_IsUndefined(expected)) {
        const char *str = JS_ToCString(ctx, expected);
        if (buf) {
            printf("FAILED %s: no error\n", name);
            failures++;
            js_free(ctx, buf);
        } else {
            JSValue err = JS_GetException(ctx);
            const char *err_str = JS_ToCString(ctx, err);
            if (!strstr(err_str, str)) {
                printf("FAILED %s: unexpected error: %s\n", name, err_str);
                failures++;
            }
            JS_FreeCString(ctx, err_str);
            JS_FreeValue(ctx, err);
        }
        JS_FreeCString(ctx, str);
        JS_FreeValue(ctx, expected);
        goto done;
    }
    if (!buf) {
        print_exception(ctx, name);
        goto done;
    }

    ctx1 = new_context(source, load_code);
    state1 = JS_ReadContinuation(ctx1, buf, size);
    if (JS_IsException(state1)) {
        print_exception(ctx1, name);
    } else {
        JSValue state2;
        uint8_t *buf1;
        size_t size1;

        JS_RunGC(JS_GetRuntime(ctx1));
        /* a restored graph can be saved again before it is used */
        buf1 = JS_WriteContinuation(ctx1, &size1, state1);
        check(ctx1, idx, state1, name);
        JS_FreeValue(ctx1, state1);
        if (!buf1) {
            print_exception(ctx1, name);
        } else {
            state2 = JS_ReadContinuation(ctx1, buf1, size1);
            if (JS_IsException(state2))
                print_exception(ctx1, name);
            else
                check(ctx1, idx, state2, name);
            JS_FreeValue(ctx1, state2);
            js_free(ctx1, buf1);
        }
        test_truncated_data(ctx1, buf, size, name);
        if (load_code && !embedded_bytecode)
            test_mutated_data(ctx1, buf, size);
    }
    free_context(ctx1);
    js_free(ctx, buf);
    check(ctx, idx, state, name);
 done:
    JS_FreeValue(ctx, state);
    JS_FreeCString(ctx, name);
    JS_FreeValue(ctx, name_val);
    free_context(ctx);
}

/* API */

static void expect_error(JSContext *ctx, int is_error, const char *msg)
{
    JSValue err = JS_GetException(ctx);
    const char *str = JS_ToCString(ctx, err);
    if (!is_error || !strstr(str, msg)) {
        printf("FAILED api: expected '%s', got '%s'\n", msg, str);
        failures++;
    }
    JS_FreeCString(ctx, str);
    JS_FreeValue(ctx, err);
}

static JSValue eval(JSContext *ctx, const char *code)
{
    JSValue val = JS_Eval(ctx, code, strlen(code), "eval.js", JS_EVAL_TYPE_GLOBAL);
    if (JS_IsException(val))
        print_exception(ctx, code);
    return val;
}

static void expect_true(JSContext *ctx, const char *code)
{
    JSValue val = eval(ctx, code);
    if (!JS_ToBool(ctx, val)) {
        printf("FAILED api: %s\n", code);
        failures++;
    }
    JS_FreeValue(ctx, val);
}

static void test_api(void)
{
    static const char code[] =
        "var n = 1; let lexical = 10; function bump() { n++; lexical++; return missing; }";
    JSContext *ctx = new_context(code, 1), *ctx1;
    JSValue root, val, lexical, func;
    uint8_t *buf;
    size_t size;

    expect_error(ctx, JS_LoadContinuationCode(ctx, code, strlen(code), FILENAME) < 0,
                 "already been loaded");

    /* closures stay attached to the global variables */
    root = eval(ctx, "n = 5; lexical = 50; ({ bump })");
    lexical = JS_GetGlobalLexicalObject(ctx);
    JS_SetPropertyStr(ctx, root, "lexical", lexical);
    buf = JS_WriteContinuation(ctx, &size, root);
    JS_FreeValue(ctx, root);

    ctx1 = new_context(code, 1);
    root = JS_ReadContinuation(ctx1, buf, size);
    if (JS_IsException(root))
        print_exception(ctx1, "api");
    lexical = JS_GetPropertyStr(ctx1, root, "lexical");
    JS_RestoreGlobalLexicalObject(ctx1, lexical);
    JS_FreeValue(ctx1, lexical);
    func = JS_GetPropertyStr(ctx1, root, "bump");
    val = JS_GetGlobalObject(ctx1);
    JS_SetPropertyStr(ctx1, val, "restored", func);
    JS_FreeValue(ctx1, val);
    expect_true(ctx1, "var missing = 7; restored() === 7 && n === 2 && lexical === 51");
    JS_FreeValue(ctx1, root);
    free_context(ctx1);

    /* other code */
    ctx1 = new_context("var n = 2;", 1);
    expect_error(ctx1, JS_IsException(JS_ReadContinuation(ctx1, buf, size)), "do not match");
    free_context(ctx1);
    js_free(ctx, buf);

    /* changed references */
    val = JS_GetChangedContinuationRealmReferences(ctx);
    root = eval(ctx, "(tab => tab.length)");
    JS_FreeValue(ctx, root);
    JS_FreeValue(ctx, val);
    val = eval(ctx, "Math.added = 1; [][Symbol.iterator]().__proto__.added = 1");
    JS_FreeValue(ctx, val);
    expect_error(ctx, JS_IsException(JS_GetChangedContinuationRealmReferences(ctx)),
                 "do not include a built-in object that was modified");
    free_context(ctx);

    /* A weak value can make a different collection's key live. Count work
       rather than elapsed time: one reachability check per entry, including
       entries which are not part of the saved graph. */
    {
        ctx = new_context("", 0);
        root = eval(ctx,
            "const item = {}, owner = {}, omitted = {};"
            "({ names: new WeakMap([[owner, 'Ada'], [omitted, 'unused']]),"
            "   active: new WeakSet([owner]),"
            "   owners: new WeakMap([[item, owner]]), item })");
        checkpoint_test_weak_visits = 0;
        buf = JS_WriteContinuation(ctx, &size, root);
        if (!buf) {
            print_exception(ctx, "weak entry work");
        } else if (checkpoint_test_weak_visits != 4) {
            printf("FAILED api: expected 4 weak entry visits, got %zu\n",
                   checkpoint_test_weak_visits);
            failures++;
        }
        js_free(ctx, buf);
        JS_FreeValue(ctx, root);
        free_context(ctx);
    }

    /* stateless continuation classes (e.g. singleton native globals) */
    {
        static const JSClassDef singleton_class = { "Singleton" };
        JSClassID sid = 0, bad_id = 0;
        JSRuntime *rt = JS_NewRuntime();
        JSValue global, singleton, refs, changed;

        ctx = JS_NewContext(rt);
        JS_NewClassID(rt, &bad_id);
        JS_NewClass(rt, bad_id, &singleton_class);
        expect_error(ctx, JS_RegisterContinuationClass(ctx, "half-null", bad_id, box_write, NULL) < 0,
                     "invalid continuation class");
        expect_error(ctx, JS_RegisterContinuationClass(ctx, "half-null-2", bad_id, NULL, box_read) < 0,
                     "invalid continuation class");
        {
            JSClassID stateful_id = 0;
            JS_NewClassID(rt, &stateful_id);
            JS_NewClass(rt, stateful_id, &box_class);
            expect_error(ctx, JS_RegisterContinuationClass(ctx, "stateful-null", stateful_id, NULL, NULL) < 0,
                         "invalid continuation class");
        }

        JS_NewClassID(rt, &sid);
        JS_NewClass(rt, sid, &singleton_class);
        if (JS_RegisterContinuationClass(ctx, "singleton", sid, NULL, NULL) < 0)
            print_exception(ctx, "stateless class register");
        singleton = JS_NewObjectClass(ctx, sid);
        global = JS_GetGlobalObject(ctx);
        JS_SetPropertyStr(ctx, global, "singleton", JS_DupValue(ctx, singleton));
        JS_FreeValue(ctx, global);
        refs = JS_Eval(ctx, setup_code, strlen(setup_code), "setup.js", JS_EVAL_TYPE_GLOBAL);
        if (JS_IsException(refs) || JS_SetContinuationRealmReferences(ctx, refs) < 0)
            print_exception(ctx, "stateless class refs");
        JS_FreeValue(ctx, refs);
        changed = JS_GetChangedContinuationRealmReferences(ctx);
        if (JS_IsException(changed))
            print_exception(ctx, "stateless class unchanged");
        JS_FreeValue(ctx, changed);
        /* Attaching opaque data to a stateless singleton must still fail capture. */
        JS_SetOpaque(singleton, (void *)1);
        expect_error(ctx, JS_IsException(JS_GetChangedContinuationRealmReferences(ctx)),
                     "mutable realm reference");
        buf = JS_WriteContinuation(ctx, &size, singleton);
        expect_error(ctx, !buf, "Singleton");
        js_free(ctx, buf);
        JS_SetOpaque(singleton, NULL);
        JS_FreeValue(ctx, singleton);
        /* Non-baseline stateless instances round-trip when opaque is NULL, and fail when opaque is set. */
        {
            JSValue extra = JS_NewObjectClass(ctx, sid);
            uint8_t *extra_buf;
            size_t extra_size;
            JS_SetPropertyStr(ctx, extra, "tag", JS_NewInt32(ctx, 7));
            extra_buf = JS_WriteContinuation(ctx, &extra_size, extra);
            if (!extra_buf) {
                print_exception(ctx, "stateless non-baseline write");
            } else {
                JSValue restored = JS_ReadContinuation(ctx, extra_buf, extra_size);
                if (JS_IsException(restored)) {
                    print_exception(ctx, "stateless non-baseline read");
                } else {
                    JSValue tag = JS_GetPropertyStr(ctx, restored, "tag");
                    int32_t v = 0;
                    JS_ToInt32(ctx, &v, tag);
                    if (JS_GetClassID(restored) != sid || v != 7) {
                        printf("FAILED api: stateless non-baseline round-trip\n");
                        failures++;
                    }
                    JS_FreeValue(ctx, tag);
                    JS_FreeValue(ctx, restored);
                }
                js_free(ctx, extra_buf);
            }
            JS_SetOpaque(extra, (void *)1);
            extra_buf = JS_WriteContinuation(ctx, &extra_size, extra);
            expect_error(ctx, extra_buf == NULL, "Singleton");
            JS_SetOpaque(extra, NULL);
            JS_FreeValue(ctx, extra);
        }
        JS_FreeContext(ctx);
        JS_FreeRuntime(rt);
    }

    /* no references */
    {
        JSRuntime *rt = JS_NewRuntime();
        ctx = JS_NewContext(rt);
        expect_error(ctx, !JS_WriteContinuation(ctx, &size, JS_NULL), "have not been set");
        expect_error(ctx, JS_IsException(JS_ReadContinuation(ctx, (const uint8_t *)"", 0)),
                     "have not been set");
        JS_FreeContext(ctx);
        JS_FreeRuntime(rt);
    }
}

int main(int argc, char **argv)
{
    const char *only = argc > 2 ? argv[2] : NULL;
    int i, count, load_code;
    JSContext *ctx;
    char *source;
    JSValue val;
    long size;
    FILE *f;

    f = fopen(argv[1], "rb");
    if (!f) {
        perror(argv[1]);
        return 1;
    }
    fseek(f, 0, SEEK_END);
    size = ftell(f);
    rewind(f);
    source = calloc(1, size + 1);
    if (fread(source, 1, size, f) != size)
        return 1;
    fclose(f);

    ctx = new_context(source, 1);
    val = call(ctx, "caseCount", 0, JS_UNDEFINED);
    JS_ToInt32(ctx, &count, val);
    free_context(ctx);
    for(load_code = 1; load_code >= 0; load_code--) {
        for(i = 0; i < count; i++) {
            if (!only || atoi(only) == i)
                run_case(source, load_code, i);
        }
    }
    if (!only)
        test_api();
    free(source);
    printf("%d checkpoint cases, %d failures\n", count, failures);
    return failures != 0;
}
