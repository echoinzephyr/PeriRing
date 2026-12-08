#pragma once

#include "periring_core.h"
#include "ui/context_menu.h"
#include "ui/hover_card.h"
#include "ui/ipc_server.h"

#include <windows.h>

#include <atomic>
#include <memory>
#include <string>
#include <vector>

namespace pr::ui {

class TrayHost {
public:
    TrayHost(PrCore* core, bool preview_mode);
    ~TrayHost();

    bool Initialize(bool show_on_start);
    int RunMessageLoop();
    void RequestExit();
    void ShowFlyoutFromWake();

    // Renders C++ hover card preview to PNG in out_dir for visual QA
    bool CapturePreviewSuite(const std::wstring& out_dir, const std::string& lang_override);

private:
    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    static void OnCoreSnapshot(void* user_data);
    static void OnCoreAlert(const PrAlertEvent* evt, void* user_data);
    static void OnCoreUpdate(const PrUpdateInfo* info, void* user_data);

    void RefreshIcons();
    void RemoveAllTrayIcons();
    void ShowTrayContextMenu(POINT pt);
    void SendNotification(const wchar_t* title, const wchar_t* body);
    void ScheduleIdleReclaim(UINT delay_ms = 60000);
    void CancelIdleReclaim();
    void ArmHover(POINT pt, const std::string& pinned_device_id);
    void HideHover();

    PrCore* core_ = nullptr;
    bool preview_mode_ = false;
    HWND hwnd_ = nullptr;
    HDEVNOTIFY dev_notify_hid_ = nullptr;
    HDEVNOTIFY dev_notify_bth_ = nullptr;
    UINT msg_taskbar_created_ = 0;
    UINT msg_show_window_ = 0;

    HICON primary_icon_ = nullptr;
    bool primary_added_ = false;

    struct PinnedTraySlot {
        UINT uid = 0;
        std::string device_id;
        HICON hicon = nullptr;
    };
    std::vector<PinnedTraySlot> pinned_slots_;

    std::unique_ptr<IpcServer> ipc_;
    std::unique_ptr<HoverCard> hover_;
    std::unique_ptr<ContextMenu> menu_;

    POINT hover_origin_{0, 0};
    std::string hover_device_id_;
    std::atomic<bool> quitting_{false};
};

} // namespace pr::ui
