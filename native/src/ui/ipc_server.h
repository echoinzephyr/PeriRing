#pragma once

#include "periring_core.h"

#include <windows.h>

#include <atomic>
#include <functional>
#include <mutex>
#include <string>

namespace pr::ui {

struct IpcHostCallbacks {
    std::function<void()> on_state_changed;
    std::function<void()> on_test_notification;
    std::function<void()> on_quit_app;
    std::function<void()> on_ui_hidden;
};

class IpcServer {
public:
    IpcServer(PrCore* core, bool preview_mode, IpcHostCallbacks callbacks);
    ~IpcServer();

    IpcServer(const IpcServer&) = delete;
    IpcServer& operator=(const IpcServer&) = delete;

    bool Start();
    void Stop();

    // Launches PeriRingUI.exe on demand, or routes navigate/hide to an already-connected UI process.
    bool ShowOrToggleUi(const std::string& page,
                        const std::string& device_id,
                        POINT anchor_screen,
                        bool is_toggle);
    void NotifySnapshotChanged();
    void SendShutdown();

    bool IsUiVisible() const { return ui_visible_.load(std::memory_order_acquire); }
    bool HasClient() const { return client_connected_.load(std::memory_order_acquire); }
    const std::wstring& PipeName() const { return pipe_name_; }
    const std::string& AuthToken() const { return auth_token_; }

private:
    static DWORD WINAPI ServerThreadProc(void* ctx) noexcept;
    void RunServer();
    void HandleClient(HANDLE pipe);
    bool ReadFrame(HANDLE pipe, std::string& out_json);
    bool WriteFrameLocked(HANDLE pipe, const std::string& json_payload);
    void PushEvent(const std::string& json_payload);

    std::string HandleCommand(const std::string& request_json, bool& authed, bool& should_close);
    std::string BuildSnapshotPayload() const;
    std::wstring FindUiExecutable() const;
    bool SpawnUiProcess(const std::string& page, const std::string& device_id, POINT anchor);

    PrCore* core_ = nullptr;
    bool preview_mode_ = false;
    IpcHostCallbacks callbacks_;

    std::wstring pipe_name_;
    std::string auth_token_;

    HANDLE stop_event_ = nullptr;
    HANDLE thread_ = nullptr;

    mutable std::mutex pipe_mutex_;
    HANDLE active_pipe_ = INVALID_HANDLE_VALUE;
    std::atomic<bool> client_connected_{false};
    std::atomic<bool> ui_visible_{false};
    std::atomic<ULONGLONG> last_hide_tick_{0};

    std::mutex proc_mutex_;
    HANDLE ui_process_ = nullptr;
    ULONGLONG last_launch_tick_ = 0;
    bool has_pending_nav_ = false;
    std::string pending_page_;
    std::string pending_device_;
    POINT pending_anchor_{0, 0};
};

} // namespace pr::ui
