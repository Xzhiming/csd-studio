// AgentKeyStore routing test. The real Keychain / Credential Manager must not
// be touched, so the platform backend is swapped for an in-memory fake.
#include <cstdio>

#include "app/agent/AgentKeyStore.h"

using namespace csdstudio::app::agent;

#define CHECK(cond)                                                                    \
    do {                                                                               \
        if (!(cond)) {                                                                 \
            std::fprintf(stderr, "CHECK failed at %s:%d: %s\n", __FILE__, __LINE__,   \
                         #cond);                                                       \
            return 1;                                                                  \
        }                                                                              \
    } while (0)

namespace {

class FakeBackend final : public AgentKeyStore::Backend {
public:
    bool available = true;
    bool failSave = false;
    int clearCount = 0;
    QString key;

    bool isAvailable() const override { return available; }
    QString load() override { return key; }
    bool save(const QString& apiKey) override {
        if (failSave) return false;
        key = apiKey;
        return true;
    }
    bool clear() override {
        ++clearCount;
        key.clear();
        return true;
    }
};

} // namespace

int main() {
    FakeBackend fake;
    AgentKeyStore::setBackendForTesting(&fake);

    CHECK(AgentKeyStore::isAvailable());
    CHECK(AgentKeyStore::load().isEmpty());

    CHECK(AgentKeyStore::save(QStringLiteral("sk-ant-test")));
    CHECK(AgentKeyStore::load() == QStringLiteral("sk-ant-test"));

    // Replacing a key overwrites the stored value.
    CHECK(AgentKeyStore::save(QStringLiteral("sk-ant-rotated")));
    CHECK(AgentKeyStore::load() == QStringLiteral("sk-ant-rotated"));

    // Saving an empty key removes the stored copy instead of storing "".
    CHECK(AgentKeyStore::save(QString()));
    CHECK(fake.clearCount == 1);
    CHECK(AgentKeyStore::load().isEmpty());

    // Backend failures are reported, not swallowed.
    fake.failSave = true;
    CHECK(!AgentKeyStore::save(QStringLiteral("sk-ant-fail")));
    CHECK(AgentKeyStore::load().isEmpty());

    // Availability is backend-driven.
    fake.available = false;
    CHECK(!AgentKeyStore::isAvailable());
    fake.available = true;

    // Explicit clear reaches the backend.
    fake.failSave = false;
    CHECK(AgentKeyStore::save(QStringLiteral("sk-ant-clear")));
    CHECK(AgentKeyStore::clear());
    CHECK(fake.clearCount == 2);
    CHECK(AgentKeyStore::load().isEmpty());

    AgentKeyStore::setBackendForTesting(nullptr);
    // Restored to the platform backend; only assert the call does not crash and
    // leave the availability decision to the platform.
    (void)AgentKeyStore::isAvailable();

#if defined(Q_OS_WIN)
    // Opt-in on the Windows CI runner: exercise the real Credential Manager.
    // Never enable this locally by default, it replaces the stored key and then
    // deletes it.
    if (qEnvironmentVariableIntValue("CSDSTUDIO_TEST_REAL_KEYSTORE") == 1) {
        struct Cleanup {
            ~Cleanup() { AgentKeyStore::clear(); }
        } cleanup;
        CHECK(AgentKeyStore::save(QStringLiteral("sk-ant-csdstudio-ci-1")));
        CHECK(AgentKeyStore::load() == QStringLiteral("sk-ant-csdstudio-ci-1"));
        CHECK(AgentKeyStore::save(QStringLiteral("sk-ant-csdstudio-ci-2")));
        CHECK(AgentKeyStore::load() == QStringLiteral("sk-ant-csdstudio-ci-2"));
        CHECK(AgentKeyStore::clear());
        CHECK(AgentKeyStore::load().isEmpty());
    }
#endif

    std::printf("test_agent_key_store passed\n");
    return 0;
}
