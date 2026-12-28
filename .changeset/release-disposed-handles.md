---
"quickjs-wasi": patch
---

Release disposed handles from their owning `withScope()` immediately so long-running scopes retain only live handles.
