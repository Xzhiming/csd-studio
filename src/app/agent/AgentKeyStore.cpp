#include "app/agent/AgentKeyStore.h"

#include <QByteArray>

#if defined(Q_OS_MACOS)
#include <Security/Security.h>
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
#endif

} // namespace

bool AgentKeyStore::isAvailable() {
#if defined(Q_OS_MACOS)
    return true;
#else
    return false;
#endif
}

QString AgentKeyStore::load() {
#if defined(Q_OS_MACOS)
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
#else
    return QString();
#endif
}

bool AgentKeyStore::save(const QString& apiKey) {
#if defined(Q_OS_MACOS)
    if (apiKey.isEmpty()) return clear();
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
#else
    Q_UNUSED(apiKey);
    return false;
#endif
}

bool AgentKeyStore::clear() {
#if defined(Q_OS_MACOS)
    CFMutableDictionaryRef query = baseQuery();
    const OSStatus status = SecItemDelete(query);
    CFRelease(query);
    return status == errSecSuccess || status == errSecItemNotFound;
#else
    return true; // nothing was ever stored
#endif
}

} // namespace csdstudio::app::agent