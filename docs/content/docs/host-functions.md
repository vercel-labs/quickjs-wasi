---
title: Host functions
description: Expose host callbacks to guest code and resolve promises.
---

Register a host function to let guest code call your application. These examples use `wasmBytes` from [Getting started](/getting-started/).

```typescript
using vm = await QuickJS.create(wasmBytes);

// The callback receives the call arguments as handles. The guest `this`
// value is the callback's `this` binding, so use a regular `function`
// expression (not an arrow function) if you need to access it.
{
  using add = vm.newFunction('add', (...args) => {
    return vm.newNumber(args[0].toNumber() + args[1].toNumber());
  });
  vm.setProp(vm.global, 'add', add);
}

using result = vm.evalCode('add(3, 4)');
console.log(result.toNumber()); // 7
```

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
