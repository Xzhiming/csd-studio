#pragma once

#include <QString>

namespace csdstudio::app::agent {

// Persists the built-in agent's API key in the platform credential store.
// macOS uses a generic-password Keychain item owned by this app; platforms
// without a wired secure store report isAvailable() == false so the panel can
// disable the option instead of writing the key somewhere insecure.
class AgentKeyStore {
public:
    static bool isAvailable();
    // Empty when no key is stored or the platform has no store.
    static QString load();
    static bool save(const QString& apiKey);
    static bool clear();
};

} // namespace csdstudio::app::agent