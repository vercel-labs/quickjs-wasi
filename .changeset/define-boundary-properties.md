---
"quickjs-wasi": patch
---

Define own properties on the arrays, objects and errors that the host and the bundled extensions create, instead of assigning them. Guest setters on `Array.prototype`, `Object.prototype` and `Error.prototype` no longer run or intercept values, and an own `"__proto__"` key no longer changes the prototype of the result in `dump()`, `hostToHandle()` or `structuredClone()`.
