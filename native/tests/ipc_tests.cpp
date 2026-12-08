#include "test_runner.h"

#include "periring_core.h"
#include "storage/json_mini.h"
#include "ui/ipc_server.h"

#include <windows.h>

#include <atomic>
#include <cstdint>
#include <string>

namespace {

HANDLE ConnectClientPipe(const std::wstring& pipe_name) {
    for (int i = 0; i < 40; ++i) {
        HANDLE h = CreateFileW(pipe_name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        if (h != INVALID_HANDLE_VALUE) return h;
        Sleep(25);
    }
    return INVALID_HANDLE_VALUE;
}

bool SendFramed(HANDLE h, const std::string& json) {
    uint32_t len = static_cast<uint32_t>(json.size());
    DWORD wr = 0;
    return WriteFile(h, &len, sizeof(len), &wr, nullptr) && wr == sizeof(len) &&
           WriteFile(h, json.data(), len, &wr, nullptr) && wr == len;
}

bool RecvFramed(HANDLE h, std::string& out) {
    uint32_t len = 0;
    DWORD rd = 0;
    if (!ReadFile(h, &len, sizeof(len), &rd, nullptr) || rd != sizeof(len) || len == 0 || len > 4 * 1024 * 1024) {
        return false;
    }
    out.resize(len);
    size_t got = 0;
    while (got < len) {
        if (!ReadFile(h, out.data() + got, static_cast<DWORD>(len - got), &rd, nullptr) || rd == 0) return false;
        got += rd;
    }
    return true;
}

} // namespace

void run_ipc_tests(Tests& tests) {
    tests.section("ipc_named_pipe_roundtrip", [](Tests& t) {
        PrCore* core = pr_core_create("", true);
        t.check(core != nullptr, "preview core created for IPC test");
        if (!core) return;

        std::atomic<int> state_changes{0};
        std::atomic<int> hidden_events{0};
        std::atomic<int> quit_events{0};

        pr::ui::IpcHostCallbacks cb{};
        cb.on_state_changed = [&]() { state_changes.fetch_add(1); };
        cb.on_ui_hidden = [&]() { hidden_events.fetch_add(1); };
        cb.on_quit_app = [&]() { quit_events.fetch_add(1); };

        pr::ui::IpcServer server(core, true, std::move(cb));
        t.check(server.Start(), "IPC server starts");

        // 1. Bad token must be rejected
        {
            HANDLE bad = ConnectClientPipe(server.PipeName());
            t.check(bad != INVALID_HANDLE_VALUE, "client connects for negative auth test");
            if (bad != INVALID_HANDLE_VALUE) {
                t.check(SendFramed(bad, R"({"id":1,"cmd":"auth","token":"wrong-token"})"), "send bad auth");
                std::string resp;
                t.check(RecvFramed(bad, resp), "recv bad auth response");
                auto doc = pr::json::parse(resp);
                t.check(doc && !(*doc)["ok"].boolean(true), "bad token rejected with ok=false");
                CloseHandle(bad);
            }
        }

        // 2. Valid auth + snapshot + history + mutation + notify_hidden + quit_app
        {
            HANDLE c = ConnectClientPipe(server.PipeName());
            t.check(c != INVALID_HANDLE_VALUE, "client connects for authorized session");
            if (c != INVALID_HANDLE_VALUE) {
                std::string auth_req = pr::json::serialize(pr::json::Value::Object{
                    {"id", int64_t{1}},
                    {"cmd", "auth"},
                    {"token", server.AuthToken()}
                });
                t.check(SendFramed(c, auth_req), "send valid auth");
                std::string resp;
                t.check(RecvFramed(c, resp), "recv auth snapshot");
                auto doc = pr::json::parse(resp);
                t.check(doc && (*doc)["ok"].boolean(false), "valid token accepted");
                t.check(doc && !(*doc)["data"]["devices"].array().empty(), "auth returns preview devices snapshot");

                t.check(SendFramed(c, R"({"id":2,"cmd":"get_history","deviceId":"demo:mouse-ax5","hours":168})"), "send get_history");
                t.check(RecvFramed(c, resp), "recv get_history");
                doc = pr::json::parse(resp);
                t.check(doc && (*doc)["ok"].boolean(false) && !(*doc)["data"]["samples"].array().empty(),
                        "get_history returns non-empty samples");

                t.check(SendFramed(c, R"({"id":3,"cmd":"set_pinned","deviceId":"demo:mouse-ax5","pinned":false})"), "send set_pinned");
                t.check(RecvFramed(c, resp), "recv set_pinned");
                doc = pr::json::parse(resp);
                t.check(doc && (*doc)["ok"].boolean(false), "set_pinned succeeds");
                t.check(state_changes.load() >= 1, "on_state_changed fired after mutation");

                t.check(SendFramed(c, R"({"id":4,"cmd":"notify_hidden"})"), "send notify_hidden");
                t.check(RecvFramed(c, resp), "recv notify_hidden");
                t.check(hidden_events.load() >= 1, "on_ui_hidden fired");

                t.check(SendFramed(c, R"({"id":5,"cmd":"quit_app"})"), "send quit_app");
                t.check(RecvFramed(c, resp), "recv quit_app");
                t.check(quit_events.load() == 1, "on_quit_app fired");
                CloseHandle(c);
            }
        }

        server.Stop();
        pr_core_set_callbacks(core, nullptr, nullptr, nullptr, nullptr);
        pr_core_destroy(core);
    });
}
