/*
 * QuickJS Extension: TextEncoder and TextDecoder
 *
 * Implements the TextEncoder and TextDecoder classes from the Encoding
 * Standard: https://encoding.spec.whatwg.org/. Compiled as a WASM shared
 * library (.so) that links against the QuickJS C API exported by the main
 * quickjs.wasm module.
 *
 * TextDecoder supports UTF-8, UTF-16LE and UTF-16BE. The labels of legacy
 * encodings throw a RangeError, as unknown labels do.
 */

#include "../webidl.h"
#include <string.h>

#define countof(x) (sizeof(x) / sizeof((x)[0]))

/* ---- Encodings ---- */

typedef enum {
    ENCODING_UTF8 = 0,
    ENCODING_UTF16LE = 1,
    ENCODING_UTF16BE = 2,
} EncodingType;

static const char *const encoding_names[] = { "utf-8", "utf-16le", "utf-16be" };

static const struct { const char *label; EncodingType encoding; } encoding_labels[] = {
    { "unicode-1-1-utf-8", ENCODING_UTF8 }, { "unicode11utf8", ENCODING_UTF8 },
    { "unicode20utf8", ENCODING_UTF8 },     { "utf-8", ENCODING_UTF8 },
    { "utf8", ENCODING_UTF8 },              { "x-unicode20utf8", ENCODING_UTF8 },
    { "csunicode", ENCODING_UTF16LE },      { "iso-10646-ucs-2", ENCODING_UTF16LE },
    { "ucs-2", ENCODING_UTF16LE },          { "unicode", ENCODING_UTF16LE },
    { "unicodefeff", ENCODING_UTF16LE },    { "utf-16", ENCODING_UTF16LE },
    { "utf-16le", ENCODING_UTF16LE },
    { "unicodefffe", ENCODING_UTF16BE },    { "utf-16be", ENCODING_UTF16BE },
};

static int is_ascii_whitespace(char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\f' || c == '\r';
}

/* Get an encoding. Returns -1 if the label is unknown or not supported. */
static int get_encoding(const char *label, size_t size) {
    while (size > 0 && is_ascii_whitespace(label[0])) {
        label++;
        size--;
    }
    while (size > 0 && is_ascii_whitespace(label[size - 1])) size--;
    for (size_t i = 0; i < countof(encoding_labels); i++) {
        const char *candidate = encoding_labels[i].label;
        if (strlen(candidate) != size) continue;
        size_t j = 0;
        while (j < size && (label[j] >= 'A' && label[j] <= 'Z' ? label[j] + 32 : label[j]) == candidate[j])
            j++;
        if (j == size) return encoding_labels[i].encoding;
    }
    return -1;
}

/* ---- TextEncoder ---- */

static JSClassID js_text_encoder_class_id;

static JSClassDef js_text_encoder_class = { "TextEncoder" };

static int require_encoder(JSContext *ctx, JSValueConst this_val) {
    if (JS_GetClassID(this_val) == js_text_encoder_class_id) return 0;
    JS_ThrowTypeError(ctx, "TextEncoder object expected");
    return -1;
}

static JSValue js_text_encoder_constructor(JSContext *ctx, JSValueConst new_target, int argc,
                                           JSValueConst *argv) {
    return webidl_new_object(ctx, new_target, js_text_encoder_class_id);
}

static JSValue js_text_encoder_get_encoding(JSContext *ctx, JSValueConst this_val) {
    if (require_encoder(ctx, this_val) < 0) return JS_EXCEPTION;
    return JS_NewString(ctx, "utf-8");
}

static JSValue js_text_encoder_encode(JSContext *ctx, JSValueConst this_val, int argc,
                                      JSValueConst *argv) {
    if (require_encoder(ctx, this_val) < 0) return JS_EXCEPTION;
    if (argc < 1 || JS_IsUndefined(argv[0])) return JS_NewUint8ArrayCopy(ctx, NULL, 0);
    size_t size;
    const char *input = webidl_to_usvstring(ctx, argv[0], &size);
    if (!input) return JS_EXCEPTION;
    JSValue result = JS_NewUint8ArrayCopy(ctx, (const uint8_t *)input, size);
    JS_FreeCString(ctx, input);
    return result;
}

static JSValue js_text_encoder_encodeInto(JSContext *ctx, JSValueConst this_val, int argc,
                                          JSValueConst *argv) {
    if (require_encoder(ctx, this_val) < 0 || webidl_require_arguments(ctx, argc, 2) < 0)
        return JS_EXCEPTION;
    size_t size;
    const char *source = webidl_to_usvstring(ctx, argv[0], &size);
    if (!source) return JS_EXCEPTION;
    if (JS_GetTypedArrayType(argv[1]) != JS_TYPED_ARRAY_UINT8) {
        JS_FreeCString(ctx, source);
        return JS_ThrowTypeError(ctx, "The destination is not a Uint8Array");
    }
    /* Only now, because converting the source can run guest code that detaches
     * or resizes the buffer. */
    JSValue view = argv[1];
    size_t available;
    int err;
    uint8_t *destination = qjs_get_bytes(&view, &available, &err);
    if (err) available = 0;

    /* Copy as many whole code points as fit. `read` counts UTF-16 code units. */
    size_t written = 0, read = 0;
    while (written < size) {
        uint8_t lead = source[written];
        size_t length = lead < 0x80 ? 1 : lead < 0xe0 ? 2 : lead < 0xf0 ? 3 : 4;
        if (length > available - written) break;
        written += length;
        read += length == 4 ? 2 : 1;
    }
    if (written) memcpy(destination, source, written);
    JS_FreeCString(ctx, source);

    JSValue result = JS_NewObject(ctx);
    if (JS_IsException(result)) return result;
    JS_DefinePropertyValueStr(ctx, result, "read", JS_NewInt64(ctx, read), JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, result, "written", JS_NewInt64(ctx, written), JS_PROP_C_W_E);
    return result;
}

static const JSCFunctionListEntry js_text_encoder_proto_funcs[] = {
    WEBIDL_ATTRIBUTE("encoding", js_text_encoder_get_encoding, NULL),
    WEBIDL_METHOD("encode", 0, js_text_encoder_encode),
    WEBIDL_METHOD("encodeInto", 2, js_text_encoder_encodeInto),
};

/* ---- UTF-8 decoder (https://encoding.spec.whatwg.org/#utf-8-decoder) ---- */

/* Encode a single code point to UTF-8, return number of bytes written. */
static int utf8_encode_cp(uint8_t *buf, uint32_t cp) {
    if (cp < 0x80) {
        buf[0] = (uint8_t)cp;
        return 1;
    } else if (cp < 0x800) {
        buf[0] = (uint8_t)(0xC0 | (cp >> 6));
        buf[1] = (uint8_t)(0x80 | (cp & 0x3F));
        return 2;
    } else if (cp < 0x10000) {
        buf[0] = (uint8_t)(0xE0 | (cp >> 12));
        buf[1] = (uint8_t)(0x80 | ((cp >> 6) & 0x3F));
        buf[2] = (uint8_t)(0x80 | (cp & 0x3F));
        return 3;
    } else {
        buf[0] = (uint8_t)(0xF0 | (cp >> 18));
        buf[1] = (uint8_t)(0x80 | ((cp >> 12) & 0x3F));
        buf[2] = (uint8_t)(0x80 | ((cp >> 6) & 0x3F));
        buf[3] = (uint8_t)(0x80 | (cp & 0x3F));
        return 4;
    }
}

typedef struct {
    uint32_t code_point;
    uint8_t bytes_seen;
    uint8_t bytes_needed;
    uint8_t lower_boundary;
    uint8_t upper_boundary;
} UTF8DecoderState;

static void utf8_decoder_reset(UTF8DecoderState *st) {
    st->code_point = 0;
    st->bytes_seen = 0;
    st->bytes_needed = 0;
    st->lower_boundary = 0x80;
    st->upper_boundary = 0xBF;
}

/* Handler result codes */
#define HANDLER_FINISHED  (-1)
#define HANDLER_CONTINUE  (-2)
#define HANDLER_ERROR     (-3)

/* UTF-8 handler: processes one byte, returns a code point value (>=0),
   or HANDLER_FINISHED, HANDLER_CONTINUE, or HANDLER_ERROR.
   When HANDLER_ERROR is returned, *restore_byte is set to 1 if the byte
   should be restored to the input queue (re-processed). */
static int32_t utf8_handler(UTF8DecoderState *st, int byte_or_eof,
                             int *restore_byte) {
    *restore_byte = 0;

    /* Step 1: end-of-queue with pending bytes = error */
    if (byte_or_eof < 0) {
        if (st->bytes_needed != 0) {
            /* A checkpoint after this flush must not retain a partial sequence. */
            utf8_decoder_reset(st);
            return HANDLER_ERROR;
        }
        return HANDLER_FINISHED;
    }

    uint8_t byte = (uint8_t)byte_or_eof;

    /* Step 3: bytes_needed == 0 -> start of a new sequence */
    if (st->bytes_needed == 0) {
        if (byte <= 0x7F) {
            return (int32_t)byte;
        } else if (byte >= 0xC2 && byte <= 0xDF) {
            st->bytes_needed = 1;
            st->code_point = byte & 0x1F;
        } else if (byte >= 0xE0 && byte <= 0xEF) {
            if (byte == 0xE0) st->lower_boundary = 0xA0;
            if (byte == 0xED) st->upper_boundary = 0x9F;
            st->bytes_needed = 2;
            st->code_point = byte & 0x0F;
        } else if (byte >= 0xF0 && byte <= 0xF4) {
            if (byte == 0xF0) st->lower_boundary = 0x90;
            if (byte == 0xF4) st->upper_boundary = 0x8F;
            st->bytes_needed = 3;
            st->code_point = byte & 0x07;
        } else {
            return HANDLER_ERROR;
        }
        return HANDLER_CONTINUE;
    }

    /* Step 4: byte out of range -> error + restore */
    if (byte < st->lower_boundary || byte > st->upper_boundary) {
        utf8_decoder_reset(st);
        *restore_byte = 1;
        return HANDLER_ERROR;
    }

    /* Step 5: reset boundaries */
    st->lower_boundary = 0x80;
    st->upper_boundary = 0xBF;

    /* Step 6: accumulate bits */
    st->code_point = (st->code_point << 6) | (byte & 0x3F);

    /* Step 7: increment bytes_seen */
    st->bytes_seen++;

    /* Step 8: not done yet? */
    if (st->bytes_seen != st->bytes_needed) {
        return HANDLER_CONTINUE;
    }

    /* Step 9-11: complete! */
    uint32_t cp = st->code_point;
    st->code_point = 0;
    st->bytes_needed = 0;
    st->bytes_seen = 0;
    return (int32_t)cp;
}

/* ---- Shared UTF-16 decoder (https://encoding.spec.whatwg.org/#shared-utf-16-decoder) ---- */

typedef struct {
    int lead_byte;       /* -1 if none */
    int lead_surrogate;  /* -1 if none */
    int be;
} UTF16DecoderState;

/* ---- TextDecoder ---- */

static JSClassID js_text_decoder_class_id;

typedef struct {
    EncodingType encoding;
    int fatal;
    int ignore_bom;
    int bom_seen;
    int do_not_flush;
    union {
        UTF8DecoderState utf8;
        UTF16DecoderState utf16;
    } state;
} TextDecoderData;

static void decoder_reset(TextDecoderData *d) {
    d->bom_seen = 0;
    d->do_not_flush = 0;
    if (d->encoding == ENCODING_UTF8)
        utf8_decoder_reset(&d->state.utf8);
    else
        d->state.utf16 = (UTF16DecoderState){ -1, -1, d->encoding == ENCODING_UTF16BE };
}

static void js_text_decoder_finalizer(JSRuntime *rt, JSValue val) {
    js_free_rt(rt, JS_GetOpaque(val, js_text_decoder_class_id));
}

static JSClassDef js_text_decoder_class = {
    "TextDecoder",
    .finalizer = js_text_decoder_finalizer,
};

/* Read a boolean member of a dictionary argument, which may be missing.
 * Returns -1 on exception. */
static int get_option(JSContext *ctx, int argc, JSValueConst *argv, const char *name) {
    if (argc < 2 || JS_IsUndefined(argv[1]) || JS_IsNull(argv[1])) return 0;
    if (!JS_IsObject(argv[1])) {
        JS_ThrowTypeError(ctx, "Options is not an object");
        return -1;
    }
    JSValue value = JS_GetPropertyStr(ctx, argv[1], name);
    int result = JS_IsException(value) ? -1 : JS_ToBool(ctx, value);
    JS_FreeValue(ctx, value);
    return result;
}

static JSValue js_text_decoder_constructor(JSContext *ctx, JSValueConst new_target, int argc,
                                           JSValueConst *argv) {
    const char *label = NULL;
    size_t size;
    if (argc > 0 && !JS_IsUndefined(argv[0])) {
        label = JS_ToCStringLen(ctx, &size, argv[0]);
        if (!label) return JS_EXCEPTION;
    }
    int fatal = get_option(ctx, argc, argv, "fatal");
    int ignore_bom = fatal < 0 ? -1 : get_option(ctx, argc, argv, "ignoreBOM");
    int encoding = label ? get_encoding(label, size) : ENCODING_UTF8;
    if (ignore_bom >= 0 && encoding < 0)
        JS_ThrowRangeError(ctx, "The encoding label provided ('%s') is not supported.", label);
    JS_FreeCString(ctx, label);
    if (ignore_bom < 0 || encoding < 0) return JS_EXCEPTION;

    JSValue obj = webidl_new_object(ctx, new_target, js_text_decoder_class_id);
    if (JS_IsException(obj)) return obj;
    TextDecoderData *d = js_mallocz(ctx, sizeof(*d));
    if (!d) {
        JS_FreeValue(ctx, obj);
        return JS_EXCEPTION;
    }
    d->encoding = encoding;
    d->fatal = fatal;
    d->ignore_bom = ignore_bom;
    decoder_reset(d);
    JS_SetOpaque(obj, d);
    return obj;
}

enum { DECODER_ENCODING, DECODER_FATAL, DECODER_IGNORE_BOM };

static JSValue js_text_decoder_get(JSContext *ctx, JSValueConst this_val, int attribute) {
    const TextDecoderData *d = JS_GetOpaque2(ctx, this_val, js_text_decoder_class_id);
    if (!d) return JS_EXCEPTION;
    if (attribute == DECODER_ENCODING) return JS_NewString(ctx, encoding_names[d->encoding]);
    return JS_NewBool(ctx, attribute == DECODER_FATAL ? d->fatal : d->ignore_bom);
}

typedef struct {
    TextDecoderData *decoder;
    uint8_t *data; /* UTF-8 */
    size_t size;
} Output;

/* Add a code point, dropping a leading byte order mark. */
static void output_code_point(Output *out, uint32_t cp) {
    int first = !out->decoder->bom_seen;
    out->decoder->bom_seen = 1;
    if (first && cp == 0xFEFF && !out->decoder->ignore_bom) return;
    out->size += utf8_encode_cp(out->data + out->size, cp);
}

/* Returns -1 if errors are fatal. */
static int output_error(Output *out) {
    if (out->decoder->fatal) return -1;
    output_code_point(out, 0xFFFD);
    return 0;
}

/* The decoders return -1 on a fatal error. */
static int decode_utf8(Output *out, const uint8_t *input, size_t size, int stream) {
    UTF8DecoderState *state = &out->decoder->state.utf8;
    size_t i = 0;
    while (i < size || !stream) {
        if (state->bytes_needed == 0 && i < size && input[i] < 0x80) {
            out->decoder->bom_seen = 1;
            do out->data[out->size++] = input[i++];
            while (i < size && input[i] < 0x80);
            continue;
        }
        int restore_byte;
        int32_t result = utf8_handler(state, i < size ? input[i] : -1, &restore_byte);
        if (result == HANDLER_FINISHED) break;
        if (i < size && !restore_byte) i++;
        if (result == HANDLER_CONTINUE) continue;
        if (result != HANDLER_ERROR) output_code_point(out, result);
        else if (output_error(out) < 0) return -1;
    }
    return 0;
}

static int decode_utf16(Output *out, const uint8_t *input, size_t size, int stream) {
    UTF16DecoderState *state = &out->decoder->state.utf16;
    for (size_t i = 0; i < size; i++) {
        if (state->lead_byte < 0) {
            state->lead_byte = input[i];
            continue;
        }
        uint32_t unit = state->be ? (uint32_t)state->lead_byte << 8 | input[i]
                                  : (uint32_t)input[i] << 8 | state->lead_byte;
        state->lead_byte = -1;
        int is_trail = unit >= 0xDC00 && unit <= 0xDFFF;
        if (state->lead_surrogate >= 0) {
            uint32_t lead = state->lead_surrogate;
            state->lead_surrogate = -1;
            if (is_trail) {
                output_code_point(out, 0x10000 + ((lead - 0xD800) << 10) + (unit - 0xDC00));
                continue;
            }
            /* The lead was alone. The current unit is still to be decoded. */
            if (output_error(out) < 0) return -1;
        }
        if (unit >= 0xD800 && unit <= 0xDBFF) state->lead_surrogate = unit;
        else if (!is_trail) output_code_point(out, unit);
        else if (output_error(out) < 0) return -1;
    }
    if (stream || (state->lead_byte < 0 && state->lead_surrogate < 0)) return 0;
    /* A pending surrogate and a pending byte are one error. */
    state->lead_byte = state->lead_surrogate = -1;
    return output_error(out);
}

static JSValue js_text_decoder_decode(JSContext *ctx, JSValueConst this_val, int argc,
                                      JSValueConst *argv) {
    TextDecoderData *d = JS_GetOpaque2(ctx, this_val, js_text_decoder_class_id);
    if (!d) return JS_EXCEPTION;
    JSValue source = argc > 0 ? argv[0] : JS_UNDEFINED;
    const uint8_t *input = NULL;
    size_t size = 0;
    int err;
    if (!JS_IsUndefined(source)) {
        qjs_get_bytes(&source, &size, &err);
        if (err && !JS_IsArrayBuffer(source) && !JS_IsDataView(source) &&
            JS_GetTypedArrayType(source) < 0)
            return JS_ThrowTypeError(ctx, "The input is not an ArrayBuffer or a view of one");
    }
    int stream = get_option(ctx, argc, argv, "stream");
    if (stream < 0) return JS_EXCEPTION;
    size = 0;
    /* Again, because the option's getter can run guest code. A detached or
     * out-of-bounds buffer reads as empty. */
    if (!JS_IsUndefined(source)) input = qjs_get_bytes(&source, &size, &err);

    if (!d->do_not_flush) decoder_reset(d);
    d->do_not_flush = stream;

    /* A byte becomes at most one U+FFFD, plus one for pending input. Longer
     * strings are not possible. */
    if (size > 1u << 30) return JS_ThrowRangeError(ctx, "The input is too long");
    Output out = { d, js_malloc(ctx, size * 3 + 8), 0 };
    if (!out.data) return JS_EXCEPTION;
    int status = d->encoding == ENCODING_UTF8 ? decode_utf8(&out, input, size, stream)
                                              : decode_utf16(&out, input, size, stream);
    /* After a fatal error, the next call starts over. */
    if (status < 0) d->do_not_flush = 0;
    JSValue result = status < 0 ? JS_ThrowTypeError(ctx, "The encoded data was not valid.")
                                : JS_NewStringLen(ctx, (const char *)out.data, out.size);
    js_free(ctx, out.data);
    return result;
}

static const JSCFunctionListEntry js_text_decoder_proto_funcs[] = {
    WEBIDL_ATTRIBUTE_MAGIC("encoding", js_text_decoder_get, NULL, DECODER_ENCODING),
    WEBIDL_ATTRIBUTE_MAGIC("fatal", js_text_decoder_get, NULL, DECODER_FATAL),
    WEBIDL_ATTRIBUTE_MAGIC("ignoreBOM", js_text_decoder_get, NULL, DECODER_IGNORE_BOM),
    WEBIDL_METHOD("decode", 0, js_text_decoder_decode),
};

/* ---- Compact checkpoints ---- */

static JSValue encoder_checkpoint_write(JSContext *ctx, JSValueConst obj)
{
    return JS_UNDEFINED;
}

static int encoder_checkpoint_read(JSContext *ctx, JSValueConst obj, JSValueConst state)
{
    if (!JS_IsUndefined(state)) {
        JS_ThrowTypeError(ctx, "invalid TextEncoder checkpoint");
        return -1;
    }
    return 0;
}

static JSValue decoder_checkpoint_write(JSContext *ctx, JSValueConst obj)
{
    const TextDecoderData *d = JS_GetOpaque2(ctx, obj, js_text_decoder_class_id);
    if (!d)
        return JS_EXCEPTION;
    int32_t parts[10] = { d->encoding, d->fatal, d->ignore_bom, d->bom_seen,
                          d->do_not_flush };
    if (d->encoding == ENCODING_UTF8) {
        parts[5] = d->state.utf8.code_point;
        parts[6] = d->state.utf8.bytes_seen;
        parts[7] = d->state.utf8.bytes_needed;
        parts[8] = d->state.utf8.lower_boundary;
        parts[9] = d->state.utf8.upper_boundary;
    } else {
        parts[5] = d->state.utf16.lead_byte;
        parts[6] = d->state.utf16.lead_surrogate;
        parts[7] = d->state.utf16.be;
    }
    JSValue state = JS_NewArray(ctx);
    if (JS_IsException(state))
        return state;
    for (uint32_t i = 0; i < countof(parts); i++) {
        if (JS_DefinePropertyValueUint32(ctx, state, i, JS_NewInt32(ctx, parts[i]),
                                         JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, state);
            return JS_EXCEPTION;
        }
    }
    return state;
}

static int decoder_checkpoint_read(JSContext *ctx, JSValueConst obj, JSValueConst state)
{
    int32_t parts[10];
    if (!JS_IsArray(state))
        goto invalid;
    for (uint32_t i = 0; i < countof(parts); i++) {
        JSValue part = JS_GetPropertyUint32(ctx, state, i);
        int result = JS_IsNumber(part) ? JS_ToInt32(ctx, &parts[i], part) : -1;
        JS_FreeValue(ctx, part);
        if (result < 0)
            goto invalid;
    }
    if (parts[0] < ENCODING_UTF8 || parts[0] > ENCODING_UTF16BE)
        goto invalid;
    for (int i = 1; i <= 4; i++) {
        if (parts[i] != 0 && parts[i] != 1)
            goto invalid;
    }
    TextDecoderData data = {
        .encoding = parts[0], .fatal = parts[1], .ignore_bom = parts[2],
        .bom_seen = parts[3], .do_not_flush = parts[4],
    };
    if (data.encoding == ENCODING_UTF8) {
        if (parts[5] < 0 || parts[5] > 0x10ffff || parts[6] < 0 ||
            parts[7] < parts[6] || parts[7] > 3 || parts[8] < 0x80 ||
            parts[9] < parts[8] || parts[9] > 0xbf)
            goto invalid;
        data.state.utf8 = (UTF8DecoderState) {
            .code_point = parts[5], .bytes_seen = parts[6], .bytes_needed = parts[7],
            .lower_boundary = parts[8], .upper_boundary = parts[9],
        };
    } else {
        if (parts[5] < -1 || parts[5] > 255 ||
            (parts[6] != -1 && (parts[6] < 0xd800 || parts[6] > 0xdbff)) ||
            parts[7] != (data.encoding == ENCODING_UTF16BE))
            goto invalid;
        data.state.utf16 = (UTF16DecoderState) {
            .lead_byte = parts[5], .lead_surrogate = parts[6], .be = parts[7],
        };
    }
    TextDecoderData *d = js_malloc(ctx, sizeof(*d));
    if (!d)
        return -1;
    *d = data;
    JS_SetOpaque(obj, d);
    return 0;

 invalid:
    JS_ThrowTypeError(ctx, "invalid TextDecoder checkpoint");
    return -1;
}

/* ---- Extension entry point ---- */

__attribute__((visibility("default")))
int qjs_ext_encoding_init(JSContext *ctx, JSRuntime *rt) {
    webidl_init(ctx);
    QJS_EXTENSION_NEW_CLASS_ID(rt, &js_text_encoder_class_id);
    QJS_EXTENSION_NEW_CLASS_ID(rt, &js_text_decoder_class_id);
    if (JS_NewClass(rt, js_text_encoder_class_id, &js_text_encoder_class) < 0 ||
        JS_NewClass(rt, js_text_decoder_class_id, &js_text_decoder_class) < 0 ||
        JS_RegisterContinuationClass(ctx, "quickjs-wasi:text-encoder:v1", js_text_encoder_class_id,
                                     encoder_checkpoint_write, encoder_checkpoint_read) < 0 ||
        JS_RegisterContinuationClass(ctx, "quickjs-wasi:text-decoder:v1", js_text_decoder_class_id,
                                     decoder_checkpoint_write, decoder_checkpoint_read) < 0)
        return -1;
    JS_FreeValue(ctx, webidl_define_interface(
        ctx, js_text_encoder_class_id, "TextEncoder", js_text_encoder_constructor, 0,
        js_text_encoder_proto_funcs, countof(js_text_encoder_proto_funcs)));
    JS_FreeValue(ctx, webidl_define_interface(
        ctx, js_text_decoder_class_id, "TextDecoder", js_text_decoder_constructor, 0,
        js_text_decoder_proto_funcs, countof(js_text_decoder_proto_funcs)));
    return 0;
}
