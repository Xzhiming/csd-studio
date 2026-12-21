// Regression test for the runtime CSB export router (CsbExport).
//   - V33  must call the in-process serializer callback only.
//   - V310 must launch the 3.10 helper process and produce a real csb.
// The helper path is supplied via argv[1]; the sample csd via argv[2].
#include <QCoreApplication>

#include <cstdio>
#include <fstream>
#include <iostream>
#include <string>

#include "app/CsbExport.h"

namespace {
int g_inProcCalls = 0;
}

int main(int argc, char* argv[]) {
    QCoreApplication app(argc, argv);

    if (argc < 3) {
        std::fprintf(stderr, "usage: test_csb_export <helper.exe> <sample.csd>\n");
        return 2;
    }
    const std::string helper = argv[1];
    const std::string csd = argv[2];

    // Point the router at the helper explicitly.
    qputenv("CSDSTUDIO_310_HELPER", QByteArray(helper.c_str()));

    int failures = 0;
    auto check = [&](bool ok, const char* msg) {
        if (!ok) { std::fprintf(stderr, "FAIL: %s\n", msg); ++failures; }
    };

    using namespace csdstudio::app;

    // --- V33 routes to the in-process callback only ---
    CsbExport::setSchema(CsbSchema::V33);
    g_inProcCalls = 0;
    std::string err = CsbExport::serialize("in.csd", "out33.csb",
        [](const std::string&, const std::string&) {
            ++g_inProcCalls;
            return std::string();
        });
    check(err.empty(), "V33 in-process path returned an error");
    check(g_inProcCalls == 1, "V33 should call the in-process serializer exactly once");

    // --- V310 launches the helper and produces a real 3.10 csb ---
    CsbExport::setSchema(CsbSchema::V310);
    const std::string out310 = "out310.csb";
    std::remove(out310.c_str());
    const CsbExport::Serializer inProc = [](const std::string&, const std::string&) {
        return std::string("SHOULD_NOT_BE_CALLED");
    };
    err = CsbExport::serialize(csd, out310, inProc);
    check(err.empty(), ("V310 helper export failed: " + err).c_str());
    check(g_inProcCalls == 1, "V310 must not call the in-process 3.3 serializer");

    {
        std::ifstream f(out310, std::ios::binary | std::ios::ate);
        const std::streamoff sz = f.tellg();
        check(sz > 64, "3.10 csb output too small / missing");
    }

    if (failures == 0) {
        std::cout << "test_csb_export: PASS\n";
        return 0;
    }
    std::cerr << "test_csb_export: FAIL (" << failures << ")\n";
    return 1;
}
