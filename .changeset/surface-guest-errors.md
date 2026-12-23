---
"quickjs-wasi": major
---

Throw a `JSException` when guest code throws while the host reads a value. `getProp()`, `getPrototypeOf()`, `keys()`, `getOwnPropertyNames()`, `getOwnPropertyKeys()`, `hasOwnProperty()`, `propertyIsEnumerable()`, `length`, `constructorName`, `toString()` and `toNumber()` used to return a placeholder such as `[]`, `false` or `"<null>"` and leave the exception pending for `vm.getException()`. This includes `getProp()` on `undefined` or `null`.

`dump()` still does not throw. A value that cannot be enumerated becomes an `Error`, as values with a throwing getter already did, instead of `{}`.

An exception created during a host function call that then propagates out of it is now released once the guest receives it. Previously each one was kept until the VM was disposed. `dup()` its `handle` to keep the value.
