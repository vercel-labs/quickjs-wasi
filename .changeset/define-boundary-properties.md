---
"quickjs-wasi": patch
---

Define own properties when enumerating keys, dumping objects, and converting plain host objects. Guest setters on `Array.prototype` and `Object.prototype` no longer run or intercept values, and an own `"__proto__"` key no longer changes the prototype of the result.
