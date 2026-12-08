#include "i18n/i18n.h"
#include "periring_core.h"
#include "ui/d2d_shell.h"
#include "ui/tray_host.h"

#include <objbase.h>
#include <shellapi.h>
#include <windows.h>

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {

std::wstring GetExeDirectory() {
    wchar_t path[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    std::wstring s(path);
    size_t pos = s.find_last_of(L"\\/");
    return (pos == std::wstring::npos) ? L"." : s.substr(0, pos);
}

bool HasArg(const std::vector<std::wstring>& args, const wchar_t* flag) {
    for (const auto& a : args) if (a == flag) return true;
    return false;
}

std::wstring GetArgValue(const std::vector<std::wstring>& args, const wchar_t* flag) {
    for (size_t i = 0; i + 1 < args.size(); ++i) {
        if (args[i] == flag) return args[i + 1];
    }
    return {};
}

} // namespace

int WINAPI wWinMain(HINSTANCE /*hInstance*/, HINSTANCE /*hPrev*/, LPWSTR /*lpCmdLine*/, int /*nCmdShow*/) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    std::vector<std::wstring> args;
    for (int i = 1; i < argc; ++i) args.emplace_back(argv[i]);
    if (argv) LocalFree(argv);

    std::wstring exe_dir = GetExeDirectory();
    std::string app_dir_utf8 = pr::i18n::WideToUtf8(exe_dir);

    bool preview = HasArg(args, L"--ui-preview");
    bool capture_ui = HasArg(args, L"--capture-ui");
    bool show_start = HasArg(args, L"--show");
    bool diagnose = HasArg(args, L"--diagnose");
    bool export_diag = HasArg(args, L"--export-diagnostics");
    bool debug_flag = HasArg(args, L"--debug");
    std::wstring lang_arg = GetArgValue(args, L"--lang");
    std::wstring health_path = GetArgValue(args, L"--update-health");
    std::wstring out_dir = GetArgValue(args, L"--out-dir");

    auto write_health_marker = [&health_path]() {
        if (health_path.empty()) return;
        FILE* f = _wfopen(health_path.c_str(), L"wb");
        if (f) {
            const char* ver = pr_core_version();
            fwrite(ver, 1, std::strlen(ver), f);
            fclose(f);
        }
    };

    // Headless CLI operations
    if (diagnose || export_diag) {
        PrCore* core = pr_core_create(app_dir_utf8.c_str(), false);
        if (!core) { CoUninitialize(); return 1; }
        pr_core_request_scan(core, true);
        // Wait briefly for scan to complete
        for (int i = 0; i < 150 && pr_core_is_refreshing(core); ++i) Sleep(100);
        int exit_code = 0;
        if (export_diag) {
            char zip_path[512] = {};
            if (pr_core_export_diagnostics(core, zip_path, sizeof(zip_path))) {
                std::wstring txt = exe_dir + L"\\diagnostics-export.txt";
                FILE* f = _wfopen(txt.c_str(), L"wb");
                if (f) { fwrite(zip_path, 1, std::strlen(zip_path), f); fclose(f); }
            } else {
                exit_code = 1;
            }
        } else {
            std::string json_path = app_dir_utf8 + "\\diagnostics.json";
            exit_code = pr_core_write_diagnose_json(core, json_path.c_str()) ? 0 : 1;
            if (exit_code == 0) write_health_marker();
        }
        pr_core_destroy(core);
        CoUninitialize();
        return exit_code;
    }

    if (capture_ui) {
        PrCore* core = pr_core_create(app_dir_utf8.c_str(), preview);
        if (!core) { CoUninitialize(); return 1; }
        pr::ui::TrayHost host(core, preview);
        std::wstring target_dir = out_dir.empty() ? (exe_dir + L"\\captures") : out_dir;
        bool ok = host.CapturePreviewSuite(target_dir, pr::i18n::WideToUtf8(lang_arg));
        pr_core_destroy(core);
        pr::ui::D2DResources::Instance().Shutdown();
        CoUninitialize();
        return ok ? 0 : 1;
    }

    // Single-instance guard (skip when previewing)
    HANDLE mutex = nullptr;
    if (!preview) {
        mutex = CreateMutexW(nullptr, TRUE, L"Local\\PeriRing.Tray");
        if (mutex && GetLastError() == ERROR_ALREADY_EXISTS) {
            UINT wake_msg = RegisterWindowMessageW(L"PeriRing.ShowWindow");
            PostMessageW(HWND_BROADCAST, wake_msg, 0, 0);
            CloseHandle(mutex);
            CoUninitialize();
            return 0;
        }
    }

    PrCore* core = pr_core_create(app_dir_utf8.c_str(), preview);
    if (!core) {
        if (mutex) CloseHandle(mutex);
        CoUninitialize();
        return 1;
    }

    if (debug_flag) {
        PrPreferences p{};
        pr_core_get_preferences(core, &p);
        p.debug_mode = true;
        pr_core_save_preferences(core, &p);
    }

    int rc = 0;
    {
        pr::ui::TrayHost host(core, preview);
        if (host.Initialize(show_start || preview)) {
            write_health_marker();
            rc = host.RunMessageLoop();
        } else {
            rc = 1;
        }
    }

    pr_core_destroy(core);
    if (mutex) CloseHandle(mutex);
    pr::ui::D2DResources::Instance().Shutdown();
    CoUninitialize();
    return rc;
}
