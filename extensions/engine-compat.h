/* Compatibility at the QuickJS public API boundary for native extensions. */
#ifndef QUICKJS_WASI_EXTENSION_ENGINE_COMPAT_H
#define QUICKJS_WASI_EXTENSION_ENGINE_COMPAT_H

#include "quickjs.h"

#define QJS_EXTENSION_NEW_CLASS_ID(runtime, id) JS_NewClassID(runtime, id)
#define QJS_EXTENSION_IS_ARRAY(context, value) JS_IsArray(value)
#define QJS_EXTENSION_IS_ERROR(context, value) JS_IsError(value)
#define QJS_EXTENSION_IS_BIG_INT(context, value) JS_IsBigInt(value)

#endif
