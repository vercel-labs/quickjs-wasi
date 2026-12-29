---
title: JSValueHandle
description: Inspect guest objects and manage handle lifetimes.
---

A handle references a value in one VM. Release it with `using`, `consume()` or `dispose()` when you finish working with it. See [Values and errors](/values/) for examples.

## `JSValueHandle`

| Method / Property | Description |
|-------------------|-------------|
| `handle.isUndefined` | `true` if this is `undefined` |
| `handle.isNull` | `true` if this is `null` |
| `handle.promiseState` | `0` pending, `1` fulfilled, `2` rejected |
| `handle.toNumber()` | Extract as a `number` |
| `handle.toBigInt()` | Extract as a `bigint` |
| `handle.toString()` | Extract as a `string` |
| `handle.toArrayBuffer()` | Extract as an `ArrayBuffer` (copy from WASM memory) |
| `handle.toUint8Array()` | Extract as a `Uint8Array` (copy from WASM memory) |
| `handle.getProp(name)` | Get a property by name |
| `handle.setProp(name, value)` | Set a property by name |
| `handle.consume(fn)` | Call `fn(handle)`, then dispose, return result |
| `handle.dup()` | Duplicate the handle (increment refcount) |
| `handle.dispose()` | Free the handle |
| `handle[Symbol.dispose]()` | Same as `dispose()`, enables `using handle = ...` |

### Trap-free introspection

These use engine-level (internal class) checks and cannot be spoofed or
broken by guest-side prototype/constructor mutation. This makes them safe
to call on hostile or unknown values (e.g. when rendering an inspector UI,
or implementing side-effect-free serialization).

The brand checks, `classId`, and `getProxyTarget()`/`getProxyHandler()`
never execute guest code on **any** value: no proxy traps, no getters, no
`Symbol.hasInstance`. The two property-inspection helpers
(`getOwnPropertyKeys()` and `getOwnPropertyDescriptor()`) never invoke
getters and are guest-code free for ordinary objects, but on a Proxy they
necessarily fire its `ownKeys`/`getOwnPropertyDescriptor` traps. Check
`isProxy` first if that matters.

| Method / Property | Description |
|-------------------|-------------|
| `handle.isProxy` | `true` if this is a Proxy exotic object (undetectable from within JS) |
| `handle.isMap` / `handle.isSet` | Engine brand checks (a Proxy wrapping a Map is **not** a Map) |
| `handle.isDate` / `handle.isRegExp` | Engine brand checks |
| `handle.isWeakRef` / `handle.isWeakMap` / `handle.isWeakSet` | Engine brand checks |
| `handle.isDataView` | Engine brand check |
| `handle.classId` | Internal QuickJS class ID (`0` for non-objects) |
| `handle.getProxyTarget()` | The `[[ProxyTarget]]` of a Proxy, without firing traps |
| `handle.getProxyHandler()` | The `[[ProxyHandler]]` of a Proxy, without firing traps |
| `handle.getOwnPropertyKeys()` | All own keys (strings **and** symbols, incl. non-enumerable), à la `Reflect.ownKeys()` |
| `handle.getOwnPropertyDescriptor(key)` | Own property descriptor **without invoking getters**; accessor properties yield `get`/`set` handles |
| `handle.identity` | Numeric identity of the underlying heap value (`0` for non-heap values). Key a `Map` on this to deduplicate or detect cycles across handles |
| `handle.toBoolean()` | Extract as a `boolean`, applying JavaScript truthiness |
| `vm.construct(ctor, ...args)` | Invoke a constructor with `new`, the counterpart to `callFunction` for building values in the VM from the host |

Note that `handle.toString()` is **not** in this list: for values that are not
already strings it performs a JavaScript string conversion, which executes
guest code. Guard with `handle.isString`, or call a captured intrinsic such as
`URL.prototype.toString` through `vm.callFunction`.
