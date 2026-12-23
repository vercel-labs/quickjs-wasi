/*
 * QuickJS Extension: Web Crypto API
 *
 * Implements https://w3c.github.io/webcrypto/ on top of mbedTLS 4.0
 * (TF-PSA-Crypto). Section numbers in comments refer to that document.
 *
 * Every algorithm in the specification is supported except Ed25519, which the
 * bundled mbedTLS does not provide. As the specification requires for
 * unsupported algorithms, using it rejects with NotSupportedError.
 *
 * Conventions: functions that return int or a pointer signal failure with
 * -1 or NULL and leave a JS exception pending. SubtleCrypto methods turn that
 * exception into a rejected promise in one place, js_subtle_method().
 */

#define MBEDTLS_DECLARE_PRIVATE_IDENTIFIERS

#include "../intrinsics.h"
#include <stdlib.h>
#include <string.h>

#include "psa/crypto.h"
#include "mbedtls/nist_kw.h"
#include "mbedtls/platform_util.h"
#include "mbedtls/private/ecp.h"
#include "mbedtls/private/rsa.h"
#include "rsa_internal.h"

#define countof(x) (sizeof(x) / sizeof((x)[0]))

/* ================================================================
 * Randomness, backed by WASI random_get
 * ================================================================ */

extern int __wasi_random_get(void *buf, size_t buf_len)
    __attribute__((__import_module__("wasi_snapshot_preview1"),
                   __import_name__("random_get")));

psa_status_t mbedtls_psa_external_get_random(
    mbedtls_psa_external_random_context_t *context,
    uint8_t *output, size_t output_size, size_t *output_length)
{
    (void)context;
    if (__wasi_random_get(output, output_size) != 0) return PSA_ERROR_HARDWARE_FAILURE;
    *output_length = output_size;
    return PSA_SUCCESS;
}

static int mbedtls_rng(void *context, unsigned char *output, size_t size) {
    (void)context;
    return __wasi_random_get(output, size) == 0 ? 0 : -1;
}

/* ================================================================
 * Registries: algorithms, operations, usages, curves, hashes
 * ================================================================ */

enum Operation {
    OP_ENCRYPT, OP_DECRYPT, OP_SIGN, OP_VERIFY, OP_DIGEST, OP_GENERATE_KEY,
    OP_DERIVE_BITS, OP_IMPORT_KEY, OP_GET_KEY_LENGTH, OP_WRAP_KEY, OP_UNWRAP_KEY,
    OP_COUNT,
};

/* The IDL dictionary an operation's parameters convert to. Zero: not registered. */
enum ParamsType {
    PARAMS_UNSUPPORTED, PARAMS_NONE, PARAMS_HASH, PARAMS_RSA_GEN, PARAMS_RSA_PSS,
    PARAMS_RSA_OAEP, PARAMS_EC, PARAMS_ECDH, PARAMS_AES_LENGTH, PARAMS_AES_CTR,
    PARAMS_AES_CBC, PARAMS_AES_GCM, PARAMS_HMAC, PARAMS_HKDF, PARAMS_PBKDF2,
};

enum Algorithm {
    ALG_NONE, ALG_RSASSA, ALG_RSA_PSS, ALG_RSA_OAEP, ALG_ECDSA, ALG_ECDH, ALG_X25519,
    ALG_AES_CTR, ALG_AES_CBC, ALG_AES_GCM, ALG_AES_KW, ALG_HMAC,
    ALG_SHA1, ALG_SHA256, ALG_SHA384, ALG_SHA512, ALG_HKDF, ALG_PBKDF2,
    ALG_COUNT,
};

/* 18.4.4: the supportedAlgorithms registry */
static const struct { const char *name; uint8_t params[OP_COUNT]; } algorithms[ALG_COUNT] = {
    [ALG_RSASSA] = { "RSASSA-PKCS1-v1_5", {
        [OP_SIGN] = PARAMS_NONE, [OP_VERIFY] = PARAMS_NONE,
        [OP_GENERATE_KEY] = PARAMS_RSA_GEN, [OP_IMPORT_KEY] = PARAMS_HASH } },
    [ALG_RSA_PSS] = { "RSA-PSS", {
        [OP_SIGN] = PARAMS_RSA_PSS, [OP_VERIFY] = PARAMS_RSA_PSS,
        [OP_GENERATE_KEY] = PARAMS_RSA_GEN, [OP_IMPORT_KEY] = PARAMS_HASH } },
    [ALG_RSA_OAEP] = { "RSA-OAEP", {
        [OP_ENCRYPT] = PARAMS_RSA_OAEP, [OP_DECRYPT] = PARAMS_RSA_OAEP,
        [OP_GENERATE_KEY] = PARAMS_RSA_GEN, [OP_IMPORT_KEY] = PARAMS_HASH } },
    [ALG_ECDSA] = { "ECDSA", {
        [OP_SIGN] = PARAMS_HASH, [OP_VERIFY] = PARAMS_HASH,
        [OP_GENERATE_KEY] = PARAMS_EC, [OP_IMPORT_KEY] = PARAMS_EC } },
    [ALG_ECDH] = { "ECDH", {
        [OP_GENERATE_KEY] = PARAMS_EC, [OP_DERIVE_BITS] = PARAMS_ECDH,
        [OP_IMPORT_KEY] = PARAMS_EC } },
    [ALG_X25519] = { "X25519", {
        [OP_GENERATE_KEY] = PARAMS_NONE, [OP_DERIVE_BITS] = PARAMS_ECDH,
        [OP_IMPORT_KEY] = PARAMS_NONE } },
    [ALG_AES_CTR] = { "AES-CTR", {
        [OP_ENCRYPT] = PARAMS_AES_CTR, [OP_DECRYPT] = PARAMS_AES_CTR,
        [OP_GENERATE_KEY] = PARAMS_AES_LENGTH, [OP_IMPORT_KEY] = PARAMS_NONE,
        [OP_GET_KEY_LENGTH] = PARAMS_AES_LENGTH } },
    [ALG_AES_CBC] = { "AES-CBC", {
        [OP_ENCRYPT] = PARAMS_AES_CBC, [OP_DECRYPT] = PARAMS_AES_CBC,
        [OP_GENERATE_KEY] = PARAMS_AES_LENGTH, [OP_IMPORT_KEY] = PARAMS_NONE,
        [OP_GET_KEY_LENGTH] = PARAMS_AES_LENGTH } },
    [ALG_AES_GCM] = { "AES-GCM", {
        [OP_ENCRYPT] = PARAMS_AES_GCM, [OP_DECRYPT] = PARAMS_AES_GCM,
        [OP_GENERATE_KEY] = PARAMS_AES_LENGTH, [OP_IMPORT_KEY] = PARAMS_NONE,
        [OP_GET_KEY_LENGTH] = PARAMS_AES_LENGTH } },
    [ALG_AES_KW] = { "AES-KW", {
        [OP_WRAP_KEY] = PARAMS_NONE, [OP_UNWRAP_KEY] = PARAMS_NONE,
        [OP_GENERATE_KEY] = PARAMS_AES_LENGTH, [OP_IMPORT_KEY] = PARAMS_NONE,
        [OP_GET_KEY_LENGTH] = PARAMS_AES_LENGTH } },
    [ALG_HMAC] = { "HMAC", {
        [OP_SIGN] = PARAMS_NONE, [OP_VERIFY] = PARAMS_NONE,
        [OP_GENERATE_KEY] = PARAMS_HMAC, [OP_IMPORT_KEY] = PARAMS_HMAC,
        [OP_GET_KEY_LENGTH] = PARAMS_HMAC } },
    [ALG_SHA1] = { "SHA-1", { [OP_DIGEST] = PARAMS_NONE } },
    [ALG_SHA256] = { "SHA-256", { [OP_DIGEST] = PARAMS_NONE } },
    [ALG_SHA384] = { "SHA-384", { [OP_DIGEST] = PARAMS_NONE } },
    [ALG_SHA512] = { "SHA-512", { [OP_DIGEST] = PARAMS_NONE } },
    [ALG_HKDF] = { "HKDF", {
        [OP_DERIVE_BITS] = PARAMS_HKDF, [OP_IMPORT_KEY] = PARAMS_NONE,
        [OP_GET_KEY_LENGTH] = PARAMS_NONE } },
    [ALG_PBKDF2] = { "PBKDF2", {
        [OP_DERIVE_BITS] = PARAMS_PBKDF2, [OP_IMPORT_KEY] = PARAMS_NONE,
        [OP_GET_KEY_LENGTH] = PARAMS_NONE } },
};

static int is_rsa(int alg) { return alg >= ALG_RSASSA && alg <= ALG_RSA_OAEP; }
static int is_aes(int alg) { return alg >= ALG_AES_CTR && alg <= ALG_AES_KW; }

/* 13.2, in the order the specification lists them */
static const char *const usage_names[] = {
    "encrypt", "decrypt", "sign", "verify",
    "deriveKey", "deriveBits", "wrapKey", "unwrapKey",
};
enum {
    USAGE_ENCRYPT = 1, USAGE_DECRYPT = 2, USAGE_SIGN = 4, USAGE_VERIFY = 8,
    USAGE_DERIVE_KEY = 16, USAGE_DERIVE_BITS = 32, USAGE_WRAP = 64, USAGE_UNWRAP = 128,
    USAGE_DERIVE = USAGE_DERIVE_KEY | USAGE_DERIVE_BITS,
    USAGE_WRAPPING = USAGE_WRAP | USAGE_UNWRAP,
};

/* Usages each algorithm allows on its secret or private key, and its public key */
static const struct { uint8_t secret, public; } allowed_usages[ALG_COUNT] = {
    [ALG_RSASSA] = { USAGE_SIGN, USAGE_VERIFY },
    [ALG_RSA_PSS] = { USAGE_SIGN, USAGE_VERIFY },
    [ALG_RSA_OAEP] = { USAGE_DECRYPT | USAGE_UNWRAP, USAGE_ENCRYPT | USAGE_WRAP },
    [ALG_ECDSA] = { USAGE_SIGN, USAGE_VERIFY },
    [ALG_ECDH] = { USAGE_DERIVE, 0 },
    [ALG_X25519] = { USAGE_DERIVE, 0 },
    [ALG_AES_CTR] = { USAGE_ENCRYPT | USAGE_DECRYPT | USAGE_WRAPPING, 0 },
    [ALG_AES_CBC] = { USAGE_ENCRYPT | USAGE_DECRYPT | USAGE_WRAPPING, 0 },
    [ALG_AES_GCM] = { USAGE_ENCRYPT | USAGE_DECRYPT | USAGE_WRAPPING, 0 },
    [ALG_AES_KW] = { USAGE_WRAPPING, 0 },
    [ALG_HMAC] = { USAGE_SIGN | USAGE_VERIFY, 0 },
    [ALG_HKDF] = { USAGE_DERIVE, 0 },
    [ALG_PBKDF2] = { USAGE_DERIVE, 0 },
};

enum KeyFormat { FORMAT_RAW, FORMAT_PKCS8, FORMAT_SPKI, FORMAT_JWK };
static const char *const format_names[] = { "raw", "pkcs8", "spki", "jwk" };

enum KeyType { KEY_SECRET, KEY_PRIVATE, KEY_PUBLIC };
static const char *const type_names[] = { "secret", "private", "public" };

#define HASH_MAX_SIZE 64

/* Indexed by algorithm - ALG_SHA1. The JWK names are from the JWA mappings, A.1. */
static const struct {
    psa_algorithm_t psa;
    mbedtls_md_type_t md;
    uint8_t size, block_size;
    const char *hmac_jwk, *rsassa_jwk, *pss_jwk, *oaep_jwk;
} hashes[] = {
    { PSA_ALG_SHA_1, MBEDTLS_MD_SHA1, 20, 64, "HS1", "RS1", "PS1", "RSA-OAEP" },
    { PSA_ALG_SHA_256, MBEDTLS_MD_SHA256, 32, 64, "HS256", "RS256", "PS256", "RSA-OAEP-256" },
    { PSA_ALG_SHA_384, MBEDTLS_MD_SHA384, 48, 128, "HS384", "RS384", "PS384", "RSA-OAEP-384" },
    { PSA_ALG_SHA_512, MBEDTLS_MD_SHA512, 64, 128, "HS512", "RS512", "PS512", "RSA-OAEP-512" },
};
#define HASH(alg) (hashes[(alg) - ALG_SHA1])

/* DER-encoded object identifiers, contents only */
typedef struct { uint8_t size; uint8_t bytes[9]; } Oid;
static const Oid oid_rsa = { 9, { 0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 0x01, 0x01, 0x01 } };
static const Oid oid_ec = { 7, { 0x2a, 0x86, 0x48, 0xce, 0x3d, 0x02, 0x01 } };
static const Oid oid_x25519 = { 3, { 0x2b, 0x65, 0x6e } };

enum Curve { CURVE_UNKNOWN, CURVE_P256, CURVE_P384, CURVE_P521, CURVE_COUNT };
static const struct {
    const char *name, *jwk_alg;
    uint16_t bits;
    uint8_t size; /* bytes in a field element or scalar */
    mbedtls_ecp_group_id group;
    Oid oid;
} curves[CURVE_COUNT] = {
    [CURVE_P256] = { "P-256", "ES256", 256, 32, MBEDTLS_ECP_DP_SECP256R1,
        { 8, { 0x2a, 0x86, 0x48, 0xce, 0x3d, 0x03, 0x01, 0x07 } } },
    [CURVE_P384] = { "P-384", "ES384", 384, 48, MBEDTLS_ECP_DP_SECP384R1,
        { 5, { 0x2b, 0x81, 0x04, 0x00, 0x22 } } },
    [CURVE_P521] = { "P-521", "ES512", 521, 66, MBEDTLS_ECP_DP_SECP521R1,
        { 5, { 0x2b, 0x81, 0x04, 0x00, 0x23 } } },
};
#define EC_SCALAR_MAX 66
#define X25519_SIZE 32

/* ================================================================
 * Errors and byte sequences
 * ================================================================ */

static int has_dom_exception;

/* Throw a DOMException, or an Error with the same name if that intrinsic is disabled. */
static int fail(JSContext *ctx, const char *name, const char *message) {
    if (has_dom_exception) {
        JS_ThrowDOMException(ctx, name, "%s", message);
        return -1;
    }
    JSValue error = JS_NewError(ctx);
    JS_DefinePropertyValueStr(ctx, error, "name", JS_NewString(ctx, name),
                              JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE);
    JS_DefinePropertyValueStr(ctx, error, "message", JS_NewString(ctx, message),
                              JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE);
    JS_Throw(ctx, error);
    return -1;
}

static int type_error(JSContext *ctx, const char *message) {
    JS_ThrowTypeError(ctx, "%s", message);
    return -1;
}

typedef struct { uint8_t *data; size_t size; } Bytes;

/* Zero-filled. `data` is never NULL on success and is followed by a NUL byte. */
static int bytes_alloc(JSContext *ctx, Bytes *bytes, size_t size) {
    bytes->data = js_mallocz(ctx, size + 1);
    bytes->size = bytes->data ? size : 0;
    return bytes->data ? 0 : -1;
}

/* For sizes the caller chose: running out of memory fails the operation, not the VM. */
static int bytes_alloc_output(JSContext *ctx, Bytes *bytes, size_t size) {
    bytes->data = js_mallocz_rt(JS_GetRuntime(ctx), size + 1);
    bytes->size = bytes->data ? size : 0;
    return bytes->data ? 0 : fail(ctx, "OperationError", "The requested length is too large");
}

/* Drop unused space from the end, keeping the NUL byte. */
static void bytes_truncate(Bytes *bytes, size_t size) {
    mbedtls_platform_zeroize(bytes->data + size, bytes->size - size);
    bytes->size = size;
}

static int bytes_copy(JSContext *ctx, Bytes *bytes, const uint8_t *data, size_t size) {
    if (bytes_alloc(ctx, bytes, size) < 0) return -1;
    if (size > 0) memcpy(bytes->data, data, size);
    return 0;
}

static void bytes_free_rt(JSRuntime *rt, Bytes *bytes) {
    if (bytes->data) {
        mbedtls_platform_zeroize(bytes->data, bytes->size);
        js_free_rt(rt, bytes->data);
    }
    bytes->data = NULL;
    bytes->size = 0;
}

static void bytes_free(JSContext *ctx, Bytes *bytes) {
    bytes_free_rt(JS_GetRuntime(ctx), bytes);
}

/* Consumes `bytes`. */
static JSValue bytes_to_array_buffer(JSContext *ctx, Bytes *bytes) {
    JSValue buffer = JS_NewArrayBufferCopy(ctx, bytes->data, bytes->size);
    bytes_free(ctx, bytes);
    return buffer;
}

/* ================================================================
 * Web IDL conversions
 * ================================================================ */

static JSValue dataview_buffer = JS_UNDEFINED;
static JSAtom iterator_atom;

/* BufferSource without [AllowShared] */
static int is_buffer_source(JSContext *ctx, JSValueConst value) {
    JSValue buffer;
    if (JS_IsArrayBuffer(value)) return 1;
    if (JS_GetTypedArrayType(value) >= 0) {
        buffer = JS_GetTypedArrayBuffer(ctx, value, NULL, NULL, NULL);
    } else if (JS_IsDataView(value)) {
        buffer = JS_Call(ctx, dataview_buffer, value, 0, NULL);
    } else {
        return 0;
    }
    if (JS_IsException(buffer)) {
        /* Detached, so not shared */
        JS_FreeValue(ctx, JS_GetException(ctx));
        return 1;
    }
    int result = JS_IsArrayBuffer(buffer);
    JS_FreeValue(ctx, buffer);
    return result;
}

static int require_buffer_source(JSContext *ctx, JSValueConst value, const char *message) {
    return is_buffer_source(ctx, value) ? 0 : type_error(ctx, message);
}

/* Get a copy of the bytes held by a buffer source. Detached buffers are empty. */
static int copy_buffer_source(JSContext *ctx, JSValueConst value, Bytes *out) {
    size_t size;
    int err;
    uint8_t *data = qjs_get_bytes(&value, &size, &err);
    return bytes_copy(ctx, out, data, err ? 0 : size);
}

static int string_equals(const char *string, size_t size, const char *expected) {
    return strlen(expected) == size && memcmp(string, expected, size) == 0;
}

static int string_equals_ignore_case(const char *string, size_t size, const char *expected) {
    if (strlen(expected) != size) return 0;
    for (size_t i = 0; i < size; i++) {
        char a = string[i], b = expected[i];
        if (a >= 'A' && a <= 'Z') a += 'a' - 'A';
        if (b >= 'A' && b <= 'Z') b += 'a' - 'A';
        if (a != b) return 0;
    }
    return 1;
}

/* Returns the index of an enumeration value, or -1 with a TypeError. */
static int to_enum(JSContext *ctx, JSValueConst value, const char *const *names, int count,
                   const char *message) {
    size_t size;
    const char *string = JS_ToCStringLen(ctx, &size, value);
    if (!string) return -1;
    int result = -1;
    for (int i = 0; i < count && result < 0; i++)
        if (string_equals(string, size, names[i])) result = i;
    JS_FreeCString(ctx, string);
    return result < 0 ? type_error(ctx, message) : result;
}

/* [EnforceRange] unsigned integer */
static int to_integer(JSContext *ctx, JSValueConst value, uint32_t max, uint32_t *out) {
    double number;
    if (JS_ToFloat64(ctx, &number, value) < 0) return -1;
    if (!(number > -1 && number < (double)max + 1))
        return type_error(ctx, "Value is outside the allowed range");
    *out = (uint32_t)number;
    return 0;
}

/* (object or DOMString): returns an object or a string */
static JSValue to_algorithm_identifier(JSContext *ctx, JSValueConst value) {
    return JS_IsObject(value) ? JS_DupValue(ctx, value) : JS_ToString(ctx, value);
}

typedef int ItemCallback(JSContext *ctx, JSValueConst item, void *opaque);

/* sequence<T>. A native array was built by JSON parsing, so the guest's
 * iteration protocol must not run on it. */
static int convert_sequence(JSContext *ctx, JSValueConst value, int native,
                            ItemCallback *callback, void *opaque) {
    if (!JS_IsObject(value)) return type_error(ctx, "Value is not a sequence");
    if (native) {
        int64_t length;
        if (!JS_IsArray(value)) return type_error(ctx, "Value is not a sequence");
        if (JS_GetLength(ctx, value, &length) < 0) return -1;
        for (int64_t i = 0; i < length; i++) {
            JSValue item = JS_GetPropertyUint32(ctx, value, (uint32_t)i);
            int status = JS_IsException(item) ? -1 : callback(ctx, item, opaque);
            JS_FreeValue(ctx, item);
            if (status < 0) return -1;
        }
        return 0;
    }

    JSValue method = JS_GetProperty(ctx, value, iterator_atom);
    if (JS_IsException(method)) return -1;
    if (!JS_IsFunction(ctx, method)) {
        JS_FreeValue(ctx, method);
        return type_error(ctx, "Value is not a sequence");
    }
    JSValue iterator = JS_Call(ctx, method, value, 0, NULL);
    JS_FreeValue(ctx, method);
    if (JS_IsException(iterator)) return -1;
    int status = -1;
    JSValue next = JS_UNDEFINED;
    if (!JS_IsObject(iterator)) {
        type_error(ctx, "Iterator is not an object");
        goto done;
    }
    next = JS_GetPropertyStr(ctx, iterator, "next");
    if (JS_IsException(next)) goto done;
    for (;;) {
        JSValue result = JS_Call(ctx, next, iterator, 0, NULL);
        if (JS_IsException(result)) goto done;
        if (!JS_IsObject(result)) {
            JS_FreeValue(ctx, result);
            type_error(ctx, "Iterator result is not an object");
            goto done;
        }
        JSValue is_done = JS_GetPropertyStr(ctx, result, "done");
        int finished = JS_IsException(is_done) ? -1 : JS_ToBool(ctx, is_done);
        JS_FreeValue(ctx, is_done);
        JSValue item = finished == 0 ? JS_GetPropertyStr(ctx, result, "value") : JS_UNDEFINED;
        JS_FreeValue(ctx, result);
        if (finished != 0) {
            status = finished < 0 ? -1 : 0;
            goto done;
        }
        int item_status = JS_IsException(item) ? -1 : callback(ctx, item, opaque);
        JS_FreeValue(ctx, item);
        if (item_status < 0) goto done;
    }
done:
    JS_FreeValue(ctx, next);
    JS_FreeValue(ctx, iterator);
    return status;
}

static int add_usage(JSContext *ctx, JSValueConst item, void *opaque) {
    int usage = to_enum(ctx, item, usage_names, countof(usage_names), "Invalid key usage");
    if (usage < 0) return -1;
    *(uint32_t *)opaque |= 1u << usage;
    return 0;
}

/* sequence<KeyUsage>. The bit set is the normalized value of the list. */
static int to_usages(JSContext *ctx, JSValueConst value, uint32_t *out) {
    *out = 0;
    return convert_sequence(ctx, value, 0, add_usage, out);
}

/* ================================================================
 * CryptoKey (13)
 * ================================================================ */

static JSClassID js_cryptokey_class_id;
static JSClassID js_subtle_class_id;
static JSClassID js_crypto_class_id;

typedef struct {
    int algorithm;
    int type;
    int extractable;
    uint32_t usages;
    int hash;        /* RSA and HMAC */
    int curve;       /* ECDSA and ECDH */
    uint32_t length; /* bits: AES and HMAC keys, RSA modulus */
    Bytes exponent;  /* RSA */
    /* Secret bytes, EC scalar, X25519 private key, or RSAPrivateKey DER */
    Bytes secret;
    /* Uncompressed EC point, X25519 public key, or RSAPublicKey DER */
    Bytes public;
    JSValue algorithm_cached, usages_cached;
} CryptoKey;

static CryptoKey *key_new(JSContext *ctx, int algorithm, int type) {
    CryptoKey *key = js_mallocz(ctx, sizeof(*key));
    if (!key) return NULL;
    key->algorithm = algorithm;
    key->type = type;
    key->algorithm_cached = JS_UNDEFINED;
    key->usages_cached = JS_UNDEFINED;
    return key;
}

static void key_free_rt(JSRuntime *rt, CryptoKey *key) {
    if (!key) return;
    bytes_free_rt(rt, &key->exponent);
    bytes_free_rt(rt, &key->secret);
    bytes_free_rt(rt, &key->public);
    JS_FreeValueRT(rt, key->algorithm_cached);
    JS_FreeValueRT(rt, key->usages_cached);
    js_free_rt(rt, key);
}

/* Returns NULL, for use as `return key_discard(ctx, key)` on failure. */
static CryptoKey *key_discard(JSContext *ctx, CryptoKey *key) {
    key_free_rt(JS_GetRuntime(ctx), key);
    return NULL;
}

static void js_cryptokey_finalizer(JSRuntime *rt, JSValue val) {
    key_free_rt(rt, JS_GetOpaque(val, js_cryptokey_class_id));
}

static void js_cryptokey_mark(JSRuntime *rt, JSValueConst val, JS_MarkFunc *mark_func) {
    CryptoKey *key = JS_GetOpaque(val, js_cryptokey_class_id);
    if (!key) return;
    JS_MarkValue(rt, key->algorithm_cached, mark_func);
    JS_MarkValue(rt, key->usages_cached, mark_func);
}

static JSClassDef js_cryptokey_class = {
    "CryptoKey",
    .finalizer = js_cryptokey_finalizer,
    .gc_mark = js_cryptokey_mark,
};

/* Consumes `key`. */
static JSValue key_to_js(JSContext *ctx, CryptoKey *key) {
    if (!key) return JS_EXCEPTION;
    JSValue proto = JS_GetClassProto(ctx, js_cryptokey_class_id);
    JSValue obj = JS_NewObjectProtoClass(ctx, proto, js_cryptokey_class_id);
    JS_FreeValue(ctx, proto);
    if (JS_IsException(obj)) key_discard(ctx, key);
    else JS_SetOpaque(obj, key);
    return obj;
}

/* 13.5: serialization and deserialization, in one step */
static JSValue clone_key(JSContext *ctx, JSValueConst value) {
    const CryptoKey *source = JS_GetOpaque(value, js_cryptokey_class_id);
    CryptoKey *key = key_new(ctx, source->algorithm, source->type);
    if (!key) return JS_EXCEPTION;
    key->extractable = source->extractable;
    key->usages = source->usages;
    key->hash = source->hash;
    key->curve = source->curve;
    key->length = source->length;
    if (bytes_copy(ctx, &key->exponent, source->exponent.data, source->exponent.size) < 0 ||
        bytes_copy(ctx, &key->secret, source->secret.data, source->secret.size) < 0 ||
        bytes_copy(ctx, &key->public, source->public.data, source->public.size) < 0) {
        key_discard(ctx, key);
        return JS_EXCEPTION;
    }
    return key_to_js(ctx, key);
}

static CryptoKey *to_key(JSContext *ctx, JSValueConst value) {
    CryptoKey *key = JS_GetOpaque(value, js_cryptokey_class_id);
    if (!key) type_error(ctx, "Argument is not a CryptoKey");
    return key;
}

static void define(JSContext *ctx, JSValue obj, const char *name, JSValue value) {
    JS_DefinePropertyValueStr(ctx, obj, name, value, JS_PROP_C_W_E);
}

static JSValue usages_to_js(JSContext *ctx, uint32_t usages) {
    JSValue array = JS_NewArray(ctx);
    if (JS_IsException(array)) return array;
    uint32_t count = 0;
    for (size_t i = 0; i < countof(usage_names); i++) {
        if (usages & (1u << i))
            JS_DefinePropertyValueUint32(ctx, array, count++, JS_NewString(ctx, usage_names[i]),
                                         JS_PROP_C_W_E);
    }
    return array;
}

static JSValue js_cryptokey_get_type(JSContext *ctx, JSValueConst this_val) {
    CryptoKey *key = JS_GetOpaque2(ctx, this_val, js_cryptokey_class_id);
    return key ? JS_NewString(ctx, type_names[key->type]) : JS_EXCEPTION;
}

static JSValue js_cryptokey_get_extractable(JSContext *ctx, JSValueConst this_val) {
    CryptoKey *key = JS_GetOpaque2(ctx, this_val, js_cryptokey_class_id);
    return key ? JS_NewBool(ctx, key->extractable) : JS_EXCEPTION;
}

/* The cached ECMAScript objects (9) are ordinary mutable objects. Changing them
 * does not change the key, which only uses its internal fields. */
static JSValue js_cryptokey_get_algorithm(JSContext *ctx, JSValueConst this_val) {
    CryptoKey *key = JS_GetOpaque2(ctx, this_val, js_cryptokey_class_id);
    if (!key) return JS_EXCEPTION;
    if (JS_IsUndefined(key->algorithm_cached)) {
        JSValue obj = JS_NewObject(ctx);
        if (JS_IsException(obj)) return obj;
        define(ctx, obj, "name", JS_NewString(ctx, algorithms[key->algorithm].name));
        if (is_rsa(key->algorithm)) {
            define(ctx, obj, "modulusLength", JS_NewUint32(ctx, key->length));
            define(ctx, obj, "publicExponent",
                   JS_NewUint8ArrayCopy(ctx, key->exponent.data, key->exponent.size));
        }
        if (key->hash) {
            JSValue hash = JS_NewObject(ctx);
            define(ctx, hash, "name", JS_NewString(ctx, algorithms[key->hash].name));
            define(ctx, obj, "hash", hash);
        }
        if (is_aes(key->algorithm) || key->algorithm == ALG_HMAC)
            define(ctx, obj, "length", JS_NewUint32(ctx, key->length));
        if (key->curve)
            define(ctx, obj, "namedCurve", JS_NewString(ctx, curves[key->curve].name));
        key->algorithm_cached = obj;
    }
    return JS_DupValue(ctx, key->algorithm_cached);
}

static JSValue js_cryptokey_get_usages(JSContext *ctx, JSValueConst this_val) {
    CryptoKey *key = JS_GetOpaque2(ctx, this_val, js_cryptokey_class_id);
    if (!key) return JS_EXCEPTION;
    if (JS_IsUndefined(key->usages_cached)) {
        JSValue usages = usages_to_js(ctx, key->usages);
        if (JS_IsException(usages)) return usages;
        key->usages_cached = usages;
    }
    return JS_DupValue(ctx, key->usages_cached);
}

/* ================================================================
 * Algorithm normalization (18.4.4)
 * ================================================================ */

typedef struct {
    int algorithm;
    int hash;
    int curve;
    int has_length;
    uint32_t length; /* key, counter or RSA modulus length in bits */
    uint32_t salt_length, iterations;
    int has_tag_length;
    uint32_t tag_length;
    Bytes iv; /* AES-CBC and AES-GCM iv, AES-CTR counter */
    Bytes additional_data, label, salt, info, exponent;
    JSValue public_key;
} Params;

static void params_free(JSContext *ctx, Params *params) {
    bytes_free(ctx, &params->iv);
    bytes_free(ctx, &params->additional_data);
    bytes_free(ctx, &params->label);
    bytes_free(ctx, &params->salt);
    bytes_free(ctx, &params->info);
    bytes_free(ctx, &params->exponent);
    JS_FreeValue(ctx, params->public_key);
    memset(params, 0, sizeof(*params));
    params->public_key = JS_UNDEFINED;
}

/* Members whose conversion finishes only after every member has been read */
typedef struct { JSValue value; Bytes *bytes; int is_hash; } Deferred;
typedef struct { Deferred items[3]; int count; } DeferredList;

/* Returns 1 if present, 0 if absent, -1 on exception. */
static int get_member(JSContext *ctx, JSValueConst obj, const char *name, int required,
                      JSValue *out) {
    *out = JS_GetPropertyStr(ctx, obj, name);
    if (JS_IsException(*out)) return -1;
    if (!JS_IsUndefined(*out)) return 1;
    if (!required) return 0;
    JS_ThrowTypeError(ctx, "Algorithm requires '%s'", name);
    return -1;
}

static int get_integer(JSContext *ctx, JSValueConst obj, const char *name, int required,
                       uint32_t max, uint32_t *out) {
    JSValue value;
    int present = get_member(ctx, obj, name, required, &value);
    if (present > 0 && to_integer(ctx, value, max, out) < 0) present = -1;
    JS_FreeValue(ctx, value);
    return present;
}

static int get_buffer(JSContext *ctx, JSValueConst obj, const char *name, int required,
                      Bytes *out, DeferredList *deferred) {
    JSValue value;
    int present = get_member(ctx, obj, name, required, &value);
    if (present > 0) {
        if (require_buffer_source(ctx, value, "Algorithm parameter is not a BufferSource") == 0) {
            deferred->items[deferred->count++] = (Deferred){ value, out, 0 };
            return 1;
        }
        present = -1;
    }
    JS_FreeValue(ctx, value);
    return present;
}

static int get_hash(JSContext *ctx, JSValueConst obj, DeferredList *deferred) {
    JSValue value;
    if (get_member(ctx, obj, "hash", 1, &value) < 0) return -1;
    JSValue identifier = to_algorithm_identifier(ctx, value);
    JS_FreeValue(ctx, value);
    if (JS_IsException(identifier)) return -1;
    deferred->items[deferred->count++] = (Deferred){ identifier, NULL, 1 };
    return 0;
}

static int get_curve(JSContext *ctx, JSValueConst obj, int *out) {
    JSValue value;
    if (get_member(ctx, obj, "namedCurve", 1, &value) < 0) return -1;
    size_t size;
    const char *name = JS_ToCStringLen(ctx, &size, value);
    JS_FreeValue(ctx, value);
    if (!name) return -1;
    *out = CURVE_UNKNOWN;
    for (int i = CURVE_P256; i < CURVE_COUNT; i++)
        if (string_equals(name, size, curves[i].name)) *out = i;
    JS_FreeCString(ctx, name);
    return 0;
}

/* Members are read in Web IDL order: least derived dictionary first, then by name. */
static int get_members(JSContext *ctx, JSValueConst obj, int type, Params *out,
                       DeferredList *deferred) {
    JSValue value;
    switch (type) {
    case PARAMS_NONE:
        return 0;
    case PARAMS_HASH:
        return get_hash(ctx, obj, deferred);
    case PARAMS_RSA_GEN:
        if (get_integer(ctx, obj, "modulusLength", 1, UINT32_MAX, &out->length) < 0 ||
            get_member(ctx, obj, "publicExponent", 1, &value) < 0)
            return -1;
        if (JS_GetTypedArrayType(value) != JS_TYPED_ARRAY_UINT8 ||
            !is_buffer_source(ctx, value)) {
            JS_FreeValue(ctx, value);
            return type_error(ctx, "publicExponent must be a Uint8Array");
        }
        deferred->items[deferred->count++] = (Deferred){ value, &out->exponent, 0 };
        return get_hash(ctx, obj, deferred);
    case PARAMS_RSA_PSS:
        return get_integer(ctx, obj, "saltLength", 1, UINT32_MAX, &out->salt_length);
    case PARAMS_RSA_OAEP:
        return get_buffer(ctx, obj, "label", 0, &out->label, deferred);
    case PARAMS_EC:
        return get_curve(ctx, obj, &out->curve);
    case PARAMS_ECDH:
        if (get_member(ctx, obj, "public", 1, &out->public_key) < 0) return -1;
        return to_key(ctx, out->public_key) ? 0 : -1;
    case PARAMS_AES_LENGTH:
        return get_integer(ctx, obj, "length", 1, UINT16_MAX, &out->length);
    case PARAMS_AES_CTR:
        if (get_buffer(ctx, obj, "counter", 1, &out->iv, deferred) < 0) return -1;
        return get_integer(ctx, obj, "length", 1, UINT8_MAX, &out->length);
    case PARAMS_AES_CBC:
        return get_buffer(ctx, obj, "iv", 1, &out->iv, deferred);
    case PARAMS_AES_GCM:
        if (get_buffer(ctx, obj, "additionalData", 0, &out->additional_data, deferred) < 0 ||
            get_buffer(ctx, obj, "iv", 1, &out->iv, deferred) < 0)
            return -1;
        out->has_tag_length = get_integer(ctx, obj, "tagLength", 0, UINT8_MAX, &out->tag_length);
        return out->has_tag_length;
    case PARAMS_HMAC:
        if (get_hash(ctx, obj, deferred) < 0) return -1;
        out->has_length = get_integer(ctx, obj, "length", 0, UINT32_MAX, &out->length);
        return out->has_length;
    case PARAMS_HKDF:
        if (get_hash(ctx, obj, deferred) < 0 ||
            get_buffer(ctx, obj, "info", 1, &out->info, deferred) < 0)
            return -1;
        return get_buffer(ctx, obj, "salt", 1, &out->salt, deferred);
    case PARAMS_PBKDF2:
        if (get_hash(ctx, obj, deferred) < 0 ||
            get_integer(ctx, obj, "iterations", 1, UINT32_MAX, &out->iterations) < 0)
            return -1;
        return get_buffer(ctx, obj, "salt", 1, &out->salt, deferred);
    }
    return -1;
}

static const char *get_algorithm_name(JSContext *ctx, JSValueConst obj, size_t *size) {
    JSValue value;
    if (get_member(ctx, obj, "name", 1, &value) < 0) return NULL;
    const char *name = JS_ToCStringLen(ctx, size, value);
    JS_FreeValue(ctx, value);
    return name;
}

/* `identifier` is an object or a string. On failure `out` needs no cleanup. */
static int normalize_algorithm(JSContext *ctx, JSValueConst identifier, int op, Params *out) {
    memset(out, 0, sizeof(*out));
    out->public_key = JS_UNDEFINED;

    JSValue obj;
    if (JS_IsObject(identifier)) {
        obj = JS_DupValue(ctx, identifier);
    } else {
        obj = JS_NewObjectProto(ctx, JS_NULL);
        if (JS_IsException(obj)) return -1;
        define(ctx, obj, "name", JS_DupValue(ctx, identifier));
    }

    int status = -1;
    DeferredList deferred = { .count = 0 };
    size_t size;
    const char *name = get_algorithm_name(ctx, obj, &size);
    if (!name) goto done;
    int type = PARAMS_UNSUPPORTED;
    for (int i = ALG_NONE + 1; i < ALG_COUNT; i++) {
        if (string_equals_ignore_case(name, size, algorithms[i].name)) {
            out->algorithm = i;
            type = algorithms[i].params[op];
        }
    }
    JS_FreeCString(ctx, name);
    if (type == PARAMS_UNSUPPORTED) {
        fail(ctx, "NotSupportedError", "Unrecognized or unsupported algorithm name");
        goto done;
    }

    /* Converting to the desired type reads the inherited name again. */
    name = get_algorithm_name(ctx, obj, &size);
    if (!name) goto done;
    JS_FreeCString(ctx, name);
    if (get_members(ctx, obj, type, out, &deferred) < 0) goto done;

    for (int i = 0; i < deferred.count; i++) {
        Deferred *item = &deferred.items[i];
        if (item->is_hash) {
            Params hash;
            if (normalize_algorithm(ctx, item->value, OP_DIGEST, &hash) < 0) goto done;
            out->hash = hash.algorithm;
            params_free(ctx, &hash);
        } else if (copy_buffer_source(ctx, item->value, item->bytes) < 0) {
            goto done;
        }
    }
    status = 0;
done:
    for (int i = 0; i < deferred.count; i++) JS_FreeValue(ctx, deferred.items[i].value);
    JS_FreeValue(ctx, obj);
    if (status < 0) params_free(ctx, out);
    return status;
}

/* ================================================================
 * DER (only what SubjectPublicKeyInfo, PrivateKeyInfo and the key
 * structures inside them need; strict, as the specification requires)
 * ================================================================ */

enum {
    DER_INTEGER = 0x02, DER_BIT_STRING = 0x03, DER_OCTET_STRING = 0x04, DER_NULL = 0x05,
    DER_OID = 0x06, DER_SEQUENCE = 0x30, DER_CONTEXT_0 = 0xa0, DER_CONTEXT_1 = 0xa1,
};

typedef struct { const uint8_t *data; size_t size; } Slice;

static Slice slice(const Bytes *bytes) { return (Slice){ bytes->data, bytes->size }; }

static int der_peek(const Slice *in, uint8_t tag) { return in->size > 0 && in->data[0] == tag; }

/* Read one element with the given tag. Returns 0 if malformed. */
static int der_read(Slice *in, uint8_t tag, Slice *out) {
    if (in->size < 2 || in->data[0] != tag) return 0;
    size_t length = in->data[1], header = 2;
    if (length & 0x80) {
        size_t count = length & 0x7f;
        if (count == 0 || count > 4 || in->size < 2 + count || in->data[2] == 0) return 0;
        length = 0;
        for (size_t i = 0; i < count; i++) length = length << 8 | in->data[2 + i];
        if (length < 0x80) return 0;
        header += count;
    }
    if (length > in->size - header) return 0;
    *out = (Slice){ in->data + header, length };
    in->data += header + length;
    in->size -= header + length;
    return 1;
}

/* A non-negative INTEGER, without its sign byte. Zero is one zero byte. */
static int der_read_integer(Slice *in, Slice *out) {
    if (!der_read(in, DER_INTEGER, out) || out->size == 0 || (out->data[0] & 0x80)) return 0;
    if (out->size > 1 && out->data[0] == 0) {
        if (!(out->data[1] & 0x80)) return 0;
        out->data++;
        out->size--;
    }
    return 1;
}

static int der_read_version(Slice *in, uint8_t version) {
    Slice value;
    return der_read_integer(in, &value) && value.size == 1 && value.data[0] == version;
}

static int der_read_bit_string(Slice *in, Slice *out) {
    if (!der_read(in, DER_BIT_STRING, out) || out->size == 0 || out->data[0] != 0) return 0;
    out->data++;
    out->size--;
    return 1;
}

static int oid_equals(const Slice *value, const Oid *oid) {
    return value->size == oid->size && memcmp(value->data, oid->bytes, oid->size) == 0;
}

/* AlgorithmIdentifier. `parameters` is empty if absent. */
static int der_read_algorithm(Slice *in, const Oid *oid, Slice *parameters) {
    Slice id;
    if (!der_read(in, DER_SEQUENCE, parameters) || !der_read(parameters, DER_OID, &id)) return 0;
    if (!oid_equals(&id, oid)) return 0;
    Slice rest = *parameters, element;
    if (rest.size > 0 && (!der_read(&rest, rest.data[0], &element) || rest.size > 0)) return 0;
    return 1;
}

static int parse_spki(const Bytes *data, const Oid *oid, Slice *parameters, Slice *key) {
    Slice in = slice(data), spki;
    return der_read(&in, DER_SEQUENCE, &spki) && in.size == 0 &&
        der_read_algorithm(&spki, oid, parameters) &&
        der_read_bit_string(&spki, key) && spki.size == 0;
}

static int parse_pkcs8(const Bytes *data, const Oid *oid, Slice *parameters, Slice *key) {
    Slice in = slice(data), info, attributes;
    return der_read(&in, DER_SEQUENCE, &info) && in.size == 0 &&
        der_read_version(&info, 0) &&
        der_read_algorithm(&info, oid, parameters) &&
        der_read(&info, DER_OCTET_STRING, key) &&
        (!der_peek(&info, DER_CONTEXT_0) || der_read(&info, DER_CONTEXT_0, &attributes)) &&
        info.size == 0;
}

/* Writes backwards from the end of a buffer sized by the caller. */
typedef struct { uint8_t *start, *cursor, *end; } DerWriter;

static int der_writer_init(JSContext *ctx, DerWriter *w, size_t capacity) {
    w->start = js_mallocz(ctx, capacity);
    w->cursor = w->end = w->start + capacity;
    return w->start ? 0 : -1;
}

static void der_write(DerWriter *w, const uint8_t *data, size_t size) {
    w->cursor -= size;
    memcpy(w->cursor, data, size);
}

/* Add a header for everything written since the cursor was at `end`. */
static void der_wrap(DerWriter *w, uint8_t tag, const uint8_t *end) {
    size_t length = (size_t)(end - w->cursor);
    if (length < 0x80) {
        *--w->cursor = (uint8_t)length;
    } else {
        uint8_t count = 0;
        for (; length > 0; length >>= 8, count++) *--w->cursor = (uint8_t)length;
        *--w->cursor = 0x80 | count;
    }
    *--w->cursor = tag;
}

static void der_write_element(DerWriter *w, uint8_t tag, const uint8_t *data, size_t size) {
    const uint8_t *end = w->cursor;
    der_write(w, data, size);
    der_wrap(w, tag, end);
}

static void der_write_bit_string(DerWriter *w, const Bytes *data) {
    const uint8_t *end = w->cursor;
    der_write(w, data->data, data->size);
    *--w->cursor = 0;
    der_wrap(w, DER_BIT_STRING, end);
}

static int der_finish(JSContext *ctx, DerWriter *w, Bytes *out) {
    int status = bytes_copy(ctx, out, w->cursor, (size_t)(w->end - w->cursor));
    mbedtls_platform_zeroize(w->start, (size_t)(w->end - w->start));
    js_free(ctx, w->start);
    return status;
}

/* ================================================================
 * JSON Web Key (15)
 * ================================================================ */

/* The string members, in lexicographical order */
enum {
    JWK_ALG, JWK_CRV, JWK_D, JWK_DP, JWK_DQ, JWK_E, JWK_K, JWK_KTY, JWK_N,
    JWK_P, JWK_Q, JWK_QI, JWK_USE, JWK_X, JWK_Y, JWK_STRING_COUNT,
};
static const char *const jwk_names[JWK_STRING_COUNT] = {
    "alg", "crv", "d", "dp", "dq", "e", "k", "kty", "n", "p", "q", "qi", "use", "x", "y",
};

typedef struct {
    struct { const char *string; size_t size; } members[JWK_STRING_COUNT]; /* NULL if absent */
    int has_ext, ext;
    int has_oth;
    int has_key_ops, key_ops_count;
    const char **key_ops;
} Jwk;

static void jwk_free(JSContext *ctx, Jwk *jwk) {
    for (int i = 0; i < JWK_STRING_COUNT; i++)
        if (jwk->members[i].string) JS_FreeCString(ctx, jwk->members[i].string);
    for (int i = 0; i < jwk->key_ops_count; i++) JS_FreeCString(ctx, jwk->key_ops[i]);
    js_free(ctx, jwk->key_ops);
    memset(jwk, 0, sizeof(*jwk));
}

static int jwk_add_key_op(JSContext *ctx, JSValueConst item, void *opaque) {
    Jwk *jwk = opaque;
    const char **grown = js_realloc(ctx, jwk->key_ops,
                                    (size_t)(jwk->key_ops_count + 1) * sizeof(*grown));
    if (!grown) return -1;
    jwk->key_ops = grown;
    const char *string = JS_ToCString(ctx, item);
    if (!string) return -1;
    jwk->key_ops[jwk->key_ops_count++] = string;
    return 0;
}

/* RsaOtherPrimesInfo. Multi-prime keys are rejected later, so only convert. */
static int jwk_check_other_prime(JSContext *ctx, JSValueConst item, void *opaque) {
    static const char *const names[] = { "d", "r", "t" };
    (void)opaque;
    if (JS_IsUndefined(item) || JS_IsNull(item)) return 0;
    if (!JS_IsObject(item)) return type_error(ctx, "Invalid JsonWebKey 'oth' member");
    for (size_t i = 0; i < countof(names); i++) {
        JSValue value = JS_GetPropertyStr(ctx, item, names[i]);
        if (JS_IsException(value)) return -1;
        const char *string = JS_IsUndefined(value) ? NULL : JS_ToCString(ctx, value);
        int failed = !string && !JS_IsUndefined(value);
        if (string) JS_FreeCString(ctx, string);
        JS_FreeValue(ctx, value);
        if (failed) return -1;
    }
    return 0;
}

/* Convert to a JsonWebKey dictionary. On failure `out` needs no cleanup. */
static int to_jwk(JSContext *ctx, JSValueConst obj, int native, Jwk *out) {
    memset(out, 0, sizeof(*out));
    if (JS_IsUndefined(obj) || JS_IsNull(obj)) return 0;
    if (!JS_IsObject(obj)) return type_error(ctx, "Key data is not a JsonWebKey");

    static const char *const order[] = {
        "alg", "crv", "d", "dp", "dq", "e", "ext", "k", "key_ops", "kty", "n", "oth",
        "p", "q", "qi", "use", "x", "y",
    };
    int member = 0;
    for (size_t i = 0; i < countof(order); i++) {
        JSValue value = JS_GetPropertyStr(ctx, obj, order[i]);
        int is_string = member < JWK_STRING_COUNT && strcmp(order[i], jwk_names[member]) == 0;
        int status = JS_IsException(value) ? -1 : 0;
        if (status == 0 && !JS_IsUndefined(value)) {
            if (is_string) {
                out->members[member].string =
                    JS_ToCStringLen(ctx, &out->members[member].size, value);
                if (!out->members[member].string) status = -1;
            } else if (strcmp(order[i], "ext") == 0) {
                out->has_ext = 1;
                out->ext = JS_ToBool(ctx, value);
            } else if (strcmp(order[i], "key_ops") == 0) {
                out->has_key_ops = 1;
                status = convert_sequence(ctx, value, native, jwk_add_key_op, out);
            } else {
                out->has_oth = 1;
                status = convert_sequence(ctx, value, native, jwk_check_other_prime, NULL);
            }
        }
        JS_FreeValue(ctx, value);
        if (status < 0) {
            jwk_free(ctx, out);
            return -1;
        }
        member += is_string;
    }
    return 0;
}

/* Parse a JWK (9). The guest must not be able to observe or alter the result. */
static int parse_jwk(JSContext *ctx, const Bytes *json, Jwk *out) {
    JSValue obj = JS_ParseJSON(ctx, (const char *)json->data, json->size, "<jwk>");
    if (JS_IsException(obj)) {
        JSValue error = JS_GetException(ctx);
        if (JS_IsUncatchableError(error)) {
            JS_Throw(ctx, error);
            return -1;
        }
        JS_FreeValue(ctx, error);
        return fail(ctx, "DataError", "The unwrapped key is not valid JSON");
    }
    int status = -1;
    if (!JS_IsObject(obj) || JS_SetPrototype(ctx, obj, JS_NULL) >= 0)
        status = to_jwk(ctx, obj, 1, out);
    JS_FreeValue(ctx, obj);
    if (status == 0 && !out->members[JWK_KTY].string) {
        jwk_free(ctx, out);
        return fail(ctx, "DataError", "The unwrapped key has no 'kty' member");
    }
    return status;
}

static int jwk_has(const Jwk *jwk, int member) { return jwk->members[member].string != NULL; }

static int jwk_is(const Jwk *jwk, int member, const char *expected) {
    return jwk_has(jwk, member) &&
        string_equals(jwk->members[member].string, jwk->members[member].size, expected);
}

static int jwk_has_key_op(const Jwk *jwk, const char *name) {
    for (int i = 0; i < jwk->key_ops_count; i++)
        if (strcmp(jwk->key_ops[i], name) == 0) return 1;
    return 0;
}

/* The use, key_ops and ext checks shared by every import operation */
static int jwk_check_usages(JSContext *ctx, const Jwk *jwk, uint32_t usages, int extractable,
                            const char *use) {
    if (usages && jwk_has(jwk, JWK_USE) && !jwk_is(jwk, JWK_USE, use))
        return fail(ctx, "DataError", "The JWK 'use' member does not match the key usages");
    if (jwk->has_key_ops) {
        /* RFC 7517, 4.3: no duplicates, and consistent with "use" */
        for (int i = 0; i < jwk->key_ops_count; i++)
            for (int j = 0; j < i; j++)
                if (strcmp(jwk->key_ops[i], jwk->key_ops[j]) == 0)
                    return fail(ctx, "DataError", "The JWK 'key_ops' member has duplicates");
        int signs = jwk_has_key_op(jwk, "sign") || jwk_has_key_op(jwk, "verify");
        int encrypts = 0;
        for (size_t i = 0; i < countof(usage_names); i++) {
            int has = jwk_has_key_op(jwk, usage_names[i]);
            if (has && !((1u << i) & (USAGE_SIGN | USAGE_VERIFY))) encrypts = 1;
            if ((usages & (1u << i)) && !has)
                return fail(ctx, "DataError", "The JWK 'key_ops' member lacks a requested usage");
        }
        if ((signs && jwk_is(jwk, JWK_USE, "enc")) || (encrypts && jwk_is(jwk, JWK_USE, "sig")))
            return fail(ctx, "DataError", "The JWK 'use' and 'key_ops' members conflict");
    }
    if (jwk->has_ext && !jwk->ext && extractable)
        return fail(ctx, "DataError", "The JWK is not extractable");
    return 0;
}

static int base64url_value(char c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    return c == '-' ? 62 : c == '_' ? 63 : -1;
}

/* Decode a required base64url member. */
static int jwk_decode(JSContext *ctx, const Jwk *jwk, int member, Bytes *out) {
    const char *string = jwk->members[member].string;
    size_t size = jwk->members[member].size;
    if (!string || size % 4 == 1) goto invalid;
    if (bytes_alloc(ctx, out, size * 3 / 4) < 0) return -1;
    uint32_t bits = 0;
    for (size_t i = 0, o = 0; i < size; i++) {
        int value = base64url_value(string[i]);
        if (value < 0) goto invalid;
        bits = bits << 6 | (uint32_t)value;
        if (i % 4 != 0) out->data[o++] = (uint8_t)(bits >> (6 - 2 * (i % 4)));
    }
    return 0;
invalid:
    bytes_free(ctx, out);
    return fail(ctx, "DataError", "A required JWK member is missing or is not base64url");
}

/* Decode a member that must have a fixed size. */
static int jwk_decode_fixed(JSContext *ctx, const Jwk *jwk, int member, size_t size, Bytes *out) {
    if (jwk_decode(ctx, jwk, member, out) < 0) return -1;
    if (out->size == size) return 0;
    bytes_free(ctx, out);
    return fail(ctx, "DataError", "A JWK member has the wrong length");
}

/* A JsonWebKey to export. Members hold base64url or constant ASCII strings. */
typedef struct {
    const char *members[JWK_STRING_COUNT];
    char *owned[JWK_STRING_COUNT];
    uint32_t key_ops;
    int ext;
} JwkOutput;

static void jwk_output_free(JSContext *ctx, JwkOutput *jwk) {
    for (int i = 0; i < JWK_STRING_COUNT; i++) {
        if (!jwk->owned[i]) continue;
        mbedtls_platform_zeroize(jwk->owned[i], strlen(jwk->owned[i]));
        js_free(ctx, jwk->owned[i]);
    }
    memset(jwk, 0, sizeof(*jwk));
}

static int jwk_encode(JSContext *ctx, JwkOutput *jwk, int member, Slice data) {
    static const char alphabet[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    char *string = js_mallocz(ctx, (data.size * 4 + 2) / 3 + 1), *cursor = string;
    if (!string) return -1;
    uint32_t bits = 0;
    int count = 0;
    for (size_t i = 0; i < data.size; i++) {
        bits = bits << 8 | data.data[i];
        for (count += 8; count >= 6; count -= 6) *cursor++ = alphabet[bits >> (count - 6) & 63];
    }
    if (count > 0) *cursor++ = alphabet[bits << (6 - count) & 63];
    jwk->members[member] = jwk->owned[member] = string;
    return 0;
}

static JSValue jwk_output_to_js(JSContext *ctx, const JwkOutput *jwk) {
    JSValue obj = JS_NewObject(ctx);
    if (JS_IsException(obj)) return obj;
    for (int i = 0; i < JWK_STRING_COUNT; i++) {
        if (i == JWK_K) define(ctx, obj, "ext", JS_NewBool(ctx, jwk->ext));
        if (i == JWK_KTY) define(ctx, obj, "key_ops", usages_to_js(ctx, jwk->key_ops));
        if (jwk->members[i]) define(ctx, obj, jwk_names[i], JS_NewString(ctx, jwk->members[i]));
    }
    return obj;
}

static size_t append(char *out, size_t at, const char *string) {
    size_t size = strlen(string);
    if (out) memcpy(out + at, string, size);
    return at + size;
}

/* Written natively because JSON.stringify would call a guest's toJSON. No
 * member needs escaping. Pass NULL to measure. */
static size_t jwk_output_write_json(const JwkOutput *jwk, char *out) {
    size_t at = append(out, 0, "{");
    for (int i = 0; i < JWK_STRING_COUNT; i++) {
        if (!jwk->members[i]) continue;
        at = append(out, at, "\"");
        at = append(out, at, jwk_names[i]);
        at = append(out, at, "\":\"");
        at = append(out, at, jwk->members[i]);
        at = append(out, at, "\",");
    }
    at = append(out, at, "\"key_ops\":[");
    const char *separator = "\"";
    for (size_t i = 0; i < countof(usage_names); i++) {
        if (!(jwk->key_ops & (1u << i))) continue;
        at = append(out, at, separator);
        at = append(out, at, usage_names[i]);
        at = append(out, at, "\"");
        separator = ",\"";
    }
    return append(out, at, jwk->ext ? "],\"ext\":true}" : "],\"ext\":false}");
}

/* ================================================================
 * PSA helpers. Key material lives in CryptoKey, so PSA keys only
 * exist for the duration of an operation.
 * ================================================================ */

static psa_status_t psa_load(psa_key_type_t type, size_t bits, psa_algorithm_t alg,
                             psa_key_usage_t usage, const uint8_t *data, size_t size,
                             psa_key_id_t *id) {
    psa_key_attributes_t attributes = PSA_KEY_ATTRIBUTES_INIT;
    psa_set_key_type(&attributes, type);
    psa_set_key_bits(&attributes, bits);
    psa_set_key_algorithm(&attributes, alg);
    psa_set_key_usage_flags(&attributes, usage);
    return psa_import_key(&attributes, data, size, id);
}

static int operation_error(JSContext *ctx) {
    return fail(ctx, "OperationError", "The operation failed");
}

static int digest(JSContext *ctx, int hash, const Bytes *data, uint8_t out[HASH_MAX_SIZE]) {
    size_t size;
    if (psa_hash_compute(HASH(hash).psa, data->data, data->size, out, HASH_MAX_SIZE, &size) !=
        PSA_SUCCESS)
        return operation_error(ctx);
    return 0;
}

/* ================================================================
 * RSA (20, 21, 22)
 * ================================================================ */

/* Big-endian integers; empty if absent */
typedef struct { Slice n, e, d, p, q, dp, dq, qi; } RsaIntegers;

static int parse_rsa_public(Slice in, RsaIntegers *out) {
    Slice key;
    memset(out, 0, sizeof(*out));
    return der_read(&in, DER_SEQUENCE, &key) && in.size == 0 &&
        der_read_integer(&key, &out->n) && der_read_integer(&key, &out->e) && key.size == 0;
}

static int parse_rsa_private(Slice in, RsaIntegers *out) {
    Slice key;
    memset(out, 0, sizeof(*out));
    return der_read(&in, DER_SEQUENCE, &key) && in.size == 0 && der_read_version(&key, 0) &&
        der_read_integer(&key, &out->n) && der_read_integer(&key, &out->e) &&
        der_read_integer(&key, &out->d) && der_read_integer(&key, &out->p) &&
        der_read_integer(&key, &out->q) && der_read_integer(&key, &out->dp) &&
        der_read_integer(&key, &out->dq) && der_read_integer(&key, &out->qi) && key.size == 0;
}

/* Store the DER form of a validated RSA context in `key`. */
static int rsa_store(JSContext *ctx, CryptoKey *key, const mbedtls_rsa_context *rsa) {
    size_t size = mbedtls_rsa_get_len(rsa);
    size_t capacity = (key->type == KEY_PRIVATE ? 5 : 2) * size + 128;
    DerWriter w;
    if (der_writer_init(ctx, &w, capacity) < 0) return -1;
    int written = key->type == KEY_PRIVATE ? mbedtls_rsa_write_key(rsa, w.start, &w.cursor)
                                           : mbedtls_rsa_write_pubkey(rsa, w.start, &w.cursor);
    if (written < 0) w.cursor = w.end;
    if (der_finish(ctx, &w, key->type == KEY_PRIVATE ? &key->secret : &key->public) < 0) return -1;
    if (written < 0) return operation_error(ctx);
    key->length = (uint32_t)mbedtls_rsa_get_bitlen(rsa);
    return 0;
}

static int mpi_equals(const mbedtls_mpi *value, Slice expected) {
    mbedtls_mpi other;
    mbedtls_mpi_init(&other);
    int equal = mbedtls_mpi_read_binary(&other, expected.data, expected.size) == 0 &&
        mbedtls_mpi_cmp_mpi(value, &other) == 0;
    mbedtls_mpi_free(&other);
    return equal;
}

static int rsa_crt_matches(const mbedtls_rsa_context *rsa, const RsaIntegers *in) {
    if (in->dp.size == 0) return 1;
    mbedtls_mpi dp, dq, qi;
    mbedtls_mpi_init(&dp);
    mbedtls_mpi_init(&dq);
    mbedtls_mpi_init(&qi);
    int equal = mbedtls_rsa_export_crt(rsa, &dp, &dq, &qi) == 0 && mpi_equals(&dp, in->dp) &&
        mpi_equals(&dq, in->dq) && mpi_equals(&qi, in->qi);
    mbedtls_mpi_free(&dp);
    mbedtls_mpi_free(&dq);
    mbedtls_mpi_free(&qi);
    return equal;
}

static const uint8_t *data_or_null(Slice s) { return s.size ? s.data : NULL; }

static CryptoKey *rsa_import_integers(JSContext *ctx, const Params *params, const RsaIntegers *in) {
    CryptoKey *key = key_new(ctx, params->algorithm, in->d.size ? KEY_PRIVATE : KEY_PUBLIC);
    if (!key) return NULL;
    key->hash = params->hash;

    mbedtls_rsa_context rsa;
    mbedtls_rsa_init(&rsa);
    int valid = mbedtls_rsa_import_raw(&rsa, in->n.data, in->n.size,
                                       data_or_null(in->p), in->p.size,
                                       data_or_null(in->q), in->q.size,
                                       data_or_null(in->d), in->d.size,
                                       in->e.data, in->e.size) == 0 &&
        mbedtls_rsa_complete(&rsa) == 0;
    if (valid) {
        valid = key->type == KEY_PRIVATE
            ? mbedtls_rsa_check_privkey(&rsa) == 0 && rsa_crt_matches(&rsa, in)
            : mbedtls_rsa_check_pubkey(&rsa) == 0;
    }
    int status = valid ? rsa_store(ctx, key, &rsa) : fail(ctx, "DataError", "Invalid RSA key");
    mbedtls_rsa_free(&rsa);
    if (status == 0) status = bytes_copy(ctx, &key->exponent, in->e.data, in->e.size);
    return status < 0 ? key_discard(ctx, key) : key;
}

static const char *rsa_jwk_alg(int algorithm, int hash) {
    switch (algorithm) {
    case ALG_RSASSA: return HASH(hash).rsassa_jwk;
    case ALG_RSA_PSS: return HASH(hash).pss_jwk;
    default: return HASH(hash).oaep_jwk;
    }
}

static CryptoKey *rsa_import_jwk(JSContext *ctx, const Params *params, const Jwk *jwk) {
    if (jwk_has(jwk, JWK_ALG) &&
        !jwk_is(jwk, JWK_ALG, rsa_jwk_alg(params->algorithm, params->hash))) {
        fail(ctx, "DataError", "The JWK 'alg' member does not match the algorithm");
        return NULL;
    }
    static const int members[] = {
        JWK_N, JWK_E, JWK_D, JWK_P, JWK_Q, JWK_DP, JWK_DQ, JWK_QI,
    };
    /* RFC 7518, 6.3.2: the optional members come all together or not at all. */
    int is_private = jwk_has(jwk, JWK_D);
    int count = !is_private ? 2 : 3;
    if (is_private) {
        for (int i = 3; i < 8; i++)
            if (jwk_has(jwk, members[i])) count = 8;
        if (jwk->has_oth) {
            fail(ctx, "DataError", "RSA keys with more than two primes are not supported");
            return NULL;
        }
    }
    CryptoKey *key = NULL;
    Bytes decoded[8] = { 0 };
    RsaIntegers in;
    memset(&in, 0, sizeof(in));
    Slice *slots[8] = { &in.n, &in.e, &in.d, &in.p, &in.q, &in.dp, &in.dq, &in.qi };
    for (int i = 0; i < count; i++) {
        if (jwk_decode(ctx, jwk, members[i], &decoded[i]) < 0) goto done;
        /* Base64urlUInt is minimal. */
        if (decoded[i].size == 0 || decoded[i].data[0] == 0) {
            fail(ctx, "DataError", "Invalid integer in JWK");
            goto done;
        }
        *slots[i] = slice(&decoded[i]);
    }
    key = rsa_import_integers(ctx, params, &in);
done:
    for (int i = 0; i < 8; i++) bytes_free(ctx, &decoded[i]);
    return key;
}

static int rsa_generate(JSContext *ctx, const Params *params, CryptoKey *private_key,
                        CryptoKey *public_key) {
    int exponent = 0;
    for (size_t i = 0; i < params->exponent.size; i++) exponent = exponent << 8 | params->exponent.data[i];
    mbedtls_rsa_context rsa;
    mbedtls_rsa_init(&rsa);
    int status = mbedtls_rsa_gen_key(&rsa, mbedtls_rng, NULL, params->length, exponent) == 0
        ? 0 : operation_error(ctx);
    if (status == 0) status = rsa_store(ctx, private_key, &rsa);
    if (status == 0) status = rsa_store(ctx, public_key, &rsa);
    mbedtls_rsa_free(&rsa);
    if (status == 0) status = bytes_copy(ctx, &private_key->exponent, params->exponent.data, params->exponent.size);
    if (status == 0) status = bytes_copy(ctx, &public_key->exponent, params->exponent.data, params->exponent.size);
    private_key->hash = public_key->hash = params->hash;
    return status;
}

/* 20.5, plus the limits of mbedTLS: an even modulus length of at least 1024
 * bits and an exponent below 2^31 */
static int rsa_check_generation(JSContext *ctx, const Params *params) {
    size_t start = 0, size = params->exponent.size;
    const uint8_t *e = params->exponent.data;
    while (start < size && e[start] == 0) start++;
    int valid = size > start && size - start <= 4 && (size - start < 4 || e[start] < 0x80) &&
        (e[size - 1] & 1) && !(size - start == 1 && e[start] < 3) &&
        params->length >= MBEDTLS_RSA_GEN_KEY_MIN_BITS && params->length % 2 == 0 &&
        params->length <= MBEDTLS_MPI_MAX_BITS;
    return valid ? 0 : fail(ctx, "OperationError", "Unsupported RSA key generation parameters");
}

static int rsa_load(JSContext *ctx, const CryptoKey *key, mbedtls_rsa_context *rsa, int padding) {
    mbedtls_rsa_init(rsa);
    int status = key->type == KEY_PRIVATE
        ? mbedtls_rsa_parse_key(rsa, key->secret.data, key->secret.size)
        : mbedtls_rsa_parse_pubkey(rsa, key->public.data, key->public.size);
    if (status == 0) status = mbedtls_rsa_set_padding(rsa, padding, HASH(key->hash).md);
    if (status == 0) return 0;
    mbedtls_rsa_free(rsa);
    return operation_error(ctx);
}

static int rsa_sign(JSContext *ctx, const Params *params, const CryptoKey *key, const Bytes *data,
                    Bytes *out) {
    uint8_t hash[HASH_MAX_SIZE];
    mbedtls_rsa_context rsa;
    int pss = key->algorithm == ALG_RSA_PSS;
    if (digest(ctx, key->hash, data, hash) < 0 ||
        rsa_load(ctx, key, &rsa, pss ? MBEDTLS_RSA_PKCS_V21 : MBEDTLS_RSA_PKCS_V15) < 0)
        return -1;
    size_t size = mbedtls_rsa_get_len(&rsa);
    int status = bytes_alloc(ctx, out, size);
    if (status == 0) {
        int result = -1;
        if (!pss) {
            result = mbedtls_rsa_rsassa_pkcs1_v15_sign(&rsa, mbedtls_rng, NULL, HASH(key->hash).md,
                                                       HASH(key->hash).size, hash, out->data);
        } else if (params->salt_length <= size) {
            result = mbedtls_rsa_rsassa_pss_sign_ext(&rsa, mbedtls_rng, NULL, HASH(key->hash).md,
                                                     HASH(key->hash).size, hash,
                                                     (int)params->salt_length, out->data);
        }
        if (result != 0) status = operation_error(ctx);
    }
    mbedtls_rsa_free(&rsa);
    return status;
}

/* Returns 1 if valid, 0 if not, -1 on exception. */
static int rsa_verify(JSContext *ctx, const Params *params, const CryptoKey *key,
                      const Bytes *signature, const Bytes *data) {
    uint8_t hash[HASH_MAX_SIZE];
    mbedtls_rsa_context rsa;
    int pss = key->algorithm == ALG_RSA_PSS;
    if (digest(ctx, key->hash, data, hash) < 0 ||
        rsa_load(ctx, key, &rsa, pss ? MBEDTLS_RSA_PKCS_V21 : MBEDTLS_RSA_PKCS_V15) < 0)
        return -1;
    int valid = 0;
    size_t size = mbedtls_rsa_get_len(&rsa);
    if (signature->size == size) {
        mbedtls_md_type_t md = HASH(key->hash).md;
        if (!pss) {
            valid = mbedtls_rsa_rsassa_pkcs1_v15_verify(&rsa, md, HASH(key->hash).size, hash,
                                                        signature->data) == 0;
        } else if (params->salt_length <= size) {
            valid = mbedtls_rsa_rsassa_pss_verify_ext(&rsa, md, HASH(key->hash).size, hash, md,
                                                      (int)params->salt_length,
                                                      signature->data) == 0;
        }
    }
    mbedtls_rsa_free(&rsa);
    return valid;
}

static int rsa_oaep(JSContext *ctx, const Params *params, const CryptoKey *key, int encrypt,
                    const Bytes *data, Bytes *out) {
    static const uint8_t empty[1];
    const uint8_t *label = params->label.data ? params->label.data : empty;
    mbedtls_rsa_context rsa;
    if (rsa_load(ctx, key, &rsa, MBEDTLS_RSA_PKCS_V21) < 0) return -1;
    size_t size = mbedtls_rsa_get_len(&rsa);
    int status = bytes_alloc(ctx, out, size);
    if (status == 0) {
        int result = -1;
        if (encrypt) {
            result = mbedtls_rsa_rsaes_oaep_encrypt(&rsa, mbedtls_rng, NULL, label,
                                                    params->label.size, data->size, data->data,
                                                    out->data);
        } else if (data->size == size) {
            size_t written = 0;
            result = mbedtls_rsa_rsaes_oaep_decrypt(&rsa, mbedtls_rng, NULL, label,
                                                    params->label.size, &written, data->data,
                                                    out->data, size);
            if (result == 0) bytes_truncate(out, written);
        }
        if (result != 0) status = operation_error(ctx);
    }
    mbedtls_rsa_free(&rsa);
    return status;
}

/* ================================================================
 * Elliptic curves (23, 24, 26)
 * ================================================================ */

static psa_key_type_t ec_family(const CryptoKey *key) {
    return key->algorithm == ALG_X25519 ? PSA_ECC_FAMILY_MONTGOMERY : PSA_ECC_FAMILY_SECP_R1;
}

static size_t ec_bits(const CryptoKey *key) {
    return key->algorithm == ALG_X25519 ? 255 : curves[key->curve].bits;
}

static psa_status_t ec_load(const CryptoKey *key, psa_algorithm_t alg, psa_key_usage_t usage,
                            psa_key_id_t *id) {
    int is_public = key->type == KEY_PUBLIC;
    const Bytes *data = is_public ? &key->public : &key->secret;
    return psa_load(is_public ? PSA_KEY_TYPE_ECC_PUBLIC_KEY(ec_family(key))
                              : PSA_KEY_TYPE_ECC_KEY_PAIR(ec_family(key)),
                    ec_bits(key), alg, usage, data->data, data->size, id);
}

/* Validate a private key and derive its public key. */
static int ec_complete_private(JSContext *ctx, CryptoKey *key) {
    psa_key_id_t id;
    uint8_t public[1 + 2 * EC_SCALAR_MAX];
    size_t size = 0;
    if (ec_load(key, PSA_ALG_NONE, 0, &id) != PSA_SUCCESS)
        return fail(ctx, "DataError", "Invalid private key");
    psa_status_t status = psa_export_public_key(id, public, sizeof(public), &size);
    psa_destroy_key(id);
    if (status != PSA_SUCCESS) return fail(ctx, "DataError", "Invalid private key");
    bytes_free(ctx, &key->public);
    return bytes_copy(ctx, &key->public, public, size);
}

/* Decode a SEC 1 point, compressed or not, and store it uncompressed. */
static int ec_store_point(JSContext *ctx, CryptoKey *key, Slice point) {
    uint8_t out[1 + 2 * EC_SCALAR_MAX];
    size_t size = 0;
    mbedtls_ecp_group group;
    mbedtls_ecp_point q;
    mbedtls_ecp_group_init(&group);
    mbedtls_ecp_point_init(&q);
    int valid = mbedtls_ecp_group_load(&group, curves[key->curve].group) == 0 &&
        mbedtls_ecp_point_read_binary(&group, &q, point.data, point.size) == 0 &&
        !mbedtls_ecp_is_zero(&q) &&
        mbedtls_ecp_check_pubkey(&group, &q) == 0 &&
        mbedtls_ecp_point_write_binary(&group, &q, MBEDTLS_ECP_PF_UNCOMPRESSED, &size, out,
                                       sizeof(out)) == 0;
    mbedtls_ecp_point_free(&q);
    mbedtls_ecp_group_free(&group);
    if (!valid) return fail(ctx, "DataError", "Invalid elliptic curve point");
    return bytes_copy(ctx, &key->public, out, size);
}

/* ECPrivateKey, RFC 5915 */
static int ec_parse_private(JSContext *ctx, CryptoKey *key, Slice in) {
    Slice structure, scalar, parameters, id, public;
    const Oid *oid = &curves[key->curve].oid;
    int has_public = 0;
    if (!der_read(&in, DER_SEQUENCE, &structure) || in.size > 0 ||
        !der_read_version(&structure, 1) || !der_read(&structure, DER_OCTET_STRING, &scalar) ||
        scalar.size != curves[key->curve].size)
        return fail(ctx, "DataError", "Invalid ECPrivateKey");
    if (der_peek(&structure, DER_CONTEXT_0) &&
        (!der_read(&structure, DER_CONTEXT_0, &parameters) ||
         !der_read(&parameters, DER_OID, &id) || parameters.size > 0 || !oid_equals(&id, oid)))
        return fail(ctx, "DataError", "Invalid ECPrivateKey parameters");
    if (der_peek(&structure, DER_CONTEXT_1)) {
        Slice wrapper;
        has_public = 1;
        if (!der_read(&structure, DER_CONTEXT_1, &wrapper) ||
            !der_read_bit_string(&wrapper, &public) || wrapper.size > 0)
            return fail(ctx, "DataError", "Invalid ECPrivateKey public key");
    }
    if (structure.size > 0) return fail(ctx, "DataError", "Invalid ECPrivateKey");
    if (bytes_copy(ctx, &key->secret, scalar.data, scalar.size) < 0) return -1;
    if (!has_public) return ec_complete_private(ctx, key);

    if (ec_store_point(ctx, key, public) < 0) return -1;
    Bytes given = key->public;
    key->public = (Bytes){ 0 };
    int status = ec_complete_private(ctx, key);
    if (status == 0 && (given.size != key->public.size ||
                        memcmp(given.data, key->public.data, given.size) != 0))
        status = fail(ctx, "DataError", "The public key does not match the private key");
    bytes_free(ctx, &given);
    return status;
}

/* CurvePrivateKey, RFC 8410 */
static int x25519_parse_private(JSContext *ctx, CryptoKey *key, Slice in) {
    Slice scalar;
    if (!der_read(&in, DER_OCTET_STRING, &scalar) || in.size > 0 || scalar.size != X25519_SIZE)
        return fail(ctx, "DataError", "Invalid CurvePrivateKey");
    if (bytes_copy(ctx, &key->secret, scalar.data, scalar.size) < 0) return -1;
    return ec_complete_private(ctx, key);
}

static int ec_import_jwk(JSContext *ctx, CryptoKey *key, const Jwk *jwk) {
    int is_x25519 = key->algorithm == ALG_X25519;
    size_t size = is_x25519 ? X25519_SIZE : curves[key->curve].size;
    Bytes x = { 0 }, y = { 0 }, given = { 0 };
    int status = -1;
    if (jwk_decode_fixed(ctx, jwk, JWK_X, size, &x) < 0) goto done;
    if (is_x25519) {
        given = x;
        x = (Bytes){ 0 };
    } else {
        if (jwk_decode_fixed(ctx, jwk, JWK_Y, size, &y) < 0 ||
            bytes_alloc(ctx, &given, 1 + 2 * size) < 0)
            goto done;
        given.data[0] = 0x04;
        memcpy(given.data + 1, x.data, size);
        memcpy(given.data + 1 + size, y.data, size);
    }
    if (key->type == KEY_PUBLIC) {
        status = is_x25519 ? bytes_copy(ctx, &key->public, given.data, given.size)
                           : ec_store_point(ctx, key, slice(&given));
        goto done;
    }
    if (jwk_decode_fixed(ctx, jwk, JWK_D, size, &key->secret) < 0 ||
        ec_complete_private(ctx, key) < 0)
        goto done;
    if (memcmp(given.data, key->public.data, given.size) != 0) {
        fail(ctx, "DataError", "The public key does not match the private key");
        goto done;
    }
    status = 0;
done:
    bytes_free(ctx, &x);
    bytes_free(ctx, &y);
    bytes_free(ctx, &given);
    return status;
}

static int ec_generate(JSContext *ctx, CryptoKey *private_key, CryptoKey *public_key) {
    if (private_key->algorithm == ALG_X25519) {
        if (bytes_alloc(ctx, &private_key->secret, X25519_SIZE) < 0) return -1;
        if (__wasi_random_get(private_key->secret.data, X25519_SIZE) != 0)
            return operation_error(ctx);
    } else {
        psa_key_attributes_t attributes = PSA_KEY_ATTRIBUTES_INIT;
        psa_key_id_t id;
        uint8_t scalar[EC_SCALAR_MAX];
        size_t size = 0;
        psa_set_key_type(&attributes, PSA_KEY_TYPE_ECC_KEY_PAIR(PSA_ECC_FAMILY_SECP_R1));
        psa_set_key_bits(&attributes, curves[private_key->curve].bits);
        psa_set_key_usage_flags(&attributes, PSA_KEY_USAGE_EXPORT);
        if (psa_generate_key(&attributes, &id) != PSA_SUCCESS) return operation_error(ctx);
        psa_status_t status = psa_export_key(id, scalar, sizeof(scalar), &size);
        psa_destroy_key(id);
        if (status != PSA_SUCCESS) return operation_error(ctx);
        int copied = bytes_copy(ctx, &private_key->secret, scalar, size);
        mbedtls_platform_zeroize(scalar, sizeof(scalar));
        if (copied < 0) return -1;
    }
    if (ec_complete_private(ctx, private_key) < 0) return -1;
    return bytes_copy(ctx, &public_key->public, private_key->public.data, private_key->public.size);
}

static int ecdsa_sign(JSContext *ctx, const Params *params, const CryptoKey *key,
                      const Bytes *data, Bytes *out) {
    uint8_t hash[HASH_MAX_SIZE];
    psa_key_id_t id;
    psa_algorithm_t alg = PSA_ALG_ECDSA(HASH(params->hash).psa);
    if (digest(ctx, params->hash, data, hash) < 0 ||
        bytes_alloc(ctx, out, 2 * curves[key->curve].size) < 0)
        return -1;
    if (ec_load(key, alg, PSA_KEY_USAGE_SIGN_HASH, &id) != PSA_SUCCESS) return operation_error(ctx);
    size_t size;
    psa_status_t status = psa_sign_hash(id, alg, hash, HASH(params->hash).size, out->data,
                                        out->size, &size);
    psa_destroy_key(id);
    return status == PSA_SUCCESS ? 0 : operation_error(ctx);
}

static int ecdsa_verify(JSContext *ctx, const Params *params, const CryptoKey *key,
                        const Bytes *signature, const Bytes *data) {
    uint8_t hash[HASH_MAX_SIZE];
    psa_key_id_t id;
    psa_algorithm_t alg = PSA_ALG_ECDSA(HASH(params->hash).psa);
    if (digest(ctx, params->hash, data, hash) < 0) return -1;
    if (signature->size != 2 * (size_t)curves[key->curve].size) return 0;
    if (ec_load(key, alg, PSA_KEY_USAGE_VERIFY_HASH, &id) != PSA_SUCCESS)
        return operation_error(ctx);
    psa_status_t status = psa_verify_hash(id, alg, hash, HASH(params->hash).size,
                                          signature->data, signature->size);
    psa_destroy_key(id);
    return status == PSA_SUCCESS;
}

/* 24.4.2 and 26.3.1. A negative length means null. */
static int ecdh_derive_bits(JSContext *ctx, const Params *params, const CryptoKey *key,
                            int64_t length, Bytes *out) {
    const CryptoKey *peer = JS_GetOpaque(params->public_key, js_cryptokey_class_id);
    if (peer->type != KEY_PUBLIC)
        return fail(ctx, "InvalidAccessError", "'public' is not a public key");
    if (peer->algorithm != params->algorithm)
        return fail(ctx, "InvalidAccessError", "'public' is for a different algorithm");
    size_t size = peer->algorithm == ALG_X25519 ? X25519_SIZE : curves[peer->curve].size;
    if (length > (int64_t)size * 8)
        return fail(ctx, "OperationError", "The requested length is too large");
    if (key->type != KEY_PRIVATE)
        return fail(ctx, "InvalidAccessError", "The base key is not a private key");
    if (peer->curve != key->curve)
        return fail(ctx, "InvalidAccessError", "'public' is on a different curve");

    uint8_t secret[EC_SCALAR_MAX], zero = 0;
    size_t written = 0;
    psa_key_id_t id;
    if (ec_load(key, PSA_ALG_ECDH, PSA_KEY_USAGE_DERIVE, &id) != PSA_SUCCESS)
        return operation_error(ctx);
    psa_status_t status = psa_raw_key_agreement(PSA_ALG_ECDH, id, peer->public.data,
                                                peer->public.size, secret, sizeof(secret), &written);
    psa_destroy_key(id);
    /* An all-zero X25519 secret means a small-order public key. */
    for (size_t i = 0; i < written; i++) zero |= secret[i];
    int result;
    if (status != PSA_SUCCESS || written != size || (key->algorithm == ALG_X25519 && zero == 0)) {
        result = operation_error(ctx);
    } else {
        size_t bits = length < 0 ? size * 8 : (size_t)length;
        result = bytes_copy(ctx, out, secret, (bits + 7) / 8);
        if (result == 0 && bits % 8) out->data[out->size - 1] &= (uint8_t)(0xff << (8 - bits % 8));
    }
    mbedtls_platform_zeroize(secret, sizeof(secret));
    return result;
}

/* ================================================================
 * AES (27, 28, 29, 30)
 * ================================================================ */

static int aes_load(JSContext *ctx, const CryptoKey *key, psa_algorithm_t alg, int encrypt,
                    psa_key_id_t *id) {
    if (psa_load(PSA_KEY_TYPE_AES, key->length, alg,
                 encrypt ? PSA_KEY_USAGE_ENCRYPT : PSA_KEY_USAGE_DECRYPT, key->secret.data,
                 key->secret.size, id) != PSA_SUCCESS)
        return operation_error(ctx);
    return 0;
}

/* One pass of an unauthenticated mode. `out` has room for `size` + 16 bytes. */
static psa_status_t aes_cipher(psa_key_id_t id, psa_algorithm_t alg, int encrypt,
                               const uint8_t iv[16], const uint8_t *data, size_t size,
                               uint8_t *out, size_t *written) {
    psa_cipher_operation_t op = PSA_CIPHER_OPERATION_INIT;
    size_t head = 0, tail = 0;
    psa_status_t status = encrypt ? psa_cipher_encrypt_setup(&op, id, alg)
                                  : psa_cipher_decrypt_setup(&op, id, alg);
    if (status == PSA_SUCCESS) status = psa_cipher_set_iv(&op, iv, 16);
    if (status == PSA_SUCCESS) status = psa_cipher_update(&op, data, size, out, size + 16, &head);
    if (status == PSA_SUCCESS)
        status = psa_cipher_finish(&op, out + head, size + 16 - head, &tail);
    psa_cipher_abort(&op);
    *written = head + tail;
    return status;
}

static int aes_cbc(JSContext *ctx, const Params *params, const CryptoKey *key, int encrypt,
                   const Bytes *data, Bytes *out) {
    psa_key_id_t id;
    if (params->iv.size != 16) return fail(ctx, "OperationError", "The iv must be 16 bytes");
    if (!encrypt && (data->size == 0 || data->size % 16 != 0))
        return fail(ctx, "OperationError", "The ciphertext length is not a multiple of 16");
    if (bytes_alloc(ctx, out, data->size + 16) < 0 ||
        aes_load(ctx, key, PSA_ALG_CBC_PKCS7, encrypt, &id) < 0)
        return -1;
    size_t written;
    psa_status_t status = aes_cipher(id, PSA_ALG_CBC_PKCS7, encrypt, params->iv.data, data->data,
                                     data->size, out->data, &written);
    psa_destroy_key(id);
    if (status != PSA_SUCCESS) return operation_error(ctx);
    bytes_truncate(out, written);
    return 0;
}

/* PSA increments the whole counter block, but only its low `length` bits may
 * change, so split the data where those bits wrap. */
static int aes_ctr(JSContext *ctx, const Params *params, const CryptoKey *key, const Bytes *data,
                   Bytes *out) {
    psa_key_id_t id;
    if (params->iv.size != 16) return fail(ctx, "OperationError", "The counter must be 16 bytes");
    if (params->length == 0 || params->length > 128)
        return fail(ctx, "OperationError", "The counter length must be between 1 and 128");
    uint64_t high = 0, low = 0;
    for (int i = 0; i < 8; i++) {
        high = high << 8 | params->iv.data[i];
        low = low << 8 | params->iv.data[8 + i];
    }
    /* The bits of each half that belong to the counter */
    uint64_t low_mask = params->length >= 64 ? UINT64_MAX : ((uint64_t)1 << params->length) - 1;
    uint64_t high_mask = params->length <= 64 ? 0 : UINT64_MAX >> (128 - params->length);
    size_t blocks = data->size / 16 + (data->size % 16 != 0);
    if (blocks > 0 && !high_mask && blocks - 1 > low_mask)
        return fail(ctx, "OperationError", "The data is too long for the counter length");
    if (bytes_alloc(ctx, out, data->size + 16) < 0 ||
        aes_load(ctx, key, PSA_ALG_CTR, 1, &id) < 0)
        return -1;

    /* Blocks until the counter wraps to zero. If it starts at zero, it never does. */
    uint64_t until_wrap = -low & low_mask;
    if ((~high + (low == 0)) & high_mask) until_wrap = 0; /* 2^64 or more */
    size_t head = until_wrap == 0 || until_wrap >= blocks ? data->size : (size_t)until_wrap * 16;
    size_t written;
    psa_status_t status = aes_cipher(id, PSA_ALG_CTR, 1, params->iv.data, data->data, head,
                                     out->data, &written);
    if (status == PSA_SUCCESS && head < data->size) {
        uint8_t wrapped[16];
        high &= ~high_mask;
        low &= ~low_mask;
        for (int i = 7; i >= 0; i--, high >>= 8, low >>= 8) {
            wrapped[i] = (uint8_t)high;
            wrapped[8 + i] = (uint8_t)low;
        }
        status = aes_cipher(id, PSA_ALG_CTR, 1, wrapped, data->data + head, data->size - head,
                            out->data + head, &written);
    }
    psa_destroy_key(id);
    if (status != PSA_SUCCESS) return operation_error(ctx);
    bytes_truncate(out, data->size);
    return 0;
}

static int aes_gcm(JSContext *ctx, const Params *params, const CryptoKey *key, int encrypt,
                   const Bytes *data, Bytes *out) {
    uint32_t tag_bits = params->has_tag_length ? params->tag_length : 128;
    if (tag_bits != 32 && tag_bits != 64 && (tag_bits < 96 || tag_bits > 128 || tag_bits % 8))
        return fail(ctx, "OperationError", "Invalid tag length");
    size_t tag = tag_bits / 8;
    if (!encrypt && data->size < tag)
        return fail(ctx, "OperationError", "The ciphertext is shorter than the tag");
    psa_key_id_t id;
    psa_algorithm_t alg = PSA_ALG_AEAD_WITH_SHORTENED_TAG(PSA_ALG_GCM, tag);
    if (bytes_alloc(ctx, out, encrypt ? data->size + tag : data->size) < 0 ||
        aes_load(ctx, key, alg, encrypt, &id) < 0)
        return -1;
    size_t written = 0;
    psa_status_t status = encrypt
        ? psa_aead_encrypt(id, alg, params->iv.data, params->iv.size, params->additional_data.data,
                           params->additional_data.size, data->data, data->size, out->data,
                           out->size, &written)
        : psa_aead_decrypt(id, alg, params->iv.data, params->iv.size, params->additional_data.data,
                           params->additional_data.size, data->data, data->size, out->data,
                           out->size, &written);
    psa_destroy_key(id);
    if (status != PSA_SUCCESS) return operation_error(ctx);
    bytes_truncate(out, written);
    return 0;
}

static int aes_kw(JSContext *ctx, const CryptoKey *key, int wrap, const Bytes *data, Bytes *out) {
    psa_key_id_t id;
    if (bytes_alloc(ctx, out, data->size + 8) < 0 ||
        aes_load(ctx, key, PSA_ALG_ECB_NO_PADDING, wrap, &id) < 0)
        return -1;
    size_t written = 0;
    psa_status_t status = wrap
        ? mbedtls_nist_kw_wrap(id, MBEDTLS_KW_MODE_KW, data->data, data->size, out->data,
                               out->size, &written)
        : mbedtls_nist_kw_unwrap(id, MBEDTLS_KW_MODE_KW, data->data, data->size, out->data,
                                 out->size, &written);
    psa_destroy_key(id);
    if (status != PSA_SUCCESS) return operation_error(ctx);
    bytes_truncate(out, written);
    return 0;
}

/* ================================================================
 * HMAC (31) and key derivation (33, 34)
 * ================================================================ */

static int hmac_load(JSContext *ctx, const CryptoKey *key, psa_key_id_t *id) {
    uint8_t hash[HASH_MAX_SIZE];
    const uint8_t *data = key->secret.data;
    size_t size = key->secret.size;
    /* HMAC hashes longer keys. Doing so here avoids PSA's key size limit. */
    if (size > HASH(key->hash).block_size) {
        if (digest(ctx, key->hash, &key->secret, hash) < 0) return -1;
        data = hash;
        size = HASH(key->hash).size;
    }
    psa_status_t status = psa_load(PSA_KEY_TYPE_HMAC, 0, PSA_ALG_HMAC(HASH(key->hash).psa),
                                   PSA_KEY_USAGE_SIGN_MESSAGE | PSA_KEY_USAGE_VERIFY_MESSAGE,
                                   data, size, id);
    mbedtls_platform_zeroize(hash, sizeof(hash));
    return status == PSA_SUCCESS ? 0 : operation_error(ctx);
}

static int hmac_sign(JSContext *ctx, const CryptoKey *key, const Bytes *data, Bytes *out) {
    psa_key_id_t id;
    if (bytes_alloc(ctx, out, HASH(key->hash).size) < 0 || hmac_load(ctx, key, &id) < 0) return -1;
    size_t size;
    psa_status_t status = psa_mac_compute(id, PSA_ALG_HMAC(HASH(key->hash).psa), data->data,
                                          data->size, out->data, out->size, &size);
    psa_destroy_key(id);
    return status == PSA_SUCCESS ? 0 : operation_error(ctx);
}

static int hmac_verify(JSContext *ctx, const CryptoKey *key, const Bytes *signature,
                       const Bytes *data) {
    psa_key_id_t id;
    if (hmac_load(ctx, key, &id) < 0) return -1;
    psa_status_t status = psa_mac_verify(id, PSA_ALG_HMAC(HASH(key->hash).psa), data->data,
                                         data->size, signature->data, signature->size);
    psa_destroy_key(id);
    return status == PSA_SUCCESS;
}

static int kdf_derive_bits(JSContext *ctx, const Params *params, const CryptoKey *key,
                           int64_t length, Bytes *out) {
    int is_hkdf = key->algorithm == ALG_HKDF;
    if (length < 0 || length % 8 != 0)
        return fail(ctx, "OperationError", "The length must be a multiple of 8");
    if (is_hkdf && length > 255 * 8 * (int64_t)HASH(params->hash).size)
        return fail(ctx, "OperationError", "The requested length is too large");
    if (!is_hkdf && params->iterations == 0)
        return fail(ctx, "OperationError", "The iteration count must not be zero");
    if (bytes_alloc_output(ctx, out, (size_t)(length / 8)) < 0) return -1;
    if (length == 0) return 0;

    psa_key_derivation_operation_t op = PSA_KEY_DERIVATION_OPERATION_INIT;
    psa_algorithm_t hash = HASH(params->hash).psa;
    psa_status_t status =
        psa_key_derivation_setup(&op, is_hkdf ? PSA_ALG_HKDF(hash) : PSA_ALG_PBKDF2_HMAC(hash));
    if (status == PSA_SUCCESS && !is_hkdf)
        status = psa_key_derivation_input_integer(&op, PSA_KEY_DERIVATION_INPUT_COST,
                                                  params->iterations);
    if (status == PSA_SUCCESS)
        status = psa_key_derivation_input_bytes(&op, PSA_KEY_DERIVATION_INPUT_SALT,
                                                params->salt.data, params->salt.size);
    if (status == PSA_SUCCESS)
        status = psa_key_derivation_input_bytes(&op, is_hkdf ? PSA_KEY_DERIVATION_INPUT_SECRET
                                                             : PSA_KEY_DERIVATION_INPUT_PASSWORD,
                                                key->secret.data, key->secret.size);
    if (status == PSA_SUCCESS && is_hkdf)
        status = psa_key_derivation_input_bytes(&op, PSA_KEY_DERIVATION_INPUT_INFO,
                                                params->info.data, params->info.size);
    if (status == PSA_SUCCESS) status = psa_key_derivation_output_bytes(&op, out->data, out->size);
    psa_key_derivation_abort(&op);
    return status == PSA_SUCCESS ? 0 : operation_error(ctx);
}

/* ================================================================
 * Operations, dispatched by algorithm
 * ================================================================ */

static int require_type(JSContext *ctx, const CryptoKey *key, int type) {
    if (key->type == type) return 0;
    return fail(ctx, "InvalidAccessError", "The key type does not support this operation");
}

static int perform_cipher(JSContext *ctx, const Params *params, const CryptoKey *key, int encrypt,
                          const Bytes *data, Bytes *out) {
    switch (params->algorithm) {
    case ALG_AES_CBC: return aes_cbc(ctx, params, key, encrypt, data, out);
    case ALG_AES_CTR: return aes_ctr(ctx, params, key, data, out);
    case ALG_AES_GCM: return aes_gcm(ctx, params, key, encrypt, data, out);
    case ALG_AES_KW: return aes_kw(ctx, key, encrypt, data, out);
    default:
        if (require_type(ctx, key, encrypt ? KEY_PUBLIC : KEY_PRIVATE) < 0) return -1;
        return rsa_oaep(ctx, params, key, encrypt, data, out);
    }
}

static int perform_sign(JSContext *ctx, const Params *params, const CryptoKey *key,
                        const Bytes *data, Bytes *out) {
    if (key->algorithm == ALG_HMAC) return hmac_sign(ctx, key, data, out);
    if (require_type(ctx, key, KEY_PRIVATE) < 0) return -1;
    return key->algorithm == ALG_ECDSA ? ecdsa_sign(ctx, params, key, data, out)
                                       : rsa_sign(ctx, params, key, data, out);
}

static int perform_verify(JSContext *ctx, const Params *params, const CryptoKey *key,
                          const Bytes *signature, const Bytes *data) {
    if (key->algorithm == ALG_HMAC) return hmac_verify(ctx, key, signature, data);
    if (require_type(ctx, key, KEY_PUBLIC) < 0) return -1;
    return key->algorithm == ALG_ECDSA ? ecdsa_verify(ctx, params, key, signature, data)
                                       : rsa_verify(ctx, params, key, signature, data);
}

static int perform_derive_bits(JSContext *ctx, const Params *params, const CryptoKey *key,
                               int64_t length, Bytes *out) {
    return params->algorithm == ALG_HKDF || params->algorithm == ALG_PBKDF2
        ? kdf_derive_bits(ctx, params, key, length, out)
        : ecdh_derive_bits(ctx, params, key, length, out);
}

static int check_usages(JSContext *ctx, uint32_t usages, uint32_t allowed) {
    return usages & ~allowed ? fail(ctx, "SyntaxError", "Unsupported key usage for this algorithm")
                             : 0;
}

static int check_aes_length(JSContext *ctx, uint32_t length) {
    if (length == 128 || length == 192 || length == 256) return 0;
    return fail(ctx, "OperationError", "AES key length must be 128, 192 or 256 bits");
}

/* Zero the bits of the last byte beyond `length`. */
static void clear_unused_bits(Bytes *bytes, uint32_t length) {
    if (length % 8) bytes->data[bytes->size - 1] &= (uint8_t)(0xff << (8 - length % 8));
}

/* The generate key operations. Returns a CryptoKey or a CryptoKeyPair. */
static JSValue perform_generate_key(JSContext *ctx, const Params *params, int extractable,
                                    uint32_t usages) {
    int alg = params->algorithm;
    uint32_t secret_usages = allowed_usages[alg].secret;
    uint32_t public_usages = allowed_usages[alg].public;
    if (check_usages(ctx, usages, secret_usages | public_usages) < 0) return JS_EXCEPTION;

    uint32_t length = params->length;
    if (is_aes(alg)) {
        if (check_aes_length(ctx, length) < 0) return JS_EXCEPTION;
    } else if (alg == ALG_HMAC) {
        if (!params->has_length) {
            length = HASH(params->hash).block_size * 8u;
        } else if (length == 0) {
            fail(ctx, "OperationError", "HMAC key length must not be zero");
            return JS_EXCEPTION;
        }
    } else if (is_rsa(alg)) {
        if (rsa_check_generation(ctx, params) < 0) return JS_EXCEPTION;
    } else if (alg != ALG_X25519 && params->curve == CURVE_UNKNOWN) {
        fail(ctx, "NotSupportedError", "Unsupported named curve");
        return JS_EXCEPTION;
    }
    /* 14.3.6 checks this after generating, but the outcome is the same. */
    if (!(usages & secret_usages)) {
        fail(ctx, "SyntaxError", "The key usages must not be empty");
        return JS_EXCEPTION;
    }

    if (is_aes(alg) || alg == ALG_HMAC) {
        CryptoKey *key = key_new(ctx, alg, KEY_SECRET);
        if (!key) return JS_EXCEPTION;
        key->extractable = extractable;
        key->usages = usages;
        key->hash = params->hash;
        key->length = length;
        if (bytes_alloc_output(ctx, &key->secret, length / 8 + (length % 8 != 0)) < 0) {
            key_discard(ctx, key);
            return JS_EXCEPTION;
        }
        if (__wasi_random_get(key->secret.data, key->secret.size) != 0) {
            key_discard(ctx, key);
            operation_error(ctx);
            return JS_EXCEPTION;
        }
        clear_unused_bits(&key->secret, length);
        return key_to_js(ctx, key);
    }

    CryptoKey *private_key = key_new(ctx, alg, KEY_PRIVATE);
    CryptoKey *public_key = private_key ? key_new(ctx, alg, KEY_PUBLIC) : NULL;
    if (!public_key) {
        key_discard(ctx, private_key);
        return JS_EXCEPTION;
    }
    private_key->curve = public_key->curve = params->curve;
    private_key->extractable = extractable;
    public_key->extractable = 1;
    private_key->usages = usages & secret_usages;
    public_key->usages = usages & public_usages;
    if ((is_rsa(alg) ? rsa_generate(ctx, params, private_key, public_key)
                     : ec_generate(ctx, private_key, public_key)) < 0) {
        key_discard(ctx, private_key);
        key_discard(ctx, public_key);
        return JS_EXCEPTION;
    }
    JSValue pair = JS_NewObject(ctx);
    JSValue private_value = key_to_js(ctx, private_key), public_value = key_to_js(ctx, public_key);
    if (JS_IsException(pair) || JS_IsException(private_value) || JS_IsException(public_value)) {
        JS_FreeValue(ctx, pair);
        JS_FreeValue(ctx, private_value);
        JS_FreeValue(ctx, public_value);
        return JS_EXCEPTION;
    }
    define(ctx, pair, "privateKey", private_value);
    define(ctx, pair, "publicKey", public_value);
    return pair;
}

static CryptoKey *unsupported_format(JSContext *ctx) {
    fail(ctx, "NotSupportedError", "Unsupported key format for this algorithm");
    return NULL;
}

static const char *aes_jwk_alg(int algorithm, uint32_t length) {
    static const char *const names[4][3] = {
        { "A128CTR", "A192CTR", "A256CTR" }, { "A128CBC", "A192CBC", "A256CBC" },
        { "A128GCM", "A192GCM", "A256GCM" }, { "A128KW", "A192KW", "A256KW" },
    };
    return names[algorithm - ALG_AES_CTR][length / 64 - 2];
}

static CryptoKey *import_secret(JSContext *ctx, const Params *params, int format,
                                const Bytes *data, const Jwk *jwk, int extractable,
                                uint32_t usages) {
    int alg = params->algorithm;
    int is_kdf = alg == ALG_HKDF || alg == ALG_PBKDF2;
    if (alg == ALG_HMAC && params->has_length && params->length == 0) {
        fail(ctx, "DataError", "HMAC key length must not be zero");
        return NULL;
    }
    if (is_kdf && format != FORMAT_RAW) return unsupported_format(ctx);
    if (check_usages(ctx, usages, allowed_usages[alg].secret) < 0) return NULL;
    if (is_kdf && extractable) {
        fail(ctx, "SyntaxError", "Key derivation keys cannot be extractable");
        return NULL;
    }
    if (format != FORMAT_RAW && format != FORMAT_JWK) return unsupported_format(ctx);

    CryptoKey *key = key_new(ctx, alg, KEY_SECRET);
    if (!key) return NULL;
    if (format == FORMAT_RAW) {
        if (bytes_copy(ctx, &key->secret, data->data, data->size) < 0) return key_discard(ctx, key);
    } else {
        if (!jwk_is(jwk, JWK_KTY, "oct")) {
            fail(ctx, "DataError", "The JWK 'kty' member must be 'oct'");
            return key_discard(ctx, key);
        }
        if (jwk_decode(ctx, jwk, JWK_K, &key->secret) < 0) return key_discard(ctx, key);
    }
    if (is_kdf) return key;

    size_t size = key->secret.size;
    if (is_aes(alg)) {
        if (size != 16 && size != 24 && size != 32) {
            fail(ctx, "DataError", "AES keys must be 128, 192 or 256 bits");
            return key_discard(ctx, key);
        }
        key->length = (uint32_t)size * 8;
    }
    if (format == FORMAT_JWK) {
        const char *expected = is_aes(alg) ? aes_jwk_alg(alg, key->length)
                                           : HASH(params->hash).hmac_jwk;
        if (jwk_has(jwk, JWK_ALG) && !jwk_is(jwk, JWK_ALG, expected)) {
            fail(ctx, "DataError", "The JWK 'alg' member does not match the algorithm");
            return key_discard(ctx, key);
        }
        if (jwk_check_usages(ctx, jwk, usages, extractable, is_aes(alg) ? "enc" : "sig") < 0)
            return key_discard(ctx, key);
    }
    if (alg == ALG_HMAC) {
        uint64_t bits = (uint64_t)size * 8;
        key->hash = params->hash;
        if (bits == 0 || bits > UINT32_MAX ||
            (params->has_length && (params->length > bits || params->length + 8ull <= bits))) {
            fail(ctx, "DataError", "The key data does not match the HMAC key length");
            return key_discard(ctx, key);
        }
        key->length = params->has_length ? params->length : (uint32_t)bits;
        clear_unused_bits(&key->secret, key->length);
    }
    return key;
}

static CryptoKey *import_rsa(JSContext *ctx, const Params *params, int format, const Bytes *data,
                             const Jwk *jwk, int extractable, uint32_t usages) {
    if (format == FORMAT_RAW) return unsupported_format(ctx);
    int is_private = format == FORMAT_PKCS8 || (format == FORMAT_JWK && jwk_has(jwk, JWK_D));
    if (check_usages(ctx, usages, is_private ? allowed_usages[params->algorithm].secret
                                             : allowed_usages[params->algorithm].public) < 0)
        return NULL;
    if (format == FORMAT_JWK) {
        if (!jwk_is(jwk, JWK_KTY, "RSA")) {
            fail(ctx, "DataError", "The JWK 'kty' member must be 'RSA'");
            return NULL;
        }
        if (jwk_check_usages(ctx, jwk, usages, extractable,
                             params->algorithm == ALG_RSA_OAEP ? "enc" : "sig") < 0)
            return NULL;
        return rsa_import_jwk(ctx, params, jwk);
    }
    Slice parameters, contents;
    RsaIntegers integers;
    if (is_private ? !parse_pkcs8(data, &oid_rsa, &parameters, &contents) ||
                         !parse_rsa_private(contents, &integers)
                   : !parse_spki(data, &oid_rsa, &parameters, &contents) ||
                         !parse_rsa_public(contents, &integers)) {
        fail(ctx, "DataError", "Invalid RSA key data");
        return NULL;
    }
    return rsa_import_integers(ctx, params, &integers);
}

/* ECDSA, ECDH and X25519 */
static CryptoKey *import_ec(JSContext *ctx, const Params *params, int format, const Bytes *data,
                            const Jwk *jwk, int extractable, uint32_t usages) {
    int alg = params->algorithm;
    int is_x25519 = alg == ALG_X25519;
    if (!is_x25519 && params->curve == CURVE_UNKNOWN) {
        fail(ctx, "NotSupportedError", "Unsupported named curve");
        return NULL;
    }
    int is_private = format == FORMAT_PKCS8 || (format == FORMAT_JWK && jwk_has(jwk, JWK_D));
    if (check_usages(ctx, usages, is_private ? allowed_usages[alg].secret
                                             : allowed_usages[alg].public) < 0)
        return NULL;

    CryptoKey *key = key_new(ctx, alg, is_private ? KEY_PRIVATE : KEY_PUBLIC);
    if (!key) return NULL;
    key->curve = params->curve;
    const char *curve = is_x25519 ? "X25519" : curves[key->curve].name;
    int status;
    if (format == FORMAT_JWK) {
        if (!jwk_is(jwk, JWK_KTY, is_x25519 ? "OKP" : "EC") || !jwk_is(jwk, JWK_CRV, curve)) {
            status = fail(ctx, "DataError", "The JWK is for a different kind of key");
        } else if (jwk_check_usages(ctx, jwk, usages, extractable,
                                    alg == ALG_ECDSA ? "sig" : "enc") < 0) {
            status = -1;
        } else if (alg == ALG_ECDSA && jwk_has(jwk, JWK_ALG) &&
                   !jwk_is(jwk, JWK_ALG, curves[key->curve].jwk_alg)) {
            status = fail(ctx, "DataError", "The JWK 'alg' member does not match the curve");
        } else {
            status = ec_import_jwk(ctx, key, jwk);
        }
        return status < 0 ? key_discard(ctx, key) : key;
    }

    Slice contents = slice(data);
    if (format != FORMAT_RAW) {
        Slice parameters, id;
        const Oid *oid = is_x25519 ? &oid_x25519 : &oid_ec;
        int valid = is_private ? parse_pkcs8(data, oid, &parameters, &contents)
                               : parse_spki(data, oid, &parameters, &contents);
        if (valid) {
            valid = is_x25519 ? parameters.size == 0
                              : der_read(&parameters, DER_OID, &id) && parameters.size == 0 &&
                                    oid_equals(&id, &curves[key->curve].oid);
        }
        if (!valid) {
            fail(ctx, "DataError", "Invalid key data, or a key for a different curve");
            return key_discard(ctx, key);
        }
    }
    if (is_private) {
        status = is_x25519 ? x25519_parse_private(ctx, key, contents)
                           : ec_parse_private(ctx, key, contents);
    } else if (!is_x25519) {
        status = ec_store_point(ctx, key, contents);
    } else if (contents.size != X25519_SIZE) {
        status = fail(ctx, "DataError", "X25519 public keys must be 32 bytes");
    } else {
        status = bytes_copy(ctx, &key->public, contents.data, contents.size);
    }
    return status < 0 ? key_discard(ctx, key) : key;
}

/* The import key operations, and the steps every caller performs after them */
static JSValue perform_import_key(JSContext *ctx, const Params *params, int format,
                                  const Bytes *data, const Jwk *jwk, int extractable,
                                  uint32_t usages) {
    CryptoKey *key;
    if (is_rsa(params->algorithm)) {
        key = import_rsa(ctx, params, format, data, jwk, extractable, usages);
    } else if (params->algorithm == ALG_ECDSA || params->algorithm == ALG_ECDH ||
               params->algorithm == ALG_X25519) {
        key = import_ec(ctx, params, format, data, jwk, extractable, usages);
    } else {
        key = import_secret(ctx, params, format, data, jwk, extractable, usages);
    }
    if (!key) return JS_EXCEPTION;
    if (key->type != KEY_PUBLIC && usages == 0) {
        key_discard(ctx, key);
        fail(ctx, "SyntaxError", "The key usages must not be empty");
        return JS_EXCEPTION;
    }
    key->extractable = extractable;
    key->usages = usages;
    return key_to_js(ctx, key);
}

/* SubjectPublicKeyInfo and PrivateKeyInfo */
static int export_der(JSContext *ctx, const CryptoKey *key, int format, Bytes *out) {
    DerWriter w;
    const Oid *oid = is_rsa(key->algorithm) ? &oid_rsa
        : key->algorithm == ALG_X25519 ? &oid_x25519 : &oid_ec;
    if (der_writer_init(ctx, &w, key->secret.size + key->public.size + 128) < 0) return -1;

    if (format == FORMAT_SPKI) {
        der_write_bit_string(&w, &key->public);
    } else {
        const uint8_t *end = w.cursor;
        if (is_rsa(key->algorithm)) {
            der_write(&w, key->secret.data, key->secret.size);
        } else if (key->algorithm == ALG_X25519) {
            der_write_element(&w, DER_OCTET_STRING, key->secret.data, key->secret.size);
        } else {
            static const uint8_t version = 1;
            const Oid *curve = &curves[key->curve].oid;
            der_write_bit_string(&w, &key->public);
            der_wrap(&w, DER_CONTEXT_1, end);
            const uint8_t *parameters_end = w.cursor;
            der_write_element(&w, DER_OID, curve->bytes, curve->size);
            der_wrap(&w, DER_CONTEXT_0, parameters_end);
            der_write_element(&w, DER_OCTET_STRING, key->secret.data, key->secret.size);
            der_write_element(&w, DER_INTEGER, &version, 1);
            der_wrap(&w, DER_SEQUENCE, end);
        }
        der_wrap(&w, DER_OCTET_STRING, end);
    }
    const uint8_t *algorithm_end = w.cursor;
    if (is_rsa(key->algorithm))
        der_write_element(&w, DER_NULL, NULL, 0);
    else if (key->curve)
        der_write_element(&w, DER_OID, curves[key->curve].oid.bytes, curves[key->curve].oid.size);
    der_write_element(&w, DER_OID, oid->bytes, oid->size);
    der_wrap(&w, DER_SEQUENCE, algorithm_end);
    if (format == FORMAT_PKCS8) {
        static const uint8_t version = 0;
        der_write_element(&w, DER_INTEGER, &version, 1);
    }
    der_wrap(&w, DER_SEQUENCE, w.end);
    return der_finish(ctx, &w, out);
}

static int export_jwk(JSContext *ctx, const CryptoKey *key, JwkOutput *out) {
    memset(out, 0, sizeof(*out));
    out->key_ops = key->usages;
    out->ext = key->extractable;
    int status = 0;
    if (is_rsa(key->algorithm)) {
        RsaIntegers in;
        out->members[JWK_KTY] = "RSA";
        out->members[JWK_ALG] = rsa_jwk_alg(key->algorithm, key->hash);
        if (key->type == KEY_PRIVATE ? !parse_rsa_private(slice(&key->secret), &in)
                                     : !parse_rsa_public(slice(&key->public), &in))
            return operation_error(ctx);
        status |= jwk_encode(ctx, out, JWK_N, in.n) | jwk_encode(ctx, out, JWK_E, in.e);
        if (key->type == KEY_PRIVATE) {
            status |= jwk_encode(ctx, out, JWK_D, in.d) | jwk_encode(ctx, out, JWK_P, in.p) |
                jwk_encode(ctx, out, JWK_Q, in.q) | jwk_encode(ctx, out, JWK_DP, in.dp) |
                jwk_encode(ctx, out, JWK_DQ, in.dq) | jwk_encode(ctx, out, JWK_QI, in.qi);
        }
    } else if (key->type == KEY_SECRET) {
        out->members[JWK_KTY] = "oct";
        out->members[JWK_ALG] = is_aes(key->algorithm) ? aes_jwk_alg(key->algorithm, key->length)
                                                       : HASH(key->hash).hmac_jwk;
        status = jwk_encode(ctx, out, JWK_K, slice(&key->secret));
    } else {
        if (key->algorithm == ALG_X25519) {
            out->members[JWK_KTY] = "OKP";
            out->members[JWK_CRV] = "X25519";
            status = jwk_encode(ctx, out, JWK_X, slice(&key->public));
        } else {
            size_t size = curves[key->curve].size;
            out->members[JWK_KTY] = "EC";
            out->members[JWK_CRV] = curves[key->curve].name;
            status = jwk_encode(ctx, out, JWK_X, (Slice){ key->public.data + 1, size }) |
                jwk_encode(ctx, out, JWK_Y, (Slice){ key->public.data + 1 + size, size });
        }
        if (key->type == KEY_PRIVATE)
            status |= jwk_encode(ctx, out, JWK_D, slice(&key->secret));
    }
    if (status < 0) jwk_output_free(ctx, out);
    return status;
}

/* The export key operations for every format except JWK */
static int export_bytes(JSContext *ctx, const CryptoKey *key, int format, Bytes *out) {
    int is_secret = key->type == KEY_SECRET;
    if (is_secret ? format != FORMAT_RAW : is_rsa(key->algorithm) && format == FORMAT_RAW) {
        unsupported_format(ctx);
        return -1;
    }
    if (is_secret) return bytes_copy(ctx, out, key->secret.data, key->secret.size);
    if (require_type(ctx, key, format == FORMAT_PKCS8 ? KEY_PRIVATE : KEY_PUBLIC) < 0) return -1;
    if (format == FORMAT_RAW) return bytes_copy(ctx, out, key->public.data, key->public.size);
    return export_der(ctx, key, format, out);
}

static int check_exportable(JSContext *ctx, const CryptoKey *key) {
    if (key->algorithm == ALG_HKDF || key->algorithm == ALG_PBKDF2)
        return fail(ctx, "NotSupportedError", "This algorithm does not support exporting keys");
    if (!key->extractable) return fail(ctx, "InvalidAccessError", "The key is not extractable");
    return 0;
}

/* ================================================================
 * SubtleCrypto methods (14.3)
 * ================================================================ */

enum Method {
    METHOD_ENCRYPT, METHOD_DECRYPT, METHOD_SIGN, METHOD_VERIFY, METHOD_DIGEST,
    METHOD_GENERATE_KEY, METHOD_DERIVE_KEY, METHOD_DERIVE_BITS, METHOD_IMPORT_KEY,
    METHOD_EXPORT_KEY, METHOD_WRAP_KEY, METHOD_UNWRAP_KEY,
};

static int check_key(JSContext *ctx, const CryptoKey *key, const Params *params, uint32_t usage) {
    if (key->algorithm != params->algorithm)
        return fail(ctx, "InvalidAccessError", "The key is for a different algorithm");
    if (!(key->usages & usage))
        return fail(ctx, "InvalidAccessError", "The key does not permit this operation");
    return 0;
}

/* encrypt, decrypt and sign take the same arguments and return bytes. */
static JSValue subtle_transform(JSContext *ctx, JSValueConst *argv, int method) {
    static const struct { int op; uint32_t usage; } info[] = {
        [METHOD_ENCRYPT] = { OP_ENCRYPT, USAGE_ENCRYPT },
        [METHOD_DECRYPT] = { OP_DECRYPT, USAGE_DECRYPT },
        [METHOD_SIGN] = { OP_SIGN, USAGE_SIGN },
    };
    JSValue identifier = to_algorithm_identifier(ctx, argv[0]);
    if (JS_IsException(identifier)) return identifier;
    Bytes data = { 0 }, out = { 0 };
    Params params;
    CryptoKey *key = to_key(ctx, argv[1]);
    int status = -1;
    if (key && require_buffer_source(ctx, argv[2], "Data is not a BufferSource") == 0 &&
        normalize_algorithm(ctx, identifier, info[method].op, &params) == 0) {
        if (copy_buffer_source(ctx, argv[2], &data) == 0 &&
            check_key(ctx, key, &params, info[method].usage) == 0) {
            status = method == METHOD_SIGN
                ? perform_sign(ctx, &params, key, &data, &out)
                : perform_cipher(ctx, &params, key, method == METHOD_ENCRYPT, &data, &out);
        }
        params_free(ctx, &params);
    }
    JS_FreeValue(ctx, identifier);
    bytes_free(ctx, &data);
    if (status == 0) return bytes_to_array_buffer(ctx, &out);
    bytes_free(ctx, &out);
    return JS_EXCEPTION;
}

static JSValue subtle_verify(JSContext *ctx, JSValueConst *argv) {
    JSValue identifier = to_algorithm_identifier(ctx, argv[0]);
    if (JS_IsException(identifier)) return identifier;
    Bytes signature = { 0 }, data = { 0 };
    Params params;
    CryptoKey *key = to_key(ctx, argv[1]);
    int valid = -1;
    if (key && require_buffer_source(ctx, argv[2], "Signature is not a BufferSource") == 0 &&
        require_buffer_source(ctx, argv[3], "Data is not a BufferSource") == 0 &&
        normalize_algorithm(ctx, identifier, OP_VERIFY, &params) == 0) {
        if (copy_buffer_source(ctx, argv[2], &signature) == 0 &&
            copy_buffer_source(ctx, argv[3], &data) == 0 &&
            check_key(ctx, key, &params, USAGE_VERIFY) == 0)
            valid = perform_verify(ctx, &params, key, &signature, &data);
        params_free(ctx, &params);
    }
    JS_FreeValue(ctx, identifier);
    bytes_free(ctx, &signature);
    bytes_free(ctx, &data);
    return valid < 0 ? JS_EXCEPTION : JS_NewBool(ctx, valid);
}

static JSValue subtle_digest(JSContext *ctx, JSValueConst *argv) {
    JSValue identifier = to_algorithm_identifier(ctx, argv[0]);
    if (JS_IsException(identifier)) return identifier;
    JSValue result = JS_EXCEPTION;
    Params params;
    if (require_buffer_source(ctx, argv[1], "Data is not a BufferSource") == 0 &&
        normalize_algorithm(ctx, identifier, OP_DIGEST, &params) == 0) {
        Bytes data = { 0 };
        uint8_t hash[HASH_MAX_SIZE];
        if (copy_buffer_source(ctx, argv[1], &data) == 0 &&
            digest(ctx, params.algorithm, &data, hash) == 0)
            result = JS_NewArrayBufferCopy(ctx, hash, HASH(params.algorithm).size);
        bytes_free(ctx, &data);
        params_free(ctx, &params);
    }
    JS_FreeValue(ctx, identifier);
    return result;
}

static JSValue subtle_generate_key(JSContext *ctx, JSValueConst *argv) {
    JSValue identifier = to_algorithm_identifier(ctx, argv[0]);
    if (JS_IsException(identifier)) return identifier;
    JSValue result = JS_EXCEPTION;
    int extractable = JS_ToBool(ctx, argv[1]);
    uint32_t usages;
    Params params;
    if (to_usages(ctx, argv[2], &usages) == 0 &&
        normalize_algorithm(ctx, identifier, OP_GENERATE_KEY, &params) == 0) {
        result = perform_generate_key(ctx, &params, extractable, usages);
        params_free(ctx, &params);
    }
    JS_FreeValue(ctx, identifier);
    return result;
}

/* The get key length operations. -1 means null, -2 means exception. */
static int64_t get_key_length(JSContext *ctx, const Params *params) {
    if (is_aes(params->algorithm))
        return check_aes_length(ctx, params->length) < 0 ? -2 : (int64_t)params->length;
    if (params->algorithm != ALG_HMAC) return -1;
    if (!params->has_length) return HASH(params->hash).block_size * 8;
    if (params->length == 0) {
        type_error(ctx, "HMAC key length must not be zero");
        return -2;
    }
    return params->length;
}

static JSValue subtle_derive_key(JSContext *ctx, JSValueConst *argv) {
    JSValue result = JS_EXCEPTION, derived_type = JS_UNDEFINED;
    JSValue identifier = to_algorithm_identifier(ctx, argv[0]);
    if (JS_IsException(identifier)) return identifier;
    Params params = { .public_key = JS_UNDEFINED };
    Params import_params = { .public_key = JS_UNDEFINED };
    Params length_params = { .public_key = JS_UNDEFINED };
    Bytes secret = { 0 };
    uint32_t usages;
    CryptoKey *key = to_key(ctx, argv[1]);
    if (!key) goto done;
    derived_type = to_algorithm_identifier(ctx, argv[2]);
    if (JS_IsException(derived_type)) goto done;
    int extractable = JS_ToBool(ctx, argv[3]);
    if (to_usages(ctx, argv[4], &usages) < 0 ||
        normalize_algorithm(ctx, identifier, OP_DERIVE_BITS, &params) < 0 ||
        normalize_algorithm(ctx, derived_type, OP_IMPORT_KEY, &import_params) < 0 ||
        normalize_algorithm(ctx, derived_type, OP_GET_KEY_LENGTH, &length_params) < 0 ||
        check_key(ctx, key, &params, USAGE_DERIVE_KEY) < 0)
        goto done;
    int64_t length = get_key_length(ctx, &length_params);
    if (length < -1 || perform_derive_bits(ctx, &params, key, length, &secret) < 0) goto done;
    result = perform_import_key(ctx, &import_params, FORMAT_RAW, &secret, NULL, extractable, usages);
done:
    bytes_free(ctx, &secret);
    params_free(ctx, &params);
    params_free(ctx, &import_params);
    params_free(ctx, &length_params);
    JS_FreeValue(ctx, derived_type);
    JS_FreeValue(ctx, identifier);
    return result;
}

static JSValue subtle_derive_bits(JSContext *ctx, int argc, JSValueConst *argv) {
    JSValue identifier = to_algorithm_identifier(ctx, argv[0]);
    if (JS_IsException(identifier)) return identifier;
    Bytes out = { 0 };
    Params params;
    int status = -1;
    int64_t length = -1; /* optional [EnforceRange] unsigned long? length = null */
    CryptoKey *key = to_key(ctx, argv[1]);
    if (!key) goto done;
    if (argc > 2 && !JS_IsUndefined(argv[2]) && !JS_IsNull(argv[2])) {
        uint32_t value;
        if (to_integer(ctx, argv[2], UINT32_MAX, &value) < 0) goto done;
        length = value;
    }
    if (normalize_algorithm(ctx, identifier, OP_DERIVE_BITS, &params) == 0) {
        if (check_key(ctx, key, &params, USAGE_DERIVE_BITS) == 0)
            status = perform_derive_bits(ctx, &params, key, length, &out);
        params_free(ctx, &params);
    }
done:
    JS_FreeValue(ctx, identifier);
    if (status == 0) return bytes_to_array_buffer(ctx, &out);
    bytes_free(ctx, &out);
    return JS_EXCEPTION;
}

static int to_format(JSContext *ctx, JSValueConst value) {
    return to_enum(ctx, value, format_names, countof(format_names), "Invalid key format");
}

static JSValue subtle_import_key(JSContext *ctx, JSValueConst *argv) {
    int format = to_format(ctx, argv[0]);
    if (format < 0) return JS_EXCEPTION;
    /* (BufferSource or JsonWebKey) keyData */
    Jwk jwk = { 0 };
    int is_buffer = is_buffer_source(ctx, argv[1]);
    if (!is_buffer && to_jwk(ctx, argv[1], 0, &jwk) < 0) return JS_EXCEPTION;

    JSValue result = JS_EXCEPTION;
    Bytes data = { 0 };
    uint32_t usages;
    Params params;
    JSValue identifier = to_algorithm_identifier(ctx, argv[2]);
    if (JS_IsException(identifier)) goto done;
    int extractable = JS_ToBool(ctx, argv[3]);
    if (to_usages(ctx, argv[4], &usages) < 0 ||
        normalize_algorithm(ctx, identifier, OP_IMPORT_KEY, &params) < 0)
        goto done;
    if (is_buffer == (format == FORMAT_JWK))
        type_error(ctx, "The key data does not match the key format");
    else if (!is_buffer || copy_buffer_source(ctx, argv[1], &data) == 0)
        result = perform_import_key(ctx, &params, format, &data, &jwk, extractable, usages);
    params_free(ctx, &params);
done:
    bytes_free(ctx, &data);
    JS_FreeValue(ctx, identifier);
    jwk_free(ctx, &jwk);
    return result;
}

static JSValue subtle_export_key(JSContext *ctx, JSValueConst *argv) {
    int format = to_format(ctx, argv[0]);
    if (format < 0) return JS_EXCEPTION;
    CryptoKey *key = to_key(ctx, argv[1]);
    if (!key || check_exportable(ctx, key) < 0) return JS_EXCEPTION;
    if (format == FORMAT_JWK) {
        JwkOutput jwk;
        if (export_jwk(ctx, key, &jwk) < 0) return JS_EXCEPTION;
        JSValue result = jwk_output_to_js(ctx, &jwk);
        jwk_output_free(ctx, &jwk);
        return result;
    }
    Bytes out = { 0 };
    return export_bytes(ctx, key, format, &out) < 0 ? JS_EXCEPTION
                                                    : bytes_to_array_buffer(ctx, &out);
}

/* Normalize for `op`, or for `fallback` if that fails for any catchable reason. */
static int normalize_with_fallback(JSContext *ctx, JSValueConst identifier, int op, int fallback,
                                   Params *out) {
    if (normalize_algorithm(ctx, identifier, op, out) == 0) return 0;
    JSValue error = JS_GetException(ctx);
    if (JS_IsUncatchableError(error)) {
        JS_Throw(ctx, error);
        return -1;
    }
    JS_FreeValue(ctx, error);
    return normalize_algorithm(ctx, identifier, fallback, out);
}

static JSValue subtle_wrap_key(JSContext *ctx, JSValueConst *argv) {
    int format = to_format(ctx, argv[0]);
    if (format < 0) return JS_EXCEPTION;
    CryptoKey *key = to_key(ctx, argv[1]);
    CryptoKey *wrapping_key = key ? to_key(ctx, argv[2]) : NULL;
    if (!wrapping_key) return JS_EXCEPTION;
    JSValue identifier = to_algorithm_identifier(ctx, argv[3]);
    if (JS_IsException(identifier)) return identifier;

    int status = -1;
    Bytes bytes = { 0 }, out = { 0 };
    Params params;
    if (normalize_with_fallback(ctx, identifier, OP_WRAP_KEY, OP_ENCRYPT, &params) < 0) goto done;
    if (check_key(ctx, wrapping_key, &params, USAGE_WRAP) == 0 && check_exportable(ctx, key) == 0) {
        if (format == FORMAT_JWK) {
            JwkOutput jwk;
            status = export_jwk(ctx, key, &jwk);
            if (status == 0) {
                status = bytes_alloc(ctx, &bytes, jwk_output_write_json(&jwk, NULL));
                if (status == 0) jwk_output_write_json(&jwk, (char *)bytes.data);
                jwk_output_free(ctx, &jwk);
            }
        } else {
            status = export_bytes(ctx, key, format, &bytes);
        }
        if (status == 0) status = perform_cipher(ctx, &params, wrapping_key, 1, &bytes, &out);
    }
    params_free(ctx, &params);
done:
    JS_FreeValue(ctx, identifier);
    bytes_free(ctx, &bytes);
    if (status == 0) return bytes_to_array_buffer(ctx, &out);
    bytes_free(ctx, &out);
    return JS_EXCEPTION;
}

static JSValue subtle_unwrap_key(JSContext *ctx, JSValueConst *argv) {
    int format = to_format(ctx, argv[0]);
    if (format < 0 ||
        require_buffer_source(ctx, argv[1], "The wrapped key is not a BufferSource") < 0)
        return JS_EXCEPTION;
    CryptoKey *unwrapping_key = to_key(ctx, argv[2]);
    if (!unwrapping_key) return JS_EXCEPTION;

    JSValue result = JS_EXCEPTION, key_identifier = JS_UNDEFINED;
    JSValue identifier = to_algorithm_identifier(ctx, argv[3]);
    if (JS_IsException(identifier)) return identifier;
    Params params = { .public_key = JS_UNDEFINED }, key_params = { .public_key = JS_UNDEFINED };
    Bytes wrapped = { 0 }, bytes = { 0 };
    Jwk jwk = { 0 };
    uint32_t usages;
    key_identifier = to_algorithm_identifier(ctx, argv[4]);
    if (JS_IsException(key_identifier)) goto done;
    int extractable = JS_ToBool(ctx, argv[5]);
    if (to_usages(ctx, argv[6], &usages) < 0 ||
        normalize_with_fallback(ctx, identifier, OP_UNWRAP_KEY, OP_DECRYPT, &params) < 0 ||
        normalize_algorithm(ctx, key_identifier, OP_IMPORT_KEY, &key_params) < 0 ||
        copy_buffer_source(ctx, argv[1], &wrapped) < 0 ||
        check_key(ctx, unwrapping_key, &params, USAGE_UNWRAP) < 0 ||
        perform_cipher(ctx, &params, unwrapping_key, 0, &wrapped, &bytes) < 0)
        goto done;
    if (format == FORMAT_JWK && parse_jwk(ctx, &bytes, &jwk) < 0) goto done;
    result = perform_import_key(ctx, &key_params, format, &bytes, &jwk, extractable, usages);
done:
    jwk_free(ctx, &jwk);
    bytes_free(ctx, &wrapped);
    bytes_free(ctx, &bytes);
    params_free(ctx, &params);
    params_free(ctx, &key_params);
    JS_FreeValue(ctx, key_identifier);
    JS_FreeValue(ctx, identifier);
    return result;
}

static const uint8_t required_arguments[] = {
    [METHOD_ENCRYPT] = 3, [METHOD_DECRYPT] = 3, [METHOD_SIGN] = 3, [METHOD_VERIFY] = 4,
    [METHOD_DIGEST] = 2, [METHOD_GENERATE_KEY] = 3, [METHOD_DERIVE_KEY] = 5,
    [METHOD_DERIVE_BITS] = 2, [METHOD_IMPORT_KEY] = 5, [METHOD_EXPORT_KEY] = 2,
    [METHOD_WRAP_KEY] = 4, [METHOD_UNWRAP_KEY] = 7,
};

/* All errors, including Web IDL conversion errors, reject the returned promise. */
static JSValue js_subtle_method(JSContext *ctx, JSValueConst this_val, int argc,
                                JSValueConst *argv, int method) {
    JSValue result = JS_EXCEPTION;
    if (JS_GetClassID(this_val) != js_subtle_class_id) {
        type_error(ctx, "Illegal invocation");
    } else if (argc < required_arguments[method]) {
        type_error(ctx, "Not enough arguments");
    } else {
        switch (method) {
        case METHOD_ENCRYPT:
        case METHOD_DECRYPT:
        case METHOD_SIGN: result = subtle_transform(ctx, argv, method); break;
        case METHOD_VERIFY: result = subtle_verify(ctx, argv); break;
        case METHOD_DIGEST: result = subtle_digest(ctx, argv); break;
        case METHOD_GENERATE_KEY: result = subtle_generate_key(ctx, argv); break;
        case METHOD_DERIVE_KEY: result = subtle_derive_key(ctx, argv); break;
        case METHOD_DERIVE_BITS: result = subtle_derive_bits(ctx, argc, argv); break;
        case METHOD_IMPORT_KEY: result = subtle_import_key(ctx, argv); break;
        case METHOD_EXPORT_KEY: result = subtle_export_key(ctx, argv); break;
        case METHOD_WRAP_KEY: result = subtle_wrap_key(ctx, argv); break;
        case METHOD_UNWRAP_KEY: result = subtle_unwrap_key(ctx, argv); break;
        }
    }
    int rejected = JS_IsException(result);
    if (rejected) {
        result = JS_GetException(ctx);
        /* Running out of memory or being interrupted is not a crypto error. */
        if (JS_IsUncatchableError(result)) return JS_Throw(ctx, result);
    }
    JSValue promise = JS_NewSettledPromise(ctx, rejected, result);
    JS_FreeValue(ctx, result);
    return promise;
}

/* ================================================================
 * Crypto (10)
 * ================================================================ */

static JSValue subtle_instance = JS_UNDEFINED;

static int require_crypto(JSContext *ctx, JSValueConst this_val) {
    return JS_GetClassID(this_val) == js_crypto_class_id ? 0
                                                         : type_error(ctx, "Illegal invocation");
}

static JSValue js_crypto_get_subtle(JSContext *ctx, JSValueConst this_val) {
    if (require_crypto(ctx, this_val) < 0) return JS_EXCEPTION;
    return JS_DupValue(ctx, subtle_instance);
}

static JSValue js_crypto_getRandomValues(JSContext *ctx, JSValueConst this_val, int argc,
                                         JSValueConst *argv) {
    if (require_crypto(ctx, this_val) < 0) return JS_EXCEPTION;
    JSValue array = argc > 0 ? argv[0] : JS_UNDEFINED;
    if (JS_IsArrayBuffer(array) || !is_buffer_source(ctx, array))
        return JS_ThrowTypeError(ctx, "Argument is not an ArrayBufferView");
    int type = JS_GetTypedArrayType(array);
    if (type < 0 || type == JS_TYPED_ARRAY_FLOAT16 || type == JS_TYPED_ARRAY_FLOAT32 ||
        type == JS_TYPED_ARRAY_FLOAT64) {
        fail(ctx, "TypeMismatchError", "Argument must be an integer typed array");
        return JS_EXCEPTION;
    }
    size_t size;
    int err;
    uint8_t *data = qjs_get_bytes(&array, &size, &err);
    if (err) size = 0;
    if (size > 65536) {
        fail(ctx, "QuotaExceededError", "At most 65536 random bytes can be requested at once");
        return JS_EXCEPTION;
    }
    if (size > 0 && __wasi_random_get(data, size) != 0) {
        operation_error(ctx);
        return JS_EXCEPTION;
    }
    return JS_DupValue(ctx, array);
}

static JSValue js_crypto_randomUUID(JSContext *ctx, JSValueConst this_val, int argc,
                                    JSValueConst *argv) {
    if (require_crypto(ctx, this_val) < 0) return JS_EXCEPTION;
    uint8_t bytes[16];
    if (__wasi_random_get(bytes, sizeof(bytes)) != 0) {
        operation_error(ctx);
        return JS_EXCEPTION;
    }
    bytes[6] = (bytes[6] & 0x0f) | 0x40; /* version 4 */
    bytes[8] = (bytes[8] & 0x3f) | 0x80; /* variant 1 */

    static const char hex[] = "0123456789abcdef";
    char uuid[36];
    int at = 0;
    for (int i = 0; i < 16; i++) {
        if (i == 4 || i == 6 || i == 8 || i == 10) uuid[at++] = '-';
        uuid[at++] = hex[bytes[i] >> 4];
        uuid[at++] = hex[bytes[i] & 0x0f];
    }
    return JS_NewStringLen(ctx, uuid, sizeof(uuid));
}

/* ================================================================
 * Classes and extension entry point
 * ================================================================ */

#define METHOD(name, length, method) \
    { name, JS_PROP_C_W_E, JS_DEF_CFUNC, method, \
      { .func = { length, JS_CFUNC_generic_magic, { .generic_magic = js_subtle_method } } } }
#define ATTRIBUTE(name, getter) \
    JS_CGETSET_DEF2(name, getter, NULL, JS_PROP_CONFIGURABLE | JS_PROP_ENUMERABLE)

static const JSCFunctionListEntry js_cryptokey_proto_funcs[] = {
    ATTRIBUTE("type", js_cryptokey_get_type),
    ATTRIBUTE("extractable", js_cryptokey_get_extractable),
    ATTRIBUTE("algorithm", js_cryptokey_get_algorithm),
    ATTRIBUTE("usages", js_cryptokey_get_usages),
};

static const JSCFunctionListEntry js_subtle_proto_funcs[] = {
    METHOD("encrypt", 3, METHOD_ENCRYPT),
    METHOD("decrypt", 3, METHOD_DECRYPT),
    METHOD("sign", 3, METHOD_SIGN),
    METHOD("verify", 4, METHOD_VERIFY),
    METHOD("digest", 2, METHOD_DIGEST),
    METHOD("generateKey", 3, METHOD_GENERATE_KEY),
    METHOD("deriveKey", 5, METHOD_DERIVE_KEY),
    METHOD("deriveBits", 2, METHOD_DERIVE_BITS),
    METHOD("importKey", 5, METHOD_IMPORT_KEY),
    METHOD("exportKey", 2, METHOD_EXPORT_KEY),
    METHOD("wrapKey", 4, METHOD_WRAP_KEY),
    METHOD("unwrapKey", 7, METHOD_UNWRAP_KEY),
};

static const JSCFunctionListEntry js_crypto_proto_funcs[] = {
    ATTRIBUTE("subtle", js_crypto_get_subtle),
    JS_CFUNC_DEF2("getRandomValues", 1, js_crypto_getRandomValues, JS_PROP_C_W_E),
    JS_CFUNC_DEF2("randomUUID", 0, js_crypto_randomUUID, JS_PROP_C_W_E),
};

static JSClassDef js_subtle_class = { "SubtleCrypto" };
static JSClassDef js_crypto_class = { "Crypto" };

static JSValue js_illegal_constructor(JSContext *ctx, JSValueConst new_target, int argc,
                                      JSValueConst *argv) {
    return JS_ThrowTypeError(ctx, "Illegal constructor");
}

static int register_class(JSContext *ctx, JSRuntime *rt, JSValueConst global, JSClassID *id,
                          const JSClassDef *def, const JSCFunctionListEntry *funcs, int count) {
    QJS_EXTENSION_NEW_CLASS_ID(rt, id);
    if (JS_NewClass(rt, *id, def) < 0) return -1;
    JSValue proto = JS_NewObject(ctx);
    JS_SetPropertyFunctionList(ctx, proto, funcs, count);

    JSValue symbol = JS_GetPropertyStr(ctx, global, "Symbol");
    JSValue tag = JS_GetPropertyStr(ctx, symbol, "toStringTag");
    JSAtom atom = JS_ValueToAtom(ctx, tag);
    JS_DefinePropertyValue(ctx, proto, atom, JS_NewString(ctx, def->class_name),
                           JS_PROP_CONFIGURABLE);
    JS_FreeAtom(ctx, atom);
    JS_FreeValue(ctx, tag);
    JS_FreeValue(ctx, symbol);

    JSValue ctor = JS_NewCFunction2(ctx, js_illegal_constructor, def->class_name, 0,
                                    JS_CFUNC_constructor, 0);
    JS_DefinePropertyValueStr(ctx, proto, "constructor", JS_DupValue(ctx, ctor),
                              JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE);
    JS_DefinePropertyValueStr(ctx, ctor, "prototype", JS_DupValue(ctx, proto), 0);
    JS_DefinePropertyValueStr(ctx, global, def->class_name, ctor,
                              JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE);
    JS_SetClassProto(ctx, *id, proto);
    return 0;
}

static JSValue new_instance(JSContext *ctx, JSClassID id) {
    JSValue proto = JS_GetClassProto(ctx, id);
    JSValue obj = JS_NewObjectProtoClass(ctx, proto, id);
    JS_FreeValue(ctx, proto);
    return obj;
}

__attribute__((visibility("default")))
int qjs_ext_crypto_init(JSContext *ctx, JSRuntime *rt) {
    if (psa_crypto_init() != PSA_SUCCESS) return -1;

    dataview_buffer = ext_capture_method(ctx, "DataView", "buffer");
    JSValue dom_exception = ext_capture_global(ctx, "DOMException");
    has_dom_exception = JS_IsFunction(ctx, dom_exception);
    JS_FreeValue(ctx, dom_exception);
    JSValue symbol = ext_capture_global(ctx, "Symbol");
    JSValue iterator = JS_GetPropertyStr(ctx, symbol, "iterator");
    iterator_atom = JS_ValueToAtom(ctx, iterator);
    JS_FreeValue(ctx, iterator);
    JS_FreeValue(ctx, symbol);

    JSValue global = JS_GetGlobalObject(ctx);
    int status = -1;
    if (register_class(ctx, rt, global, &js_cryptokey_class_id, &js_cryptokey_class,
                       js_cryptokey_proto_funcs, countof(js_cryptokey_proto_funcs)) < 0 ||
        register_class(ctx, rt, global, &js_subtle_class_id, &js_subtle_class,
                       js_subtle_proto_funcs, countof(js_subtle_proto_funcs)) < 0 ||
        register_class(ctx, rt, global, &js_crypto_class_id, &js_crypto_class,
                       js_crypto_proto_funcs, countof(js_crypto_proto_funcs)) < 0 ||
        JS_RegisterContinuationClass(ctx, "quickjs-wasi:subtle-crypto:v1", js_subtle_class_id,
                                     NULL, NULL) < 0 ||
        JS_RegisterContinuationClass(ctx, "quickjs-wasi:crypto:v1", js_crypto_class_id,
                                     NULL, NULL) < 0 ||
        qjs_register_clone(js_cryptokey_class_id, clone_key) < 0)
        goto done;
    subtle_instance = new_instance(ctx, js_subtle_class_id);
    JS_DefinePropertyValueStr(ctx, global, "crypto", new_instance(ctx, js_crypto_class_id),
                              JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE);
    status = 0;
done:
    JS_FreeValue(ctx, global);
    return status;
}

/*
 * Version reporting: returns a null-terminated string of key=value pairs
 * (separated by newlines) describing native library versions bundled
 * by this extension. Surfaced via vm.versions on the host side.
 */
#include "mbedtls/build_info.h"

__attribute__((visibility("default")))
const char *qjs_ext_crypto_versions(void) {
    return "mbedtls=" MBEDTLS_VERSION_STRING;
}
