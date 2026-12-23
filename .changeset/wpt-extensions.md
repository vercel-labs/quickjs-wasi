---
"quickjs-wasi": minor
---

Fix the `url`, `encoding`, `headers` and `structured-clone` extensions to pass the official web-platform-tests, except where they need APIs that do not exist here or legacy text encodings.

- `url`: add `URL.searchParams` and `URL.parse()`. `new URLSearchParams()` accepts objects and iterables, which used to give an empty list. Upgrade ada to 4.1.1, which fixes the validation of internationalized domain names.
- `structured-clone`: add `options.transfer` for ArrayBuffers, and clone resizable buffers, `DOMException` and primitive wrapper objects. Objects that cannot be cloned, such as a `WeakMap` or `URL`, throw a `DataCloneError` instead of becoming `{}`.
- `headers`: accept any iterable. `null` and characters above U+00FF throw a `TypeError`.
- `encoding`: fix `TextEncoder.encodeInto()` writing to freed memory when converting the source string detaches the destination. `TextDecoder.decode(null)` throws a `TypeError`.
- Iterators of `Headers` and `URLSearchParams` are live, class members are enumerable, lone surrogates become U+FFFD, and missing arguments or a wrong `this` throw a `TypeError`.
