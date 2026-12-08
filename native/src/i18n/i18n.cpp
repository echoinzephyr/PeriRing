#include "i18n/i18n.h"

#include <windows.h>
#include <cstdio>
#include <cstring>

namespace pr::i18n {

namespace {
Lang g_lang = Lang::ZhCN;
} // namespace

Lang ResolveLanguage(const char* pref_lang) {
    if (pref_lang) {
        if (std::strcmp(pref_lang, "zh-CN") == 0) return Lang::ZhCN;
        if (std::strcmp(pref_lang, "en-US") == 0) return Lang::EnUS;
    }
    LANGID id = GetUserDefaultUILanguage();
    if (PRIMARYLANGID(id) == LANG_CHINESE) return Lang::ZhCN;
    return Lang::EnUS;
}

void SetCurrentLanguage(Lang lang) { g_lang = lang; }
Lang CurrentLanguage() { return g_lang; }

std::wstring Utf8ToWide(std::string_view utf8) {
    if (utf8.empty()) return {};
    int len = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    if (len <= 0) return {};
    std::wstring out(static_cast<size_t>(len), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), out.data(), len);
    return out;
}

std::string WideToUtf8(std::wstring_view wide) {
    if (wide.empty()) return {};
    int len = WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), nullptr, 0, nullptr, nullptr);
    if (len <= 0) return {};
    std::string out(static_cast<size_t>(len), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), out.data(), len, nullptr, nullptr);
    return out;
}

std::wstring FormatInt(const wchar_t* fmt, int value) {
    wchar_t buf[256];
    std::swprintf(buf, 256, fmt, value);
    return buf;
}

const wchar_t* Tr(StrKey key) {
    bool zh = (g_lang == Lang::ZhCN);
    switch (key) {
        case StrKey::AppName: return zh ? L"环电 PeriRing" : L"PeriRing";
        case StrKey::DevicesTitle: return zh ? L"外设电量" : L"Peripherals";
        case StrKey::SettingsTitle: return zh ? L"设置" : L"Settings";
        case StrKey::DeviceOrderTitle: return zh ? L"设备开关与排序" : L"Visibility & Order";
        case StrKey::SupportTitle: return zh ? L"支持设备与协议" : L"Supported Devices";
        case StrKey::DiagnosticsTitle: return zh ? L"诊断与日志" : L"Diagnostics & Logs";
        case StrKey::UpdatesTitle: return zh ? L"检查更新" : L"Updates";
        case StrKey::DeviceDetailTitle: return zh ? L"设备详情" : L"Device Details";

        case StrKey::ConnectedSection: return zh ? L"已连接" : L"Connected";
        case StrKey::CachedCountSuffix: return zh ? L"上次读数" : L"Cached";
        case StrKey::OfflineSection: return zh ? L"未连接或暂未取得电量" : L"Offline or No Reading";
        case StrKey::EmptyTitle: return zh ? L"连接外设后，电量会显示在这里" : L"Connect a wireless peripheral to view battery";
        case StrKey::EmptySearching: return zh ? L"正在扫描无线外设..." : L"Scanning wireless peripherals...";
        case StrKey::EmptySubtitle: return zh ? L"支持 2.4G / 星闪 / 蓝牙 / 手柄" : L"Supports 2.4G / NearLink / Bluetooth / Controllers";
        case StrKey::OpenBluetoothSettings: return zh ? L"打开系统蓝牙设置" : L"Open Windows Bluetooth Settings";
        case StrKey::NoOnlineDevicesHover: return zh ? L"暂未取得在线设备电量" : L"No active peripheral battery readings";

        case StrKey::RefreshTooltip: return zh ? L"刷新电量" : L"Refresh";
        case StrKey::PinFlyoutTooltip: return zh ? L"固定窗口" : L"Keep Open";
        case StrKey::SettingsTooltip: return zh ? L"设置" : L"Settings";
        case StrKey::ExitTooltip: return zh ? L"退出" : L"Exit";
        case StrKey::BackTooltip: return zh ? L"返回" : L"Back";
        case StrKey::PinToTaskbarTooltip: return zh ? L"固定到任务栏" : L"Pin to Taskbar";
        case StrKey::UnpinFromTaskbarTooltip: return zh ? L"取消固定到任务栏" : L"Unpin from Taskbar";
        case StrKey::PinnedBadge: return zh ? L"已固定" : L"Pinned";

        case StrKey::StateCharging: return zh ? L"正在充电" : L"Charging";
        case StrKey::StateConnected: return zh ? L"已连接" : L"Connected";
        case StrKey::StateConnectedNoBattery: return zh ? L"已连接 / 未上报电量" : L"Connected / No Battery";
        case StrKey::StateCachedSleep: return zh ? L"休眠中 / 显示上次电量" : L"Sleeping / Last Reading";
        case StrKey::StateOfflineCached: return zh ? L"已断开 / 上次读数" : L"Offline / Last Reading";
        case StrKey::StateOfflineNoData: return zh ? L"已断开 / 暂无数据" : L"Offline / No Data";
        case StrKey::StateEstimated: return zh ? L"估算电量" : L"Estimated";
        case StrKey::TooltipLastSuffix: return zh ? L" (上次)" : L" (cached)";

        case StrKey::TransportBluetooth: return zh ? L"蓝牙" : L"Bluetooth";
        case StrKey::TransportUsb24G: return L"2.4G";
        case StrKey::TransportUsbWired: return L"USB";
        case StrKey::TransportNearLink: return zh ? L"星闪" : L"NearLink";
        case StrKey::TransportController: return zh ? L"手柄" : L"Controller";
        case StrKey::TransportUnknown: return zh ? L"无线" : L"Wireless";

        case StrKey::IconAuto: return zh ? L"自动" : L"Auto";
        case StrKey::IconMouse: return zh ? L"鼠标" : L"Mouse";
        case StrKey::IconKeyboard: return zh ? L"键盘" : L"Keyboard";
        case StrKey::IconHeadset: return zh ? L"头戴耳机" : L"Headset";
        case StrKey::IconEarbuds: return zh ? L"入耳耳机" : L"Earbuds";
        case StrKey::IconController: return zh ? L"手柄" : L"Controller";
        case StrKey::IconStylus: return zh ? L"触控笔" : L"Stylus";
        case StrKey::IconSpeaker: return zh ? L"音箱" : L"Speaker";
        case StrKey::IconGeneric: return zh ? L"通用" : L"Device";

        case StrKey::DetailAliasLabel: return zh ? L"设备别名" : L"Device Alias";
        case StrKey::DetailAliasPlaceholder: return zh ? L"输入自定义名称" : L"Enter custom name";
        case StrKey::DetailSaveAlias: return zh ? L"保存" : L"Save";
        case StrKey::DetailResetAlias: return zh ? L"恢复原名" : L"Reset";
        case StrKey::DetailIconLabel: return zh ? L"设备图标" : L"Device Icon";
        case StrKey::DetailThresholdLabel: return zh ? L"独立低电量阈值" : L"Custom Low Alert";
        case StrKey::DetailThresholdInherit: return zh ? L"跟随全局" : L"Global";
        case StrKey::DetailPinTaskbar: return zh ? L"独立固定到任务栏（直显数字）" : L"Pin to Taskbar (Show Numeric %)";
        case StrKey::DetailShowInRing: return zh ? L"在聚合圆环中显示" : L"Show in Aggregated Ring";
        case StrKey::DetailMultiModeTitle: return zh ? L"多模设备关联" : L"Multi-Mode Linking";
        case StrKey::DetailLinkAction: return zh ? L"关联" : L"Link";
        case StrKey::DetailUnlinkAction: return zh ? L"解除" : L"Unlink";
        case StrKey::DetailSuggestedBadge: return zh ? L"推荐" : L"Suggested";
        case StrKey::DetailHistoryTitle: return zh ? L"电量趋势" : L"Battery Trend";
        case StrKey::DetailWindow24h: return zh ? L"24 小时" : L"24 Hours";
        case StrKey::DetailWindow7d: return zh ? L"7 天" : L"7 Days";
        case StrKey::DetailNoHistory: return zh ? L"暂无足够的电量采样记录" : L"Not enough battery samples yet";
        case StrKey::DetailLastCharged: return zh ? L"上次充电" : L"Last Charged";
        case StrKey::DetailDrainRate: return zh ? L"平均耗电" : L"Drain Rate";
        case StrKey::DetailEstEndurance: return zh ? L"保守续航" : L"Est. Remaining";
        case StrKey::DetailRecentRecords: return zh ? L"最近记录" : L"Recent Readings";
        case StrKey::DetailEarbudsLRC: return zh ? L"左 %d%% / 右 %d%% / 仓 %d%%" : L"L %d%% / R %d%% / Case %d%%";

        case StrKey::OrderHint: return zh ? L"控制聚合圆环优先级，也可直接固定单台设备到任务栏" : L"Control ring priority or pin individual devices to the taskbar";
        case StrKey::OrderHistorySection: return zh ? L"有历史记录的离线设备" : L"Offline Devices with History";
        case StrKey::OrderMoveUp: return zh ? L"上移" : L"Up";
        case StrKey::OrderMoveDown: return zh ? L"下移" : L"Down";
        case StrKey::OrderPinShort: return zh ? L"固定" : L"Pin";

        case StrKey::SecTrayDisplay: return zh ? L"托盘与显示" : L"Tray & Display";
        case StrKey::SecGeneral: return zh ? L"常规" : L"General";
        case StrKey::SecAlerts: return zh ? L"提醒与免打扰" : L"Alerts & Focus";
        case StrKey::SecSupportDiag: return zh ? L"支持与诊断" : L"Support & Diagnostics";

        case StrKey::TrayStyleLabel: return zh ? L"主托盘图标样式" : L"Primary Tray Icon Style";
        case StrKey::StyleSegmented: return zh ? L"分段圆环" : L"Segmented";
        case StrKey::StyleConcentric: return zh ? L"同心圆环" : L"Concentric";
        case StrKey::StyleDotRing: return zh ? L"环形点阵" : L"Dot Ring";
        case StrKey::ConcentricColorLabel: return zh ? L"同心圆环分色" : L"Color-Coded Concentric Rings";
        case StrKey::VendorDisplayLabel: return zh ? L"与官方驱动电量分档一致" : L"Match Official Driver Binning";
        case StrKey::DeviceOrderEntry: return zh ? L"设备开关与排序" : L"Device Visibility & Order";

        case StrKey::ThemeLabel: return zh ? L"外观主题" : L"Appearance";
        case StrKey::ThemeSystem: return zh ? L"跟随系统" : L"System";
        case StrKey::ThemeLight: return zh ? L"浅色" : L"Light";
        case StrKey::ThemeDark: return zh ? L"深色" : L"Dark";
        case StrKey::LanguageLabel: return zh ? L"界面语言" : L"Language";
        case StrKey::LangAuto: return zh ? L"自动" : L"Auto";
        case StrKey::LangZhCN: return L"简体中文";
        case StrKey::LangEnUS: return L"English";
        case StrKey::AutoStartLabel: return zh ? L"开机自启" : L"Launch at Startup";
        case StrKey::RefreshIntervalLabel: return zh ? L"后台刷新间隔" : L"Polling Interval";
        case StrKey::Interval15s: return zh ? L"15 秒" : L"15s";
        case StrKey::Interval30s: return zh ? L"30 秒" : L"30s";
        case StrKey::Interval1m: return zh ? L"1 分钟" : L"1m";
        case StrKey::Interval5m: return zh ? L"5 分钟" : L"5m";

        case StrKey::LowAlertLabel: return zh ? L"低电量提醒" : L"Low Battery Alerts";
        case StrKey::LowThresholdLabel: return zh ? L"低电量阈值" : L"Low Battery Threshold";
        case StrKey::FullChargeAlertLabel: return zh ? L"充满电提醒 (100%)" : L"Full Charge Alert (100%)";
        case StrKey::FullscreenDndLabel: return zh ? L"全屏游戏免打扰" : L"Fullscreen Game DND";
        case StrKey::TestNotificationBtn: return zh ? L"发送测试通知" : L"Send Test Notification";

        case StrKey::SupportEntry: return zh ? L"支持设备与协议" : L"Supported Devices & Protocols";
        case StrKey::CatalogSummaryFmt: return zh ? L"已内置 %d+ 品牌 / %d 条规则 / %d 大公模平台" : L"%d+ Brands / %d Rules / %d OEM Platforms";
        case StrKey::DiagnosticsEntry: return zh ? L"诊断与日志" : L"Diagnostics & Logs";
        case StrKey::DebugModeLabel: return zh ? L"Debug 采集模式" : L"Debug Logging";
        case StrKey::ExportDiagnosticsBtn: return zh ? L"导出脱敏诊断包" : L"Export Sanitized Diagnostics";
        case StrKey::CleanupDiagnosticsBtn: return zh ? L"清理诊断数据" : L"Clean Diagnostic Data";
        case StrKey::UpdatesEntry: return zh ? L"检查更新" : L"Check for Updates";
        case StrKey::AutoUpdateLabel: return zh ? L"自动后台检查更新" : L"Automatic Update Check";
        case StrKey::CheckUpdateBtn: return zh ? L"立即检查" : L"Check Now";
        case StrKey::InstallUpdateBtn: return zh ? L"下载并更新" : L"Download & Install";
        case StrKey::CancelUpdateBtn: return zh ? L"取消" : L"Cancel";
        case StrKey::UpdateUpToDate: return zh ? L"当前已是最新版本" : L"You are up to date";
        case StrKey::UpdateChecking: return zh ? L"正在检查更新..." : L"Checking for updates...";
        case StrKey::UpdateAvailableFmt: return zh ? L"发现新版本 v%ls" : L"Update available: v%ls";

        case StrKey::MenuRefresh: return zh ? L"刷新电量" : L"Refresh Now";
        case StrKey::MenuDevices: return zh ? L"显示的设备" : L"Devices";
        case StrKey::MenuOrder: return zh ? L"设备开关与排序..." : L"Visibility & Order...";
        case StrKey::MenuPinDevice: return zh ? L"固定到任务栏" : L"Pin to Taskbar";
        case StrKey::MenuAutoStart: return zh ? L"开机自启" : L"Launch at Startup";
        case StrKey::MenuTrayStyle: return zh ? L"托盘图标样式" : L"Tray Icon Style";
        case StrKey::MenuConcentricColor: return zh ? L"同心圆环分色" : L"Color-Coded Rings";
        case StrKey::MenuVendorDisplay: return zh ? L"与官方驱动一致" : L"Match Vendor Display";
        case StrKey::MenuLowAlerts: return zh ? L"低电量提醒" : L"Low Battery Alerts";
        case StrKey::MenuFullscreenDnd: return zh ? L"全屏游戏免打扰" : L"Fullscreen Game DND";
        case StrKey::MenuTheme: return zh ? L"外观主题" : L"Theme";
        case StrKey::MenuLanguage: return zh ? L"语言" : L"Language";
        case StrKey::MenuSettings: return zh ? L"更多设置..." : L"Settings...";
        case StrKey::MenuSupport: return zh ? L"支持设备..." : L"Supported Devices...";
        case StrKey::MenuCheckUpdate: return zh ? L"检查更新..." : L"Check for Updates...";
        case StrKey::MenuExit: return zh ? L"退出 PeriRing" : L"Exit PeriRing";

        case StrKey::NotifLowTitle: return zh ? L"外设电量偏低" : L"Low Peripheral Battery";
        case StrKey::NotifFullTitle: return zh ? L"外设已充满电" : L"Peripheral Fully Charged";
        case StrKey::NotifTestTitle: return zh ? L"环电 PeriRing 通知测试" : L"PeriRing Notification Test";
        case StrKey::NotifTestBody: return zh ? L"系统通知工作正常" : L"Windows notifications are working properly";
        case StrKey::ExportSuccessFmt: return zh ? L"诊断包已导出" : L"Diagnostics exported";
    }
    return L"";
}

} // namespace pr::i18n
