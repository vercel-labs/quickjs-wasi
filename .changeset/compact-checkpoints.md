---
"quickjs-wasi": minor
---

Add `vm.experimental_prepareCheckpoint()` to save suspended JavaScript and restore it in a fresh VM without copying the full heap per run. Share a compiled script across runs, preserve changes to globals and built-ins, and register native extension state with the low-level continuation API.
