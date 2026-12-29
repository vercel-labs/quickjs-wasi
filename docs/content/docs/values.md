---
title: Values and errors
description: Read guest values, set properties and handle JavaScript exceptions.
---

Use a `JSValueHandle` to work with a value inside the VM. Call `vm.dump()` to copy it into the host. Start with [the WASM bytes and QuickJS import](/getting-started/).

## Working with values

```typescript
using vm = await QuickJS.create(wasmBytes);

// Create values. `using` ensures they're disposed at end of scope
{
  using str = vm.newString('hello');
  using num = vm.newNumber(42);
  using big = vm.newBigInt(9007199254740993n);
  vm.setProp(vm.global, 'message', str);
}

// Read back the value
using msg = vm.evalCode('message');
console.log(msg.toString()); // "hello"

// Convert host values to QuickJS handles (and back)
using handle = vm.hostToHandle({ x: 1, y: [2, 3] });
const dumped = vm.dump(handle); // { x: 1, y: [2, 3] }

// `consume()` is useful for inline one-liners
const value = vm.evalCode('1 + 2').consume(h => h.toNumber()); // 3
```

## Error handling

```typescript
using vm = await QuickJS.create(wasmBytes);

// evalCode() throws a JSException if the evaluated code throws
try {
  vm.evalCode('throw new TypeError("bad")');
} catch (err) {
  console.log(err.name);    // "TypeError"
  console.log(err.message); // "bad"
  console.log(err.stack);   // QuickJS stack trace
}

// Create errors from host Error objects (preserves name, message, stack)
{
  using errHandle = vm.newError(new RangeError('out of bounds'));
  vm.setProp(vm.global, 'hostError', errHandle);
}
```

## Handle lifetime

| Method / Property | Description |
|-------------------|-------------|
| `vm.withScope(fn)` | Run `fn`, disposing every handle created during it; use `scope.escape(handle)` to keep one. Scopes nest, and `escape()` transfers to the enclosing scope |
| `vm.newEphemeralFunction(fn)` | Like `newFunction()`, but the host callback is unregistered when the handle is disposed. Use for short-lived callbacks instead of inventing unique names |
| `vm.unregisterHostCallback(name)` | Remove a callback registered by `newFunction()` / `registerHostCallback()` |
| `handle.disposed` | Whether `dispose()` has been called |

```typescript
const name = vm.withScope((scope) => {
  const user = root.getProp('user');       // freed automatically
  const profile = user.getProp('profile'); // freed automatically
  return scope.escape(profile.getProp('name'));
});
```

Handle methods do not guard against use after disposal: reading from a
disposed handle reads freed memory. Check `handle.disposed` when a handle's
lifetime is managed elsewhere.
