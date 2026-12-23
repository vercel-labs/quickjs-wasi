/*
 * QuickJS checkpoints
 *
 * Save a JavaScript object graph, including suspended async functions and
 * generators, and restore it in another runtime of the same engine build.
 *
 * Suspended async functions and generators are heap objects that own their
 * stack frame, so there is no native stack to save. A function which is still
 * running cannot be saved.
 *
 * This file is included at the end of quickjs.c and uses its internals. The
 * API is documented in quickjs.h.
 *
 * Format. Each object, function, suspended frame and captured variable is a
 * numbered node, and values refer to nodes by number. The reader first
 * allocates every node and then fills them in, so neither side recurses over
 * the graph. The sections are:
 *
 *   header, atoms, node definitions, shapes, node contents, weak entries,
 *   context state
 *
 * What the destination realm already has is not saved: built-in objects,
 * symbols and compiled functions are referred to by their number in the
 * JSRealmBaseline.
 *
 * Every ck_xxx(s, &field) function below works in both directions: it writes
 * the field when saving and assigns it when restoring. Restoring only assigns
 * to fields which are zero or undefined.
 */

#define CK_MAGIC   0x51
#define CK_VERSION 3

#ifdef JS_CHECKPOINT_TEST
/* Test-only observations, never part of the reactor or wire format. */
extern bool checkpoint_test_embedded_bytecode;
extern size_t checkpoint_test_weak_visits;
#endif

#define BOOL  bool
#define TRUE  true
#define FALSE false

static void *ck_malloc_array(JSContext *ctx, size_t count, size_t elem_size)
{
    if (elem_size != 0 && count > SIZE_MAX / elem_size) {
        JS_ThrowOutOfMemory(ctx);
        return NULL;
    }
    return js_malloc(ctx, count * elem_size);
}

static void *ck_mallocz_array(JSContext *ctx, size_t count, size_t elem_size)
{
    if (elem_size != 0 && count > SIZE_MAX / elem_size) {
        JS_ThrowOutOfMemory(ctx);
        return NULL;
    }
    return js_mallocz(ctx, count * elem_size);
}

static int ck_expand_array_internal(JSContext *ctx, void **parray, int *psize,
                                    int min_size, size_t elem_size)
{
    if (min_size <= *psize)
        return 0;
    return js_realloc_array(ctx, parray, (int)elem_size, psize, min_size);
}

#define js_malloc_array(ctx, n, sz) ck_malloc_array(ctx, n, sz)
#define js_mallocz_array(ctx, n, sz) ck_mallocz_array(ctx, n, sz)
#define js_expand_array(ctx, pa, ps, n) \
    ck_expand_array_internal(ctx, (void **)(pa), (ps), (n), sizeof(**(pa)))

/* Number distinct pointers in the order in which they are added. */
typedef struct JSPointerTable {
    void **items;
    int count, size;
    uint32_t *slots; /* index + 1, or 0 if empty */
    uint32_t mask;
} JSPointerTable;

typedef struct JSRealmProperty {
    JSAtom atom;
    uint32_t flags;
    JSValue value; /* or getter */
    JSValue setter;
} JSRealmProperty;

typedef struct JSRealmObject {
    JSValue proto;
    int first, count; /* range in JSRealmBaseline.properties. count = -1 if
                         the own properties are not only in the shape */
    BOOL extensible;
} JSRealmObject;

/* What every realm created by the same code has in common. Each table owns
   a reference to its items, except for the templates, which belong to the
   constant pools of 'functions'. */
typedef struct JSRealmBaseline {
    JSPointerTable objects;   /* JSObject: the references of the embedder,
                                 then the built-ins found from them */
    int reference_count;
    JSPointerTable symbols;   /* JSAtomStruct: not registered symbols */
    JSPointerTable functions; /* JSFunctionBytecode */
    JSPointerTable templates; /* JSObject: template objects */
    /* copy of the own properties of 'objects', used to find the ones that
       were modified */
    JSRealmObject *states;
    JSRealmProperty *properties;
    int property_count, property_size;
    uint64_t fingerprint;
    JSValue code; /* from JS_LoadContinuationCode() or undefined */
} JSRealmBaseline;

typedef struct JSContinuationFunction {
    struct JSContinuationFunction *next;
    JSAtom name;
    JSCFunctionData *func;
} JSContinuationFunction;

typedef struct JSContinuationClass {
    struct JSContinuationClass *next;
    JSAtom name;
    JSClassID class_id;
    JSContinuationClassWrite *write;
    JSContinuationClassRead *read;
} JSContinuationClass;

struct JSCheckpointContext {
    JSRealmBaseline *baseline;
    JSContinuationFunction *functions;
    JSContinuationClass *classes;
};

/* Pointer tables */

static uint32_t js_pointer_hash(const void *ptr)
{
    uint32_t h = (uint32_t)((uintptr_t)ptr >> 3) * 0x9e3779b1u;
    return h ^ (h >> 15);
}

/* return the index or -1 if not found */
static int js_pointer_find(const JSPointerTable *t, const void *ptr)
{
    uint32_t h, idx;

    if (!t->slots)
        return -1;
    for(h = js_pointer_hash(ptr);; h++) {
        idx = t->slots[h & t->mask];
        if (idx == 0)
            return -1;
        if (t->items[idx - 1] == ptr)
            return idx - 1;
    }
}

static void js_pointer_link(JSPointerTable *t, int idx)
{
    uint32_t h = js_pointer_hash(t->items[idx]);
    while (t->slots[h & t->mask] != 0)
        h++;
    t->slots[h & t->mask] = idx + 1;
}

/* 'ptr' must not be present. Return the index or -1 if exception. */
static int js_pointer_add(JSContext *ctx, JSPointerTable *t, void *ptr)
{
    int i, idx = t->count;

    if (js_expand_array(ctx, &t->items, &t->size, idx + 1))
        return -1;
    if (2 * (uint64_t)(idx + 1) > t->mask) {
        uint32_t n = max_uint32(2 * (t->mask + 1), 16);
        uint32_t *slots = js_mallocz_array(ctx, n, sizeof(slots[0]));
        if (!slots)
            return -1;
        js_free(ctx, t->slots);
        t->slots = slots;
        t->mask = n - 1;
        for(i = 0; i < idx; i++)
            js_pointer_link(t, i);
    }
    t->items[idx] = ptr;
    t->count++;
    js_pointer_link(t, idx);
    return idx;
}

static void js_pointer_free(JSRuntime *rt, JSPointerTable *t)
{
    js_free_rt(rt, t->items);
    js_free_rt(rt, t->slots);
}

/* Realm baseline */

static JSValueConst js_object_or_undefined(JSObject *p)
{
    return p ? JS_MKPTR(JS_TAG_OBJECT, p) : JS_UNDEFINED;
}

static void js_mark_realm_baseline(JSRuntime *rt, JSRealmBaseline *b,
                                   JS_MarkFunc *mark_func)
{
    int i;

    for(i = 0; i < b->objects.count; i++) {
        JS_MarkValue(rt, JS_MKPTR(JS_TAG_OBJECT, b->objects.items[i]), mark_func);
        if (b->states)
            JS_MarkValue(rt, b->states[i].proto, mark_func);
    }
    for(i = 0; i < b->property_count; i++) {
        JS_MarkValue(rt, b->properties[i].value, mark_func);
        JS_MarkValue(rt, b->properties[i].setter, mark_func);
    }
    for(i = 0; i < b->functions.count; i++)
        JS_MarkValue(rt, JS_MKPTR(JS_TAG_FUNCTION_BYTECODE, b->functions.items[i]), mark_func);
    JS_MarkValue(rt, b->code, mark_func);
}

static void js_free_realm_baseline(JSRuntime *rt, JSRealmBaseline *b)
{
    int i;

    if (!b)
        return;
    for(i = 0; i < b->objects.count; i++) {
        JS_FreeValueRT(rt, JS_MKPTR(JS_TAG_OBJECT, b->objects.items[i]));
        if (b->states)
            JS_FreeValueRT(rt, b->states[i].proto);
    }
    for(i = 0; i < b->property_count; i++) {
        JS_FreeAtomRT(rt, b->properties[i].atom);
        JS_FreeValueRT(rt, b->properties[i].value);
        JS_FreeValueRT(rt, b->properties[i].setter);
    }
    for(i = 0; i < b->symbols.count; i++)
        JS_FreeValueRT(rt, JS_MKPTR(JS_TAG_SYMBOL, b->symbols.items[i]));
    for(i = 0; i < b->functions.count; i++)
        JS_FreeValueRT(rt, JS_MKPTR(JS_TAG_FUNCTION_BYTECODE, b->functions.items[i]));
    JS_FreeValueRT(rt, b->code);
    js_pointer_free(rt, &b->objects);
    js_pointer_free(rt, &b->symbols);
    js_pointer_free(rt, &b->functions);
    js_pointer_free(rt, &b->templates);
    js_free_rt(rt, b->states);
    js_free_rt(rt, b->properties);
    js_free_rt(rt, b);
}

static void js_checkpoint_mark(JSRuntime *rt, JSCheckpointContext *s,
                               JS_MarkFunc *mark_func)
{
    if (s && s->baseline)
        js_mark_realm_baseline(rt, s->baseline, mark_func);
}

static void js_checkpoint_free(JSRuntime *rt, JSCheckpointContext *s)
{
    JSContinuationFunction *f;
    JSContinuationClass *c;

    if (!s)
        return;
    js_free_realm_baseline(rt, s->baseline);
    while ((f = s->functions) != NULL) {
        s->functions = f->next;
        JS_FreeAtomRT(rt, f->name);
        js_free_rt(rt, f);
    }
    while ((c = s->classes) != NULL) {
        s->classes = c->next;
        JS_FreeAtomRT(rt, c->name);
        js_free_rt(rt, c);
    }
    js_free_rt(rt, s);
}

static JSCheckpointContext *js_checkpoint_context(JSContext *ctx)
{
    if (!ctx->checkpoint)
        ctx->checkpoint = js_mallocz(ctx, sizeof(*ctx->checkpoint));
    return ctx->checkpoint;
}

static JSRealmBaseline *js_get_realm_baseline(JSContext *ctx)
{
    if (!ctx->checkpoint || !ctx->checkpoint->baseline) {
        JS_ThrowTypeError(ctx, "continuation realm references have not been set");
        return NULL;
    }
    return ctx->checkpoint->baseline;
}

static uint64_t js_fingerprint(uint64_t h, const void *data, size_t size)
{
    const uint8_t *p = data;
    size_t i;

    /* FNV-1a */
    for(i = 0; i < size; i++)
        h = (h ^ p[i]) * 0x100000001b3;
    return h;
}

/* A function, the functions nested in it and their template objects are
   immutable. */
static int js_realm_add_function(JSContext *ctx, JSRealmBaseline *r,
                                 JSFunctionBytecode *b)
{
    JSProperty *raw;
    JSObject *p;
    int i;

    if (b->realm != ctx || js_pointer_find(&r->functions, b) >= 0)
        return 0;
    if (js_pointer_add(ctx, &r->functions, b) < 0)
        return -1;
    JS_DupValue(ctx, JS_MKPTR(JS_TAG_FUNCTION_BYTECODE, b));
    for(i = 0; i < b->cpool_count; i++) {
        switch(JS_VALUE_GET_TAG(b->cpool[i])) {
        case JS_TAG_FUNCTION_BYTECODE:
            if (js_realm_add_function(ctx, r, JS_VALUE_GET_PTR(b->cpool[i])))
                return -1;
            break;
        case JS_TAG_OBJECT:
            /* the only objects in a constant pool are template objects */
            p = JS_VALUE_GET_OBJ(b->cpool[i]);
            if (!find_own_property(&raw, p, JS_ATOM_raw)) {
                JS_ThrowInternalError(ctx, "unexpected object in the constants of a function");
                return -1;
            }
            if (js_pointer_add(ctx, &r->templates, p) < 0 ||
                js_pointer_add(ctx, &r->templates, JS_VALUE_GET_OBJ(raw->u.value)) < 0)
                return -1;
            break;
        }
    }
    return 0;
}

static int js_realm_add_symbol(JSContext *ctx, JSRealmBaseline *r, JSAtomStruct *p)
{
    if (p->atom_type != JS_ATOM_TYPE_SYMBOL ||
        __JS_AtomIsConst(js_get_atom_index(ctx->rt, p)) ||
        js_pointer_find(&r->symbols, p) >= 0)
        return 0;
    if (js_pointer_add(ctx, &r->symbols, p) < 0)
        return -1;
    JS_DupValue(ctx, JS_MKPTR(JS_TAG_SYMBOL, p));
    return 0;
}

/* Add an object to 'queue'. 'owned' is TRUE if the queue owns its items. The
   global object is not a part of the baseline because the embedder saves its
   properties. */
static int js_realm_add_value(JSContext *ctx, JSRealmBaseline *r,
                              JSPointerTable *queue, BOOL owned, JSValueConst val)
{
    JSObject *p;

    if (JS_VALUE_GET_TAG(val) == JS_TAG_SYMBOL)
        return js_realm_add_symbol(ctx, r, JS_VALUE_GET_PTR(val));
    if (!JS_IsObject(val))
        return 0;
    p = JS_VALUE_GET_OBJ(val);
    if ((owned && p == JS_VALUE_GET_OBJ(ctx->global_obj)) ||
        js_pointer_find(queue, p) >= 0)
        return 0;
    if (js_pointer_add(ctx, queue, p) < 0)
        return -1;
    if (owned)
        JS_DupValue(ctx, val);
    return 0;
}

/* Add the prototype and the property values of 'p'. */
static int js_realm_add_properties(JSContext *ctx, JSRealmBaseline *r,
                                   JSPointerTable *queue, BOOL owned, JSObject *p)
{
    JSShapeProperty *prs;
    JSProperty *pr;
    int i, ret;

    if (js_realm_add_value(ctx, r, queue, owned, js_object_or_undefined(p->shape->proto)))
        return -1;
    /* A view's buffer is an internal slot, not an own property. Give it one
       realm index even when several preinstalled views share it. */
    if ((is_typed_array(p->class_id) || p->class_id == JS_CLASS_DATAVIEW) &&
        js_realm_add_value(ctx, r, queue, owned, JS_MKPTR(JS_TAG_OBJECT, p->u.typed_array->buffer)))
        return -1;
    if (p->class_id == JS_CLASS_ARRAY && p->fast_array) {
        for(i = 0; i < p->u.array.count; i++) {
            if (js_realm_add_value(ctx, r, queue, owned, p->u.array.u.values[i]))
                return -1;
        }
    }
    for(i = 0; i < p->shape->prop_count; i++) {
        /* the shape is modified by JS_AutoInitProperty() */
        prs = &get_shape_prop(p->shape)[i];
        pr = &p->prop[i];
        if (prs->atom == JS_ATOM_NULL)
            continue;
        if (!__JS_AtomIsTaggedInt(prs->atom) &&
            js_realm_add_symbol(ctx, r, ctx->rt->atom_array[prs->atom]))
            return -1;
        if (owned && (prs->flags & JS_PROP_TMASK) == JS_PROP_AUTOINIT) {
            if (JS_AutoInitProperty(ctx, p, prs->atom, pr, prs))
                return -1;
            prs = &get_shape_prop(p->shape)[i];
        }
        switch(prs->flags & JS_PROP_TMASK) {
        case JS_PROP_NORMAL:
            ret = js_realm_add_value(ctx, r, queue, owned, pr->u.value);
            break;
        case JS_PROP_GETSET:
            ret = js_realm_add_value(ctx, r, queue, owned,
                                     js_object_or_undefined(pr->u.getset.getter)) ||
                js_realm_add_value(ctx, r, queue, owned,
                                   js_object_or_undefined(pr->u.getset.setter));
            break;
        case JS_PROP_VARREF:
            ret = js_realm_add_value(ctx, r, queue, owned, *pr->u.var_ref->pvalue);
            break;
        default:
            ret = 0;
            break;
        }
        if (ret)
            return -1;
    }
    return 0;
}

/* Find the built-in objects from the references of the embedder and from the
   context, which is the only owner of some of them, such as the iterator
   prototypes. */
static int js_realm_find_objects(JSContext *ctx, JSRealmBaseline *r, JSObject *references)
{
    JSPointerTable *t = &r->objects;
    JSValueConst roots[] = {
        ctx->function_proto, ctx->function_ctor, ctx->array_ctor,
        ctx->regexp_ctor, ctx->promise_ctor, ctx->iterator_ctor,
        ctx->iterator_ctor_getset, ctx->iterator_proto,
        ctx->async_iterator_proto, ctx->array_proto_values,
        ctx->throw_type_error, ctx->eval_obj,
        ctx->error_ctor, ctx->error_back_trace,
        ctx->error_prepare_stack, ctx->error_stack_trace_limit,
    };
    int i;

    for(i = 0; i < references->u.array.count; i++) {
        JSValueConst val = references->u.array.u.values[i];
        if (!JS_IsObject(val) || js_pointer_find(t, JS_VALUE_GET_OBJ(val)) >= 0 ||
            JS_VALUE_GET_OBJ(val) == JS_VALUE_GET_OBJ(ctx->global_obj)) {
            JS_ThrowTypeError(ctx, "invalid continuation realm reference value");
            return -1;
        }
        if (js_realm_add_value(ctx, r, t, TRUE, val))
            return -1;
    }
    r->reference_count = t->count;
    for(i = 0; i < countof(roots); i++) {
        if (js_realm_add_value(ctx, r, t, TRUE, roots[i]))
            return -1;
    }
    for(i = 0; i < JS_NATIVE_ERROR_COUNT; i++) {
        if (js_realm_add_value(ctx, r, t, TRUE, ctx->native_error_proto[i]))
            return -1;
    }
    for(i = 0; i < ctx->rt->class_count; i++) {
        if (js_realm_add_value(ctx, r, t, TRUE, ctx->class_proto[i]))
            return -1;
    }
    for(i = 0; i < t->count; i++) {
        JSObject *p = t->items[i];
        if (js_realm_add_properties(ctx, r, t, TRUE, p))
            return -1;
        /* Self-hosted builtins (e.g. Iterator.zip, Array.fromAsync in quickjs-ng)
           are bytecode closures that capture built-in constructors like TypeError. */
        if (js_class_has_bytecode(p->class_id) && p->u.func.function_bytecode) {
            JSFunctionBytecode *b = p->u.func.function_bytecode;
            JSVarRef **var_refs = p->u.func.var_refs;
            int j;
            for(j = 0; var_refs && j < b->closure_var_count; j++) {
                if (var_refs[j] &&
                    js_realm_add_value(ctx, r, t, TRUE, *var_refs[j]->pvalue))
                    return -1;
            }
        }
    }
    return 0;
}

/* Find the functions and the symbols of the realm, also those which are only
   referenced by closures. The walk only depends on the graph, hence realms
   created by the same code number them identically. */
static int js_realm_find_functions(JSContext *ctx, JSRealmBaseline *r)
{
    JSPointerTable seen_s, *seen = &seen_s;
    int i, j, ret = -1;

    memset(seen, 0, sizeof(*seen));
    if (js_realm_add_value(ctx, r, seen, FALSE, ctx->global_obj) ||
        js_realm_add_value(ctx, r, seen, FALSE, ctx->global_var_obj))
        goto done;
    for(i = 0; i < r->objects.count; i++) {
        if (js_realm_add_value(ctx, r, seen, FALSE,
                               JS_MKPTR(JS_TAG_OBJECT, r->objects.items[i])))
            goto done;
    }
    for(i = 0; i < seen->count; i++) {
        JSObject *p = seen->items[i];
        if (js_realm_add_properties(ctx, r, seen, FALSE, p))
            goto done;
        if (js_class_has_bytecode(p->class_id) && p->u.func.function_bytecode) {
            JSFunctionBytecode *b = p->u.func.function_bytecode;
            JSVarRef **var_refs = p->u.func.var_refs;
            if (js_realm_add_function(ctx, r, b) ||
                js_realm_add_value(ctx, r, seen, FALSE,
                                   js_object_or_undefined(p->u.func.home_object)))
                goto done;
            for(j = 0; var_refs && j < b->closure_var_count; j++) {
                if (var_refs[j] &&
                    js_realm_add_value(ctx, r, seen, FALSE, *var_refs[j]->pvalue))
                    goto done;
            }
        }
    }
    ret = 0;
 done:
    js_pointer_free(ctx->rt, seen);
    return ret;
}

/* The numbers stored in a checkpoint are only valid in a realm with the same
   objects and functions. */
static int js_realm_compute_fingerprint(JSContext *ctx, JSRealmBaseline *r)
{
    BCWriterState w_s, *w = &w_s;
    uint64_t h = 0xcbf29ce484222325;
    uint32_t counts[4];
    int i, j, ret = -1;

    const char *ver = JS_GetVersion();
    h = js_fingerprint(h, ver, strlen(ver) + 1);
    counts[0] = r->objects.count;
    counts[1] = r->symbols.count;
    counts[2] = r->functions.count;
    counts[3] = r->templates.count;
    h = js_fingerprint(h, counts, sizeof(counts));
    for(i = 0; i < r->objects.count; i++) {
        JSObject *p = r->objects.items[i];
        counts[0] = p->class_id < JS_CLASS_INIT_COUNT ? p->class_id : 0;
        counts[1] = p->shape->prop_count - p->shape->deleted_prop_count;
        h = js_fingerprint(h, counts, 2 * sizeof(counts[0]));
    }

    memset(w, 0, sizeof(*w));
    w->ctx = ctx;
    w->allow_bytecode = TRUE;
    w->first_atom = JS_ATOM_END;
    js_dbuf_init(ctx, &w->dbuf);
    for(i = 0; i < r->functions.count; i++) {
        JSFunctionBytecode *b = r->functions.items[i];
        /* the nested functions have their own entry */
        w->skip_cpool = TRUE;
        if (JS_WriteFunctionTag(w, JS_MKPTR(JS_TAG_FUNCTION_BYTECODE, b)))
            goto done;
        w->skip_cpool = FALSE;
        for(j = 0; j < b->cpool_count; j++) {
            if (JS_VALUE_GET_TAG(b->cpool[j]) != JS_TAG_FUNCTION_BYTECODE &&
                JS_WriteObjectRec(w, b->cpool[j]))
                goto done;
        }
    }
    if (JS_WriteObjectAtoms(w))
        goto done;
    if (dbuf_error(&w->dbuf)) {
        JS_ThrowOutOfMemory(ctx);
        goto done;
    }
    r->fingerprint = js_fingerprint(h, w->dbuf.buf, w->dbuf.size);
    ret = 0;
 done:
    js_free(ctx, w->atom_to_idx);
    js_free(ctx, w->idx_to_atom);
    dbuf_free(&w->dbuf);
    return ret;
}

/* Return FALSE if the value of the property is not stored in the object. */
static BOOL js_realm_property(JSShapeProperty *prs, JSProperty *pr,
                              JSValueConst *pvalue, JSValueConst *psetter)
{
    *psetter = JS_UNDEFINED;
    switch(prs->flags & JS_PROP_TMASK) {
    case JS_PROP_NORMAL:
        *pvalue = pr->u.value;
        return TRUE;
    case JS_PROP_GETSET:
        *pvalue = js_object_or_undefined(pr->u.getset.getter);
        *psetter = js_object_or_undefined(pr->u.getset.setter);
        return TRUE;
    default:
        return FALSE;
    }
}

/* Return TRUE if all the own properties that can change are in the shape.
   The indexes of a String object are immutable. */
static BOOL js_realm_object_is_plain(JSObject *p)
{
    return !p->is_exotic || p->class_id == JS_CLASS_STRING ||
        (p->class_id == JS_CLASS_ARRAY && p->fast_array && p->u.array.count == 0);
}

static int js_realm_save_properties(JSContext *ctx, JSRealmBaseline *r)
{
    int i, j;

    r->states = js_mallocz_array(ctx, max_int(r->objects.count, 1), sizeof(r->states[0]));
    if (!r->states)
        return -1;
    for(i = 0; i < r->objects.count; i++)
        r->states[i].proto = JS_UNDEFINED;
    for(i = 0; i < r->objects.count; i++) {
        JSObject *p = r->objects.items[i];
        JSRealmObject *state = &r->states[i];
        JSShapeProperty *prs = get_shape_prop(p->shape);

        state->proto = JS_DupValue(ctx, js_object_or_undefined(p->shape->proto));
        state->extensible = p->extensible;
        state->first = r->property_count;
        state->count = -1;
        if (!js_realm_object_is_plain(p))
            continue;
        if (js_expand_array(ctx, &r->properties, &r->property_size,
                            r->property_count + p->shape->prop_count))
            return -1;
        for(j = 0; j < p->shape->prop_count; j++, prs++) {
            JSRealmProperty *rp = &r->properties[r->property_count];
            JSValueConst value, setter;
            if (prs->atom == JS_ATOM_NULL)
                continue;
            if (!js_realm_property(prs, &p->prop[j], &value, &setter))
                break;
            rp->atom = JS_DupAtom(ctx, prs->atom);
            rp->flags = prs->flags;
            rp->value = JS_DupValue(ctx, value);
            rp->setter = JS_DupValue(ctx, setter);
            r->property_count++;
        }
        if (j == p->shape->prop_count)
            state->count = r->property_count - state->first;
    }
    return 0;
}

/* Compare the stored bits. Equal values with a different representation, such
   as two equal strings, are reported as different. */
static BOOL js_is_same_representation(JSValueConst a, JSValueConst b)
{
    int tag = JS_VALUE_GET_NORM_TAG(a);

    if (tag != JS_VALUE_GET_NORM_TAG(b))
        return FALSE;
    if (tag == JS_TAG_FLOAT64) {
        JSFloat64Union x, y;
        x.d = JS_VALUE_GET_FLOAT64(a);
        y.d = JS_VALUE_GET_FLOAT64(b);
        return x.u64 == y.u64;
    }
    if (JS_VALUE_HAS_REF_COUNT(a))
        return JS_VALUE_GET_PTR(a) == JS_VALUE_GET_PTR(b);
    if (tag == JS_TAG_SHORT_BIG_INT)
        return JS_VALUE_GET_SHORT_BIG_INT(a) == JS_VALUE_GET_SHORT_BIG_INT(b);
    return JS_VALUE_GET_INT(a) == JS_VALUE_GET_INT(b);
}

/* Return -1 on interruption, otherwise a boolean. */
static int js_realm_object_is_unchanged(JSContext *ctx, JSRealmBaseline *r, int idx)
{
    JSObject *p = r->objects.items[idx];
    JSRealmObject *state = &r->states[idx];
    JSRealmProperty *rp = &r->properties[state->first];
    JSShapeProperty *prs = get_shape_prop(p->shape);
    JSValueConst value, setter;
    int i, count;

    if (state->count < 0 || !js_realm_object_is_plain(p) ||
        state->extensible != p->extensible ||
        state->count != p->shape->prop_count - p->shape->deleted_prop_count ||
        !js_is_same_representation(state->proto, js_object_or_undefined(p->shape->proto)))
        return FALSE;
    count = 0;
    for(i = 0; i < p->shape->prop_count; i++, prs++) {
        if (js_poll_interrupts(ctx))
            return -1;
        if (prs->atom == JS_ATOM_NULL)
            continue;
        if (rp[count].atom != prs->atom || rp[count].flags != prs->flags ||
            !js_realm_property(prs, &p->prop[i], &value, &setter) ||
            !js_is_same_representation(rp[count].value, value) ||
            !js_is_same_representation(rp[count].setter, setter))
            return FALSE;
        count++;
    }
    return TRUE;
}

int JS_SetContinuationRealmReferences(JSContext *ctx, JSValueConst values)
{
    JSCheckpointContext *s;
    JSRealmBaseline *r;

    if (JS_GetClassID(values) != JS_CLASS_ARRAY || !JS_VALUE_GET_OBJ(values)->fast_array) {
        JS_ThrowTypeError(ctx, "invalid continuation realm references");
        return -1;
    }
    s = js_checkpoint_context(ctx);
    if (!s)
        return -1;
    r = js_mallocz(ctx, sizeof(*r));
    if (!r)
        return -1;
    r->code = JS_UNDEFINED;
    if (js_realm_find_objects(ctx, r, JS_VALUE_GET_OBJ(values)) ||
        js_realm_find_functions(ctx, r) ||
        js_realm_compute_fingerprint(ctx, r) ||
        js_realm_save_properties(ctx, r)) {
        js_free_realm_baseline(ctx->rt, r);
        return -1;
    }
    js_free_realm_baseline(ctx->rt, s->baseline);
    s->baseline = r;
    return 0;
}

static JSContinuationClass *ck_find_class(JSContext *ctx, JSClassID class_id)
{
    JSContinuationClass *c;

    for(c = ctx->checkpoint->classes; c; c = c->next) {
        if (c->class_id == class_id)
            return c;
    }
    return NULL;
}

static BOOL js_is_stateless_continuation_class(JSContext *ctx, JSClassID class_id)
{
    JSContinuationClass *c = ck_find_class(ctx, class_id);
    return c && !c->write && !c->read;
}

JSValue JS_GetChangedContinuationRealmReferences(JSContext *ctx)
{
    JSRealmBaseline *r = js_get_realm_baseline(ctx);
    uint32_t count = 0;
    JSValue ret;
    int i;

    if (!r)
        return JS_EXCEPTION;
    if (ctx->rt->current_stack_frame)
        return JS_ThrowTypeError(ctx, "capture checkpoints between guest calls");
    ret = JS_NewArray(ctx);
    if (JS_IsException(ret))
        return ret;
    for(i = 0; i < r->objects.count; i++) {
        /* An embedder can install a mutable object even without evaluating
           a script. Its internal slots are not property descriptor changes. */
        JSObject *obj = r->objects.items[i];
        if (obj->class_id == JS_CLASS_PROMISE || obj->class_id == JS_CLASS_DATE ||
            (obj->class_id >= JS_CLASS_MAP && obj->class_id <= JS_CLASS_WEAKSET) ||
            (obj->class_id >= JS_CLASS_INIT_COUNT &&
             (!js_is_stateless_continuation_class(ctx, obj->class_id) ||
              obj->u.opaque != NULL))) {
            JS_FreeValue(ctx, ret);
            return JS_ThrowTypeError(ctx, "cannot checkpoint a mutable realm reference");
        }
        int unchanged = js_realm_object_is_unchanged(ctx, r, i);
        if (unchanged < 0 || js_poll_interrupts(ctx)) {
            JS_FreeValue(ctx, ret);
            return JS_EXCEPTION;
        }
        if (unchanged)
            continue;
        if (i >= r->reference_count) {
            JS_FreeValue(ctx, ret);
            return JS_ThrowTypeError(ctx, "continuation realm references do not include "
                                     "a built-in object that was modified");
        }
        if (JS_DefinePropertyValueUint32(ctx, ret, count++, JS_NewInt32(ctx, i),
                                         JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, ret);
            return JS_EXCEPTION;
        }
    }
    return ret;
}

int JS_LoadContinuationCode(JSContext *ctx, const char *input, size_t input_len,
                            const char *filename)
{
    JSRealmBaseline *r = js_get_realm_baseline(ctx);
    JSValue code;

    if (!r)
        return -1;
    if (!JS_IsUndefined(r->code)) {
        JS_ThrowTypeError(ctx, "continuation code has already been loaded");
        return -1;
    }
    code = JS_Eval(ctx, input, input_len, filename,
                   JS_EVAL_TYPE_GLOBAL | JS_EVAL_FLAG_COMPILE_ONLY);
    if (JS_IsException(code))
        return -1;
    /* also keeps the functions alive if js_realm_add_function() fails */
    r->code = code;
    /* An engine build always compiles the same source to the same functions,
       so the source can stand for them. */
    r->fingerprint = js_fingerprint(r->fingerprint, filename, strlen(filename) + 1);
    r->fingerprint = js_fingerprint(r->fingerprint, input, input_len);
    return js_realm_add_function(ctx, r, JS_VALUE_GET_PTR(code));
}

JSValue JS_RunContinuationCode(JSContext *ctx)
{
    JSRealmBaseline *r = js_get_realm_baseline(ctx);

    if (!r)
        return JS_EXCEPTION;
    if (JS_IsUndefined(r->code))
        return JS_ThrowTypeError(ctx, "continuation code has not been loaded");
    return JS_EvalFunction(ctx, JS_DupValue(ctx, r->code));
}

JSValue JS_GetGlobalLexicalObject(JSContext *ctx)
{
    return JS_DupValue(ctx, ctx->global_var_obj);
}

int JS_RestoreGlobalLexicalObject(JSContext *ctx, JSValueConst val)
{
    if (JS_GetClassID(val) != JS_CLASS_OBJECT || JS_VALUE_GET_OBJ(val)->shape->proto) {
        JS_ThrowTypeError(ctx, "invalid global lexical bindings");
        return -1;
    }
    set_value(ctx, &ctx->global_var_obj, JS_DupValue(ctx, val));
    return 0;
}

int JS_RegisterContinuationFunction(JSContext *ctx, const char *name,
                                    JSCFunctionData *func)
{
    JSCheckpointContext *s = js_checkpoint_context(ctx);
    JSContinuationFunction *f;
    JSAtom atom;

    if (!s)
        return -1;
    atom = JS_NewAtom(ctx, name);
    if (atom == JS_ATOM_NULL)
        return -1;
    for(f = s->functions; f; f = f->next) {
        if (f->name == atom || f->func == func) {
            JS_ThrowTypeError(ctx, "continuation function already registered: %s", name);
            goto fail;
        }
    }
    f = js_malloc(ctx, sizeof(*f));
    if (!f)
        goto fail;
    f->name = atom;
    f->func = func;
    f->next = s->functions;
    s->functions = f;
    return 0;
 fail:
    JS_FreeAtom(ctx, atom);
    return -1;
}

int JS_RegisterContinuationClass(JSContext *ctx, const char *name, JSClassID class_id,
                                 JSContinuationClassWrite *write,
                                 JSContinuationClassRead *read)
{
    JSCheckpointContext *s = js_checkpoint_context(ctx);
    JSContinuationClass *c;
    JSAtom atom;

    if (!s)
        return -1;
    if (class_id < JS_CLASS_INIT_COUNT || !JS_IsRegisteredClass(ctx->rt, class_id) ||
        (write == NULL) != (read == NULL)) {
        JS_ThrowTypeError(ctx, "invalid continuation class: %s", name);
        return -1;
    }
    if (!write) {
        const JSClass *cl = &ctx->rt->class_array[class_id];
        if (cl->finalizer || cl->gc_mark || cl->call || cl->exotic) {
            JS_ThrowTypeError(ctx, "invalid continuation class: %s", name);
            return -1;
        }
    }
    atom = JS_NewAtom(ctx, name);
    if (atom == JS_ATOM_NULL)
        return -1;
    for(c = s->classes; c; c = c->next) {
        if (c->name == atom || c->class_id == class_id) {
            JS_ThrowTypeError(ctx, "continuation class already registered: %s", name);
            goto fail;
        }
    }
    c = js_malloc(ctx, sizeof(*c));
    if (!c)
        goto fail;
    c->name = atom;
    c->class_id = class_id;
    c->write = write;
    c->read = read;
    c->next = s->classes;
    s->classes = c;
    return 0;
 fail:
    JS_FreeAtom(ctx, atom);
    return -1;
}

/* Checkpoint state */

enum {
    /* kinds of nodes */
    CK_NODE_FUNCTION,   /* JSFunctionBytecode */
    CK_NODE_FRAME,      /* JSAsyncFunctionState */
    CK_NODE_VAR_REF,    /* JSVarRef */
    CK_NODE_GLOBAL_VAR, /* JSVarRef of the global object */
    CK_NODE_RESOLVED,   /* JSPromiseFunctionDataResolved */
    CK_NODE_HOST_OBJECT, /* JSObject of a registered class */
    CK_NODE_OBJECT,     /* JSObject: add the class ID */
};

enum {
    /* tags of the values which are not handled by JS_WriteObjectRec() */
    CK_TAG_NODE = 64,
    CK_TAG_GLOBAL_OBJECT,
    CK_TAG_REALM_OBJECT,
    CK_TAG_REALM_FUNCTION,
    CK_TAG_TEMPLATE,
    CK_TAG_SYMBOL,
    CK_TAG_ATOM_STRING,
    CK_TAG_SHARED_STRING,
    CK_TAG_STRING_REFERENCE,
    CK_TAG_UNINITIALIZED,
    CK_TAG_CATCH_OFFSET,
};

enum {
    CK_ATOM_STRING,
    CK_ATOM_GLOBAL_SYMBOL,
    CK_ATOM_SYMBOL,
    CK_ATOM_UNNAMED_SYMBOL,
    CK_ATOM_PRIVATE,
    CK_ATOM_REALM,
};

typedef struct CKNodeInfo {
    int kind;
    JSAtom name; /* CK_NODE_GLOBAL_VAR, CK_NODE_HOST_OBJECT */
} CKNodeInfo;

typedef struct CKSection {
    DynBuf buf;
    int last_node;
} CKSection;

typedef struct CKMapIterPending {
    JSObject *iter_obj;
    int64_t idx;
} CKMapIterPending;

/* Borrowed from the guest while GC is suspended. Neither a waiting key nor
   its value is part of the saved graph until the key is reachable. */
typedef struct CKWeakEntry {
    JSValue key, value;
    int owner, finrec_idx;
    int next;
} CKWeakEntry;

typedef struct JSCheckpoint {
    JSContext *ctx;
    JSRealmBaseline *realm;
    BOOL reading;
    BCWriterState w; /* if !reading */
    BCReaderState r; /* if reading */
    JSPointerTable nodes; /* not hashed when reading. Reading owns them. */
    CKNodeInfo *infos;
    int info_size;
    JSPointerTable strings; /* strings with several references */
    JSPointerTable shapes; /* owned when reading */
    JSPointerTable finrec_entries; /* JSFinRecEntry */

    int last_node; /* last node referenced in the current section */

    /* writing: sections which are not the current one */
    CKSection shapes_out, weak_out, context_out;
    JSPointerTable weak_keys; /* object or symbol pointer -> index in weak_heads */
    int *weak_heads;
    int weak_heads_size;
    CKWeakEntry *waiting;
    int waiting_count, waiting_size;

    /* objects of the registered classes and their saved state */
    JSValue *host_states; /* pairs object, state */
    int host_state_count, host_state_size;

    /* reading: Map/Set iterators resolved once maps are populated */
    CKMapIterPending *map_iters;
    int map_iter_count, map_iter_size;
} JSCheckpoint;

static int ck_invalid(JSCheckpoint *s)
{
    JS_ThrowSyntaxError(s->ctx, "invalid continuation");
    return -1;
}

static int ck_unsupported(JSCheckpoint *s, const char *what)
{
    JS_ThrowTypeError(s->ctx, "cannot save %s in a continuation", what);
    return -1;
}

/* Exchange the current output section with another one. */
static void ck_swap_section(JSCheckpoint *s, CKSection *out)
{
    CKSection tmp = *out;

    out->buf = s->w.dbuf;
    out->last_node = s->last_node;
    s->w.dbuf = tmp.buf;
    s->last_node = tmp.last_node;
}

/* signed integer with a variable length */
static int ck_int(JSCheckpoint *s, int64_t *pv)
{
    uint64_t v;
    uint8_t b;
    int shift;

    if (s->reading) {
        v = 0;
        for(shift = 0; shift < 64; shift += 7) {
            if (bc_get_u8(&s->r, &b))
                return -1;
            v |= (uint64_t)(b & 0x7f) << shift;
            if (!(b & 0x80)) {
                *pv = (int64_t)(v >> 1) ^ -(int64_t)(v & 1);
                return 0;
            }
        }
        return ck_invalid(s);
    } else {
        v = ((uint64_t)*pv << 1) ^ (uint64_t)(*pv >> 63);
        while (v >= 0x80) {
            bc_put_u8(&s->w, v | 0x80);
            v >>= 7;
        }
        bc_put_u8(&s->w, v);
        return 0;
    }
}

/* number in [0, max] */
static int ck_count(JSCheckpoint *s, int *pv, int64_t max)
{
    int64_t v = s->reading ? 0 : *pv;
    if (ck_int(s, &v))
        return -1;
    if (v < 0 || v > min_int64(max, INT32_MAX))
        return ck_invalid(s);
    *pv = v;
    return 0;
}

/* number of items, each of which needs at least one byte */
static int ck_length(JSCheckpoint *s, int *pv)
{
    return ck_count(s, pv, s->reading ? s->r.buf_end - s->r.ptr : INT32_MAX);
}

/* integer, enum or bit field */
#define CK_FIELD(s, field)                      \
    do {                                        \
        int64_t ck_v = (s)->reading ? 0 : (int64_t)(field); \
        if (ck_int(s, &ck_v))                   \
            return -1;                          \
        if ((s)->reading)                       \
            (field) = ck_v;                     \
    } while (0)

#define CK(expr)                                \
    do {                                        \
        if (expr)                               \
            return -1;                          \
    } while (0)

/* Byte copies can be large even for a graph with just one node. */
static int ck_append(JSContext *ctx, DynBuf *out, const uint8_t *buf, size_t size)
{
    const size_t interval = 64 * 1024;
    while (size) {
        size_t chunk = size;
        if (ctx->rt->interrupt_handler && size > interval) {
            CK(__js_poll_interrupts(ctx));
            chunk = interval;
        }
        if (dbuf_put(out, buf, chunk)) {
            JS_ThrowOutOfMemory(ctx);
            return -1;
        }
        buf += chunk;
        size -= chunk;
    }
    return 0;
}

static int ck_bytes(JSCheckpoint *s, uint8_t *buf, size_t size)
{
    if (s->reading)
        return bc_get_buf(&s->r, buf, size);
    return ck_append(s->ctx, &s->w.dbuf, buf, size);
}

static int ck_atom(JSCheckpoint *s, JSAtom *patom)
{
    return s->reading ? bc_get_atom(&s->r, patom) : bc_put_atom(&s->w, *patom);
}

/* Return the node number or -1 if exception. */
static int ck_add_node(JSCheckpoint *s, void *ptr, int kind, JSAtom name)
{
    int idx = js_pointer_find(&s->nodes, ptr);

    if (idx >= 0)
        return idx;
    if (js_expand_array(s->ctx, &s->infos, &s->info_size, s->nodes.count + 1))
        return -1;
    idx = js_pointer_add(s->ctx, &s->nodes, ptr);
    if (idx >= 0) {
        s->infos[idx].kind = kind;
        s->infos[idx].name = name;
    }
    return idx;
}

static int ck_add_object(JSCheckpoint *s, JSObject *p)
{
    JSContinuationClass *c;

    if (p->class_id < JS_CLASS_INIT_COUNT)
        return ck_add_node(s, p, CK_NODE_OBJECT + p->class_id, JS_ATOM_NULL);
    c = ck_find_class(s->ctx, p->class_id);
    if (!c) {
        char buf[ATOM_GET_STR_BUF_SIZE];
        return ck_unsupported(s, JS_AtomGetStr(s->ctx, buf, sizeof(buf),
                                               s->ctx->rt->class_array[p->class_id].class_name));
    }
    return ck_add_node(s, p, CK_NODE_HOST_OBJECT, c->name);
}

/* Node number or -1. The numbers are relative because most references are to
   the node which follows the last one. This compresses better. */
static int ck_node_index(JSCheckpoint *s, int *pidx)
{
    int64_t v = s->reading ? 0 : (int64_t)*pidx - s->last_node;

    CK(ck_int(s, &v));
    if (s->reading) {
        if (v < -1 - (int64_t)s->last_node || v >= (int64_t)s->nodes.count - s->last_node)
            return ck_invalid(s);
        *pidx = s->last_node + v;
    }
    if (*pidx >= 0)
        s->last_node = *pidx;
    return 0;
}

/* Reference to a node which is not a value. It can be NULL. When reading, the
   result is borrowed. */
static int ck_node(JSCheckpoint *s, void **pptr, int kind, JSAtom name)
{
    int idx = -1;

    if (!s->reading)
        CK(js_poll_interrupts(s->ctx));
    if (!s->reading && *pptr) {
        idx = ck_add_node(s, *pptr, kind, name);
        if (idx < 0)
            return -1;
    }
    CK(ck_node_index(s, &idx));
    if (s->reading) {
        *pptr = NULL;
        if (idx >= 0) {
            int kind1 = s->infos[idx].kind;
            if (kind1 != kind &&
                !(kind == CK_NODE_VAR_REF && kind1 == CK_NODE_GLOBAL_VAR))
                return ck_invalid(s);
            *pptr = s->nodes.items[idx];
        }
    }
    return 0;
}

static int ck_put_index(JSCheckpoint *s, int tag, int idx)
{
    if (idx < 0)
        return -1;
    bc_put_u8(&s->w, tag);
    bc_put_leb128(&s->w, idx);
    return 0;
}

static int ck_put_node(JSCheckpoint *s, int idx)
{
    if (idx < 0)
        return -1;
    bc_put_u8(&s->w, CK_TAG_NODE);
    return ck_node_index(s, &idx);
}

static int ck_put_string(JSCheckpoint *s, JSValueConst val)
{
    BOOL is_shared = js_rc(JS_VALUE_GET_PTR(val))->ref_count > 1;
    BCWriterState *w = &s->w;
    JSValue str;
    JSString *p;
    int idx, ret;

    /* A rope is replaced by its flat string, which it then owns. */
    str = JS_ToString(s->ctx, val);
    if (JS_IsException(str))
        return -1;
    p = JS_VALUE_GET_STRING(str);
    if (p->atom_type == JS_ATOM_TYPE_STRING) {
        bc_put_u8(w, CK_TAG_ATOM_STRING);
        ret = bc_put_atom(w, js_get_atom_index(s->ctx->rt, p));
    } else if (!is_shared) {
        ret = JS_WriteObjectRec(w, str);
    } else if ((idx = js_pointer_find(&s->strings, p)) >= 0) {
        ret = ck_put_index(s, CK_TAG_STRING_REFERENCE, idx);
    } else {
        ret = js_pointer_add(s->ctx, &s->strings, p) < 0 ? -1 : 0;
        bc_put_u8(w, CK_TAG_SHARED_STRING);
        JS_WriteString(w, p);
    }
    JS_FreeValue(s->ctx, str);
    return ret;
}

static int ck_put_value(JSCheckpoint *s, JSValueConst val)
{
    JSContext *ctx = s->ctx;
    JSFunctionBytecode *b;
    JSObject *p;
    int idx;

    CK(js_poll_interrupts(ctx));
    switch(JS_VALUE_GET_NORM_TAG(val)) {
    case JS_TAG_OBJECT:
        p = JS_VALUE_GET_OBJ(val);
        if ((idx = js_pointer_find(&s->realm->objects, p)) >= 0)
            return ck_put_index(s, CK_TAG_REALM_OBJECT, idx);
        if ((idx = js_pointer_find(&s->realm->templates, p)) >= 0)
            return ck_put_index(s, CK_TAG_TEMPLATE, idx);
        if (p == JS_VALUE_GET_OBJ(ctx->global_obj)) {
            bc_put_u8(&s->w, CK_TAG_GLOBAL_OBJECT);
            return 0;
        }
        return ck_put_node(s, ck_add_object(s, p));
    case JS_TAG_FUNCTION_BYTECODE:
        b = JS_VALUE_GET_PTR(val);
        if ((idx = js_pointer_find(&s->realm->functions, b)) >= 0)
            return ck_put_index(s, CK_TAG_REALM_FUNCTION, idx);
        if (b->realm && b->realm != ctx)
            return ck_unsupported(s, "a function of another realm");
        return ck_put_node(s, ck_add_node(s, b, CK_NODE_FUNCTION, JS_ATOM_NULL));
    case JS_TAG_SYMBOL:
        bc_put_u8(&s->w, CK_TAG_SYMBOL);
        return bc_put_atom(&s->w, js_symbol_to_atom(ctx, val));
    case JS_TAG_STRING:
    case JS_TAG_STRING_ROPE:
        return ck_put_string(s, val);
    case JS_TAG_UNINITIALIZED:
        bc_put_u8(&s->w, CK_TAG_UNINITIALIZED);
        return 0;
    case JS_TAG_CATCH_OFFSET:
        return ck_put_index(s, CK_TAG_CATCH_OFFSET, JS_VALUE_GET_INT(val));
    case JS_TAG_MODULE:
        return ck_unsupported(s, "a module");
    default:
        return JS_WriteObjectRec(&s->w, val);
    }
}

/* Weak entries and context data are discovered early but decoded after all
   nodes. A shared string defined there could be referenced before its first
   occurrence. Write those strings inline instead. */
static int ck_put_late_value(JSCheckpoint *s, JSValueConst value)
{
    if (JS_IsString(value))
        return JS_WriteObjectRec(&s->w, value);
    return ck_put_value(s, value);
}

static void *ck_get_item(JSCheckpoint *s, const JSPointerTable *t)
{
    uint32_t idx;

    if (bc_get_leb128(&s->r, &idx))
        return NULL;
    if (idx >= t->count) {
        ck_invalid(s);
        return NULL;
    }
    return t->items[idx];
}

static JSValue ck_get_value(JSCheckpoint *s)
{
    JSContext *ctx = s->ctx;
    BCReaderState *r = &s->r;
    const JSPointerTable *table;
    uint32_t idx;
    JSAtom atom;
    JSString *p;
    JSValue val;
    uint8_t tag;
    void *ptr;
    int kind, node;

    if (r->ptr < r->buf_end && *r->ptr < CK_TAG_NODE) {
        /* only the primitive values are written with these tags */
        switch(*r->ptr) {
        case BC_TAG_NULL:
        case BC_TAG_UNDEFINED:
        case BC_TAG_BOOL_FALSE:
        case BC_TAG_BOOL_TRUE:
        case BC_TAG_INT32:
        case BC_TAG_FLOAT64:
        case BC_TAG_STRING:
        case BC_TAG_BIG_INT:
            return JS_ReadObjectRec(r);
        default:
            goto invalid;
        }
    }
    if (bc_get_u8(r, &tag))
        return JS_EXCEPTION;
    kind = JS_TAG_OBJECT;
    switch(tag) {
    case CK_TAG_NODE:
        if (ck_node_index(s, &node))
            return JS_EXCEPTION;
        if (node < 0)
            goto invalid;
        ptr = s->nodes.items[node];
        if (s->infos[node].kind == CK_NODE_FUNCTION)
            kind = JS_TAG_FUNCTION_BYTECODE;
        else if (s->infos[node].kind < CK_NODE_HOST_OBJECT)
            goto invalid;
        return JS_DupValue(ctx, JS_MKPTR(kind, ptr));
    case CK_TAG_GLOBAL_OBJECT:
        return JS_DupValue(ctx, ctx->global_obj);
    case CK_TAG_REALM_OBJECT:
        table = &s->realm->objects;
        break;
    case CK_TAG_TEMPLATE:
        table = &s->realm->templates;
        break;
    case CK_TAG_REALM_FUNCTION:
        table = &s->realm->functions;
        kind = JS_TAG_FUNCTION_BYTECODE;
        break;
    case CK_TAG_STRING_REFERENCE:
        table = &s->strings;
        kind = JS_TAG_STRING;
        break;
    case CK_TAG_SYMBOL:
    case CK_TAG_ATOM_STRING:
        if (bc_get_atom(r, &atom))
            return JS_EXCEPTION;
        if (__JS_AtomIsTaggedInt(atom) || atom == JS_ATOM_NULL ||
            (ctx->rt->atom_array[atom]->atom_type == JS_ATOM_TYPE_STRING) !=
            (tag == CK_TAG_ATOM_STRING)) {
            JS_FreeAtom(ctx, atom);
            goto invalid;
        }
        val = JS_DupValue(ctx, JS_MKPTR(tag == CK_TAG_SYMBOL ? JS_TAG_SYMBOL : JS_TAG_STRING,
                                        ctx->rt->atom_array[atom]));
        JS_FreeAtom(ctx, atom);
        return val;
    case CK_TAG_SHARED_STRING:
        p = JS_ReadString(r);
        if (!p)
            return JS_EXCEPTION;
        val = JS_MKPTR(JS_TAG_STRING, p);
        /* 'strings' owns a reference so that the number stays valid */
        if (js_expand_array(ctx, &s->strings.items, &s->strings.size, s->strings.count + 1)) {
            JS_FreeValue(ctx, val);
            return JS_EXCEPTION;
        }
        s->strings.items[s->strings.count++] = p;
        return JS_DupValue(ctx, val);
    case CK_TAG_UNINITIALIZED:
        return JS_UNINITIALIZED;
    case CK_TAG_CATCH_OFFSET:
        if (bc_get_leb128(r, &idx))
            return JS_EXCEPTION;
        return JS_NewCatchOffset(ctx, idx);
    default:
        goto invalid;
    }
    ptr = ck_get_item(s, table);
    if (!ptr)
        return JS_EXCEPTION;
    return JS_DupValue(ctx, JS_MKPTR(kind, ptr));
 invalid:
    ck_invalid(s);
    return JS_EXCEPTION;
}

static int ck_value(JSCheckpoint *s, JSValue *pval)
{
    JSValue val;

    if (!s->reading)
        return ck_put_value(s, *pval);
    val = ck_get_value(s);
    if (JS_IsException(val))
        return -1;
    *pval = val;
    return 0;
}

static int ck_values(JSCheckpoint *s, JSValue *tab, int count)
{
    int i;

    for(i = 0; i < count; i++)
        CK(ck_value(s, &tab[i]));
    return 0;
}

/* object or NULL */
static int ck_object(JSCheckpoint *s, JSObject **pp)
{
    JSValue val;

    val = s->reading ? JS_UNDEFINED : (JSValue)js_object_or_undefined(*pp);
    CK(ck_value(s, &val));
    if (s->reading) {
        if (!JS_IsObject(val) && !JS_IsUndefined(val)) {
            JS_FreeValue(s->ctx, val);
            return ck_invalid(s);
        }
        *pp = JS_IsObject(val) ? JS_VALUE_GET_OBJ(val) : NULL;
    }
    return 0;
}

/* object of class 'class_id', or undefined if 'optional' */
static int ck_object_of_class(JSCheckpoint *s, JSValue *pval, JSClassID class_id, BOOL optional)
{
    CK(ck_value(s, pval));
    if (s->reading && JS_GetClassID(*pval) != class_id &&
        !(optional && JS_IsUndefined(*pval))) {
        JS_FreeValue(s->ctx, *pval);
        *pval = JS_UNDEFINED;
        return ck_invalid(s);
    }
    return 0;
}

static int ck_string(JSCheckpoint *s, JSString **pp)
{
    JSValue val;

    val = s->reading ? JS_UNDEFINED : JS_MKPTR(JS_TAG_STRING, *pp);
    CK(ck_value(s, &val));
    if (s->reading) {
        if (JS_VALUE_GET_TAG(val) != JS_TAG_STRING) {
            JS_FreeValue(s->ctx, val);
            return ck_invalid(s);
        }
        *pp = JS_VALUE_GET_STRING(val);
    }
    return 0;
}

/* suspended async function data or NULL */
static int ck_frame(JSCheckpoint *s, JSAsyncFunctionData **pp)
{
    void *ptr = s->reading ? NULL : *pp;

    CK(ck_node(s, &ptr, CK_NODE_FRAME, JS_ATOM_NULL));
    if (s->reading) {
        if (ptr)
            js_rc(ptr)->ref_count++;
        *pp = ptr;
    }
    return 0;
}

/* Return TRUE if 'ref' is a JS_PROP_VARREF variable on the global object. */
static BOOL ck_is_global_var(JSCheckpoint *s, JSVarRef *ref, JSAtom name)
{
    JSObject *p = JS_VALUE_GET_OBJ(s->ctx->global_obj);
    JSShapeProperty *prs;
    JSProperty *pr;

    if (name == JS_ATOM_NULL)
        return FALSE;
    prs = find_own_property(&pr, p, name);
    if (!prs || (prs->flags & JS_PROP_TMASK) != JS_PROP_VARREF || pr->u.var_ref != ref)
        return FALSE;
    return TRUE;
}

static int ck_var_ref(JSCheckpoint *s, JSVarRef **pref, JSAtom name)
{
    void *ptr = s->reading ? NULL : *pref;
    int kind = CK_NODE_VAR_REF;

    if (!s->reading) {
        if (!ptr)
            return ck_unsupported(s, "a variable of a module");
        if (js_pointer_find(&s->nodes, ptr) < 0 && ck_is_global_var(s, ptr, name))
            kind = CK_NODE_GLOBAL_VAR;
    }
    CK(ck_node(s, &ptr, kind, name));
    if (s->reading) {
        if (!ptr)
            return ck_invalid(s);
        js_rc(ptr)->ref_count++;
        *pref = ptr;
    }
    return 0;
}

/* Shapes and properties */

static int ck_put_shape(JSCheckpoint *s, JSShape *sh)
{
    JSShapeProperty *prs;
    int i, count, idx;

    idx = js_pointer_find(&s->shapes, sh);
    if (idx >= 0)
        return idx;
    idx = js_pointer_add(s->ctx, &s->shapes, sh);
    if (idx < 0)
        return -1;
    ck_swap_section(s, &s->shapes_out);
    count = sh->prop_count - sh->deleted_prop_count;
    if (ck_object(s, &sh->proto) || ck_count(s, &count, INT32_MAX))
        idx = -1;
    for(i = 0, prs = get_shape_prop(sh); i < sh->prop_count && idx >= 0; i++, prs++) {
        if (js_poll_interrupts(s->ctx)) {
            idx = -1;
            break; /* restore the active section before returning */
        }
        if (prs->atom == JS_ATOM_NULL)
            continue;
        if (bc_put_atom(&s->w, prs->atom))
            idx = -1;
        bc_put_u8(&s->w, prs->flags);
    }
    ck_swap_section(s, &s->shapes_out);
    return idx;
}

/* same as add_property() but without an object */
static int ck_add_shape_property(JSContext *ctx, JSShape **psh, JSAtom atom, int flags)
{
    JSShape *sh = *psh, *new_sh;

    new_sh = find_hashed_shape_prop(ctx->rt, sh, atom, flags);
    if (new_sh) {
        *psh = js_dup_shape(new_sh);
        js_free_shape(ctx->rt, sh);
        return 0;
    }
    if (js_rc(sh)->ref_count != 1) {
        new_sh = js_clone_shape(ctx, sh);
        if (!new_sh)
            return -1;
        new_sh->is_hashed = TRUE;
        js_shape_hash_link(ctx->rt, new_sh);
        js_free_shape(ctx->rt, sh);
        *psh = new_sh;
    }
    return add_shape_property(ctx, psh, NULL, atom, flags);
}

static int ck_get_shapes(JSCheckpoint *s)
{
    JSContext *ctx = s->ctx;
    JSPointerTable *t = &s->shapes;
    int i, j, count, prop_count;

    CK(ck_length(s, &count));
    if (count > 0) {
        t->items = js_malloc_array(ctx, count, sizeof(t->items[0]));
        if (!t->items)
            return -1;
    }
    for(i = 0; i < count; i++) {
        JSObject *proto;
        JSShape *sh;

        CK(ck_object(s, &proto));
        sh = find_hashed_shape_proto(ctx->rt, proto);
        sh = sh ? js_dup_shape(sh) : js_new_shape(ctx, proto);
        if (proto)
            JS_FreeValue(ctx, JS_MKPTR(JS_TAG_OBJECT, proto));
        if (!sh)
            return -1;
        t->items[t->count++] = sh;
        CK(ck_length(s, &prop_count));
        for(j = 0; j < prop_count; j++) {
            JSAtom atom;
            uint8_t flags;
            int ret;
            CK(bc_get_atom(&s->r, &atom));
            ret = bc_get_u8(&s->r, &flags);
            if (!ret && atom == JS_ATOM_NULL)
                ret = ck_invalid(s);
            if (!ret)
                ret = ck_add_shape_property(ctx, &sh, atom, flags);
            JS_FreeAtom(ctx, atom);
            t->items[i] = sh;
            CK(ret);
        }
    }
    return 0;
}

/* On error, the property can be freed. */
static int ck_property(JSCheckpoint *s, JSProperty *pr, int flags)
{
    JSContext *ctx = s->ctx;

    switch(flags & JS_PROP_TMASK) {
    case JS_PROP_NORMAL:
        return ck_value(s, &pr->u.value);
    case JS_PROP_GETSET:
        if (s->reading) {
            pr->u.getset.getter = NULL;
            pr->u.getset.setter = NULL;
        }
        if (ck_object(s, &pr->u.getset.getter) || ck_object(s, &pr->u.getset.setter)) {
            if (s->reading)
                free_property(ctx->rt, pr, flags);
            return -1;
        }
        return 0;
    case JS_PROP_VARREF:
        return ck_var_ref(s, &pr->u.var_ref, JS_ATOM_NULL);
    case JS_PROP_AUTOINIT:
    default:
        /* the prototype of a function is only created when it is used */
        if (s->reading) {
            pr->u.init.realm_and_id = (uintptr_t)JS_DupContext(ctx) | JS_AUTOINIT_ID_PROTOTYPE;
            pr->u.init.opaque = NULL;
        } else if (js_autoinit_get_id(pr) != JS_AUTOINIT_ID_PROTOTYPE) {
            return ck_unsupported(s, "a built-in property which is not initialized");
        }
        return 0;
    }
}

static int ck_properties(JSCheckpoint *s, JSObject *p)
{
    JSContext *ctx = s->ctx;
    JSShapeProperty *prs;
    JSProperty *prop;
    JSShape *sh;
    int64_t v;
    int i, idx;

    /* the shape number and the object flags share an integer */
    if (!s->reading) {
        idx = ck_put_shape(s, p->shape);
        if (idx < 0)
            return -1;
        v = ((int64_t)idx << 3) | p->extensible | (p->is_constructor << 1) | (p->fast_array << 2);
        CK(ck_int(s, &v));
        for(i = 0, prs = get_shape_prop(p->shape); i < p->shape->prop_count; i++, prs++) {
            CK(js_poll_interrupts(ctx));
            if (prs->atom != JS_ATOM_NULL)
                CK(ck_property(s, &p->prop[i], prs->flags));
        }
        return 0;
    }

    CK(ck_int(s, &v));
    if (v < 0 || (v >> 3) >= s->shapes.count)
        return ck_invalid(s);
    sh = s->shapes.items[v >> 3];
    p->extensible = v & 1;
    p->is_constructor = (v >> 1) & 1;
    p->fast_array = (v >> 2) & 1;
    prop = js_malloc_array(ctx, sh->prop_size, sizeof(prop[0]));
    if (!prop)
        return -1;
    prs = get_shape_prop(sh);
    for(i = 0; i < sh->prop_count; i++) {
        if (ck_property(s, &prop[i], prs[i].flags)) {
            while (--i >= 0)
                free_property(ctx->rt, &prop[i], prs[i].flags);
            js_free(ctx, prop);
            return -1;
        }
    }
    /* the object was created with an empty shape */
    js_free(ctx, p->prop);
    js_free_shape(ctx->rt, p->shape);
    p->prop = prop;
    p->shape = js_dup_shape(sh);
    return 0;
}

/* Object contents. The order of the fields is the order in the file. */

/* When reading, allocate the zeroed internal data of the object. */
static void *ck_payload(JSCheckpoint *s, JSObject *p, size_t size)
{
    if (s->reading)
        p->u.opaque = js_mallocz(s->ctx, size);
    return p->u.opaque;
}

static const struct {
    JSCFunctionData *func;
    uint8_t data_len;
} ck_functions[] = {
    { js_promise_all_resolve_element, 5 },
    { js_promise_then_finally_func, 2 },
    { js_promise_finally_value_thunk, 1 },
    { js_promise_finally_thrower, 1 },
    { js_promise_executor, 2 },
    { js_async_generator_resolve_function, 1 },
    { js_async_from_sync_iterator_unwrap, 1 },
    { js_proxy_revoke, 1 },
    { js_sync_dispose_wrapper, 1 },
    { js_async_dispose_to_undef, 0 },
    { js_async_dispose_rethrow, 1 },
    { js_async_dispose_step, 3 },
};

static int ck_c_function_data(JSCheckpoint *s, JSObject *p)
{
    JSCFunctionDataRecord *d = p->u.c_function_data_record;
    JSContinuationFunction *f = s->ctx->checkpoint->functions;
    JSCFunctionData *func = NULL;
    JSAtom name = JS_ATOM_NULL;
    int i, n;

    if (!s->reading) {
        for(i = 0; i < countof(ck_functions) && ck_functions[i].func != d->func; i++)
            continue;
        while (i == countof(ck_functions) && f && f->func != d->func)
            f = f->next;
        if (i == countof(ck_functions) && !f)
            return ck_unsupported(s, "a native function which is not registered");
        n = d->data_len;
    }
    CK(ck_count(s, &i, countof(ck_functions)));
    if (i < countof(ck_functions)) {
        func = ck_functions[i].func;
    } else if (!s->reading) {
        CK(ck_atom(s, &f->name));
    } else {
        CK(ck_atom(s, &name));
        while (f && f->name != name)
            f = f->next;
        JS_FreeAtom(s->ctx, name);
        if (!f) {
            JS_ThrowTypeError(s->ctx, "continuation function is not registered");
            return -1;
        }
        func = f->func;
    }
    CK(ck_count(s, &n, 255));
    if (i < countof(ck_functions) && n != ck_functions[i].data_len)
        return s->reading ? ck_invalid(s) : ck_unsupported(s, "an unknown built-in function");
    d = ck_payload(s, p, sizeof(*d) + n * sizeof(d->data[0]));
    if (!d)
        return -1;
    if (s->reading) {
        d->func = func;
        d->data_len = n;
    }
    CK_FIELD(s, d->length);
    CK_FIELD(s, d->magic);
    return ck_values(s, d->data, n);
}

static int ck_array(JSCheckpoint *s, JSObject *p)
{
    int i, n = p->u.array.count;
    BOOL is_mapped = (p->class_id == JS_CLASS_MAPPED_ARGUMENTS);

    if (!p->fast_array)
        return 0;
    CK(ck_length(s, &n));
    if (n == 0)
        return 0;
    if (s->reading) {
        p->u.array.u.ptr = js_mallocz_array(s->ctx, n, is_mapped ? sizeof(JSVarRef *) :
                                            sizeof(JSValue));
        if (!p->u.array.u.ptr)
            return -1;
        if (p->class_id == JS_CLASS_ARRAY)
            p->u.array.u1.size = n;
    }
    for(i = 0; i < n; i++) {
        if (is_mapped)
            CK(ck_var_ref(s, &p->u.array.u.var_refs[i], JS_ATOM_NULL));
        else
            CK(ck_value(s, &p->u.array.u.values[i]));
        if (s->reading)
            p->u.array.count = i + 1;
    }
    return 0;
}

static int ck_closure(JSCheckpoint *s, JSObject *p)
{
    JSFunctionBytecode *b = p->u.func.function_bytecode;
    int i;

    CK(ck_object(s, &p->u.func.home_object));
    for(i = 0; i < b->closure_var_count; i++)
        CK(ck_var_ref(s, &p->u.func.var_refs[i], b->closure_var[i].var_name));
    return 0;
}

static int ck_for_in_iterator(JSCheckpoint *s, JSObject *p)
{
    JSForInIterator *it = ck_payload(s, p, sizeof(*it));

    if (!it)
        return -1;
    CK(ck_value(s, &it->obj));
    CK_FIELD(s, it->is_array);
    CK_FIELD(s, it->array_length);
    CK_FIELD(s, it->idx);
    return 0;
}

static bool ck_buffer_class(JSClassID id)
{
    return id == JS_CLASS_ARRAY_BUFFER || id == JS_CLASS_SHARED_ARRAY_BUFFER;
}

/* Both kinds of buffer live inside the WASI instance. Preserve the shared
   brand and aliasing within that instance, never a pointer into another VM. */
static int ck_array_buffer(JSCheckpoint *s, JSObject *p)
{
    JSArrayBuffer *abuf = p->u.array_buffer;
    JSRuntime *rt = s->ctx->rt;
    int len = abuf->byte_length;

    if (abuf->shared && (rt->sab_funcs.sab_alloc || rt->sab_funcs.sab_free ||
                         rt->sab_funcs.sab_dup || (abuf->data && abuf->realloc_func != js_array_buffer_realloc)))
        return ck_unsupported(s, "an externally shared backing store");
    CK(ck_length(s, &len));
    CK_FIELD(s, abuf->max_byte_length);
    CK_FIELD(s, abuf->immutable);
    CK_FIELD(s, abuf->detached);
    if (!s->reading)
        return ck_bytes(s, abuf->data, len);
    if ((abuf->detached && len) || (abuf->shared && (abuf->detached ||
        abuf->max_byte_length > len)))
        return ck_invalid(s);

    /* A prepared buffer may already have live host handles and guest views.
       Replace its storage, not the JSObject or its list of views. */
    uint8_t *data = abuf->detached ? NULL : js_malloc(s->ctx, max_int(len, 1));
    if (!abuf->detached && !data)
        return -1;
    if (len && ck_bytes(s, data, len)) {
        js_free(s->ctx, data);
        return -1;
    }
    if (abuf->data && abuf->realloc_func)
        abuf->realloc_func(rt, abuf->opaque, abuf->data, 0);
    abuf->data = data;
    abuf->byte_length = len;
    abuf->opaque = NULL;
    abuf->realloc_func = data ? js_array_buffer_realloc : NULL;
    return 0;
}

static int ck_typed_array(JSCheckpoint *s, JSObject *p)
{
    JSTypedArray *ta = s->reading ? NULL : p->u.typed_array;
    JSValue buffer = ta ? JS_MKPTR(JS_TAG_OBJECT, ta->buffer) : JS_UNDEFINED;

    CK(ck_value(s, &buffer));
    if (s->reading) {
        if (!ck_buffer_class(JS_GetClassID(buffer))) {
            JS_FreeValue(s->ctx, buffer);
            return ck_invalid(s);
        }
        ta = js_mallocz(s->ctx, sizeof(*ta));
        if (!ta) {
            JS_FreeValue(s->ctx, buffer);
            return -1;
        }
        ta->obj = p;
        ta->buffer = JS_VALUE_GET_OBJ(buffer);
        /* js_array_buffer_update_typed_arrays() computes the rest */
        list_add_tail(&ta->link, &ta->buffer->u.array_buffer->array_list);
        p->u.typed_array = ta;
    }
    CK_FIELD(s, ta->offset);
    CK_FIELD(s, ta->length);
    CK_FIELD(s, ta->track_rab);
    return 0;
}

static int ck_visit_weak_entry(JSCheckpoint *s, JSObject *owner, int finrec_idx,
                               JSValueConst key, JSValueConst value);

static int ck_map(JSCheckpoint *s, JSObject *p)
{
    JSMapState *map = p->u.map_state;
    JSMapRecord *mr;
    struct list_head *el;
    int i, n;

    if (map->is_weak && s->reading)
        return 0;
    n = map->record_count;
    if (!map->is_weak)
        CK(ck_length(s, &n));
    if (!s->reading) {
        list_for_each(el, &map->records) {
            CK(js_poll_interrupts(s->ctx));
            mr = list_entry(el, JSMapRecord, link);
            if (mr->empty)
                continue;
            if (map->is_weak) {
                CK(ck_visit_weak_entry(s, p, 0, mr->key, mr->value));
                continue;
            }
            CK(ck_value(s, &mr->key));
            CK(ck_value(s, &mr->value));
        }
    } else {
        for(i = 0; i < n; i++) {
            JSValue key, value;
            CK(ck_value(s, &key));
            mr = map_add_record(s->ctx, map, key);
            JS_FreeValue(s->ctx, key);
            if (!mr)
                return -1;
            mr->value = JS_UNDEFINED;
            CK(ck_value(s, &value));
            mr->value = value;
        }
    }
    return 0;
}

static int ck_map_iterator(JSCheckpoint *s, JSObject *p)
{
    JSMapIteratorData *it = p->u.map_iterator_data;
    JSMapState *map;
    JSValue obj = JS_UNDEFINED;
    int64_t idx = -1;
    int kind = 0;

    if (!s->reading) {
        obj = it->obj;
        kind = it->kind;
        if (!JS_IsUndefined(obj) && it->cur_record) {
            struct list_head *el;
            /* deleted records are not saved; count live records up to cur_record */
            map = JS_VALUE_GET_OBJ(obj)->u.map_state;
            list_for_each(el, &map->records) {
                CK(js_poll_interrupts(s->ctx));
                JSMapRecord *mr = list_entry(el, JSMapRecord, link);
                if (!mr->empty)
                    idx++;
                if (mr == it->cur_record)
                    break;
            }
        }
    }
    CK(ck_count(s, &kind, JS_ITERATOR_KIND_KEY_AND_VALUE));
    CK(ck_int(s, &idx));
    CK(ck_object_of_class(s, &obj, p->class_id - JS_CLASS_MAP_ITERATOR + JS_CLASS_MAP, TRUE));
    if (s->reading) {
        it = ck_payload(s, p, sizeof(*it));
        if (!it) {
            JS_FreeValue(s->ctx, obj);
            return -1;
        }
        it->obj = obj;
        it->kind = kind;
        it->cur_record = NULL;
        if (!JS_IsUndefined(obj) && idx >= 0) {
            if (js_expand_array(s->ctx, &s->map_iters, &s->map_iter_size,
                                s->map_iter_count + 1))
                return -1;
            s->map_iters[s->map_iter_count].iter_obj = p;
            s->map_iters[s->map_iter_count].idx = idx;
            s->map_iter_count++;
        }
    }
    return 0;
}

static int ck_iterator_concat(JSCheckpoint *s, JSObject *p)
{
    JSIteratorConcatData *it = p->u.iterator_concat_data;
    int n = s->reading ? 0 : it->count - it->index;

    if (!s->reading && it->running)
        return ck_unsupported(s, "a running iterator");
    CK(ck_length(s, &n));
    it = s->reading ? ck_payload(s, p, sizeof(*it) + n * sizeof(it->values[0])) : it;
    if (!it)
        return -1;
    if (s->reading)
        it->count = n;
    /* An abrupt completion closes the iterator even if inputs remain. */
    CK_FIELD(s, it->done);
    CK(ck_value(s, &it->iter));
    CK(ck_value(s, &it->next));
    return ck_values(s, &it->values[it->index], n);
}

static int ck_async_state_data(JSCheckpoint *s, JSAsyncFunctionState *f);

static int ck_iterator_helper(JSCheckpoint *s, JSObject *p)
{
    JSIteratorHelperData *it = ck_payload(s, p, sizeof(*it));
    int i, n;

    if (!it)
        return -1;
    if (it->executing)
        return ck_unsupported(s, "a running iterator");
    CK_FIELD(s, it->kind);
    CK_FIELD(s, it->done);
    CK_FIELD(s, it->allow_partial);
    CK_FIELD(s, it->count);
    CK(ck_value(s, &it->obj));
    CK(ck_value(s, &it->next));
    CK(ck_value(s, &it->func));
    CK(ck_value(s, &it->inner));
    n = it->buf_count;
    CK(ck_length(s, &n));
    if (s->reading && n > 0) {
        it->buf = js_mallocz_array(s->ctx, n, sizeof(it->buf[0]));
        if (!it->buf)
            return -1;
        it->buf_size = n;
        it->buf_count = n;
    }
    for(i = 0; i < n; i++)
        CK(ck_value(s, &it->buf[i]));
    return 0;
}

static int ck_generator(JSCheckpoint *s, JSObject *p)
{
    JSGeneratorData *g = p->u.generator_data;

    if (!g)
        return -1;
    CK_FIELD(s, g->state);
    if (!s->reading && g->state == JS_GENERATOR_STATE_EXECUTING)
        return ck_unsupported(s, "a running generator");
    if (g->state > JS_GENERATOR_STATE_COMPLETED || g->state == JS_GENERATOR_STATE_EXECUTING)
        return ck_invalid(s);
    if (g->state != JS_GENERATOR_STATE_COMPLETED) {
        if (!g->func_state.frame.arg_buf)
            return ck_invalid(s);
        CK(ck_async_state_data(s, &g->func_state));
    }
    return 0;
}

static int ck_async_generator(JSCheckpoint *s, JSObject *p)
{
    JSAsyncGeneratorData *g = p->u.async_generator_data;
    JSAsyncGeneratorRequest *req;
    struct list_head *el;
    int n;

    if (!g)
        return -1;
    CK_FIELD(s, g->state);
    if (g->state > JS_ASYNC_GENERATOR_STATE_COMPLETED)
        return ck_invalid(s);
    if (g->state != JS_ASYNC_GENERATOR_STATE_COMPLETED &&
        g->state != JS_ASYNC_GENERATOR_STATE_AWAITING_RETURN) {
        if (!g->func_state.frame.arg_buf)
            return ck_invalid(s);
        CK(ck_async_state_data(s, &g->func_state));
    }
    n = 0;
    list_for_each(el, &g->queue) {
        CK(js_poll_interrupts(s->ctx));
        n++;
    }
    CK(ck_length(s, &n));
    el = &g->queue;
    while (n-- > 0) {
        if (s->reading) {
            req = js_mallocz(s->ctx, sizeof(*req));
            if (!req)
                return -1;
            list_add_tail(&req->link, &g->queue);
        } else {
            el = el->next;
            req = list_entry(el, JSAsyncGeneratorRequest, link);
        }
        CK_FIELD(s, req->completion_type);
        if (req->completion_type < GEN_MAGIC_NEXT || req->completion_type > GEN_MAGIC_THROW)
            return ck_invalid(s);
        CK(ck_value(s, &req->result));
        CK(ck_value(s, &req->promise));
        CK(ck_values(s, req->resolving_funcs, 2));
    }
    return 0;
}

static int ck_promise(JSCheckpoint *s, JSObject *p)
{
    JSPromiseData *d = ck_payload(s, p, sizeof(*d));
    JSPromiseReactionData *rd;
    struct list_head *el;
    int i, n;

    if (!d)
        return -1;
    if (s->reading) {
        init_list_head(&d->promise_reactions[0]);
        init_list_head(&d->promise_reactions[1]);
    }
    CK_FIELD(s, d->promise_state);
    if (d->promise_state < JS_PROMISE_PENDING || d->promise_state > JS_PROMISE_REJECTED)
        return ck_invalid(s);
    CK_FIELD(s, d->is_handled);
    CK(ck_value(s, &d->promise_result));
    for(i = 0; i < 2; i++) {
        n = 0;
        list_for_each(el, &d->promise_reactions[i]) {
            CK(js_poll_interrupts(s->ctx));
            n++;
        }
        CK(ck_length(s, &n));
        el = &d->promise_reactions[i];
        while (n-- > 0) {
            if (s->reading) {
                rd = js_mallocz(s->ctx, sizeof(*rd));
                if (!rd)
                    return -1;
                list_add_tail(&rd->link, &d->promise_reactions[i]);
            } else {
                el = el->next;
                rd = list_entry(el, JSPromiseReactionData, link);
            }
            CK(ck_values(s, rd->resolving_funcs, 2));
            CK(ck_value(s, &rd->handler));
        }
    }
    return 0;
}

static int ck_promise_function(JSCheckpoint *s, JSObject *p)
{
    JSPromiseFunctionData *d = p->u.promise_function_data;
    void *resolved = s->reading ? NULL : d->presolved;

    /* the resolve and reject functions of a promise share this flag */
    CK(ck_node(s, &resolved, CK_NODE_RESOLVED, JS_ATOM_NULL));
    if (s->reading) {
        if (!resolved)
            return ck_invalid(s);
        d = ck_payload(s, p, sizeof(*d));
        if (!d)
            return -1;
        d->presolved = resolved;
        d->presolved->ref_count++;
    }
    return ck_object_of_class(s, &d->promise, JS_CLASS_PROMISE, FALSE);
}

static int ck_dom_exception(JSCheckpoint *s, JSObject *p)
{
    JSDOMExceptionData *d = ck_payload(s, p, sizeof(*d));

    if (!d)
        return -1;
    CK(ck_value(s, &d->name));
    CK(ck_value(s, &d->message));
    CK_FIELD(s, d->code);
    return 0;
}

static int ck_call_site(JSCheckpoint *s, JSObject *p)
{
    JSCallSiteData *d = ck_payload(s, p, sizeof(*d));

    if (!d)
        return -1;
    CK(ck_value(s, &d->filename));
    CK(ck_value(s, &d->func));
    CK(ck_value(s, &d->func_name));
    CK_FIELD(s, d->native);
    CK_FIELD(s, d->constructor);
    CK_FIELD(s, d->line_num);
    CK_FIELD(s, d->col_num);
    return 0;
}

static int ck_disposable_stack(JSCheckpoint *s, JSObject *p)
{
    JSDisposableStack *d = ck_payload(s, p, sizeof(*d));
    int i, n;

    if (!d)
        return -1;
    CK_FIELD(s, d->disposed);
    n = d->resource_count;
    CK(ck_length(s, &n));
    if (s->reading && n > 0) {
        d->resources = js_mallocz_array(s->ctx, n, sizeof(d->resources[0]));
        if (!d->resources)
            return -1;
        d->resource_count = d->resource_capacity = n;
    }
    for(i = 0; i < n; i++) {
        CK(ck_value(s, &d->resources[i].value));
        CK(ck_value(s, &d->resources[i].method));
        CK_FIELD(s, d->resources[i].hint);
    }
    return 0;
}

static int ck_finalization_registry(JSCheckpoint *s, JSObject *p)
{
    JSContext *ctx = s->ctx;
    JSFinalizationRegistryData *d = ck_payload(s, p, sizeof(*d));
    JSFinRecEntry *fre;
    struct list_head *el;
    int n;

    if (!d)
        return -1;
    if (s->reading) {
        init_list_head(&d->entries);
        d->ctx = ctx;
        d->cb = JS_UNDEFINED;
    }
    CK(ck_value(s, &d->cb));
    n = 0;
    list_for_each(el, &d->entries) {
        CK(js_poll_interrupts(ctx));
        n++;
    }
    CK(ck_length(s, &n));
    el = &d->entries;
    while (n-- > 0) {
        /* the target is a weak entry; held_val and token are strong in quickjs-ng */
        if (s->reading) {
            fre = js_mallocz(ctx, sizeof(*fre));
            if (!fre)
                return -1;
            fre->target = JS_UNDEFINED;
            fre->held_val = JS_UNDEFINED;
            fre->token = JS_UNDEFINED;
            fre->cb = JS_DupValue(ctx, d->cb);
            fre->ctx = JS_DupContext(ctx);
            list_add_tail(&fre->link, &d->entries);
        } else {
            el = el->next;
            fre = list_entry(el, JSFinRecEntry, link);
        }
        int idx = js_pointer_add(ctx, &s->finrec_entries, fre);
        if (idx < 0)
            return -1;
        CK(ck_value(s, &fre->held_val));
        CK(ck_value(s, &fre->token));
        if (!s->reading)
            CK(ck_visit_weak_entry(s, p, idx, fre->target, JS_UNDEFINED));
    }
    return 0;
}

static int ck_weak_ref(JSCheckpoint *s, JSObject *p)
{
    if (s->reading) {
        p->u.opaque = &js_weakref_sentinel;
        return 0;
    }
    JSWeakRefData *d = p->u.opaque;
    if (!d || d == &js_weakref_sentinel)
        return 0;
    return ck_visit_weak_entry(s, p, 0, d->target, JS_UNDEFINED);
}

static int ck_unsupported_object(JSCheckpoint *s, JSObject *p)
{
    char buf[ATOM_GET_STR_BUF_SIZE];
    const char *name = NULL;

    if (p->class_id == JS_CLASS_C_FUNCTION) {
        JSValue v = JS_GetProperty(s->ctx, JS_MKPTR(JS_TAG_OBJECT, p), JS_ATOM_name);
        if (!JS_IsException(v))
            name = JS_ToCString(s->ctx, v);
        JS_FreeValue(s->ctx, v);
        JS_ThrowTypeError(s->ctx, "cannot save the native function '%s' in a continuation: "
                          "it is not in the realm references", name ? name : "");
        JS_FreeCString(s->ctx, name);
        return -1;
    }
    return ck_unsupported(s, JS_AtomGetStr(s->ctx, buf, sizeof(buf),
                                           s->ctx->rt->class_array[p->class_id].class_name));
}

static int ck_object_data(JSCheckpoint *s, JSObject *p)
{
    int n;

    switch(p->class_id) {
    case JS_CLASS_OBJECT:
    case JS_CLASS_ITERATOR:
    case JS_CLASS_RAWJSON:
        return 0;
    case JS_CLASS_ERROR: /* stack */
    case JS_CLASS_NUMBER:
    case JS_CLASS_STRING:
    case JS_CLASS_BOOLEAN:
    case JS_CLASS_SYMBOL:
    case JS_CLASS_DATE:
    case JS_CLASS_BIG_INT:
        return ck_value(s, &p->u.object_data);
    case JS_CLASS_ARRAY:
    case JS_CLASS_ARGUMENTS:
    case JS_CLASS_MAPPED_ARGUMENTS:
        return ck_array(s, p);
    case JS_CLASS_BYTECODE_FUNCTION:
    case JS_CLASS_GENERATOR_FUNCTION:
    case JS_CLASS_ASYNC_FUNCTION:
    case JS_CLASS_ASYNC_GENERATOR_FUNCTION:
        return ck_closure(s, p);
    case JS_CLASS_BOUND_FUNCTION:
        {
            JSBoundFunction *d = p->u.bound_function;
            n = s->reading ? 0 : d->argc;
            CK(ck_length(s, &n));
            d = ck_payload(s, p, sizeof(*d) + n * sizeof(d->argv[0]));
            if (!d)
                return -1;
            if (s->reading)
                d->argc = n;
            CK(ck_value(s, &d->func_obj));
            CK(ck_value(s, &d->this_val));
            return ck_values(s, d->argv, n);
        }
    case JS_CLASS_C_FUNCTION_DATA:
        return ck_c_function_data(s, p);
    case JS_CLASS_FOR_IN_ITERATOR:
        return ck_for_in_iterator(s, p);
    case JS_CLASS_REGEXP:
        CK(ck_string(s, &p->u.regexp.pattern));
        return ck_string(s, &p->u.regexp.bytecode);
    case JS_CLASS_ARRAY_BUFFER:
    case JS_CLASS_SHARED_ARRAY_BUFFER:
        return ck_array_buffer(s, p);
    case JS_CLASS_UINT8C_ARRAY ... JS_CLASS_DATAVIEW:
        return ck_typed_array(s, p);
    case JS_CLASS_MAP:
    case JS_CLASS_SET:
    case JS_CLASS_WEAKMAP:
    case JS_CLASS_WEAKSET:
        return ck_map(s, p);
    case JS_CLASS_MAP_ITERATOR:
    case JS_CLASS_SET_ITERATOR:
        return ck_map_iterator(s, p);
    case JS_CLASS_ARRAY_ITERATOR:
    case JS_CLASS_STRING_ITERATOR:
        {
            JSArrayIteratorData *d = ck_payload(s, p, sizeof(*d));
            if (!d)
                return -1;
            CK_FIELD(s, d->kind);
            CK_FIELD(s, d->idx);
            return ck_value(s, &d->obj);
        }
    case JS_CLASS_REGEXP_STRING_ITERATOR:
        {
            JSRegExpStringIteratorData *d = ck_payload(s, p, sizeof(*d));
            if (!d)
                return -1;
            CK_FIELD(s, d->global);
            CK_FIELD(s, d->unicode);
            CK_FIELD(s, d->done);
            CK(ck_value(s, &d->iterating_regexp));
            return ck_value(s, &d->iterated_string);
        }
    case JS_CLASS_ITERATOR_WRAP:
        {
            JSIteratorWrapData *d = ck_payload(s, p, sizeof(*d));
            if (!d)
                return -1;
            CK(ck_value(s, &d->wrapped_iter));
            return ck_value(s, &d->wrapped_next);
        }
    case JS_CLASS_ASYNC_FROM_SYNC_ITERATOR:
        {
            JSAsyncFromSyncIteratorData *d = ck_payload(s, p, sizeof(*d));
            if (!d)
                return -1;
            CK(ck_value(s, &d->sync_iter));
            return ck_value(s, &d->next_method);
        }
    case JS_CLASS_ITERATOR_CONCAT:
        return ck_iterator_concat(s, p);
    case JS_CLASS_ITERATOR_HELPER:
        return ck_iterator_helper(s, p);
    case JS_CLASS_GENERATOR:
        return ck_generator(s, p);
    case JS_CLASS_ASYNC_GENERATOR:
        return ck_async_generator(s, p);
    case JS_CLASS_DOM_EXCEPTION:
        return ck_dom_exception(s, p);
    case JS_CLASS_CALL_SITE:
        return ck_call_site(s, p);
    case JS_CLASS_PROXY:
        {
            JSProxyData *d = ck_payload(s, p, sizeof(*d));
            if (!d)
                return -1;
            CK_FIELD(s, d->is_func);
            CK_FIELD(s, d->is_revoked);
            CK(ck_value(s, &d->target));
            return ck_value(s, &d->handler);
        }
    case JS_CLASS_PROMISE:
        return ck_promise(s, p);
    case JS_CLASS_PROMISE_RESOLVE_FUNCTION:
    case JS_CLASS_PROMISE_REJECT_FUNCTION:
        return ck_promise_function(s, p);
    case JS_CLASS_ASYNC_FUNCTION_RESOLVE:
    case JS_CLASS_ASYNC_FUNCTION_REJECT:
        return ck_frame(s, &p->u.async_function_data);
    case JS_CLASS_DISPOSABLE_STACK:
    case JS_CLASS_ASYNC_DISPOSABLE_STACK:
        return ck_disposable_stack(s, p);
    case JS_CLASS_WEAK_REF:
        return ck_weak_ref(s, p);
    case JS_CLASS_FINALIZATION_REGISTRY:
        return ck_finalization_registry(s, p);
    default:
        return ck_unsupported_object(s, p);
    }
}

static int ck_host_object(JSCheckpoint *s, JSObject *p)
{
    JSContext *ctx = s->ctx;
    JSContinuationClass *c = ck_find_class(ctx, p->class_id);
    JSValue val = JS_UNDEFINED;

    if (!s->reading) {
        if (c->write) {
            val = c->write(ctx, JS_MKPTR(JS_TAG_OBJECT, p));
            if (JS_IsException(val))
                return -1;
        } else if (p->u.opaque != NULL) {
            return ck_unsupported_object(s, p);
        }
    } else {
        CK(ck_value(s, &val));
        if (!c->read && !JS_IsUndefined(val)) {
            JS_FreeValue(ctx, val);
            return ck_invalid(s);
        }
    }
    /* When writing, 'val' must stay alive because nodes are identified by
       their address. When reading, it is not complete yet. */
    if (js_expand_array(ctx, &s->host_states, &s->host_state_size, s->host_state_count + 2)) {
        JS_FreeValue(ctx, val);
        return -1;
    }
    s->host_states[s->host_state_count++] = JS_DupValue(ctx, JS_MKPTR(JS_TAG_OBJECT, p));
    s->host_states[s->host_state_count++] = val;
    return s->reading ? 0 : ck_put_value(s, val);
}

/* Other nodes */

/* JS_WriteFunctionTag() saves the rest of the function */
static int ck_function_constants(JSCheckpoint *s, JSFunctionBytecode *b)
{
    return ck_values(s, b->cpool, b->cpool_count);
}

static int ck_async_state_data(JSCheckpoint *s, JSAsyncFunctionState *f)
{
    JSStackFrame *sf = &f->frame;
    JSFunctionBytecode *b = JS_VALUE_GET_OBJ(sf->cur_func)->u.func.function_bytecode;
    JSValue *stack_buf = sf->var_buf + b->var_count;
    int pc, n;

    CK(ck_value(s, &f->this_val));
    CK_FIELD(s, f->throw_flag);
    pc = sf->cur_pc - b->byte_code_buf;
    CK(ck_count(s, &pc, b->byte_code_len - 1));
    if (s->reading) {
        if (pc == 0)
            return ck_invalid(s);
        switch(b->byte_code_buf[pc - 1]) {
        case OP_initial_yield:
        case OP_yield:
        case OP_yield_star:
        case OP_async_yield_star:
        case OP_await:
            break;
        default:
            return ck_invalid(s);
        }
        sf->cur_pc = b->byte_code_buf + pc;
    }
    CK(ck_values(s, sf->arg_buf, stack_buf - sf->arg_buf));
    n = sf->cur_sp - stack_buf;
    CK(ck_count(s, &n, b->stack_size));
    if (!s->reading)
        return ck_values(s, stack_buf, n);
    while (n-- > 0) {
        CK(ck_value(s, sf->cur_sp));
        sf->cur_sp++;
    }
    return 0;
}

static int ck_frame_data(JSCheckpoint *s, JSAsyncFunctionData *d)
{
    CK(ck_values(s, d->resolving_funcs, 2));
    CK_FIELD(s, d->is_active);
    if (d->is_active) {
        if (!d->func_state.frame.arg_buf)
            return ck_invalid(s);
        CK(ck_async_state_data(s, &d->func_state));
    }
    return 0;
}

/* A variable is either detached and has its own value, or is still in the
   suspended coroutine frame (async function, generator, or async generator)
   that declares it. */
static int ck_var_ref_data(JSCheckpoint *s, JSVarRef *ref)
{
    JSAsyncFunctionData *afd = NULL;
    JSObject *gen_obj = NULL;
    JSFunctionBytecode *b;
    JSStackFrame *sf = NULL;
    JSGCObjectHeader *owner_gc = NULL;
    int i, flags, owner_kind = 0, idx = 0;

    flags = (ref->is_detached ? 1 : 0) | ((ref->is_lexical ? 1 : 0) << 1) |
        ((ref->is_const ? 1 : 0) << 2);
    CK(ck_count(s, &flags, 7));
    if (flags & 1) {
        ref->is_lexical = (flags >> 1) & 1;
        ref->is_const = (flags >> 2) & 1;
        return ck_value(s, &ref->value);
    }
    if (!s->reading) {
        sf = ref->stack_frame;
        if (!sf || !sf->cur_gc_obj)
            return ck_unsupported(s, "a running function");
        if (JS_GC_TYPE(sf->cur_gc_obj) == JS_GC_OBJ_TYPE_ASYNC_FUNCTION) {
            owner_kind = 0;
            afd = (JSAsyncFunctionData *)sf->cur_gc_obj;
        } else if (JS_GC_TYPE(sf->cur_gc_obj) == JS_GC_OBJ_TYPE_JS_OBJECT) {
            owner_kind = 1;
            gen_obj = (JSObject *)sf->cur_gc_obj;
        } else {
            return ck_unsupported(s, "a running function");
        }
        idx = ref->var_ref_idx;
    }
    CK(ck_count(s, &owner_kind, 1));
    if (owner_kind == 0)
        CK(ck_node(s, (void **)&afd, CK_NODE_FRAME, JS_ATOM_NULL));
    else
        CK(ck_object(s, &gen_obj));
    CK(ck_count(s, &idx, UINT16_MAX));
    if (!s->reading)
        return 0;
    if (owner_kind == 0) {
        if (!afd || !afd->is_active || !afd->func_state.frame.arg_buf)
            return ck_invalid(s);
        sf = &afd->func_state.frame;
        owner_gc = &afd->header;
    } else {
        if (!gen_obj)
            return ck_invalid(s);
        if (gen_obj->class_id == JS_CLASS_GENERATOR && gen_obj->u.generator_data &&
            gen_obj->u.generator_data->func_state.frame.arg_buf) {
            sf = &gen_obj->u.generator_data->func_state.frame;
        } else if (gen_obj->class_id == JS_CLASS_ASYNC_GENERATOR &&
                   gen_obj->u.async_generator_data &&
                   gen_obj->u.async_generator_data->func_state.frame.arg_buf) {
            sf = &gen_obj->u.async_generator_data->func_state.frame;
        } else {
            return ck_invalid(s);
        }
        owner_gc = &gen_obj->header;
    }
    b = JS_VALUE_GET_OBJ(sf->cur_func)->u.func.function_bytecode;
    if (idx >= b->var_ref_count || sf->var_refs[idx])
        return ck_invalid(s);
    for(i = 0; i < b->arg_count + b->var_count; i++) {
        if (b->vardefs[i].is_captured && b->vardefs[i].var_ref_idx == idx) {
            ref->pvalue = i < b->arg_count ? &sf->arg_buf[i] : &sf->var_buf[i - b->arg_count];
            ref->is_detached = FALSE;
            ref->is_coro = 1;
            ref->var_ref_idx = idx;
            ref->stack_frame = sf;
            sf->var_refs[idx] = ref;
            JS_REF_COUNT(owner_gc)++;
            return 0;
        }
    }
    return ck_invalid(s);
}

static int ck_node_data(JSCheckpoint *s, int idx)
{
    int kind = s->infos[idx].kind;
    void *ptr = s->nodes.items[idx];

    switch(kind) {
    case CK_NODE_FUNCTION:
        return ck_function_constants(s, ptr);
    case CK_NODE_FRAME:
        return ck_frame_data(s, ptr);
    case CK_NODE_VAR_REF:
        return ck_var_ref_data(s, ptr);
    case CK_NODE_GLOBAL_VAR:
        return 0;
    case CK_NODE_RESOLVED:
        CK_FIELD(s, ((JSPromiseFunctionDataResolved *)ptr)->already_resolved);
        return 0;
    case CK_NODE_HOST_OBJECT:
        CK(ck_properties(s, ptr));
        return ck_host_object(s, ptr);
    default:
        CK(ck_properties(s, ptr));
        return ck_object_data(s, ptr);
    }
}

/* Pending jobs. They are usually none, but freeing objects can add
   FinalizationRegistry jobs at any time. */

static const struct {
    JSJobFunc *func;
    uint8_t argc;
} ck_job_funcs[] = {
    { promise_reaction_job, 5 },
    { js_promise_resolve_thenable_job, 3 },
    { js_finrec_job, 2 },
};

static int ck_jobs(JSCheckpoint *s)
{
    struct list_head *el, *job_list = &s->ctx->rt->job_list;
    int i, n = 0, func = 0;

    if (!s->reading) {
        list_for_each(el, job_list) {
            CK(js_poll_interrupts(s->ctx));
            n++;
        }
    }
    CK(ck_length(s, &n));
    el = job_list;
    while (n-- > 0) {
        JSValue args[5];
        if (!s->reading) {
            JSJobEntry *e;
            el = el->next;
            e = list_entry(el, JSJobEntry, link);
            for(func = 0; func < countof(ck_job_funcs); func++) {
                if (ck_job_funcs[func].func == e->job_func)
                    break;
            }
            if (func == countof(ck_job_funcs) || ck_job_funcs[func].argc != e->argc ||
                e->ctx != s->ctx)
                return ck_unsupported(s, "a pending job which is not a promise reaction");
            CK(ck_count(s, &func, countof(ck_job_funcs) - 1));
            CK(ck_values(s, e->argv, e->argc));
        } else {
            int ret = 0, argc;
            CK(ck_count(s, &func, countof(ck_job_funcs) - 1));
            argc = ck_job_funcs[func].argc;
            for(i = 0; i < argc; i++)
                args[i] = JS_UNDEFINED;
            ret = ck_values(s, args, argc);
            if (!ret)
                ret = JS_EnqueueJob(s->ctx, ck_job_funcs[func].func, argc,
                                    (JSValueConst *)args);
            for(i = 0; i < argc; i++)
                JS_FreeValue(s->ctx, args[i]);
            CK(ret);
        }
    }
    return 0;
}

/* Weak entries: an entry is only saved if its key is reachable otherwise. A
   saved value can in turn make other keys reachable. */

static BOOL ck_is_reachable(JSCheckpoint *s, JSValueConst val)
{
    JSObject *p;
    JSAtom atom;

#ifdef JS_CHECKPOINT_TEST
    checkpoint_test_weak_visits++;
#endif
    if (JS_VALUE_GET_TAG(val) == JS_TAG_SYMBOL) {
        if (js_pointer_find(&s->realm->symbols, JS_VALUE_GET_PTR(val)) >= 0)
            return TRUE;
        atom = js_symbol_to_atom(s->ctx, val);
        if (atom < s->w.first_atom)
            return TRUE;
        atom -= s->w.first_atom;
        return atom < s->w.atom_to_idx_size && s->w.atom_to_idx[atom] != 0;
    }
    p = JS_VALUE_GET_OBJ(val);
    return js_pointer_find(&s->nodes, p) >= 0 ||
        js_pointer_find(&s->realm->objects, p) >= 0 ||
        js_pointer_find(&s->realm->templates, p) >= 0 ||
        p == JS_VALUE_GET_OBJ(s->ctx->global_obj);
}

static int ck_put_weak_entry(JSCheckpoint *s, CKWeakEntry *entry)
{
    int ret;

    ck_swap_section(s, &s->weak_out);
    ret = ck_node_index(s, &entry->owner) || ck_count(s, &entry->finrec_idx, INT32_MAX) ||
        ck_put_value(s, entry->key) || ck_put_late_value(s, entry->value);
    ck_swap_section(s, &s->weak_out);
    return ret ? -1 : 0;
}

/* Each owner is visited once. Emit known keys immediately; otherwise index
   the edge by key. Use indices because both arrays can move as they grow. */
static int ck_visit_weak_entry(JSCheckpoint *s, JSObject *owner, int finrec_idx,
                               JSValueConst key, JSValueConst value)
{
    int idx;
    if (!is_valid_weakref_target(key))
        return 0;
    CKWeakEntry entry = {
        .owner = js_pointer_find(&s->nodes, owner),
        .finrec_idx = finrec_idx, .key = key, .value = value,
    };
    if (ck_is_reachable(s, key))
        return ck_put_weak_entry(s, &entry);

    void *ptr = JS_VALUE_GET_PTR(key);
    idx = js_pointer_find(&s->weak_keys, ptr);
    if (idx < 0) {
        idx = js_pointer_add(s->ctx, &s->weak_keys, ptr);
        if (idx < 0 || js_expand_array(s->ctx, &s->weak_heads, &s->weak_heads_size, idx + 1))
            return -1;
        s->weak_heads[idx] = -1;
    }
    if (js_expand_array(s->ctx, &s->waiting, &s->waiting_size, s->waiting_count + 1))
        return -1;
    entry.next = s->weak_heads[idx];
    s->waiting[s->waiting_count] = entry;
    s->weak_heads[idx] = s->waiting_count++;
    return 0;
}

/* Emitting a value appends any newly reachable objects/symbols to the
   ordinary node/atom tables. Let the writer drain those queues iteratively. */
static int ck_reach_weak_key(JSCheckpoint *s, void *ptr)
{
    int idx = js_pointer_find(&s->weak_keys, ptr);
    if (idx >= 0) {
        int i = s->weak_heads[idx];
        s->weak_heads[idx] = -1;
        for (; i >= 0; i = s->waiting[i].next)
            CK(ck_put_weak_entry(s, &s->waiting[i]));
    }
    return 0;
}

static int ck_set_weak_entry(JSCheckpoint *s, JSObject *p, int finrec_idx,
                             JSValueConst key, JSValueConst value)
{
    JSContext *ctx = s->ctx;

    if (!is_valid_weakref_target(key))
        return ck_invalid(s);
    switch(p->class_id) {
    case JS_CLASS_WEAK_REF:
        {
            JSWeakRefData *wrd;
            JSWeakRefRecord *wr;
            if (p->u.opaque != &js_weakref_sentinel)
                return ck_invalid(s);
            wrd = js_malloc(ctx, sizeof(*wrd));
            if (!wrd)
                return -1;
            wr = js_malloc(ctx, sizeof(*wr));
            if (!wr) {
                js_free(ctx, wrd);
                return -1;
            }
            wrd->target = key;
            wrd->obj = JS_MKPTR(JS_TAG_OBJECT, p);
            wr->kind = JS_WEAK_REF_KIND_WEAK_REF;
            wr->u.weak_ref_data = wrd;
            insert_weakref_record(key, wr);
            p->u.opaque = wrd;
            return 0;
        }
    case JS_CLASS_FINALIZATION_REGISTRY:
        {
            JSFinRecEntry *fre;
            JSWeakRefRecord *wr;
            if (finrec_idx >= s->finrec_entries.count)
                return ck_invalid(s);
            fre = s->finrec_entries.items[finrec_idx];
            if (!JS_IsUndefined(fre->target))
                return ck_invalid(s);
            wr = js_malloc(ctx, sizeof(*wr));
            if (!wr)
                return -1;
            fre->target = key;
            wr->kind = JS_WEAK_REF_KIND_FINALIZATION_REGISTRY_ENTRY;
            wr->u.fin_rec_entry = fre;
            insert_weakref_record(key, wr);
            return 0;
        }
    case JS_CLASS_WEAKMAP:
    case JS_CLASS_WEAKSET:
        {
            JSMapRecord *mr;
            if (map_find_record(ctx, p->u.map_state, key))
                return ck_invalid(s);
            mr = map_add_record(ctx, p->u.map_state, key);
            if (!mr)
                return -1;
            mr->value = JS_DupValue(ctx, value);
            return 0;
        }
    default:
        return ck_invalid(s);
    }
}

static int ck_get_weak_entries(JSCheckpoint *s)
{
    struct list_head *el, *el1;
    int i, idx, finrec_idx, ret;

    for(;;) {
        JSValue args[2] = { JS_UNDEFINED, JS_UNDEFINED };
        CK(ck_node_index(s, &idx));
        if (idx < 0)
            break;
        if (s->infos[idx].kind < CK_NODE_OBJECT)
            return ck_invalid(s);
        CK(ck_count(s, &finrec_idx, INT32_MAX));
        ret = ck_values(s, args, 2);
        if (!ret)
            ret = ck_set_weak_entry(s, s->nodes.items[idx], finrec_idx, args[0], args[1]);
        JS_FreeValue(s->ctx, args[0]);
        JS_FreeValue(s->ctx, args[1]);
        CK(ret);
    }

    /* call the callbacks of the targets that were not saved */
    for(i = 0; i < s->nodes.count; i++) {
        JSFinalizationRegistryData *d;
        if (s->infos[i].kind != CK_NODE_OBJECT + JS_CLASS_FINALIZATION_REGISTRY)
            continue;
        d = ((JSObject *)s->nodes.items[i])->u.opaque;
        list_for_each_safe(el, el1, &d->entries) {
            JSFinRecEntry *fre = list_entry(el, JSFinRecEntry, link);
            JSValueConst args[2];
            if (!JS_IsUndefined(fre->target))
                continue;
            args[0] = d->cb;
            args[1] = fre->held_val;
            CK(JS_EnqueueJob(s->ctx, js_finrec_job, 2, args));
            list_del(&fre->link);
            js_finrec_free(s->ctx->rt, fre);
        }
    }
    return 0;
}

/* Atoms */

static int ck_put_atoms(JSCheckpoint *s)
{
    BCWriterState *w = &s->w;
    int i, idx;

    bc_put_leb128(w, w->idx_to_atom_count);
    for(i = 0; i < w->idx_to_atom_count; i++) {
        CK(js_poll_interrupts(s->ctx));
        JSAtomStruct *p = s->ctx->rt->atom_array[w->idx_to_atom[i]];
        idx = js_pointer_find(&s->realm->symbols, p);
        if (idx >= 0) {
            ck_put_index(s, CK_ATOM_REALM, idx);
            continue;
        }
        if (p->atom_type == JS_ATOM_TYPE_STRING) {
            bc_put_u8(w, CK_ATOM_STRING);
        } else if (p->atom_type == JS_ATOM_TYPE_GLOBAL_SYMBOL) {
            bc_put_u8(w, CK_ATOM_GLOBAL_SYMBOL);
        } else if (p->hash == JS_ATOM_HASH_PRIVATE) {
            bc_put_u8(w, CK_ATOM_PRIVATE);
        } else if (p->is_wide_char && p->len == 0) {
            bc_put_u8(w, CK_ATOM_UNNAMED_SYMBOL);
            continue;
        } else {
            bc_put_u8(w, CK_ATOM_SYMBOL);
        }
        JS_WriteString(w, p);
    }
    return 0;
}

static int ck_get_atoms(JSCheckpoint *s)
{
    static const uint8_t types[] = {
        JS_ATOM_TYPE_STRING, JS_ATOM_TYPE_GLOBAL_SYMBOL, JS_ATOM_TYPE_SYMBOL,
        JS_ATOM_TYPE_SYMBOL, JS_ATOM_TYPE_PRIVATE,
    };
    JSContext *ctx = s->ctx;
    BCReaderState *r = &s->r;
    uint32_t count;
    uint8_t kind;

    CK(bc_get_leb128(r, &count));
    if (count > r->buf_end - r->ptr)
        return ck_invalid(s);
    r->idx_to_atom = js_malloc_array(ctx, max_uint32(count, 1), sizeof(r->idx_to_atom[0]));
    if (!r->idx_to_atom)
        return -1;
    while (r->idx_to_atom_count < count) {
        JSString *p = NULL;
        JSAtom atom;

        CK(bc_get_u8(r, &kind));
        if (kind == CK_ATOM_REALM) {
            p = ck_get_item(s, &s->realm->symbols);
            if (!p)
                return -1;
            atom = JS_DupAtom(ctx, js_get_atom_index(ctx->rt, p));
        } else {
            if (kind > CK_ATOM_PRIVATE)
                return ck_invalid(s);
            if (kind != CK_ATOM_UNNAMED_SYMBOL) {
                p = JS_ReadString(r);
                if (!p)
                    return -1;
            }
            if (kind == CK_ATOM_STRING)
                atom = JS_NewAtomStr(ctx, p);
            else
                atom = __JS_NewAtom(ctx->rt, p, types[kind]);
            if (atom == JS_ATOM_NULL) {
                JS_ThrowOutOfMemory(ctx);
                return -1;
            }
        }
        r->idx_to_atom[r->idx_to_atom_count++] = atom;
    }
    return 0;
}

/* Node definitions: what is needed to allocate them */

static int ck_put_coroutine_def(JSCheckpoint *s, JSAsyncFunctionState *f, bool active)
{
    int has_state = active ? 1 : 0;
    CK(ck_count(s, &has_state, 1));
    if (has_state) {
        CK(ck_put_value(s, f->frame.cur_func));
        CK(ck_count(s, &f->argc, INT32_MAX));
    }
    return 0;
}

static int ck_put_definitions(JSCheckpoint *s)
{
    int i, kind;

    CK(ck_count(s, &s->nodes.count, INT32_MAX));
    for(i = 0; i < s->nodes.count; i++) {
        CK(js_poll_interrupts(s->ctx));
        kind = s->infos[i].kind;
        CK(ck_count(s, &kind, INT32_MAX));
        if (kind == CK_NODE_GLOBAL_VAR || kind == CK_NODE_HOST_OBJECT)
            CK(ck_atom(s, &s->infos[i].name));
    }
    for(i = 0; i < s->nodes.count; i++) {
        CK(js_poll_interrupts(s->ctx));
        if (s->infos[i].kind == CK_NODE_FUNCTION) {
#ifdef JS_CHECKPOINT_TEST
            /* Preloading a bundle does not preclude runtime-created functions. */
            checkpoint_test_embedded_bytecode = true;
#endif
            CK(JS_WriteFunctionTag(&s->w, JS_MKPTR(JS_TAG_FUNCTION_BYTECODE, s->nodes.items[i])));
        }
    }
    for(i = 0; i < s->nodes.count; i++) {
        CK(js_poll_interrupts(s->ctx));
        if (s->infos[i].kind >= CK_NODE_OBJECT) {
            JSObject *p = s->nodes.items[i];
            if (js_class_has_bytecode(p->class_id))
                CK(ck_put_value(s, JS_MKPTR(JS_TAG_FUNCTION_BYTECODE,
                                            p->u.func.function_bytecode)));
        }
    }
    for(i = 0; i < s->nodes.count; i++) {
        CK(js_poll_interrupts(s->ctx));
        if (s->infos[i].kind == CK_NODE_FRAME) {
            JSAsyncFunctionData *d = s->nodes.items[i];
            CK(ck_put_coroutine_def(s, &d->func_state, d->is_active));
        } else if (s->infos[i].kind == CK_NODE_OBJECT + JS_CLASS_GENERATOR) {
            JSGeneratorData *g = ((JSObject *)s->nodes.items[i])->u.generator_data;
            CK(ck_put_coroutine_def(s, &g->func_state,
                                    g->state != JS_GENERATOR_STATE_COMPLETED));
        } else if (s->infos[i].kind == CK_NODE_OBJECT + JS_CLASS_ASYNC_GENERATOR) {
            JSAsyncGeneratorData *g = ((JSObject *)s->nodes.items[i])->u.async_generator_data;
            CK(ck_put_coroutine_def(s, &g->func_state,
                                    g->state != JS_ASYNC_GENERATOR_STATE_COMPLETED &&
                                    g->state != JS_ASYNC_GENERATOR_STATE_AWAITING_RETURN));
        }
    }
    return ck_count(s, &s->shapes.count, INT32_MAX);
}

/* find the functions before the number of nodes is final */
static int ck_find_coroutine_func(JSCheckpoint *s, JSAsyncFunctionState *f)
{
    if (!f->frame.cur_sp)
        return ck_unsupported(s, "a running function");
    if (js_pointer_find(&s->realm->objects, JS_VALUE_GET_OBJ(f->frame.cur_func)) >= 0)
        return 0;
    return ck_add_object(s, JS_VALUE_GET_OBJ(f->frame.cur_func)) < 0 ? -1 : 0;
}

static int ck_find_definitions(JSCheckpoint *s, int idx)
{
    JSFunctionBytecode *b = NULL;

    if (s->infos[idx].kind == CK_NODE_FRAME) {
        JSAsyncFunctionData *d = s->nodes.items[idx];
        if (!d->is_active)
            return 0;
        return ck_find_coroutine_func(s, &d->func_state);
    }
    if (s->infos[idx].kind == CK_NODE_OBJECT + JS_CLASS_GENERATOR) {
        JSGeneratorData *g = ((JSObject *)s->nodes.items[idx])->u.generator_data;
        if (g && g->state != JS_GENERATOR_STATE_COMPLETED) {
            if (g->state == JS_GENERATOR_STATE_EXECUTING)
                return ck_unsupported(s, "a running generator");
            return ck_find_coroutine_func(s, &g->func_state);
        }
        return 0;
    }
    if (s->infos[idx].kind == CK_NODE_OBJECT + JS_CLASS_ASYNC_GENERATOR) {
        JSAsyncGeneratorData *g = ((JSObject *)s->nodes.items[idx])->u.async_generator_data;
        if (g && g->state != JS_ASYNC_GENERATOR_STATE_COMPLETED &&
            g->state != JS_ASYNC_GENERATOR_STATE_AWAITING_RETURN) {
            return ck_find_coroutine_func(s, &g->func_state);
        }
        return 0;
    }
    if (s->infos[idx].kind >= CK_NODE_OBJECT) {
        JSObject *p = s->nodes.items[idx];
        if (js_class_has_bytecode(p->class_id))
            b = p->u.func.function_bytecode;
    }
    if (b && js_pointer_find(&s->realm->functions, b) < 0) {
        if (b->realm != s->ctx)
            return ck_unsupported(s, "a function of another realm");
        return ck_add_node(s, b, CK_NODE_FUNCTION, JS_ATOM_NULL) < 0 ? -1 : 0;
    }
    return 0;
}

static JSVarRef *ck_get_global_var(JSContext *ctx, JSAtom name)
{
    JSObject *p = JS_VALUE_GET_OBJ(ctx->global_obj);
    JSShapeProperty *prs;
    JSProperty *pr;

    prs = find_own_property(&pr, p, name);
    if (prs && (prs->flags & JS_PROP_TMASK) == JS_PROP_AUTOINIT) {
        if (JS_AutoInitProperty(ctx, p, name, pr, prs))
            return NULL;
        prs = find_own_property(&pr, p, name);
    }
    if (prs && (prs->flags & JS_PROP_TMASK) == JS_PROP_VARREF) {
        js_rc(pr->u.var_ref)->ref_count++;
        return pr->u.var_ref;
    }
    JS_ThrowSyntaxError(ctx, "invalid continuation");
    return NULL;
}

/* Allocate an object without properties and in a state where it can be
   freed. */
static JSObject *ck_new_object(JSCheckpoint *s, JSShape *empty_shape, JSClassID class_id)
{
    JSContext *ctx = s->ctx;
    JSProperty no_props;
    JSValue obj;
    JSObject *p;

    /* a non NULL 'props' avoids adding the array length */
    obj = JS_NewObjectFromShape(ctx, js_dup_shape(empty_shape), class_id, &no_props);
    if (JS_IsException(obj))
        return NULL;
    p = JS_VALUE_GET_OBJ(obj);
    if (js_class_has_bytecode(class_id))
        memset(&p->u.func, 0, sizeof(p->u.func));
    /* other objects are linked to these ones */
    if (ck_buffer_class(class_id)) {
        JSArrayBuffer *abuf = ck_payload(s, p, sizeof(*abuf));
        if (!abuf)
            goto fail;
        init_list_head(&abuf->array_list);
        abuf->shared = class_id == JS_CLASS_SHARED_ARRAY_BUFFER;
    } else if (class_id >= JS_CLASS_MAP && class_id <= JS_CLASS_WEAKSET) {
        /* same as js_map_constructor() */
        JSMapState *map = ck_payload(s, p, sizeof(*map));
        uint32_t i;
        if (!map)
            goto fail;
        init_list_head(&map->records);
        map->is_weak = (class_id >= JS_CLASS_WEAKMAP);
        map->hash_size = 2;
        map->record_count_threshold = 4;
        map->hash_table = js_malloc_array(ctx, map->hash_size, sizeof(map->hash_table[0]));
        if (!map->hash_table)
            goto fail;
        for(i = 0; i < map->hash_size; i++)
            init_list_head(&map->hash_table[i]);
    } else if (class_id == JS_CLASS_GENERATOR) {
        JSGeneratorData *g = ck_payload(s, p, sizeof(*g));
        if (!g)
            goto fail;
        g->state = JS_GENERATOR_STATE_COMPLETED;
    } else if (class_id == JS_CLASS_ASYNC_GENERATOR) {
        JSAsyncGeneratorData *g = ck_payload(s, p, sizeof(*g));
        if (!g)
            goto fail;
        g->generator = p;
        g->state = JS_ASYNC_GENERATOR_STATE_COMPLETED;
        init_list_head(&g->queue);
    }
    return p;
 fail:
    JS_FreeValue(ctx, obj);
    return NULL;
}

static int ck_init_coroutine_state(JSCheckpoint *s, JSAsyncFunctionState *f,
                                   JSGCObjectHeader *owner_gc, bool *pactive)
{
    JSContext *ctx = s->ctx;
    JSValue func = JS_UNDEFINED, *args;
    JSObject *p;
    int i, argc, has_state = 0, ret = -1;

    *pactive = FALSE;
    if (ck_count(s, &has_state, 1))
        return -1;
    if (!has_state)
        return 0;
    if (ck_value(s, &func))
        return -1;
    if (ck_length(s, &argc))
        goto done;
    p = JS_IsObject(func) ? JS_VALUE_GET_OBJ(func) : NULL;
    if (!p || !js_class_has_bytecode(p->class_id) || !p->u.func.function_bytecode ||
        p->u.func.function_bytecode->func_kind == JS_FUNC_NORMAL) {
        ck_invalid(s);
        goto done;
    }
    args = js_malloc_array(ctx, max_int(argc, 1), sizeof(args[0]));
    if (!args)
        goto done;
    for(i = 0; i < argc; i++)
        args[i] = JS_UNDEFINED;
    ret = async_func_init(ctx, f, func, JS_UNDEFINED, argc, (JSValueConst *)args);
    js_free(ctx, args);
    if (!ret) {
        f->frame.cur_gc_obj = owner_gc;
        *pactive = TRUE;
    }
 done:
    JS_FreeValue(ctx, func);
    return ret;
}

static JSAsyncFunctionData *ck_new_frame(JSCheckpoint *s)
{
    JSContext *ctx = s->ctx;
    JSAsyncFunctionData *d;
    bool active = FALSE;

    d = js_mallocz(ctx, sizeof(*d));
    if (!d)
        return NULL;
    JS_REF_COUNT(d) = 1;
    add_gc_object(ctx->rt, &d->header, JS_GC_OBJ_TYPE_ASYNC_FUNCTION);
    d->is_active = FALSE;
    d->resolving_funcs[0] = JS_UNDEFINED;
    d->resolving_funcs[1] = JS_UNDEFINED;
    if (ck_init_coroutine_state(s, &d->func_state, &d->header, &active)) {
        js_async_function_free(ctx->rt, d);
        return NULL;
    }
    d->is_active = active;
    return d;
}

static int ck_get_definitions(JSCheckpoint *s)
{
    JSContext *ctx = s->ctx;
    JSPointerTable *t = &s->nodes;
    JSContinuationClass *c;
    JSShape *empty_shape;
    int i, count, ret = -1;
    void *ptr;

    CK(ck_length(s, &count));
    t->items = js_mallocz_array(ctx, max_int(count, 1), sizeof(t->items[0]));
    s->infos = js_mallocz_array(ctx, max_int(count, 1), sizeof(s->infos[0]));
    if (!t->items || !s->infos)
        return -1;
    t->count = count;
    empty_shape = js_new_shape(ctx, NULL);
    if (!empty_shape)
        return -1;
    for(i = 0; i < count; i++) {
        CKNodeInfo *info = &s->infos[i];
        int kind;
        /* 'kind' stays CK_NODE_FUNCTION until the node is allocated */
        if (ck_count(s, &kind, CK_NODE_OBJECT + JS_CLASS_INIT_COUNT - 1))
            goto done;
        if ((kind == CK_NODE_GLOBAL_VAR || kind == CK_NODE_HOST_OBJECT) &&
            ck_atom(s, &info->name))
            goto done;
        switch(kind) {
        case CK_NODE_FUNCTION:
        case CK_NODE_FRAME:
            info->kind = kind;
            continue;
        case CK_NODE_VAR_REF:
            ptr = js_create_var_ref(ctx, TRUE);
            if (ptr) {
                ((JSVarRef *)ptr)->is_lexical = 0;
                ((JSVarRef *)ptr)->is_const = 0;
            }
            break;
        case CK_NODE_GLOBAL_VAR:
            ptr = ck_get_global_var(ctx, info->name);
            break;
        case CK_NODE_RESOLVED:
            ptr = js_mallocz(ctx, sizeof(JSPromiseFunctionDataResolved));
            if (ptr)
                ((JSPromiseFunctionDataResolved *)ptr)->ref_count = 1;
            break;
        case CK_NODE_HOST_OBJECT:
            for(c = ctx->checkpoint->classes; c && c->name != info->name; c = c->next)
                continue;
            if (!c) {
                JS_ThrowTypeError(ctx, "continuation class is not registered");
                goto done;
            }
            ptr = ck_new_object(s, empty_shape, c->class_id);
            break;
        default:
            if (!JS_IsRegisteredClass(ctx->rt, kind - CK_NODE_OBJECT) ||
                kind == CK_NODE_OBJECT + JS_CLASS_C_FUNCTION) {
                ck_invalid(s);
                goto done;
            }
            ptr = ck_new_object(s, empty_shape, kind - CK_NODE_OBJECT);
            break;
        }
        if (!ptr)
            goto done;
        t->items[i] = ptr;
        info->kind = kind;
    }
    for(i = 0; i < count; i++) {
        if (s->infos[i].kind == CK_NODE_FUNCTION) {
            uint8_t tag;
            JSValue val;
            if (bc_get_u8(&s->r, &tag))
                goto done;
            if (tag != BC_TAG_FUNCTION_BYTECODE) {
                ck_invalid(s);
                goto done;
            }
            val = JS_ReadFunctionTag(&s->r);
            if (JS_IsException(val))
                goto done;
            t->items[i] = JS_VALUE_GET_PTR(val);
        }
    }
    for(i = 0; i < count; i++) {
        JSObject *p = t->items[i];
        if (s->infos[i].kind >= CK_NODE_OBJECT && js_class_has_bytecode(p->class_id)) {
            JSFunctionBytecode *b;
            JSValue val = JS_UNDEFINED;
            if (ck_value(s, &val))
                goto done;
            if (JS_VALUE_GET_TAG(val) != JS_TAG_FUNCTION_BYTECODE) {
                JS_FreeValue(ctx, val);
                ck_invalid(s);
                goto done;
            }
            b = JS_VALUE_GET_PTR(val);
            p->u.func.function_bytecode = b;
            if (b->closure_var_count) {
                p->u.func.var_refs = js_mallocz_array(ctx, b->closure_var_count,
                                                      sizeof(p->u.func.var_refs[0]));
                if (!p->u.func.var_refs)
                    goto done;
            }
        }
    }
    for(i = 0; i < count; i++) {
        if (s->infos[i].kind == CK_NODE_FRAME) {
            t->items[i] = ck_new_frame(s);
            if (!t->items[i])
                goto done;
        } else if (s->infos[i].kind == CK_NODE_OBJECT + JS_CLASS_GENERATOR) {
            JSObject *p = t->items[i];
            JSGeneratorData *g = p->u.generator_data;
            bool active = FALSE;
            if (ck_init_coroutine_state(s, &g->func_state, &p->header, &active))
                goto done;
            g->state = active ? JS_GENERATOR_STATE_SUSPENDED_START : JS_GENERATOR_STATE_COMPLETED;
        } else if (s->infos[i].kind == CK_NODE_OBJECT + JS_CLASS_ASYNC_GENERATOR) {
            JSObject *p = t->items[i];
            JSAsyncGeneratorData *g = p->u.async_generator_data;
            bool active = FALSE;
            if (ck_init_coroutine_state(s, &g->func_state, &p->header, &active))
                goto done;
            g->state = active ? JS_ASYNC_GENERATOR_STATE_SUSPENDED_START : JS_ASYNC_GENERATOR_STATE_COMPLETED;
        }
    }
    ret = 0;
 done:
    js_free_shape(ctx->rt, empty_shape);
    return ret;
}

/* Release what the reader owns. After an error, incomplete objects must be
   valid for their finalizer. */
static void ck_end_read(JSCheckpoint *s)
{
    JSContext *ctx = s->ctx;
    JSRuntime *rt = ctx->rt;
    int i;

    for(i = 0; i < s->strings.count; i++)
        JS_FreeValue(ctx, JS_MKPTR(JS_TAG_STRING, s->strings.items[i]));
    for(i = 0; i < s->shapes.count; i++)
        js_free_shape(rt, s->shapes.items[i]);
    /* the finalizers of these classes expect internal data or linked weakrefs */
    for(i = 0; i < s->nodes.count; i++) {
        JSObject *p = s->nodes.items[i];
        if (!p)
            continue;
        if ((s->infos[i].kind == CK_NODE_OBJECT + JS_CLASS_BOUND_FUNCTION ||
             s->infos[i].kind == CK_NODE_OBJECT + JS_CLASS_FOR_IN_ITERATOR) &&
            !p->u.opaque) {
            p->class_id = JS_CLASS_OBJECT;
        } else if (s->infos[i].kind == CK_NODE_OBJECT + JS_CLASS_REGEXP &&
                   (!p->u.regexp.pattern || !p->u.regexp.bytecode)) {
            if (p->u.regexp.pattern)
                JS_FreeValueRT(rt, JS_MKPTR(JS_TAG_STRING, p->u.regexp.pattern));
            if (p->u.regexp.bytecode)
                JS_FreeValueRT(rt, JS_MKPTR(JS_TAG_STRING, p->u.regexp.bytecode));
            p->u.regexp.pattern = NULL;
            p->u.regexp.bytecode = NULL;
            p->class_id = JS_CLASS_OBJECT;
        } else if (s->infos[i].kind == CK_NODE_OBJECT + JS_CLASS_FINALIZATION_REGISTRY &&
                   p->u.opaque) {
            JSFinalizationRegistryData *d = p->u.opaque;
            struct list_head *el, *el1;
            list_for_each_safe(el, el1, &d->entries) {
                JSFinRecEntry *fre = list_entry(el, JSFinRecEntry, link);
                if (JS_IsUndefined(fre->target)) {
                    list_del(&fre->link);
                    js_finrec_free(rt, fre);
                }
            }
        }
    }
    for(i = 0; i < s->nodes.count; i++) {
        void *ptr = s->nodes.items[i];
        JS_FreeAtom(ctx, s->infos[i].name);
        if (!ptr)
            continue;
        switch(s->infos[i].kind) {
        case CK_NODE_FUNCTION:
            JS_FreeValue(ctx, JS_MKPTR(JS_TAG_FUNCTION_BYTECODE, ptr));
            break;
        case CK_NODE_FRAME:
            js_async_function_free(rt, ptr);
            break;
        case CK_NODE_VAR_REF:
        case CK_NODE_GLOBAL_VAR:
            free_var_ref(rt, ptr);
            break;
        case CK_NODE_RESOLVED:
            js_promise_resolve_function_free_resolved(rt, ptr);
            break;
        default:
            JS_FreeValue(ctx, JS_MKPTR(JS_TAG_OBJECT, ptr));
            break;
        }
    }
    bc_reader_free(&s->r);
}

static void ck_end(JSCheckpoint *s)
{
    JSContext *ctx = s->ctx;
    JSRuntime *rt = ctx->rt;
    int i;

    for(i = 0; i < s->host_state_count; i++)
        JS_FreeValue(ctx, s->host_states[i]);
    js_free(ctx, s->host_states);
    js_free(ctx, s->map_iters);
    if (s->reading) {
        ck_end_read(s);
    } else {
        js_free(ctx, s->w.atom_to_idx);
        js_free(ctx, s->w.idx_to_atom);
        dbuf_free(&s->w.dbuf);
        dbuf_free(&s->shapes_out.buf);
        dbuf_free(&s->weak_out.buf);
        dbuf_free(&s->context_out.buf);
    }
    js_free(ctx, s->infos);
    js_pointer_free(rt, &s->nodes);
    js_pointer_free(rt, &s->strings);
    js_pointer_free(rt, &s->shapes);
    js_pointer_free(rt, &s->finrec_entries);
    js_pointer_free(rt, &s->weak_keys);
    js_free(ctx, s->weak_heads);
    js_free(ctx, s->waiting);
}

/* Realm references keep their identity, but not their initial bytes. Both
   sides have the same ordered table, so each backing store occurs once. */
static int ck_realm_buffers(JSCheckpoint *s)
{
    for (int i = 0; i < s->realm->objects.count; i++) {
        if (!s->reading)
            CK(js_poll_interrupts(s->ctx));
        JSObject *p = s->realm->objects.items[i];
        if (!ck_buffer_class(p->class_id))
            continue;
        CK(ck_array_buffer(s, p));
        if (s->reading)
            js_array_buffer_update_typed_arrays(p->u.array_buffer);
    }
    return 0;
}

/* A realm reference is normally restored by index. Reflect.ownKeys cannot
   see private names stamped onto these objects (or the global object).
   Include their atoms and values in the same graph as the user's closures. */
static int ck_put_context(JSCheckpoint *s)
{
    JSContext *ctx = s->ctx;
    JSFloat64Union origin = { .d = ctx->time_origin };
    int64_t end = -1;

    bc_put_u64(&s->w, ctx->random_state);
    bc_put_u64(&s->w, origin.u64);
    CK(ck_realm_buffers(s));
    CK(ck_put_late_value(s, ctx->error_stack_trace_limit));
    CK(ck_put_late_value(s, ctx->error_prepare_stack));

    for (int i = 0; i <= s->realm->objects.count; i++) {
        CK(js_poll_interrupts(ctx));
        JSObject *p = i ? s->realm->objects.items[i - 1] : JS_VALUE_GET_OBJ(ctx->global_obj);
        /* Realm references are written by index, bypassing ck_host_object.
           A low-level writer need not have requested a property diff. */
        if (p->class_id >= JS_CLASS_INIT_COUNT && p->u.opaque &&
            js_is_stateless_continuation_class(ctx, p->class_id))
            return ck_unsupported_object(s, p);
        JSShapeProperty *props = get_shape_prop(p->shape);
        for (int j = 0; j < p->shape->prop_count; j++) {
            CK(js_poll_interrupts(ctx));
            JSAtom atom = props[j].atom;
            if (atom == JS_ATOM_NULL || JS_AtomGetKind(ctx, atom) != JS_ATOM_KIND_PRIVATE)
                continue;
            if ((props[j].flags & JS_PROP_TMASK) != JS_PROP_NORMAL)
                return ck_unsupported(s, "an exotic private field");
            int64_t index = i;
            CK(ck_int(s, &index));
            CK(ck_atom(s, &atom));
            CK(ck_put_late_value(s, p->prop[j].u.value));
        }
    }
    return ck_int(s, &end);
}

/* performance.timeOrigin is a non-writable, non-configurable data property.
   Restore its backing value before applying guest changes to the global.
   A custom performance implementation has its own lifetime and clock. */
static int ck_restore_time_origin(JSContext *ctx, double origin)
{
    JSProperty *pr;
    JSShapeProperty *prop;
    JSAtom name = JS_NewAtom(ctx, "performance");
    if (name == JS_ATOM_NULL)
        return -1;
    prop = find_own_property(&pr, JS_VALUE_GET_OBJ(ctx->global_obj), name);
    JS_FreeAtom(ctx, name);
    if (prop && (prop->flags & JS_PROP_TMASK) == JS_PROP_NORMAL && JS_IsObject(pr->u.value)) {
        JSObject *perf = JS_VALUE_GET_OBJ(pr->u.value);
        name = JS_NewAtom(ctx, "timeOrigin");
        if (name == JS_ATOM_NULL)
            return -1;
        prop = find_own_property(&pr, perf, name);
        JS_FreeAtom(ctx, name);
        if (prop && (prop->flags & (JS_PROP_TMASK | JS_PROP_C_W_E)) == JS_PROP_ENUMERABLE &&
            JS_IsNumber(pr->u.value) && js_same_value(ctx, pr->u.value, js_float64(ctx->time_origin)))
            set_value(ctx, &pr->u.value, js_float64(origin));
    }
    ctx->time_origin = origin;
    return 0;
}

static int ck_get_context(JSCheckpoint *s)
{
    JSContext *ctx = s->ctx;
    JSFloat64Union origin;
    uint64_t random;
    JSValue value;

    CK(bc_get_u64(&s->r, &random));
    CK(bc_get_u64(&s->r, &origin.u64));
    if (!random || !isfinite(origin.d))
        return ck_invalid(s);
    CK(ck_realm_buffers(s));
    CK(ck_value(s, &value));
    set_value(ctx, &ctx->error_stack_trace_limit, value);
    CK(ck_value(s, &value));
    set_value(ctx, &ctx->error_prepare_stack, value);
    for (;;) {
        int64_t index;
        JSAtom atom;
        CK(ck_int(s, &index));
        if (index == -1)
            break;
        if (index < 0 || index > s->realm->objects.count)
            return ck_invalid(s);
        JSObject *p = index ? s->realm->objects.items[index - 1] : JS_VALUE_GET_OBJ(ctx->global_obj);
        CK(ck_atom(s, &atom));
        if (atom == JS_ATOM_NULL || JS_AtomGetKind(ctx, atom) != JS_ATOM_KIND_PRIVATE) {
            JS_FreeAtom(ctx, atom);
            return ck_invalid(s);
        }
        JSValue key = JS_AtomToValue(ctx, atom);
        JS_FreeAtom(ctx, atom);
        if (ck_value(s, &value)) {
            JS_FreeValue(ctx, key);
            return -1;
        }
        JSValueConst target = JS_MKPTR(JS_TAG_OBJECT, p);
        JSProperty *pr;
        int ret = find_own_property(&pr, p, js_symbol_to_atom(ctx, key))
            ? JS_SetPrivateField(ctx, target, key, value)
            : JS_DefinePrivateField(ctx, target, key, value);
        JS_FreeValue(ctx, key);
        CK(ret);
    }
    ctx->random_state = random;
    return ck_restore_time_origin(ctx, origin.d);
}

static int ck_write(JSCheckpoint *s, JSValueConst obj, DynBuf *out)
{
    BCWriterState *w = &s->w;
    CKSection defs, header;
    int next_atom = 0;
    int i, ret;

    CK(ck_put_value(s, obj));
    CK(ck_jobs(s));
    /* Discover context-only references before numbering nodes, but restore
       them last, once the graph and native payloads are fully initialized. */
    ck_swap_section(s, &s->context_out);
    ret = ck_put_context(s);
    ck_swap_section(s, &s->context_out);
    CK(ret);
    for (i = 0; i < s->nodes.count; i++) {
        CK(js_poll_interrupts(s->ctx));
        CK(ck_find_definitions(s, i));
        CK(ck_node_data(s, i));
        if (s->weak_keys.count) {
            if (s->infos[i].kind >= CK_NODE_HOST_OBJECT)
                CK(ck_reach_weak_key(s, s->nodes.items[i]));
            /* Symbols can also be discovered as property names. Process
               appended atoms even when an entry did not add any nodes. */
            while (next_atom < w->idx_to_atom_count) {
                CK(js_poll_interrupts(s->ctx));
                JSAtom atom = w->idx_to_atom[next_atom++];
                JSAtomStruct *p = s->ctx->rt->atom_array[atom];
                if (p->atom_type == JS_ATOM_TYPE_SYMBOL)
                    CK(ck_reach_weak_key(s, p));
            }
        }
    }

    i = -1; /* end of the weak entries */
    ck_swap_section(s, &s->weak_out);
    ret = ck_node_index(s, &i);
    ck_swap_section(s, &s->weak_out);

    memset(&defs, 0, sizeof(defs));
    js_dbuf_init(s->ctx, &defs.buf);
    ck_swap_section(s, &defs);
    ret = ret || ck_put_definitions(s);
    ck_swap_section(s, &defs);

    if (!ret) {
        memset(&header, 0, sizeof(header));
        header.buf = *out;
        ck_swap_section(s, &header);
        bc_put_u8(w, CK_MAGIC);
        bc_put_u8(w, CK_VERSION);
        bc_put_u64(w, s->realm->fingerprint);
        ret = ck_put_atoms(s);
        ck_swap_section(s, &header);
        *out = header.buf;
        if (!ret && (dbuf_error(out) || dbuf_error(&defs.buf) || dbuf_error(&w->dbuf) ||
                     dbuf_error(&s->shapes_out.buf) || dbuf_error(&s->weak_out.buf) ||
                     dbuf_error(&s->context_out.buf))) {
            JS_ThrowOutOfMemory(s->ctx);
            ret = -1;
        }
        DynBuf *sections[] = { &defs.buf, &s->shapes_out.buf, &w->dbuf,
                               &s->weak_out.buf, &s->context_out.buf };
        for (i = 0; !ret && i < countof(sections); i++)
            ret = ck_append(s->ctx, out, sections[i]->buf, sections[i]->size);
    }
    dbuf_free(&defs.buf);
    return ret ? -1 : 0;
}

uint8_t *JS_WriteContinuation(JSContext *ctx, size_t *psize, JSValueConst obj)
{
    JSRuntime *rt = ctx->rt;
    JSCheckpoint s_s, *s = &s_s;
    size_t gc_threshold;
    DynBuf out;
    int ret;

    *psize = 0;
    memset(s, 0, sizeof(*s));
    s->ctx = ctx;
    s->realm = js_get_realm_baseline(ctx);
    if (!s->realm)
        return NULL;
    if (rt->interrupt_handler && __js_poll_interrupts(ctx))
        return NULL;
    s->w.ctx = ctx;
    s->w.allow_bytecode = TRUE;
    s->w.allow_debug = TRUE;
    s->w.allow_source = TRUE;
    s->w.skip_cpool = TRUE;
    s->w.first_atom = JS_ATOM_END;
    js_dbuf_init(ctx, &s->w.dbuf);
    js_dbuf_init(ctx, &s->shapes_out.buf);
    js_dbuf_init(ctx, &s->weak_out.buf);
    js_dbuf_init(ctx, &s->context_out.buf);
    js_dbuf_init(ctx, &out);
    /* the garbage collector could free the targets of the weak references */
    gc_threshold = rt->malloc_gc_threshold;
    rt->malloc_gc_threshold = -1;
    ret = ck_write(s, obj, &out);
    ck_end(s);
    rt->malloc_gc_threshold = gc_threshold;
    if (ret) {
        dbuf_free(&out);
        return NULL;
    }
    *psize = out.size;
    return out.buf;
}

static int ck_read(JSCheckpoint *s, JSValue *pobj)
{
    uint64_t fingerprint;
    uint8_t magic, version;
    int i;

    CK(bc_get_u8(&s->r, &magic));
    CK(bc_get_u8(&s->r, &version));
    CK(bc_get_u64(&s->r, &fingerprint));
    if (magic != CK_MAGIC || version != CK_VERSION)
        return ck_invalid(s);
    if (fingerprint != s->realm->fingerprint) {
        JS_ThrowTypeError(s->ctx, "continuation realm functions do not match");
        return -1;
    }
    CK(ck_get_atoms(s));
    CK(ck_get_definitions(s));
    s->last_node = 0;
    CK(ck_get_shapes(s));
    s->last_node = 0;
    CK(ck_value(s, pobj));
    CK(ck_jobs(s));
    for(i = 0; i < s->nodes.count; i++)
        CK(ck_node_data(s, i));
    s->last_node = 0;
    CK(ck_get_weak_entries(s));
    for(i = 0; i < s->nodes.count; i++) {
        if (s->infos[i].kind == CK_NODE_OBJECT + JS_CLASS_ARRAY_BUFFER ||
            s->infos[i].kind == CK_NODE_OBJECT + JS_CLASS_SHARED_ARRAY_BUFFER)
            js_array_buffer_update_typed_arrays(((JSObject *)s->nodes.items[i])->u.array_buffer);
    }
    for(i = 0; i < s->map_iter_count; i++) {
        JSMapIteratorData *it = s->map_iters[i].iter_obj->u.map_iterator_data;
        JSMapState *map = JS_VALUE_GET_OBJ(it->obj)->u.map_state;
        struct list_head *el;
        int64_t pos = 0;
        list_for_each(el, &map->records) {
            JSMapRecord *mr = list_entry(el, JSMapRecord, link);
            if (!mr->empty) {
                if (pos == s->map_iters[i].idx) {
                    mr->ref_count++;
                    it->cur_record = mr;
                    break;
                }
                pos++;
            }
        }
    }
    for(i = 0; i < s->host_state_count; i += 2) {
        JSValueConst obj = s->host_states[i];
        JSContinuationClass *c = ck_find_class(s->ctx, JS_GetClassID(obj));
        if (c->read && c->read(s->ctx, obj, s->host_states[i + 1]) < 0)
            return -1;
    }
    s->last_node = 0;
    CK(ck_get_context(s));
    if (s->r.ptr != s->r.buf_end)
        return ck_invalid(s);
    return 0;
}

JSValue JS_ReadContinuation(JSContext *ctx, const uint8_t *buf, size_t buf_len)
{
    JSRuntime *rt = ctx->rt;
    JSCheckpoint s_s, *s = &s_s;
    JSValue obj = JS_UNDEFINED;
    size_t gc_threshold;
    int ret;

    memset(s, 0, sizeof(*s));
    s->ctx = ctx;
    s->reading = TRUE;
    s->realm = js_get_realm_baseline(ctx);
    if (!s->realm)
        return JS_EXCEPTION;
    s->r.ctx = ctx;
    s->r.buf_start = buf;
    s->r.buf_end = buf + buf_len;
    s->r.ptr = buf;
    s->r.allow_bytecode = TRUE;
    s->r.skip_cpool = TRUE;
    s->r.first_atom = JS_ATOM_END;
    /* the garbage collector cannot see incomplete objects */
    gc_threshold = rt->malloc_gc_threshold;
    rt->malloc_gc_threshold = -1;
    ret = ck_read(s, &obj);
    ck_end(s);
    rt->malloc_gc_threshold = gc_threshold;
    if (ret) {
        JS_FreeValue(ctx, obj);
        return JS_EXCEPTION;
    }
    return obj;
}

/* ---- Stack recovery ----
 *
 * Not part of the codec, but this file is where the embedding can reach the
 * private runtime state. */

void *JS_GetCurrentStackFrame(JSRuntime *rt)
{
    return rt->current_stack_frame;
}

/* Forget the frames of a call that a host exception discarded without
 * returning from it. Returns -1 if that interrupted the garbage collector,
 * which leaves reference counts that cannot be trusted. */
int JS_UnwindStack(JSRuntime *rt, void *frame)
{
    rt->current_stack_frame = frame;
    rt->in_build_stack_trace = false;
    return rt->gc_phase == JS_GC_PHASE_NONE ? 0 : -1;
}

/* For native extensions that recurse */
bool JS_IsStackOverflow(JSRuntime *rt)
{
    return js_check_stack_overflow(rt, 0);
}

/* Whether a typed array or DataView follows the length of its resizable buffer */
bool JS_IsLengthTracking(JSValueConst view)
{
    if (JS_VALUE_GET_TAG(view) != JS_TAG_OBJECT)
        return false;
    JSObject *p = JS_VALUE_GET_OBJ(view);
    return (is_typed_array(p->class_id) || p->class_id == JS_CLASS_DATAVIEW) &&
           p->u.typed_array->track_rab;
}

#undef BOOL
#undef TRUE
#undef FALSE
#undef js_malloc_array
#undef js_mallocz_array
#undef js_expand_array
