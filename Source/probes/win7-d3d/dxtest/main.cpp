/*
 * main.cpp - CLI runner for vag-dxtest (Layer 2 DirectX pixel-differential suite).
 */
#include "vag_dxtest.h"

static void print_usage(const char *argv0) {
    printf("Usage: %s [options]\n"
           "Options:\n"
           "  --suite all|dx8|dx9|dx9ex|dx10|dx11   Suite to run (default: all)\n"
           "  --filter <substr>                     Only run tests whose name contains <substr>\n"
           "  --out-dir <dir>                       Directory for failure *_diff.png outputs\n"
           "  --json <file>                         Write structured JSON report to <file>\n"
           "  --ref-dll <path>                      Explicit path to d3dref9.dll (optional)\n"
           "  --tol <N>                             Default per-channel pixel tolerance (default: 2)\n"
           "  --list                                List matching tests and exit\n"
           "  -h, --help                            Show this help\n",
           argv0);
}

static bool suite_matches(const vag::Str &want, const vag::Str &testSuite) {
    if (want == "all") return true;
    return want == testSuite;
}

int main(int argc, char **argv) {
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
    setvbuf(stdout, nullptr, _IONBF, 0);
    setvbuf(stderr, nullptr, _IONBF, 0);

    vag::TestConfig cfg;
    for (int i = 1; i < argc; ++i) {
        vag::Str arg = argv[i];
        if (arg == "-h" || arg == "--help") {
            print_usage(argv[0]);
            return 0;
        } else if (arg == "--list") {
            cfg.list_only = true;
        } else if (arg == "--suite" && i + 1 < argc) {
            cfg.suite = argv[++i];
        } else if (arg == "--filter" && i + 1 < argc) {
            cfg.filter = argv[++i];
        } else if (arg == "--out-dir" && i + 1 < argc) {
            cfg.out_dir = argv[++i];
        } else if (arg == "--json" && i + 1 < argc) {
            cfg.json_path = argv[++i];
        } else if (arg == "--ref-dll" && i + 1 < argc) {
            cfg.ref_dll = argv[++i];
        } else if (arg == "--tol" && i + 1 < argc) {
            cfg.tol = (uint32_t)strtoul(argv[++i], nullptr, 10);
        } else {
            fprintf(stderr, "Unknown or incomplete option: %s\n", arg.c_str());
            print_usage(argv[0]);
            return 2;
        }
    }

    vag::Vec<vag::TestCase> allTests;
    vag::register_dx8_tests(allTests);
    vag::register_dx9_align_tests(allTests);
    vag::register_dx9ex_tests(allTests);
    vag::register_dx10_11_tests(allTests);

    vag::Vec<vag::TestCase> selected;
    for (const auto &tc : allTests) {
        if (!suite_matches(cfg.suite, tc.suite)) continue;
        if (!cfg.filter.empty() && tc.name.find(cfg.filter) == vag::Str::npos) continue;
        selected.push_back(tc);
    }

    if (cfg.list_only) {
        for (const auto &tc : selected)
            printf("%s [%s]\n", tc.name.c_str(), tc.suite.c_str());
        return 0;
    }

#ifdef _WIN64
    const char *archStr = "x64";
#else
    const char *archStr = "x86";
#endif
    printf("[INFO] vag-dxtest (%s) suite=%s tol=%u selected=%u\n",
           archStr, cfg.suite.c_str(), cfg.tol, (unsigned)selected.size());

    LARGE_INTEGER qpcFreq = {};
    QueryPerformanceFrequency(&qpcFreq);

    vag::TestContext ctx{cfg};
    vag::Vec<vag::TestResult> results;
    results.reserve(selected.size());

    uint32_t passed = 0, failed = 0, skipped = 0;
    for (const auto &tc : selected) {
        LARGE_INTEGER t0 = {}, t1 = {};
        QueryPerformanceCounter(&t0);
        vag::TestResult r = tc.fn(ctx);
        QueryPerformanceCounter(&t1);
        if (qpcFreq.QuadPart > 0)
            r.duration_ms = (double)(t1.QuadPart - t0.QuadPart) * 1000.0 / (double)qpcFreq.QuadPart;
        if (r.name.empty()) r.name = tc.name;
        if (r.suite.empty()) r.suite = tc.suite;

        const char *tag = (r.status == vag::TestStatus::PASS) ? "PASS" :
                          (r.status == vag::TestStatus::FAIL) ? "FAIL" : "SKIP";
        if (r.status == vag::TestStatus::PASS) passed++;
        else if (r.status == vag::TestStatus::FAIL) failed++;
        else skipped++;

        printf("[%s] %s [ORACLE=%s]", tag, r.name.c_str(), r.oracle.c_str());
        if (r.has_crc)
            printf(" hal_crc=0x%08x ref_crc=0x%08x max_diff=%u", r.hal_crc, r.ref_crc, r.max_diff);
        if (!r.detail.empty())
            printf(" %s", r.detail.c_str());
        if (!r.diff_png.empty())
            printf(" diff=%s", r.diff_png.c_str());
        printf(" (%.1f ms)\n", r.duration_ms);

        results.push_back(r);
    }

    printf("[SUMMARY] total=%u passed=%u failed=%u skipped=%u\n",
           (unsigned)results.size(), passed, failed, skipped);

    if (!cfg.json_path.empty()) {
        if (!vag::write_json_report(cfg.json_path, results)) {
            fprintf(stderr, "[ERROR] Failed to write JSON report: %s\n", cfg.json_path.c_str());
            return 2;
        }
        printf("[INFO] Wrote JSON report: %s\n", cfg.json_path.c_str());
    }

    return (failed == 0) ? 0 : (failed > 255 ? 255 : (int)failed);
}
