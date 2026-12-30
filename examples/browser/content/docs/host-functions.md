---
title: Host functions
description: Expose host callbacks to guest code and resolve promises.
---

Register a host function to let guest code call your application. The callback receives each argument as a `JSValueHandle` and returns a handle. These examples use `QuickJS` and `wasmBytes` from [Getting started](/getting-started/).

```typescript
using vm = await QuickJS.create(wasmBytes);

using add = vm.newFunction('add', (a, b) => {
  return vm.newNumber(a.toNumber() + b.toNumber());
});
vm.setProp(vm.global, 'add', add);

using result = vm.evalCode('add(3, 4)');
console.log(result.toNumber()); // 7
```

## Access the guest `this` binding

Use a regular `function` when your callback needs to read `this`. QuickJS passes the guest's `this` value as a `JSValueHandle`. An arrow function keeps `this` from its surrounding scope instead.

```typescript
using vm = await QuickJS.create(wasmBytes);

using getName = vm.newFunction('getName', function () {
  return this.getProp('name');
});
vm.setProp(vm.global, 'getName', getName);

using result = vm.evalCode(`
  const user = { name: 'Ada', getName };
  const team = { name: 'Engineering' };
  [user.getName(), user.getName.call(team)]
`);
console.log(vm.dump(result)); // ['Ada', 'Engineering']
```

`user.getName()` binds `this` to `user`. Calling the same method with `.call(team)` binds `this` to `team` for that call.

## Promises and async host functions

Bridge async host operations into the QuickJS sandbox:

```typescript
using vm = await QuickJS.create(wasmBytes);

// Create an async host function that returns a promise to QuickJS
{
  using dnsResolve = vm.newFunction('dnsResolve', (...args) => {
    const hostname = args[0].toString();
    const deferred = vm.newPromise();

    // Do real async work on the host side
    dns.resolve4(hostname).then(
      (addresses) => {
        deferred.resolve(vm.newString(addresses[0]));
        vm.executePendingJobs(); // drain the QuickJS job queue
      },
      (err) => {
        deferred.reject(vm.newError(err));
        vm.executePendingJobs();
      }
    );

    return deferred.handle; // return the QuickJS promise
  });
  vm.setProp(vm.global, 'dnsResolve', dnsResolve);
}
```
