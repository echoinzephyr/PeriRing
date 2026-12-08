#include "ui/tray_host.h"
#include "i18n/i18n.h"
#include "ui/d2d_shell.h"
#include "ui/tray_renderer.h"
#include "ui/ui_theme.h"

#include <dbt.h>
#include <initguid.h>
#include <shellapi.h>
#include <wtsapi32.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace pr::ui {

namespace {

constexpr wchar_t kTrayHostClass[] = L"PeriRingTrayHostWnd";
constexpr UINT kWmTrayIcon = WM_APP + 10;
constexpr UINT kWmCoreSnapshot = WM_APP + 11;
constexpr UINT kWmCoreAlert = WM_APP + 12;
constexpr UINT kWmCoreUpdate = WM_APP + 13;
constexpr UINT kWmTestNotification = WM_APP + 14;
constexpr UINT kWmQuitApp = WM_APP + 15;
constexpr UINT kWmUiHidden = WM_APP + 16;

constexpr UINT kPrimaryIconUid = 1;
constexpr UINT kPinnedIconBaseUid = 100;

constexpr UINT_PTR kTimerHoverDelay = 201;
constexpr UINT_PTR kTimerHoverTrack = 202;
constexpr UINT_PTR kTimerIdleReclaim = 203;

// Standard Windows device interface GUIDs for event-driven hotplug
const GUID kGuidDevInterfaceHid = {0x4D1E55B2, 0xF16F, 0x11CF, {0x88, 0xCB, 0x00, 0x11, 0x11, 0x00, 0x00, 0x30}};
const GUID kGuidBthPortInterface = {0x0850302A, 0xB344, 0x4FDA, {0x9B, 0xE9, 0x90, 0x57, 0x6B, 0x8D, 0x46, 0xF0}};

std::vector<PrDevice> QueryAllDevices(PrCore* core) {
    size_t n = pr_core_get_devices(core, nullptr, 0);
    std::vector<PrDevice> out(n);
    if (n > 0) pr_core_get_devices(core, out.data(), n);
    return out;
}

std::vector<PrDevice> FilterTrayDevices(const std::vector<PrDevice>& all) {
    std::vector<PrDevice> out;
    for (const auto& d : all) {
        if (DeviceCanShow(d) && !d.hidden_from_tray) out.push_back(d);
    }
    return out;
}

} // namespace

TrayHost::TrayHost(PrCore* core, bool preview_mode)
    : core_(core), preview_mode_(preview_mode) {}

TrayHost::~TrayHost() {
    quitting_.store(true, std::memory_order_release);
    if (core_) {
        pr_core_set_callbacks(core_, nullptr, nullptr, nullptr, nullptr);
    }
    if (ipc_) {
        ipc_->Stop();
        ipc_.reset();
    }
    if (menu_) menu_->Close();
    if (hover_) hover_->DestroyResources();
    RemoveAllTrayIcons();
    if (dev_notify_hid_) { UnregisterDeviceNotification(dev_notify_hid_); dev_notify_hid_ = nullptr; }
    if (dev_notify_bth_) { UnregisterDeviceNotification(dev_notify_bth_); dev_notify_bth_ = nullptr; }
    if (hwnd_) {
        WTSUnRegisterSessionNotification(hwnd_);
        DestroyWindow(hwnd_);
        hwnd_ = nullptr;
    }
}

void TrayHost::OnCoreSnapshot(void* user_data) {
    auto* self = static_cast<TrayHost*>(user_data);
    if (self && self->hwnd_ && !self->quitting_.load(std::memory_order_acquire)) {
        PostMessageW(self->hwnd_, kWmCoreSnapshot, 0, 0);
    }
}

void TrayHost::OnCoreAlert(const PrAlertEvent* evt, void* user_data) {
    auto* self = static_cast<TrayHost*>(user_data);
    if (self && self->hwnd_ && !self->quitting_.load(std::memory_order_acquire) && evt) {
        auto* copy = new PrAlertEvent(*evt);
        if (!PostMessageW(self->hwnd_, kWmCoreAlert, 0, reinterpret_cast<LPARAM>(copy))) {
            delete copy;
        }
    }
}

void TrayHost::OnCoreUpdate(const PrUpdateInfo* /*info*/, void* user_data) {
    auto* self = static_cast<TrayHost*>(user_data);
    if (self && self->hwnd_ && !self->quitting_.load(std::memory_order_acquire)) {
        PostMessageW(self->hwnd_, kWmCoreUpdate, 0, 0);
    }
}

bool TrayHost::Initialize(bool show_on_start) {
    if (!D2DResources::Instance().EnsureInitialized()) return false;

    PrPreferences prefs{};
    pr_core_get_preferences(core_, &prefs);
    i18n::SetCurrentLanguage(i18n::ResolveLanguage(prefs.language));

    msg_taskbar_created_ = RegisterWindowMessageW(L"TaskbarCreated");
    msg_show_window_ = RegisterWindowMessageW(L"PeriRing.ShowWindow");

    HINSTANCE inst = GetModuleHandleW(nullptr);
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = WndProc;
    wc.hInstance = inst;
    wc.lpszClassName = kTrayHostClass;
    RegisterClassExW(&wc);

    hwnd_ = CreateWindowExW(0, kTrayHostClass, L"PeriRingHost", WS_OVERLAPPEDWINDOW,
                            0, 0, 0, 0, nullptr, nullptr, inst, this);
    if (!hwnd_) return false;

    // Event-driven HID + Bluetooth hotplug registration (zero polling!)
    DEV_BROADCAST_DEVICEINTERFACE_W filter{};
    filter.dbcc_size = sizeof(filter);
    filter.dbcc_devicetype = DBT_DEVTYP_DEVICEINTERFACE;
    filter.dbcc_classguid = kGuidDevInterfaceHid;
    dev_notify_hid_ = RegisterDeviceNotificationW(hwnd_, &filter, DEVICE_NOTIFY_WINDOW_HANDLE);
    filter.dbcc_classguid = kGuidBthPortInterface;
    dev_notify_bth_ = RegisterDeviceNotificationW(hwnd_, &filter, DEVICE_NOTIFY_WINDOW_HANDLE);

    // Lock/unlock session notifications (pause background polling on lock)
    WTSRegisterSessionNotification(hwnd_, NOTIFY_FOR_THIS_SESSION);

    IpcHostCallbacks ipc_cb{};
    ipc_cb.on_state_changed = [this]() {
        if (hwnd_ && !quitting_.load(std::memory_order_acquire)) {
            PostMessageW(hwnd_, kWmCoreSnapshot, 0, 0);
        }
    };
    ipc_cb.on_test_notification = [this]() {
        if (hwnd_ && !quitting_.load(std::memory_order_acquire)) {
            PostMessageW(hwnd_, kWmTestNotification, 0, 0);
        }
    };
    ipc_cb.on_quit_app = [this]() {
        if (hwnd_ && !quitting_.load(std::memory_order_acquire)) {
            PostMessageW(hwnd_, kWmQuitApp, 0, 0);
        }
    };
    ipc_cb.on_ui_hidden = [this]() {
        if (hwnd_ && !quitting_.load(std::memory_order_acquire)) {
            PostMessageW(hwnd_, kWmUiHidden, 0, 0);
        }
    };

    ipc_ = std::make_unique<IpcServer>(core_, preview_mode_, std::move(ipc_cb));
    ipc_->Start();

    hover_ = std::make_unique<HoverCard>();
    menu_ = std::make_unique<ContextMenu>();

    pr_core_set_callbacks(core_, OnCoreSnapshot, OnCoreAlert, OnCoreUpdate, this);
    RefreshIcons();

    if (show_on_start) {
        POINT pt{};
        GetCursorPos(&pt);
        ipc_->ShowOrToggleUi("devices", "", pt, false);
    } else if (!preview_mode_) {
        pr_core_request_scan(core_, true);
    }
    return true;
}

int TrayHost::RunMessageLoop() {
    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return static_cast<int>(msg.wParam);
}

void TrayHost::RequestExit() {
    if (quitting_.exchange(true, std::memory_order_acq_rel)) return;
    if (core_) {
        pr_core_set_callbacks(core_, nullptr, nullptr, nullptr, nullptr);
    }
    HideHover();
    if (menu_) menu_->Close();
    if (ipc_) ipc_->SendShutdown();
    if (hover_) hover_->DestroyResources();
    RemoveAllTrayIcons();
    PostQuitMessage(0);
}

void TrayHost::ShowFlyoutFromWake() {
    if (!hwnd_ || !ipc_) return;
    CancelIdleReclaim();
    HideHover();
    POINT pt{};
    GetCursorPos(&pt);
    ipc_->ShowOrToggleUi("devices", "", pt, false);
}

void TrayHost::RemoveAllTrayIcons() {
    if (hwnd_ && primary_added_) {
        NOTIFYICONDATAW nid{};
        nid.cbSize = sizeof(nid);
        nid.hWnd = hwnd_;
        nid.uID = kPrimaryIconUid;
        Shell_NotifyIconW(NIM_DELETE, &nid);
        primary_added_ = false;
    }
    if (primary_icon_) { DestroyIcon(primary_icon_); primary_icon_ = nullptr; }

    for (auto& slot : pinned_slots_) {
        if (hwnd_) {
            NOTIFYICONDATAW nid{};
            nid.cbSize = sizeof(nid);
            nid.hWnd = hwnd_;
            nid.uID = slot.uid;
            Shell_NotifyIconW(NIM_DELETE, &nid);
        }
        if (slot.hicon) DestroyIcon(slot.hicon);
    }
    pinned_slots_.clear();
}

void TrayHost::RefreshIcons() {
    if (!hwnd_ || !core_ || quitting_.load(std::memory_order_acquire)) return;

    PrPreferences prefs{};
    pr_core_get_preferences(core_, &prefs);
    i18n::SetCurrentLanguage(i18n::ResolveLanguage(prefs.language));
    auto all = QueryAllDevices(core_);
    auto tray = FilterTrayDevices(all);

    char err[128] = {};
    bool has_error = pr_core_get_last_error(core_, err, sizeof(err)) && err[0] != '\0';
    bool light_tb = IsTaskbarLightTheme();
    int icon_sz = GetTaskbarTrayIconSize();

    // 1. Separate individually pinned devices from devices shown in the primary ring icon
    std::vector<PrDevice> pinned;
    for (const auto& d : all) {
        if (d.pinned_to_taskbar && DeviceIsPresent(d)) pinned.push_back(d);
    }

    std::vector<PrDevice> unpinned_tray;
    for (const auto& d : tray) {
        if (!d.pinned_to_taskbar) unpinned_tray.push_back(d);
    }

    // Show the primary ring icon unless every visible device is already represented by a pinned icon.
    const bool show_primary = pinned.empty() || !unpinned_tray.empty();
    if (show_primary) {
        HICON new_primary = RenderAggregatedTrayIcon(unpinned_tray, prefs, has_error, light_tb, icon_sz);
        if (new_primary) {
            NOTIFYICONDATAW nid{};
            nid.cbSize = sizeof(nid);
            nid.hWnd = hwnd_;
            nid.uID = kPrimaryIconUid;
            nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
            nid.uCallbackMessage = kWmTrayIcon;
            nid.hIcon = new_primary;
            nid.szTip[0] = L'\0';
            if (!primary_added_) {
                if (Shell_NotifyIconW(NIM_ADD, &nid)) primary_added_ = true;
            } else {
                Shell_NotifyIconW(NIM_MODIFY, &nid);
            }
            if (primary_icon_) DestroyIcon(primary_icon_);
            primary_icon_ = new_primary;
        }
    } else if (primary_added_) {
        NOTIFYICONDATAW nid{};
        nid.cbSize = sizeof(nid);
        nid.hWnd = hwnd_;
        nid.uID = kPrimaryIconUid;
        Shell_NotifyIconW(NIM_DELETE, &nid);
        primary_added_ = false;
        if (primary_icon_) { DestroyIcon(primary_icon_); primary_icon_ = nullptr; }
    }

    // 2. Independent pinned device numeric tray icons

    for (auto it = pinned_slots_.begin(); it != pinned_slots_.end();) {
        bool keep = std::any_of(pinned.begin(), pinned.end(),
                                [&](const PrDevice& d) { return it->device_id == d.id; });
        if (!keep) {
            NOTIFYICONDATAW nid{};
            nid.cbSize = sizeof(nid);
            nid.hWnd = hwnd_;
            nid.uID = it->uid;
            Shell_NotifyIconW(NIM_DELETE, &nid);
            if (it->hicon) DestroyIcon(it->hicon);
            it = pinned_slots_.erase(it);
        } else {
            ++it;
        }
    }

    size_t max_pin = std::min<size_t>(pinned.size(), 8);
    for (size_t i = 0; i < max_pin; ++i) {
        const auto& d = pinned[i];
        HICON hico = RenderPinnedDeviceTrayIcon(d, prefs, light_tb, icon_sz);
        if (!hico) continue;

        auto found = std::find_if(pinned_slots_.begin(), pinned_slots_.end(),
                                  [&](const PinnedTraySlot& s) { return s.device_id == d.id; });
        if (found == pinned_slots_.end()) {
            UINT uid = kPinnedIconBaseUid;
            while (std::any_of(pinned_slots_.begin(), pinned_slots_.end(),
                               [uid](const PinnedTraySlot& s) { return s.uid == uid; })) {
                ++uid;
            }
            NOTIFYICONDATAW nid{};
            nid.cbSize = sizeof(nid);
            nid.hWnd = hwnd_;
            nid.uID = uid;
            nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
            nid.uCallbackMessage = kWmTrayIcon;
            nid.hIcon = hico;
            std::wstring tip = i18n::Utf8ToWide(d.alias[0] ? d.alias : d.name);
            std::wcsncpy(nid.szTip, tip.c_str(), 127);
            nid.szTip[127] = L'\0';
            if (Shell_NotifyIconW(NIM_ADD, &nid)) {
                pinned_slots_.push_back({uid, d.id, hico});
            } else {
                DestroyIcon(hico);
            }
        } else {
            NOTIFYICONDATAW nid{};
            nid.cbSize = sizeof(nid);
            nid.hWnd = hwnd_;
            nid.uID = found->uid;
            nid.uFlags = NIF_ICON | NIF_TIP;
            nid.hIcon = hico;
            std::wstring tip = i18n::Utf8ToWide(d.alias[0] ? d.alias : d.name);
            std::wcsncpy(nid.szTip, tip.c_str(), 127);
            nid.szTip[127] = L'\0';
            Shell_NotifyIconW(NIM_MODIFY, &nid);
            if (found->hicon) DestroyIcon(found->hicon);
            found->hicon = hico;
        }
    }

    if (hover_ && hover_->IsVisible()) {
        hover_->UpdateIfVisible(tray, prefs);
    }
}

void TrayHost::SendNotification(const wchar_t* title, const wchar_t* body) {
    if (!hwnd_) return;
    UINT target_uid = 0;
    if (primary_added_) target_uid = kPrimaryIconUid;
    else if (!pinned_slots_.empty()) target_uid = pinned_slots_.front().uid;
    else return;
    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = hwnd_;
    nid.uID = target_uid;
    nid.uFlags = NIF_INFO;
    nid.dwInfoFlags = NIIF_INFO | NIIF_NOSOUND;
    std::wcsncpy(nid.szInfoTitle, title ? title : L"", 63);
    std::wcsncpy(nid.szInfo, body ? body : L"", 255);
    Shell_NotifyIconW(NIM_MODIFY, &nid);
}

void TrayHost::ScheduleIdleReclaim(UINT delay_ms) {
    if (hwnd_ && !quitting_.load(std::memory_order_acquire)) {
        SetTimer(hwnd_, kTimerIdleReclaim, delay_ms, nullptr);
    }
}

void TrayHost::CancelIdleReclaim() {
    if (hwnd_) KillTimer(hwnd_, kTimerIdleReclaim);
}

void TrayHost::ArmHover(POINT pt, const std::string& pinned_device_id) {
    if (!hwnd_ || quitting_.load(std::memory_order_acquire)) return;
    if ((menu_ && menu_->IsOpen()) || (ipc_ && ipc_->IsUiVisible())) return;
    if (std::abs(pt.x - hover_origin_.x) > 4 || std::abs(pt.y - hover_origin_.y) > 4 || hover_device_id_ != pinned_device_id) {
        hover_origin_ = pt;
        hover_device_id_ = pinned_device_id;
        KillTimer(hwnd_, kTimerHoverDelay);
        SetTimer(hwnd_, kTimerHoverDelay, 350, nullptr);
    }
    SetTimer(hwnd_, kTimerHoverTrack, 100, nullptr);
}

void TrayHost::HideHover() {
    if (hwnd_) {
        KillTimer(hwnd_, kTimerHoverDelay);
        KillTimer(hwnd_, kTimerHoverTrack);
    }
    if (hover_) hover_->Hide();
}

void TrayHost::ShowTrayContextMenu(POINT pt) {
    if (!menu_ || !core_) return;
    HideHover();
    CancelIdleReclaim();

    PrPreferences prefs{};
    pr_core_get_preferences(core_, &prefs);
    auto all = QueryAllDevices(core_);

    std::vector<MenuItem> items;
    items.push_back({i18n::Tr(i18n::StrKey::MenuRefresh), L"", false, false, true,
                     [this]() { pr_core_request_scan(core_, true); }});
    items.push_back({i18n::Tr(i18n::StrKey::MenuOrder), L"", false, false, true,
                     [this, pt]() { if (ipc_) ipc_->ShowOrToggleUi("manage", "", pt, false); }});
    items.push_back({L"", L"", true, false, false, nullptr});

    int shown = 0;
    for (const auto& d : all) {
        if (!DeviceIsPresent(d) || shown >= 5) continue;
        std::string dev_id = d.id;
        bool visible_in_tray = !d.hidden_from_tray;
        int val = EffectiveDisplayBattery(d, prefs.prefer_vendor_display);
        wchar_t bdg[16] = L"--";
        if (val >= 0) std::swprintf(bdg, 16, L"%d%%", val);
        items.push_back({i18n::Utf8ToWide(d.alias[0] ? d.alias : d.name), bdg, false, visible_in_tray, true,
                         [this, dev_id, visible_in_tray]() {
                             pr_core_set_device_hidden(core_, dev_id.c_str(), visible_in_tray);
                             RefreshIcons();
                         }});
        ++shown;
    }
    if (shown > 0) items.push_back({L"", L"", true, false, false, nullptr});

    const wchar_t* style_badge = prefs.tray_style == PR_TRAY_CONCENTRIC ? i18n::Tr(i18n::StrKey::StyleConcentric)
                               : prefs.tray_style == PR_TRAY_DOT_RING ? i18n::Tr(i18n::StrKey::StyleDotRing)
                               : i18n::Tr(i18n::StrKey::StyleSegmented);
    items.push_back({i18n::Tr(i18n::StrKey::MenuTrayStyle), style_badge, false, false, true,
                     [this, prefs]() mutable {
                         prefs.tray_style = static_cast<PrTrayStyle>((static_cast<int>(prefs.tray_style) + 1) % 3);
                         pr_core_save_preferences(core_, &prefs);
                         RefreshIcons();
                     }});
    items.push_back({i18n::Tr(i18n::StrKey::MenuFullscreenDnd), L"", false, prefs.fullscreen_dnd, true,
                     [this, prefs]() mutable {
                         prefs.fullscreen_dnd = !prefs.fullscreen_dnd;
                         pr_core_save_preferences(core_, &prefs);
                     }});
    bool autostart = pr_core_get_autostart();
    items.push_back({i18n::Tr(i18n::StrKey::MenuAutoStart), L"", false, autostart, true,
                     [autostart]() {
                         wchar_t exe[MAX_PATH] = {};
                         GetModuleFileNameW(nullptr, exe, MAX_PATH);
                         pr_core_set_autostart(!autostart, i18n::WideToUtf8(exe).c_str());
                     }});
    items.push_back({i18n::Tr(i18n::StrKey::MenuLanguage),
                     i18n::CurrentLanguage() == i18n::Lang::ZhCN ? L"中文" : L"EN", false, false, true,
                     [this, prefs]() mutable {
                         const char* next = (i18n::CurrentLanguage() == i18n::Lang::ZhCN) ? "en-US" : "zh-CN";
                         std::strncpy(prefs.language, next, sizeof(prefs.language) - 1);
                         prefs.language[sizeof(prefs.language) - 1] = '\0';
                         pr_core_save_preferences(core_, &prefs);
                         i18n::SetCurrentLanguage(i18n::ResolveLanguage(prefs.language));
                         if (ipc_) ipc_->NotifySnapshotChanged();
                         RefreshIcons();
                     }});
    items.push_back({L"", L"", true, false, false, nullptr});
    items.push_back({i18n::Tr(i18n::StrKey::MenuSettings), L"", false, false, true,
                     [this, pt]() { if (ipc_) ipc_->ShowOrToggleUi("settings", "", pt, false); }});
    items.push_back({i18n::Tr(i18n::StrKey::MenuSupport), L"", false, false, true,
                     [this, pt]() { if (ipc_) ipc_->ShowOrToggleUi("support", "", pt, false); }});
    items.push_back({i18n::Tr(i18n::StrKey::MenuCheckUpdate), L"", false, false, true,
                     [this, pt]() { if (ipc_) ipc_->ShowOrToggleUi("updates", "", pt, false); }});
    items.push_back({L"", L"", true, false, false, nullptr});
    items.push_back({i18n::Tr(i18n::StrKey::MenuExit), L"", false, false, true,
                     [this]() { RequestExit(); }});

    menu_->Show(items, prefs.theme, pt);
}

bool TrayHost::CapturePreviewSuite(const std::wstring& out_dir, const std::string& lang_override) {
    if (!D2DResources::Instance().EnsureInitialized()) return false;
    CreateDirectoryW(out_dir.c_str(), nullptr);

    PrPreferences prefs{};
    pr_core_get_preferences(core_, &prefs);
    if (!lang_override.empty()) {
        std::strncpy(prefs.language, lang_override.c_str(), sizeof(prefs.language) - 1);
        prefs.language[sizeof(prefs.language) - 1] = '\0';
        pr_core_save_preferences(core_, &prefs);
    }
    i18n::SetCurrentLanguage(i18n::ResolveLanguage(prefs.language));

    auto all = QueryAllDevices(core_);
    auto tray = FilterTrayDevices(all);

    HoverCard hc;
    std::wstring suffix = (i18n::CurrentLanguage() == i18n::Lang::EnUS) ? L"-en.png" : L"-zh.png";
    return hc.CaptureToPng(tray, prefs, out_dir + L"\\hover" + suffix);
}

LRESULT CALLBACK TrayHost::WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    auto* self = reinterpret_cast<TrayHost*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        self = static_cast<TrayHost*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
    if (!self) return DefWindowProcW(hwnd, msg, wp, lp);

    if (msg == self->msg_taskbar_created_ && self->msg_taskbar_created_ != 0) {
        self->primary_added_ = false;
        for (auto& s : self->pinned_slots_) { if (s.hicon) DestroyIcon(s.hicon); }
        self->pinned_slots_.clear();
        self->RefreshIcons();
        return 0;
    }
    if (msg == self->msg_show_window_ && self->msg_show_window_ != 0) {
        self->ShowFlyoutFromWake();
        return 0;
    }

    switch (msg) {
        case kWmTrayIcon: {
            UINT uid = static_cast<UINT>(wp);
            UINT evt = static_cast<UINT>(lp);
            std::string pinned_dev_id;
            if (uid >= kPinnedIconBaseUid) {
                for (const auto& s : self->pinned_slots_) {
                    if (s.uid == uid) { pinned_dev_id = s.device_id; break; }
                }
            }
            if (evt == WM_MOUSEMOVE) {
                POINT pt{};
                GetCursorPos(&pt);
                self->ArmHover(pt, pinned_dev_id);
            } else if (evt == WM_LBUTTONUP) {
                self->HideHover();
                self->CancelIdleReclaim();
                SetForegroundWindow(hwnd);
                AllowSetForegroundWindow(ASFW_ANY);
                POINT pt{};
                GetCursorPos(&pt);
                if (self->ipc_) {
                    if (!pinned_dev_id.empty()) {
                        self->ipc_->ShowOrToggleUi("device", pinned_dev_id, pt, true);
                    } else {
                        self->ipc_->ShowOrToggleUi("devices", "", pt, true);
                    }
                }
            } else if (evt == WM_RBUTTONUP || evt == WM_CONTEXTMENU) {
                POINT pt{};
                GetCursorPos(&pt);
                self->ShowTrayContextMenu(pt);
            }
            return 0;
        }
        case kWmCoreSnapshot:
            self->RefreshIcons();
            if (self->ipc_) self->ipc_->NotifySnapshotChanged();
            return 0;
        case kWmCoreAlert: {
            std::unique_ptr<PrAlertEvent> evt(reinterpret_cast<PrAlertEvent*>(lp));
            if (evt) {
                const wchar_t* title = evt->is_full_charge
                                           ? i18n::Tr(i18n::StrKey::NotifFullTitle)
                                           : i18n::Tr(i18n::StrKey::NotifLowTitle);
                wchar_t body[192];
                std::swprintf(body, 192, L"%ls: %d%%", i18n::Utf8ToWide(evt->display_name).c_str(), evt->level);
                self->SendNotification(title, body);
            }
            return 0;
        }
        case kWmCoreUpdate:
            if (self->ipc_) self->ipc_->NotifySnapshotChanged();
            return 0;
        case kWmTestNotification:
            self->SendNotification(i18n::Tr(i18n::StrKey::NotifTestTitle), i18n::Tr(i18n::StrKey::NotifTestBody));
            return 0;
        case kWmQuitApp:
            self->RequestExit();
            return 0;
        case kWmUiHidden:
            self->ScheduleIdleReclaim(15000);
            return 0;
        case WM_DEVICECHANGE:
            if (wp == DBT_DEVICEARRIVAL || wp == DBT_DEVICEREMOVECOMPLETE || wp == DBT_DEVNODES_CHANGED) {
                pr_core_notify_device_change(self->core_);
            }
            return TRUE;
        case WM_POWERBROADCAST:
            if (wp == PBT_APMRESUMEAUTOMATIC || wp == PBT_APMRESUMESUSPEND) {
                pr_core_request_scan(self->core_, true);
            }
            return TRUE;
        case WM_WTSSESSION_CHANGE:
            if (wp == WTS_SESSION_LOCK) pr_core_set_session_locked(self->core_, true);
            else if (wp == WTS_SESSION_UNLOCK) pr_core_set_session_locked(self->core_, false);
            return 0;
        case WM_SETTINGCHANGE:
        case WM_DISPLAYCHANGE:
        case WM_DPICHANGED:
            self->RefreshIcons();
            if (self->ipc_) self->ipc_->NotifySnapshotChanged();
            return 0;
        case WM_TIMER:
            if (wp == kTimerHoverDelay) {
                KillTimer(hwnd, kTimerHoverDelay);
                if ((!self->menu_ || !self->menu_->IsOpen()) && (!self->ipc_ || !self->ipc_->IsUiVisible())) {
                    PrPreferences prefs{};
                    pr_core_get_preferences(self->core_, &prefs);
                    auto all = QueryAllDevices(self->core_);
                    std::vector<PrDevice> list;
                    if (!self->hover_device_id_.empty()) {
                        for (const auto& d : all) if (d.id == self->hover_device_id_) list.push_back(d);
                    } else {
                        list = FilterTrayDevices(all);
                    }
                    if (self->hover_) self->hover_->Show(list, prefs, self->hover_origin_);
                }
                return 0;
            }
            if (wp == kTimerHoverTrack) {
                POINT cur{};
                GetCursorPos(&cur);
                if (std::abs(cur.x - self->hover_origin_.x) > 22 || std::abs(cur.y - self->hover_origin_.y) > 22 ||
                    (self->menu_ && self->menu_->IsOpen()) || (self->ipc_ && self->ipc_->IsUiVisible())) {
                    self->HideHover();
                    self->ScheduleIdleReclaim(15000);
                }
                return 0;
            }
            if (wp == kTimerIdleReclaim) {
                KillTimer(hwnd, kTimerIdleReclaim);
                if ((!self->hover_ || !self->hover_->IsVisible()) &&
                    (!self->menu_ || !self->menu_->IsOpen())) {
                    if (self->hover_) self->hover_->DestroyResources();
                }
                return 0;
            }
            break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

} // namespace pr::ui
