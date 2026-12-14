#include "app/agent/AgentKeyStore.h"

#include <QByteArray>

#if defined(Q_OS_MACOS)
#include <Security/Security.h>
#elif defined(Q_OS_WIN)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <wincred.h>
#elif defined(Q_OS_LINUX) && defined(CSDSTUDIO_HAVE_LIBSECRET)
#include <libsecret/secret.h>
#endif

namespace csdstudio::app::agent {

namespace {

#if defined(Q_OS_MACOS)
// Service/account identify this app's item; the key itself lives in the value.
CFMutableDictionaryRef baseQuery() {
    CFMutableDictionaryRef query = CFDictionaryCreateMutable(
        kCFAllocatorDefault, 0, &kCFTypeDictionaryKeyCallBacks,
        &kCFTypeDictionaryValueCallBacks);
    CFDictionarySetValue(query, kSecClass, kSecClassGenericPassword);
    CFDictionarySetValue(query, kSecAttrService, CFSTR("csdstudio.agent"));
    CFDictionarySetValue(query, kSecAttrAccount, CFSTR("anthropic-api-key"));
    return query;
}

class MacKeychainBackend final : public AgentKeyStore::Backend {
public:
    bool isAvailable() const override { return true; }

    QString load() override {
        CFMutableDictionaryRef query = baseQuery();
        CFDictionarySetValue(query, kSecReturnData, kCFBooleanTrue);
        CFDictionarySetValue(query, kSecMatchLimit, kSecMatchLimitOne);
        CFTypeRef result = nullptr;
        const OSStatus status = SecItemCopyMatching(query, &result);
        CFRelease(query);
        if (status != errSecSuccess || result == nullptr) return QString();

        QString key;
        if (CFGetTypeID(result) == CFDataGetTypeID()) {
            const CFDataRef data = static_cast<CFDataRef>(result);
            key = QString::fromUtf8(
                reinterpret_cast<const char*>(CFDataGetBytePtr(data)),
                static_cast<int>(CFDataGetLength(data)));
        }
        CFRelease(result);
        return key;
    }

    bool save(const QString& apiKey) override {
        const QByteArray bytes = apiKey.toUtf8();
        CFDataRef data =
            CFDataCreate(kCFAllocatorDefault,
                         reinterpret_cast<const UInt8*>(bytes.constData()),
                         static_cast<CFIndex>(bytes.size()));
        if (data == nullptr) return false;

        CFMutableDictionaryRef addQuery = baseQuery();
        CFDictionarySetValue(addQuery, kSecValueData, data);
        OSStatus status = SecItemAdd(addQuery, nullptr);
        CFRelease(addQuery);
        if (status == errSecDuplicateItem) {
            // Re-saving an updated key keeps the same item instead of erroring.
            CFMutableDictionaryRef match = baseQuery();
            CFMutableDictionaryRef attributes = CFDictionaryCreateMutable(
                kCFAllocatorDefault, 0, &kCFTypeDictionaryKeyCallBacks,
                &kCFTypeDictionaryValueCallBacks);
            CFDictionarySetValue(attributes, kSecValueData, data);
            status = SecItemUpdate(match, attributes);
            CFRelease(attributes);
            CFRelease(match);
        }
        CFRelease(data);
        return status == errSecSuccess;
    }

    bool clear() override {
        CFMutableDictionaryRef query = baseQuery();
        const OSStatus status = SecItemDelete(query);
        CFRelease(query);
        return status == errSecSuccess || status == errSecItemNotFound;
    }
};
#elif defined(Q_OS_WIN)
constexpr wchar_t kCredentialTarget[] = L"csdstudio.agent/anthropic-api-key";

class WindowsCredentialBackend final : public AgentKeyStore::Backend {
public:
    bool isAvailable() const override { return true; }

    QString load() override {
        PCREDENTIALW credential = nullptr;
        if (CredReadW(kCredentialTarget, CRED_TYPE_GENERIC, 0, &credential) == FALSE ||
            credential == nullptr) {
            return QString();
        }
        QString key;
        if (credential->CredentialBlob != nullptr && credential->CredentialBlobSize > 0) {
            key = QString::fromUtf8(
                reinterpret_cast<const char*>(credential->CredentialBlob),
                static_cast<int>(credential->CredentialBlobSize));
        }
        CredFree(credential);
        return key;
    }

    bool save(const QString& apiKey) override {
        const QByteArray bytes = apiKey.toUtf8();
        if (bytes.size() > CRED_MAX_CREDENTIAL_BLOB_SIZE) return false;
        CREDENTIALW credential{};
        credential.Type = CRED_TYPE_GENERIC;
        credential.TargetName = const_cast<LPWSTR>(kCredentialTarget);
        credential.CredentialBlobSize = static_cast<DWORD>(bytes.size());
        credential.CredentialBlob =
            reinterpret_cast<LPBYTE>(const_cast<char*>(bytes.constData()));
        credential.Persist = CRED_PERSIST_LOCAL_MACHINE;
        credential.UserName = const_cast<LPWSTR>(L"csdstudio");
        return CredWriteW(&credential, 0) != FALSE;
    }

    bool clear() override {
        if (CredDeleteW(kCredentialTarget, CRED_TYPE_GENERIC, 0) != FALSE) return true;
        return GetLastError() == ERROR_NOT_FOUND;
    }
};
#elif defined(Q_OS_LINUX) && defined(CSDSTUDIO_HAVE_LIBSECRET)
// libsecret talks to the Secret Service (gnome-keyring / KSecretService).
// Attributes mirror the other platforms so one service/account pair names the
// item everywhere; no plaintext fallback exists — an unavailable or locked
// keyring simply reports failure or an empty key.
constexpr char kSchemaName[] = "org.csdstudio.agent";
constexpr char kAttributeKey[] = "account";

const SecretSchema* keyStoreSchema() {
    static const SecretSchema schema = {
        kSchemaName,
        SECRET_SCHEMA_DONT_MATCH_NAME,
        {
            {kAttributeKey, SECRET_SCHEMA_ATTRIBUTE_STRING},
            {nullptr, SECRET_SCHEMA_ATTRIBUTE_STRING},
        },
    };
    return &schema;
}

class LibsecretBackend final : public AgentKeyStore::Backend {
public:
    bool isAvailable() const override { return true; }

    QString load() override {
        GError* error = nullptr;
        gchar* value = secret_password_lookup_sync(
            keyStoreSchema(), nullptr, &error, kAttributeKey,
            "anthropic-api-key", nullptr);
        if (error != nullptr) {
            // A locked or missing keyring is a normal "no key", not a crash.
            g_error_free(error);
            return QString();
        }
        QString key;
        if (value != nullptr) {
            key = QString::fromUtf8(value);
            secret_password_free(value);
        }
        return key;
    }

    bool save(const QString& apiKey) override {
        GError* error = nullptr;
        const bool ok = secret_password_store_sync(
            keyStoreSchema(), SECRET_COLLECTION_DEFAULT,
            "csdstudio.agent API key", apiKey.toUtf8().constData(), nullptr,
            &error, kAttributeKey, "anthropic-api-key", nullptr);
        if (error != nullptr) g_error_free(error);
        return ok;
    }

    bool clear() override {
        GError* error = nullptr;
        const bool ok = secret_password_clear_sync(
            keyStoreSchema(), nullptr, &error, kAttributeKey,
            "anthropic-api-key", nullptr);
        if (error != nullptr) {
            g_error_free(error);
            return false;
        }
        return ok;
    }
};
#endif

AgentKeyStore::Backend*& testBackend() {
    static AgentKeyStore::Backend* backend = nullptr;
    return backend;
}

AgentKeyStore::Backend* platformBackend() {
#if defined(Q_OS_MACOS)
    static MacKeychainBackend backend;
    return &backend;
#elif defined(Q_OS_WIN)
    static WindowsCredentialBackend backend;
    return &backend;
#elif defined(Q_OS_LINUX) && defined(CSDSTUDIO_HAVE_LIBSECRET)
    static LibsecretBackend backend;
    return &backend;
#else
    return nullptr;
#endif
}

AgentKeyStore::Backend* activeBackend() {
    if (AgentKeyStore::Backend* test = testBackend()) return test;
    return platformBackend();
}

} // namespace

void AgentKeyStore::setBackendForTesting(Backend* backend) {
    testBackend() = backend;
}

bool AgentKeyStore::isAvailable() {
    Backend* backend = activeBackend();
    return backend != nullptr && backend->isAvailable();
}

QString AgentKeyStore::load() {
    Backend* backend = activeBackend();
    return backend ? backend->load() : QString();
}

bool AgentKeyStore::save(const QString& apiKey) {
    Backend* backend = activeBackend();
    if (!backend) return false;
    if (apiKey.isEmpty()) return backend->clear();
    return backend->save(apiKey);
}

bool AgentKeyStore::clear() {
    Backend* backend = activeBackend();
    return backend ? backend->clear() : true;
}

} // namespace csdstudio::app::agent
