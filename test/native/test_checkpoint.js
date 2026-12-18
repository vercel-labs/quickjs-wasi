"use strict";
/* see test_checkpoint.c */

const cases = [];
const test = (name, setup, check) => cases.push({ name, setup, check });
const testError = (name, setup, error) => cases.push({ name, setup, error });

globalThis.caseCount = () => cases.length;
globalThis.caseName = i => cases[i].name;
globalThis.runSetup = i => cases[i].setup();
globalThis.runCheck = async (i, state) => { await cases[i].check(state); };
globalThis.expectedError = i => cases[i].error;

function same(actual, expected) {
    if (!Object.is(actual, expected))
        throw Error(`got ${String(actual)}, expected ${String(expected)}`);
}

function json(actual, expected) {
    same(JSON.stringify(actual), JSON.stringify(expected));
}

function throws(func, type) {
    try {
        func();
    } catch (e) {
        if (e instanceof type)
            return e;
        throw Error(`unexpected error: ${e}`);
    }
    throw Error("no error");
}

async function rejects(promise, message) {
    try {
        await promise;
    } catch (e) {
        same(e.message ?? e, message);
        return e;
    }
    throw Error("no rejection");
}

/* values */

test("primitive values", () => [
    null, undefined, true, false, 0, -0, 1, -1, 2 ** 31, -(2 ** 31), 1.5, NaN, Infinity,
    "", "latin1 \xe9", "wide € \ud800", 0n, -1n, 123456789012345678901234567890n, -(2n ** 63n),
], tab => {
    const expected = [
        null, undefined, true, false, 0, -0, 1, -1, 2 ** 31, -(2 ** 31), 1.5, NaN, Infinity,
        "", "latin1 \xe9", "wide € \ud800", 0n, -1n, 123456789012345678901234567890n, -(2n ** 63n),
    ];
    same(tab.length, expected.length);
    expected.forEach((v, i) => same(tab[i], v));
});

test("strings: ropes and shared strings", () => {
    let rope = "x".repeat(5000);
    for (let i = 0; i < 100; i++)
        rope += "y".repeat(600) + i;
    const shared = "shared ".repeat(10);
    return { rope, again: rope, a: shared, b: shared, name: "length", key: { length: 1 } };
}, s => {
    same(s.rope.length, 5000 + 100 * 600 + 190);
    same(s.rope.endsWith("y99"), true);
    same(s.again, s.rope);
    same(s.a, "shared ".repeat(10));
    same(s.b, s.a);
    same(s.name, "length");
});

test("symbols", () => {
    const local = Symbol("local"), unnamed = Symbol(), empty = Symbol("");
    return {
        local, unnamed, empty, registered: Symbol.for("registered"), known: Symbol.iterator,
        realm: realmState.secret, boxed: Object(local),
        obj: { [local]: 1, [unnamed]: 2, [Symbol.for("registered")]: 3, [realmState.secret]: 4 },
    };
}, s => {
    same(s.local.description, "local");
    same(s.unnamed.description, undefined);
    same(s.empty.description, "");
    same(s.registered, Symbol.for("registered"));
    same(s.known, Symbol.iterator);
    same(s.realm, realmState.secret);
    same(s.boxed.valueOf(), s.local);
    same(s.obj[s.local] + 10 * s.obj[s.unnamed] + 100 * s.obj[s.registered] +
         1000 * s.obj[realmState.secret], 4321);
});

/* objects */

test("objects: identity, cycles, descriptors and order", () => {
    const obj = { z: 1, a: 2, 5: "five", deleted: 0, 1: "one" };
    delete obj.deleted;
    obj.self = obj;
    obj.after = 3;
    Object.defineProperty(obj, "hidden", { value: 4, configurable: true });
    Object.defineProperty(obj, "acc", { get() { return this.z; }, set(v) { this.z = v; } });
    Object.defineProperty(obj, "getter", { get: () => 9 });
    return {
        obj, same: obj, frozen: Object.freeze({ a: [1] }), sealed: Object.seal({ a: 1 }),
        nothing: Object.create(null), child: Object.create(obj, { own: { value: 1 } }),
    };
}, s => {
    same(s.obj, s.same);
    same(s.obj.self, s.obj);
    json(Reflect.ownKeys(s.obj), ["1", "5", "z", "a", "self", "after", "hidden", "acc", "getter"]);
    same(Object.getOwnPropertyDescriptor(s.obj, "hidden").writable, false);
    s.obj.acc = 8;
    same(s.obj.acc, 8);
    same(s.obj.getter, 9);
    s.obj.added = 1;
    same(Object.isFrozen(s.frozen) && Object.isSealed(s.sealed), true);
    throws(() => { s.frozen.a = 1; }, TypeError);
    same(Object.getPrototypeOf(s.nothing), null);
    same(Object.getPrototypeOf(s.child), s.obj);
    same(s.child.z, 8);
});

test("many properties", () => {
    const obj = {};
    for (let i = 0; i < 2000; i++)
        obj["key" + i] = i;
    for (let i = 0; i < 2000; i += 2)
        delete obj["key" + i];
    return obj;
}, obj => {
    same(Object.keys(obj).length, 1000);
    same(obj.key1999, 1999);
    obj.more = 1;
    delete obj.key1;
    same("key1" in obj, false);
});

test("very deep graphs", () => {
    let list = null, nested = [];
    const top = nested;
    for (let i = 0; i < 200000; i++) {
        list = { next: list };
        const inner = [];
        nested.push(inner);
        nested = inner;
    }
    return { list, top };
}, s => {
    let n = 0;
    for (let p = s.list; p; p = p.next)
        n++;
    for (let p = s.top; p; p = p[0])
        n++;
    same(n, 400001);
});

test("arrays", () => {
    const sparse = [1, , 3], props = [1, 2], slow = [1, 2, 3], fixed = Object.freeze([1, 2]);
    sparse[1000000] = 4;
    props.name = "props";
    Object.defineProperty(slow, 1, { get: () => 20 });
    const readonly = [1, 2];
    Object.defineProperty(readonly, "length", { writable: false });
    return { sparse, props, slow, fixed, readonly, empty: [], trailing: new Array(5), sub: new (class Sub extends Array {})(3) };
}, s => {
    same(1 in s.sparse, false);
    same(s.sparse.length, 1000001);
    json([s.props.length, s.props.name, s.slow[1], s.slow.length], [2, "props", 20, 3]);
    s.props.push(3);
    json(s.props, [1, 2, 3]);
    throws(() => s.fixed.push(1), TypeError);
    throws(() => s.readonly.push(1), TypeError);
    s.empty.push(1, 2, 3);
    json(s.empty, [1, 2, 3]);
    same(s.trailing.length, 5);
    same(Array.isArray(s.sub) && s.sub.length === 3 && s.sub.constructor.name === "Sub", true);
    same(s.empty instanceof Array, true);
});

test("boxed values, dates, raw JSON and errors", () => {
    const error = new RangeError("range", { cause: { deep: 1 } });
    return {
        num: Object(1), str: Object("abc"), bool: Object(false), big: Object(5n),
        date: new Date(86400000), raw: JSON.rawJSON?.("123"), error, stack: error.stack,
        all: new AggregateError([error, 1], "all"), custom: new (class MyError extends Error {})("mine"),
    };
}, s => {
    same(s.num + 1, 2);
    same(s.str[1] + s.str.length, "b3");
    same(s.bool.valueOf(), false);
    same(s.big + 1n, 6n);
    same(s.date.toISOString(), "1970-01-02T00:00:00.000Z");
    if (s.raw)
        same(JSON.stringify([s.raw]), "[123]");
    same(s.error instanceof RangeError && s.error.message === "range", true);
    same(s.error.stack, s.stack);
    same(s.stack.includes("test_checkpoint.js"), true);
    same(s.error.cause.deep, 1);
    same(s.all.errors[0], s.error);
    same(s.custom.constructor.name, "MyError");
    same(Error.isError?.(s.custom) ?? true, true);
});

test("arguments objects", () => {
    const strict = (function () { return arguments; })(1, 2);
    const sloppy = Function("a", "b", "const set = v => { a = v; }; const args = arguments; " +
                            "return { args, set, get: () => a };")(1, 2, 3);
    const detached = Function("a", "delete arguments[0]; a = 5; return arguments;")(1, 2);
    return { strict, sloppy, detached };
}, s => {
    json([...s.strict], [1, 2]);
    s.sloppy.set(10);
    same(s.sloppy.args[0], 10);
    s.sloppy.args[0] = 20;
    same(s.sloppy.get(), 20);
    same(s.sloppy.args.length, 3);
    json([s.detached[0] ?? null, s.detached[1]], [null, 2]);
});

test("regular expressions", () => {
    const re = /(?<y>\d{4})-\d+/gu;
    re.exec("2024-1 2025-2");
    return { re, match: "2026-3".match(/(?<y>\d+)/d), it: "a1b2c3".matchAll(/[a-z](\d)/g), it2: (() => {
        const it = "a1b2c3".matchAll(/[a-z](\d)/g);
        it.next();
        return it;
    })() };
}, s => {
    same(s.re.lastIndex, 6);
    same(s.re.exec("2024-1 2025-2").groups.y, "2025");
    same(s.re.source + s.re.flags, "(?<y>\\d{4})-\\d+gu");
    same(s.match.groups.y, "2026");
    json([...s.it].map(m => m[1]), ["1", "2", "3"]);
    json([...s.it2].map(m => m[1]), ["2", "3"]);
});

test("buffers and typed arrays", () => {
    const buf = new ArrayBuffer(16), u8 = new Uint8Array(buf), f64 = new Float64Array(buf, 8);
    f64[0] = 1.5;
    u8[0] = 7;
    const rab = new ArrayBuffer(8, { maxByteLength: 32 });
    const track = new Uint8Array(rab), fixed = new Uint16Array(rab, 4, 2), view = new DataView(rab, 2);
    const oob = new Uint8Array(rab, 6, 2);
    rab.resize(7);
    const detached = new ArrayBuffer(8), gone = new Uint8Array(detached);
    detached.transfer();
    return { u8, f64, buf, view, track, fixed, rab, oob, detached, gone, dv: new DataView(buf, 8, 8),
             big: BigInt64Array.of(-5n), empty: new Uint8Array(0), sub: u8.subarray(8) };
}, s => {
    same(s.u8.buffer, s.buf);
    same(s.f64[0], 1.5);
    same(s.dv.getFloat64(0, true), 1.5);
    s.u8[0] = 8;
    same(new Uint8Array(s.buf)[0], 8);
    same(s.sub.byteOffset, 8);
    same(s.track.length, 7);
    same(s.fixed.length, 0);
    same(s.oob.length, 0);
    s.rab.resize(20);
    json([s.track.length, s.fixed.length, s.oob.length, s.view.byteLength], [20, 2, 2, 18]);
    same(s.detached.detached, true);
    same(s.gone.length, 0);
    same(s.big[0], -5n);
    same(s.empty.length, 0);
});

/* collections */

test("maps and sets", () => {
    const key = {}, map = new Map([[key, "key"], [NaN, "nan"], ["gone", 1], [1, "one"], [2, "two"]]);
    const keys = map.keys(), entries = map.entries(), done = map.values();
    keys.next(); keys.next(); keys.next();
    entries.next();
    for (const v of done);
    map.delete("gone");
    map.set(map, map);
    const set = new Set([1, "a", key]), values = set.values();
    values.next();
    return { map, key, set, keys, entries, done, values, big: new Map(Array.from({ length: 1000 }, (_, i) => [i, i])) };
}, s => {
    same(s.map.get(s.key), "key");
    same(s.map.get(NaN), "nan");
    same(s.map.get(s.map), s.map);
    same(s.map.size, 5);
    same(s.keys.next().value, 1);
    s.map.set("late", 1);
    json([...s.keys].length, 3);
    same(s.entries.next().value[1], "nan");
    same(s.done.next().done, true);
    same(s.set.has(s.key) && s.set.has("a") && s.set.size === 3, true);
    json(s.values.next(), { value: "a", done: false });
    same(s.big.get(999), 999);
});

test("weak collections keep only reachable keys", () => {
    const a = { name: "a" }, b = { name: "b" }, c = { name: "c" }, sym = Symbol("weak");
    const map = new WeakMap([[a, b], [b, c], [c, "end"], [{}, "lost"], [sym, "sym"], [Array, "realm"]]);
    const set = new WeakSet([a, {}]);
    return { a, map, set, sym, ref: new WeakRef(c), lost: new WeakRef({}), refs: [new WeakRef(sym)] };
}, s => {
    const b = s.map.get(s.a), c = s.map.get(b);
    same(b.name + c.name + s.map.get(c), "bcend");
    same(s.map.get(s.sym), "sym");
    same(s.map.get(Array), "realm");
    same(s.map.delete(Array), true);
    same(s.set.has(s.a), true);
    same(s.ref.deref(), c);
    same(s.lost.deref(), undefined);
    same(s.refs[0].deref(), s.sym);
});

test("weak owners waiting for object and symbol keys", () => {
    const root = {}, item = {}, tag = Symbol("tag"), token = Symbol("token");
    const registry = new FinalizationRegistry(() => {});
    const unregister = {};
    registry.register(item, "item", unregister);
    // The property name reaches tag. Its value in tokens reaches another
    // symbol, without allocating an object node. Several owners need item.
    return {
        registry, unregister, ref: new WeakRef(item),
        members: new WeakSet([item, tag, token]),
        labels: new WeakMap([[token, "ready"]]),
        tokens: new WeakMap([[tag, token]]),
        parents: new WeakMap([[item, root]]),
        children: new WeakMap([[root, { [tag]: item }]]), root,
    };
}, s => {
    const child = s.children.get(s.root);
    const [tag] = Object.getOwnPropertySymbols(child);
    const item = child[tag], token = s.tokens.get(tag);
    same(s.ref.deref(), item);
    same(s.parents.get(item), s.root);
    same(s.labels.get(token), "ready");
    same(s.members.has(item) && s.members.has(tag) && s.members.has(token), true);
    same(s.registry.unregister(s.unregister), true);
});

test("finalization registries", () => {
    const log = [], registry = new FinalizationRegistry(v => log.push(v));
    const kept = {}, token = {}, hidden = {};
    registry.register(kept, "kept", token);
    registry.register(hidden, "hidden");
    return { log, registry, kept, token, holder: new WeakMap([[kept, 1]]),
             /* only reachable from the stack of the host */
             extra: new WeakRef(hidden) };
}, async s => {
    await 0;
    same(s.log.includes("kept"), false);
    same(s.registry.unregister(s.token), true);
    same(s.registry.unregister(s.token), false);
    s.kept = null;
    await 0;
    same(s.log.includes("kept"), false);
});

/* functions */

test("closures share their variables", () => {
    let n = 0, own;
    const inc = () => ++n, get = () => n, fact = function f(i) { return i < 2 ? 1 : i * f(i - 1); };
    own = () => own;
    const loop = [];
    for (let i = 0; i < 3; i++)
        loop.push(() => i++);
    function Old(v) { this.v = v; }
    Old.prototype.twice = function () { return 2 * this.v; };
    function fresh() {}
    fresh.prop = 1;
    inc();
    return { inc, get, fact, own, loop, Old, old: new Old(4), fresh, opt: (a, b = a, ...c) => a + b + c.length };
}, s => {
    s.inc();
    same(s.get(), 2);
    same(s.fact(5), 120);
    same(s.own(), s.own);
    same(s.loop[2]() + s.loop[2](), 5);
    same(s.old.twice(), 8);
    same(s.old instanceof s.Old && new s.Old(1).v === 1, true);
    same(s.fresh.prototype.constructor, s.fresh);
    same(s.fresh.prop + s.fresh.name, "1fresh");
    throws(() => new s.get(), TypeError);
    same(s.opt(1, 2, 3, 4) + s.opt(1) + s.opt.length, 8);
});

test("uninitialized variables", () => {
    const read = (() => { const f = () => later; queueMicrotask?.(() => 0); return f; }).toString() && (() => {
        let get, set;
        {
            get = () => value;
            try { throw 0; } catch { set = get; }
            if (globalThis.never)
                var unused = value;
            if (get === null) { let value = 1; }
        }
        return get;
    })();
    const gate = Promise.withResolvers();
    let peek;
    (async () => { peek = () => value; await gate.promise; let value = 3; })();
    return { peek, gate, read };
}, async s => {
    throws(s.peek, ReferenceError);
    s.gate.resolve();
    await 0; await 0;
    same(s.peek(), 3);
});

test("classes", () => {
    class A {
        static #count = 0;
        static total = 10;
        #secret = 1;
        field = "f";
        constructor() { A.#count++; }
        get secret() { return this.#secret; }
        set secret(v) { this.#secret = v; }
        #hidden() { return "hidden" + this.#secret; }
        callHidden() { return this.#hidden(); }
        static count() { return A.#count; }
        static isA(v) { return #secret in v; }
        name() { return "A"; }
    }
    class B extends A {
        name() { return super.name() + "B"; }
    }
    return { A, B, b: new B(), make: () => new B(), method: { __proto__: { m() { return 1; } }, m() { return 1 + super.m(); } } };
}, s => {
    same(s.b.name() + s.b.field, "ABf");
    s.b.secret = 5;
    same(s.b.callHidden(), "hidden5");
    same(s.A.count(), 1);
    same(new s.B() instanceof s.A && s.make().secret, 1);
    same(s.A.count(), 3);
    same(s.A.isA(s.b) && !s.A.isA({}), true);
    throws(() => s.B(), TypeError);
    same(s.B.total, 10);
    same(s.method.m(), 2);
});

test("template objects", () => {
    const tag = t => t, get = () => tag`a${1}b`, first = get();
    return { get, first, cache: new WeakMap([[first, "cached"]]), realm: realmState.template() };
}, s => {
    same(s.get(), s.first);
    same(s.cache.get(s.get()), "cached");
    json([s.first, s.first.raw, Object.isFrozen(s.first)], [["a", "b"], ["a", "b"], true]);
    same(s.realm, realmState.template());
});

test("functions created at run time", () => {
    const add = new Function("a", "b", "return a + b"), gen = new Function("return function* () { yield 1; }")();
    const nested = (0, eval)("(x => y => z => [x, y, z, () => 'deep'])");
    return { add, gen, nested, part: nested(1)(2), inner: nested(1)(2)(3)[3] };
}, s => {
    same(s.add(1, 2), 3);
    json([...s.gen()], [1]);
    json(s.part(3).slice(0, 3), [1, 2, 3]);
    same(s.inner(), "deep");
    same(s.add.toString().includes("return a + b"), true);
});

test("bound functions, proxies and host functions", () => {
    const { proxy, revoke } = Proxy.revocable({ a: 1 }, { get: (t, k) => k in t ? t[k] : `no ${String(k)}` });
    const dead = Proxy.revocable({}, {});
    dead.revoke();
    return {
        bound: function (...args) { return [this.v, ...args]; }.bind({ v: 1 }, 2, 3), proxy, revoke, dead,
        func: new Proxy(function () {}, { apply: () => "applied", construct: () => ({ made: 1 }) }),
        native: Math.max.bind(null, 5), add: newHostAdd(40), box: newBox({ in: "box" }),
        nested: newBox(newBox("inner")),
    };
}, s => {
    json(s.bound(4), [1, 2, 3, 4]);
    same(s.bound.name, "bound ");
    same(s.proxy.a + s.proxy.b, "1no b");
    s.revoke();
    throws(() => s.proxy.a, TypeError);
    throws(() => s.dead.proxy.a, TypeError);
    s.dead.revoke();
    same(s.func() + new s.func().made, "applied1");
    same(s.native(1, 2), 5);
    same(s.add(2), 1042);
    same(s.box.value.in, "box");
    same(s.nested.value.value, "inner");
});

test("built-in objects and functions", () => ({
    math: Math, map: Array.prototype.map, global: globalThis, Map, getter: Object.getOwnPropertyDescriptor(Map.prototype, "size").get,
    iterator: Object.getPrototypeOf([][Symbol.iterator]()), gen: Object.getPrototypeOf(function* () {}),
    asyncGen: Object.getPrototypeOf(async function* () {}), thrower: Object.getOwnPropertyDescriptor((function () { return arguments; })(), "callee").get,
    stamp: new realmState.Stamp(6), count: (() => { const c = realmState.counter(); c(); return c; })(),
}), s => {
    same(s.math, Math);
    same(s.map, Array.prototype.map);
    same(s.global, globalThis);
    same(s.Map, Map);
    same(s.getter.call(new Map([[1, 1]])), 1);
    same(s.iterator, Object.getPrototypeOf([].keys()));
    same(s.gen, Object.getPrototypeOf(function* () {}));
    same(s.asyncGen, Object.getPrototypeOf(async function* () {}));
    throws(s.thrower, TypeError);
    same(s.stamp.v, 6);
    same(s.count(), 2);
});

test("private stamps and error hooks share the restored graph", () => {
    const payload = { text: "field".repeat(40) };
    class Stamp extends class { constructor(target) { return target; } } {
        #value = payload;
        #read() { return this.#value; }
        static read(target) { return target.#read(); }
    }
    new Stamp(Math);
    new Stamp(globalThis);
    const format = () => payload.text;
    Error.stackTraceLimit = 1;
    Error.prepareStackTrace = format;
    return { Stamp, payload, format };
}, s => {
    same(s.Stamp.read(Math), s.payload);
    same(s.Stamp.read(globalThis), s.payload);
    same(Error.stackTraceLimit, 1);
    same(Error.prepareStackTrace, s.format);
    same(new Error().stack, s.payload.text);
});

/* suspended code */

test("async functions", () => {
    const gate = Promise.withResolvers(), log = [], self = { name: "self" };
    async function inner(a, b = 2, ...rest) {
        let local = [a, b, rest.length, this.name];
        const late = () => local;
        try {
            for (const i of [1, 2]) {
                log.push(`before ${i}`);
                local.push(await gate.promise);
            }
            throw Error("inner");
        } catch (e) {
            log.push(e.message);
            await null;
        } finally {
            log.push("finally");
        }
        return late();
    }
    const outer = async () => [1 + await inner.call(self, 1, undefined, 3, 4).then(v => v.length), "x" + await 1];
    return { gate, log, result: outer(), realm: realmState.later(gate.promise), args: (async function () {
        await gate.promise;
        return [...arguments];
    })(1, 2, 3) };
}, async s => {
    json(s.log, ["before 1"]);
    s.gate.resolve(5);
    json(await s.result, [7, "x1"]);
    json(s.log, ["before 1", "before 2", "inner", "finally"]);
    same(await s.realm, 6);
    json(await s.args, [1, 2, 3]);
});

test("variables shared with a suspended function", () => {
    const gate = Promise.withResolvers();
    let get, set;
    const done = (async arg => {
        let v = 1;
        get = () => [arg, v];
        set = x => { v = x; arg = x + 1; };
        await gate.promise;
        v += 100;
        return [arg, v];
    })(0);
    return { gate, get, set, done };
}, async s => {
    json(s.get(), [0, 1]);
    s.set(5);
    json(s.get(), [6, 5]);
    s.gate.resolve();
    json(await s.done, [6, 105]);
    json(s.get(), [6, 105]);
});

test("rejections and thenables", () => {
    const gate = Promise.withResolvers(), log = [];
    const thenable = { then(resolve) { thenable.resolve = resolve; } };
    const caught = (async () => { try { await gate.promise; } catch (e) { return e.message; } })();
    const uncaught = (async () => { await gate.promise; })();
    uncaught.catch(() => log.push("catch"));
    return { gate, caught, uncaught, thenable, log, waits: (async () => 1 + await thenable)() };
}, async s => {
    s.gate.reject(Error("no"));
    same(await s.caught, "no");
    await rejects(s.uncaught, "no");
    json(s.log, ["catch"]);
    s.thenable.resolve(1);
    same(await s.waits, 2);
});

test("promises", () => {
    const a = Promise.withResolvers(), b = Promise.withResolvers(), log = [];
    const p = a.promise.then(v => v + 1);
    class Sub extends Promise {}
    const once = Promise.withResolvers();
    once.resolve(new Promise(() => {}));
    return {
        a, b, log, p, all: Promise.all([a.promise, b.promise, 3]), settled: Promise.allSettled([a.promise, b.promise]),
        any: Promise.any([b.promise, new Promise(() => {})]), race: Promise.race([a.promise, b.promise]),
        keyed: Promise.allKeyed?.({ x: a.promise, y: b.promise }),
        fin: p.finally(() => { log.push("finally"); }), fail: Promise.reject(Error("f")).finally(() => a.promise).catch(e => e.message),
        ok: Promise.resolve(8), bad: Promise.reject(9), once, sub: Sub.resolve(a.promise), tried: Promise.try?.(() => b.promise),
    };
}, async s => {
    s.a.resolve(1);
    s.a.resolve(100);
    s.b.resolve(2);
    s.b.reject(3);
    json(await s.all, [1, 2, 3]);
    json((await s.settled).map(r => r.value), [1, 2]);
    json([await s.any, await s.race, await s.p, await s.fin], [2, 1, 2, 2]);
    if (s.keyed)
        json(await s.keyed, { x: 1, y: 2 });
    json(s.log, ["finally"]);
    same(await s.fail, "f");
    same(await s.ok, 8);
    await rejects(s.bad, 9);
    s.once.resolve(1);
    same(await Promise.race([s.once.promise, 5]), 5);
    same(s.sub.constructor.name + await s.sub, "Sub1");
    same(await (s.tried ?? 2), 2);
});

test("generators", () => {
    function* count(n) {
        const got = [];
        try {
            while (true)
                got.push(yield n++);
        } finally {
            yield got;
        }
    }
    function* outer() { const r = yield* inner(); yield r; for (const k in { a: 1, b: 2 }) yield k; }
    function* inner() { yield 1; yield 2; return 3; }
    const started = count(5), fresh = count(9), done = inner(), star = outer(), keys = outer();
    started.next(); started.next("x");
    star.next();
    while (done.next().done === false);
    for (let i = 0; i < 4; i++)
        keys.next();
    return { started, fresh, done, star, keys };
}, s => {
    same(s.started.next("y").value, 7);
    json(s.started.return("r").value, ["x", "y"]);
    json(s.started.next(), { value: "r", done: true });
    same(s.fresh.next().value, 9);
    same(s.done.next().done, true);
    json([...s.star], [2, 3, "a", "b"]);
    json([...s.keys], ["b"]);
});

test("for-in with deleted and inherited keys", () => {
    function* keys(obj) { for (const k in obj) yield k; }
    const obj = { __proto__: { inherited: 1, a: 1 }, a: 1, b: 2, c: 3 }, it = keys(obj), tab = keys([1, 2, 3]);
    it.next(); tab.next();
    return { obj, it, tab };
}, s => {
    delete s.obj.b;
    json([...s.it], ["c", "inherited"]);
    json([...s.tab], ["1", "2"]);
});

test("async generators", () => {
    const gate = Promise.withResolvers(), log = [];
    async function* source() {
        try {
            for (let i = 0; ; i++)
                log.push(yield i + await gate.promise);
        } finally {
            log.push("closed");
        }
    }
    async function* relay() { yield* source(); }
    async function consume() {
        const out = [];
        for await (const v of source()) {
            out.push(v);
            if (v > 11)
                break;
        }
        return out;
    }
    const it = source(), queued = [it.next("a"), it.next("b"), it.return("end"), it.next()];
    async function* quick() { yield 1; yield 2; }
    const part = quick(), started = part.next();
    return { gate, log, queued, consumed: consume(), relayed: relay().next(), fresh: source(), part, started,
             returning: (() => { const g = source(); return g.return(gate.promise); })() };
}, async s => {
    s.gate.resolve(10);
    json((await Promise.all(s.queued)).map(r => r.value ?? null), [10, 11, "end", null]);
    json(await s.consumed, [10, 11, 12]);
    same((await s.relayed).value, 10);
    same((await s.fresh.next()).value, 10);
    same((await s.part.next()).value, 2);
    same((await s.part.next()).done, true);
    json(await s.returning, { value: 10, done: true });
});

test("for await over a sync iterator and Array.fromAsync", () => {
    const gate = Promise.withResolvers();
    return {
        gate, sum: (async () => { let n = 0; for await (const v of [1, gate.promise, 3]) n += v; return n; })(),
        tab: Array.fromAsync([gate.promise, 2], async v => v + await gate.promise),
        like: Array.fromAsync({ length: 2, 0: gate.promise, 1: 5 }),
        gen: Array.fromAsync((async function* () { yield gate.promise; yield 4; })()),
    };
}, async s => {
    s.gate.resolve(10);
    same(await s.sum, 14);
    json(await s.tab, [20, 12]);
    json(await s.like, [10, 5]);
    json(await s.gen, [10, 4]);
});

test("iterators", () => {
    const start = (it, n = 1) => { while (n-- > 0) it.next(); return it; };
    const step = { next() { return { value: 1, done: false }; } };
    return {
        values: start([1, 2, 3].values()), entries: start(["a", "b"].entries()), done: start([1].values(), 2),
        chars: start("a\u{1f600}b"[Symbol.iterator]()), map: start([1, 2, 3].values().map(v => 10 * v)),
        flat: start([[1, 2], [3]].values().flatMap(v => v)), take: start([1, 2, 3].values().take(2)),
        filter: [1, 2, 3].values().filter(v => v & 1), drop: [1, 2, 3].values().drop(1), wrap: Iterator.from(step),
        concat: Iterator.concat && start(Iterator.concat([1, 2], [3], [4])),
        zip: Iterator.zip && start(Iterator.zip([[1, 2], [3, 4, 5]], { mode: "longest", padding: ["p"] })),
        zipKeyed: Iterator.zipKeyed && start(Iterator.zipKeyed({ a: [1, 2], b: [3, 4] })),
        chunks: Iterator.prototype.chunks && start([1, 2, 3, 4, 5].values().chunks(2)),
        windows: Iterator.prototype.windows && start([1, 2, 3, 4].values().windows(2)),
    };
}, s => {
    json([...s.values], [2, 3]);
    json([...s.entries], [[1, "b"]]);
    json([...s.done], []);
    json([...s.chars], ["\u{1f600}", "b"]);
    json([...s.map], [20, 30]);
    json([...s.flat], [2, 3]);
    json([...s.take], [2]);
    json([...s.filter], [1, 3]);
    json([...s.drop], [2, 3]);
    same(s.wrap.next().value, 1);
    json([...s.concat ?? [2, 3, 4]], [2, 3, 4]);
    json([...s.zip ?? [[2, 4], ["p", 5]]], [[2, 4], ["p", 5]]);
    json([...s.zipKeyed ?? [{ a: 2, b: 4 }]], [{ a: 2, b: 4 }]);
    json([...s.chunks ?? [[3, 4], [5]]], [[3, 4], [5]]);
    json([...s.windows ?? [[2, 3], [3, 4]]], [[2, 3], [3, 4]]);
});

test("explicit resource management", () => {
    const gate = Promise.withResolvers(), log = [];
    const res = name => ({ [Symbol.dispose]() { log.push(name); } });
    const ares = name => ({ async [Symbol.asyncDispose]() { await gate.promise; log.push(name); } });
    const stack = new DisposableStack();
    stack.use(res("stack1"));
    stack.defer(() => log.push("stack2"));
    const astack = new AsyncDisposableStack();
    astack.use(ares("async1"));
    astack.use(ares("async2"));
    const run = async () => {
        using a = res("using");
        await using b = ares("await using");
        await gate.promise;
        return "ran";
    };
    return { gate, log, stack, disposing: astack.disposeAsync(), ran: run(),
             inDispose: (async () => { await using c = ares("leaving"); return "left"; })() };
}, async s => {
    s.stack.dispose();
    json(s.log, ["stack2", "stack1"]);
    s.gate.resolve();
    await s.disposing;
    same(await s.ran, "ran");
    same(await s.inDispose, "left");
    json(s.log.slice(2).sort(), ["async1", "async2", "await using", "leaving", "using"]);
    same(s.log.indexOf("async2") < s.log.indexOf("async1"), true);
    same(s.log.indexOf("await using") < s.log.indexOf("using"), true);
});

test("shared buffer aliases and overlapping views", () => {
    const buffer = new SharedArrayBuffer(12);
    const words = new Int32Array(buffer, 4, 2);
    const bytes = new Uint8Array(buffer);
    const view = new DataView(buffer, 4, 4);
    words[0] = 41;
    return { buffer, words, bytes, view, empty: new SharedArrayBuffer(0) };
}, s => {
    same(s.buffer instanceof SharedArrayBuffer, true);
    same(s.empty.byteLength, 0);
    same(s.buffer, s.words.buffer);
    same(s.buffer, s.view.buffer);
    same(s.buffer, s.bytes.buffer);
    same(s.words.byteOffset, 4);
    same(s.words[0], 41);
    s.view.setUint8(2, 42);
    same(s.bytes[6], 42);
    throws(() => ArrayBuffer.prototype.transfer.call(s.buffer), TypeError);
});

/* what cannot be saved */

test("running functions", () => ({ tryWrite: 1 }), async () => {
    const check = (value, error) => same(String(tryWrite(value)), `TypeError: cannot save ${error} in a continuation`);
    let local = 1;
    await 0;
    check(() => local, "a running function");
    (() => { let v = 1; check(() => v, "a running function"); })();
    const gen = (function* () { check(gen, "a running generator"); yield 1; })();
    gen.next();
    const agen = (async function* () { check(agen, "a running function"); yield 1; })();
    await agen.next();
    const helper = [1].values().map(() => check(helper, "a running iterator"));
    helper.next();
    const zip = Iterator.zip?.([{ [Symbol.iterator]: () => ({ next() { check(zip, "a running function"); return { done: true }; } }) }]);
    zip?.next();
    const concat = Iterator.concat?.({ [Symbol.iterator]: () => ({ next() { check(concat, "a running iterator"); return { done: true }; } }) });
    concat?.next();
    [3, 1, 2].sort((a, b) => { same(tryWrite({ a, b }), undefined); return a - b; });
});

testError("unregistered host functions", () => [newUnsavedFunction()], "native function which is not registered");
testError("unfinished built-in state", () => new Proxy({}, { get: newUnsavedFunction() }), "native function which is not registered");
