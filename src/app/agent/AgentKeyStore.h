#pragma once

#include <QString>

namespace csdstudio::app::agent {

// Persists the built-in agent's API key in the platform credential store.
// macOS uses a generic-password Keychain item, Windows uses a generic
// Credential Manager entry, Linux uses libsecret (Secret Service) when the
// library is present at build time; platforms without a wired secure store
// report isAvailable() == false so the panel disables the option instead of
// writing the key somewhere insecure.
class AgentKeyStore {
public:
    // Platform store abstraction; primarily a seam for tests, which must never
    // touch the real Keychain / Credential Manager.
    class Backend {
    public:
        virtual ~Backend() = default;
        virtual bool isAvailable() const = 0;
        virtual QString load() = 0;
        virtual bool save(const QString& apiKey) = 0;
        virtual bool clear() = 0;
    };

    // `backend` must outlive the store calls; nullptr restores the platform
    // backend. Tests only.
    static void setBackendForTesting(Backend* backend);
    static bool isAvailable();
    // Empty when no key is stored or the platform has no store.
    static QString load();
    // An empty key removes the stored value.
    static bool save(const QString& apiKey);
    static bool clear();
};

} // namespace csdstudio::app::agent