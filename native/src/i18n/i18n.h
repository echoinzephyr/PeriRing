#pragma once

#include <string>
#include <string_view>

namespace pr::i18n {

enum class Lang {
    ZhCN = 0,
    EnUS = 1
};

enum class StrKey {
    AppName,
    DevicesTitle,
    SettingsTitle,
    DeviceOrderTitle,
    SupportTitle,
    DiagnosticsTitle,
    UpdatesTitle,
    DeviceDetailTitle,

    ConnectedSection,
    CachedCountSuffix,
    OfflineSection,
    EmptyTitle,
    EmptySearching,
    EmptySubtitle,
    OpenBluetoothSettings,
    NoOnlineDevicesHover,

    RefreshTooltip,
    PinFlyoutTooltip,
    SettingsTooltip,
    ExitTooltip,
    BackTooltip,
    PinToTaskbarTooltip,
    UnpinFromTaskbarTooltip,
    PinnedBadge,

    StateCharging,
    StateConnected,
    StateConnectedNoBattery,
    StateCachedSleep,
    StateOfflineCached,
    StateOfflineNoData,
    StateEstimated,
    TooltipLastSuffix,

    TransportBluetooth,
    TransportUsb24G,
    TransportUsbWired,
    TransportNearLink,
    TransportController,
    TransportUnknown,

    IconAuto,
    IconMouse,
    IconKeyboard,
    IconHeadset,
    IconEarbuds,
    IconController,
    IconStylus,
    IconSpeaker,
    IconGeneric,

    DetailAliasLabel,
    DetailAliasPlaceholder,
    DetailSaveAlias,
    DetailResetAlias,
    DetailIconLabel,
    DetailThresholdLabel,
    DetailThresholdInherit,
    DetailPinTaskbar,
    DetailShowInRing,
    DetailMultiModeTitle,
    DetailLinkAction,
    DetailUnlinkAction,
    DetailSuggestedBadge,
    DetailHistoryTitle,
    DetailWindow24h,
    DetailWindow7d,
    DetailNoHistory,
    DetailLastCharged,
    DetailDrainRate,
    DetailEstEndurance,
    DetailRecentRecords,
    DetailEarbudsLRC,

    OrderHint,
    OrderHistorySection,
    OrderMoveUp,
    OrderMoveDown,
    OrderPinShort,

    SecTrayDisplay,
    SecGeneral,
    SecAlerts,
    SecSupportDiag,

    TrayStyleLabel,
    StyleSegmented,
    StyleConcentric,
    StyleDotRing,
    ConcentricColorLabel,
    VendorDisplayLabel,
    DeviceOrderEntry,

    ThemeLabel,
    ThemeSystem,
    ThemeLight,
    ThemeDark,
    LanguageLabel,
    LangAuto,
    LangZhCN,
    LangEnUS,
    AutoStartLabel,
    RefreshIntervalLabel,
    Interval15s,
    Interval30s,
    Interval1m,
    Interval5m,

    LowAlertLabel,
    LowThresholdLabel,
    FullChargeAlertLabel,
    FullscreenDndLabel,
    TestNotificationBtn,

    SupportEntry,
    CatalogSummaryFmt,
    DiagnosticsEntry,
    DebugModeLabel,
    ExportDiagnosticsBtn,
    CleanupDiagnosticsBtn,
    UpdatesEntry,
    AutoUpdateLabel,
    CheckUpdateBtn,
    InstallUpdateBtn,
    CancelUpdateBtn,
    UpdateUpToDate,
    UpdateChecking,
    UpdateAvailableFmt,

    MenuRefresh,
    MenuDevices,
    MenuOrder,
    MenuPinDevice,
    MenuAutoStart,
    MenuTrayStyle,
    MenuConcentricColor,
    MenuVendorDisplay,
    MenuLowAlerts,
    MenuFullscreenDnd,
    MenuTheme,
    MenuLanguage,
    MenuSettings,
    MenuSupport,
    MenuCheckUpdate,
    MenuExit,

    NotifLowTitle,
    NotifFullTitle,
    NotifTestTitle,
    NotifTestBody,
    ExportSuccessFmt
};

Lang ResolveLanguage(const char* pref_lang);
void SetCurrentLanguage(Lang lang);
Lang CurrentLanguage();

const wchar_t* Tr(StrKey key);
std::wstring Utf8ToWide(std::string_view utf8);
std::string WideToUtf8(std::wstring_view wide);
std::wstring FormatInt(const wchar_t* fmt, int value);

} // namespace pr::i18n
