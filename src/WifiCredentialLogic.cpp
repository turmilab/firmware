#include "WifiCredentialLogic.h"

#include <algorithm>

#include "mbedtls/version.h"
#if MBEDTLS_VERSION_MAJOR >= 4
#include "psa/crypto.h"
#else
#include "mbedtls/md.h"
#include "mbedtls/pkcs5.h"
#endif

namespace WifiCredentialLogic {
namespace {

bool isHexDigit(char c) {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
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
    if (value.size() > kPskHexLength) {
        return CredentialFormat::Invalid;
    }
    if (value.size() == kPskHexLength) {
        for (const char c : value) {
            if (!isHexDigit(c)) {
                return CredentialFormat::Invalid;
            }
        }
        return CredentialFormat::RawPsk;
    }
    return value.size() >= kMinPassphraseLength ? CredentialFormat::Passphrase
                                                : CredentialFormat::Unconvertible;
}

bool needsScan(const std::string& ssid, const std::string& value) {
    const CredentialFormat format = classify(value);
    return !ssid.empty()
        && (format == CredentialFormat::RawPsk || format == CredentialFormat::Passphrase);
}

ScanVerdict addAccessPoint(ScanVerdict soFar, ApAuthMode authMode) {
    ScanVerdict found = ScanVerdict::Unsupported;
    switch (authMode) {
    case ApAuthMode::Wpa2Psk:
    case ApAuthMode::WpaWpa2Psk:
    case ApAuthMode::Wpa2Wpa3Psk:
        found = ScanVerdict::PskCapable;
        break;
    case ApAuthMode::Wpa3Psk:
        found = ScanVerdict::SaeOnly;
        break;
    default:
        break;
    }
    return found > soFar ? found : soFar;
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
        for (char& c : pskHex) {
            if (c >= 'A' && c <= 'F') {
                c = static_cast<char>(c - 'A' + 'a');
            }
        }
        return true;
    case CredentialFormat::Passphrase:
        return derivePskHex(value, ssid, pskHex);
    default:
        return false;
    }
}

LoadedCredential load(IWifiCredentialStore& store) {
    const std::string ssid = store.get(CredentialKey::Ssid);
    if (ssid.empty()) {
        store.remove(CredentialKey::Psk);
        store.remove(CredentialKey::PskSsid);
        return {};
    }

    if (!store.has(CredentialKey::Password)) {
        if (store.has(CredentialKey::Psk) && store.has(CredentialKey::PskSsid)) {
            return {{store.get(CredentialKey::PskSsid), store.get(CredentialKey::Psk), ""}, false};
        }
        return {{ssid, "", ""}, false};
    }

    const std::string password = store.get(CredentialKey::Password);
    const bool kept = store.get(CredentialKey::KeepSsid) == ssid;
    std::string derived;
    if (!kept && store.get(CredentialKey::PskSsid) == ssid
        && resolvePskHex(password, ssid, derived) && derived == store.get(CredentialKey::Psk)) {
        // Both the legacy password and the PSK derived from it are stored:
        // the PSK has not yet been confirmed to actually connect (see
        // confirmConnected()). Try it, but keep the password as a fallback.
        return {{ssid, derived, password}, false};
    }

    store.remove(CredentialKey::Psk);
    store.remove(CredentialKey::PskSsid);
    return {{ssid, password, ""}, !kept && needsScan(ssid, password)};
}

bool isRejected(const std::string& password, ScanVerdict verdict) {
    return verdict == ScanVerdict::SaeOnly && classify(password) == CredentialFormat::RawPsk;
}

bool requiresPmfDisabled(const uint8_t* staPassword, size_t fieldSize) {
    const uint8_t* end = std::find(staPassword, staPassword + fieldSize, '\0');
    return classify(std::string(staPassword, end)) == CredentialFormat::RawPsk;
}

Credential persist(IWifiCredentialStore& store, const std::string& ssid,
                   const std::string& password, ScanVerdict verdict) {
    if (isRejected(password, verdict)) {
        return load(store).credential;
    }

    std::string pskHex;
    if (verdict == ScanVerdict::PskCapable && needsScan(ssid, password)
        && resolvePskHex(password, ssid, pskHex)) {
        if (store.put(CredentialKey::Ssid, ssid) && store.put(CredentialKey::Password, password)
            && store.put(CredentialKey::Psk, pskHex) && store.put(CredentialKey::PskSsid, ssid)) {
            store.remove(CredentialKey::KeepSsid);
            // Keep the legacy password until a connection with this PSK is
            // confirmed (confirmConnected()) - an unusable PSK must not
            // strand the device offline with its only working credential
            // erased.
            return {ssid, pskHex, password};
        }
        store.remove(CredentialKey::Psk);
        store.remove(CredentialKey::PskSsid);
    }

    if (store.put(CredentialKey::Ssid, ssid) && store.put(CredentialKey::Password, password)) {
        store.remove(CredentialKey::Psk);
        store.remove(CredentialKey::PskSsid);
        if (verdict == ScanVerdict::SaeOnly || verdict == ScanVerdict::Unsupported) {
            store.put(CredentialKey::KeepSsid, ssid);
        } else {
            store.remove(CredentialKey::KeepSsid);
        }
    }
    return {ssid, password, ""};
}

Credential migrate(IWifiCredentialStore& store, ScanVerdict verdict) {
    const LoadedCredential loaded = load(store);
    if (!loaded.needsScan || verdict == ScanVerdict::NotFound) {
        return loaded.credential;
    }
    return persist(store, loaded.credential.ssid, loaded.credential.secret, verdict);
}

bool confirmConnected(IWifiCredentialStore& store, const std::string& ssid,
                      const std::string& connectedSecret) {
    if (!store.has(CredentialKey::Password)) return false;
    if (store.get(CredentialKey::PskSsid) != ssid) return false;
    if (store.get(CredentialKey::Psk) != connectedSecret) return false;
    store.remove(CredentialKey::Password);
    return true;
}

} // namespace WifiCredentialLogic
