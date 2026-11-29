#include "WifiCredentialLogic.h"

#include "mbedtls/version.h"
#if MBEDTLS_VERSION_MAJOR >= 4
#include "psa/crypto.h"
#else
#include "mbedtls/md.h"
#include "mbedtls/pkcs5.h"
#endif

namespace WifiCredentialLogic {
namespace {

bool isLowercaseHexDigit(char c) {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
}

void toLowercaseHex(const uint8_t* bytes, size_t len, std::string& out) {
    static const char kDigits[] = "0123456789abcdef";
    out.clear();
    out.reserve(len * 2);
    for (size_t i = 0; i < len; ++i) {
        out.push_back(kDigits[bytes[i] >> 4]);
        out.push_back(kDigits[bytes[i] & 0x0Fu]);
    }
}

#if MBEDTLS_VERSION_MAJOR >= 4
// mbedtls 4.x routes PBKDF2 through the PSA key-derivation API; the classic
// mbedtls_pkcs5_pbkdf2_hmac() is no longer part of the public API. The
// on-device mbedtls (ESP-IDF 4.4.7, bundled with espressif32@6.9.0) is a
// pre-4.x fork, so this branch is exercised only by the native host tests.
bool pbkdf2HmacSha1(const std::string& passphrase, const std::string& ssid, uint8_t* out, size_t outLen) {
    if (psa_crypto_init() != PSA_SUCCESS) {
        return false;
    }

    psa_key_derivation_operation_t op = PSA_KEY_DERIVATION_OPERATION_INIT;
    bool ok = false;
    do {
        if (psa_key_derivation_setup(&op, PSA_ALG_PBKDF2_HMAC(PSA_ALG_SHA_1)) != PSA_SUCCESS) break;
        if (psa_key_derivation_set_capacity(&op, outLen) != PSA_SUCCESS) break;
        // Input order (iteration count, salt, password) is mandated by the
        // PSA PBKDF2-HMAC algorithm definition.
        if (psa_key_derivation_input_integer(&op, PSA_KEY_DERIVATION_INPUT_COST, kPbkdf2Iterations) != PSA_SUCCESS) break;
        if (psa_key_derivation_input_bytes(&op, PSA_KEY_DERIVATION_INPUT_SALT,
                reinterpret_cast<const uint8_t*>(ssid.data()), ssid.size()) != PSA_SUCCESS) break;
        if (psa_key_derivation_input_bytes(&op, PSA_KEY_DERIVATION_INPUT_PASSWORD,
                reinterpret_cast<const uint8_t*>(passphrase.data()), passphrase.size()) != PSA_SUCCESS) break;
        if (psa_key_derivation_output_bytes(&op, out, outLen) != PSA_SUCCESS) break;
        ok = true;
    } while (false);
    psa_key_derivation_abort(&op);
    return ok;
}
#else
bool pbkdf2HmacSha1(const std::string& passphrase, const std::string& ssid, uint8_t* out, size_t outLen) {
    const mbedtls_md_info_t* mdInfo = mbedtls_md_info_from_type(MBEDTLS_MD_SHA1);
    if (!mdInfo) {
        return false;
    }

    mbedtls_md_context_t ctx;
    mbedtls_md_init(&ctx);
    bool ok = false;
    if (mbedtls_md_setup(&ctx, mdInfo, 1) == 0) {
        const int ret = mbedtls_pkcs5_pbkdf2_hmac(&ctx,
            reinterpret_cast<const unsigned char*>(passphrase.data()), passphrase.size(),
            reinterpret_cast<const unsigned char*>(ssid.data()), ssid.size(),
            kPbkdf2Iterations, static_cast<uint32_t>(outLen), out);
        ok = (ret == 0);
    }
    mbedtls_md_free(&ctx);
    return ok;
}
#endif

} // namespace

CredentialFormat classify(const std::string& value) {
    if (value.size() == kPskHexLength) {
        for (const char c : value) {
            if (!isLowercaseHexDigit(c)) {
                return CredentialFormat::Invalid;
            }
        }
        return CredentialFormat::RawPsk;
    }
    if (value.size() >= kMinPassphraseLength && value.size() <= kMaxPassphraseLength) {
        return CredentialFormat::Passphrase;
    }
    return CredentialFormat::Invalid;
}

bool derivePskHex(const std::string& passphrase, const std::string& ssid, std::string& pskHex) {
    uint8_t psk[kPskBytes];
    if (!pbkdf2HmacSha1(passphrase, ssid, psk, kPskBytes)) {
        return false;
    }
    toLowercaseHex(psk, kPskBytes, pskHex);
    return true;
}

bool resolvePskHex(const std::string& value, const std::string& ssid, std::string& pskHex) {
    switch (classify(value)) {
    case CredentialFormat::RawPsk:
        pskHex = value;
        return true;
    case CredentialFormat::Passphrase:
        return derivePskHex(value, ssid, pskHex);
    case CredentialFormat::Invalid:
    default:
        return false;
    }
}

bool migrateIfNeeded(IWifiCredentialStore& store) {
    if (!store.hasPassword() || store.hasPsk()) {
        return true; // nothing to migrate, or already migrated
    }

    const std::string ssid = store.getSsid();
    const std::string password = store.getPassword();
    std::string pskHex;
    if (ssid.empty() || !resolvePskHex(password, ssid, pskHex)) {
        return false;
    }

    store.putPsk(pskHex);
    store.removePassword();
    store.commit();
    return true;
}

} // namespace WifiCredentialLogic
