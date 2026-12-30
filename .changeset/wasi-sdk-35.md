---
"quickjs-wasi": major
---

The runtime and bundled extensions now use wasi-sdk 35 (previously 32) and Binaryen 134. If you ship custom native extensions, rebuild them with wasi-sdk 35 before loading them with this runtime. The runtime and extensions must use the same SDK version because the native ABI can change between versions.
