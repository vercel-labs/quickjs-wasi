---
"quickjs-wasi": patch
---

Fix out-of-bounds reads in `TextDecoder.decode()` and `crypto.subtle`, and an out-of-bounds write in `crypto.getRandomValues()`, when guest code forged view properties or shrank a resizable buffer. The bundled extensions no longer look up built-ins that guest code can replace, such as `Object.freeze`, `Promise.resolve` and `Map.prototype.set`.
