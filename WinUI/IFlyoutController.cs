namespace BatteryDisplay;

internal sealed record CatalogStatsInfo(int BrandCount, int DeviceEntryCount, int OemPlatformCount, int CustomEntryCount);
internal sealed record LinkCandidateInfo(string Id, string Label, bool IsLinked, bool IsSuggested);

internal interface IFlyoutController
{
    bool IsIpcMode { get; }
    string AppVersion { get; }
    Preferences Preferences { get; }
    List<Peripheral> Devices { get; }
    List<Peripheral> PresentedDevices { get; }
    List<Peripheral> ManagedDevices { get; }
    List<Peripheral> TrayDevices { get; }
    List<ProviderState> Providers { get; }
    List<BatteryJournalDevice> JournalDevices { get; }
    CatalogStatsInfo? CatalogStats { get; }
    bool Refreshing { get; }
    string? Error { get; }
    bool CheckingUpdates { get; }
    bool InstallingUpdate { get; }
    UpdateResult? Update { get; }
    string UpdateStatus { get; }
    int UpdateProgressPercent { get; }
    bool IsAutoStartEnabled { get; }
    (int X, int Y)? AnchorOverride { get; }

    void Refresh();
    void NotifyDeviceChanged();
    void Save();
    void SetStartup(bool enabled);
    void SetLowBatteryAlerts(bool enabled);
    void SetLowBatteryThreshold(int threshold);
    void SetFullChargeAlerts(bool enabled);
    void SetFullscreenDnd(bool enabled);
    void SetLanguage(string language);
    string TestBatteryNotification();
    void ToggleDevice(string id, bool visible);
    void SetDevicePinned(string id, bool pinned);
    bool SetDeviceAlias(string id, string? alias);
    bool SetDeviceIcon(string id, string iconCode);
    bool SetDeviceThreshold(string id, int threshold);
    void SetOrder(IEnumerable<string> ids);
    void MoveDevice(string id, int direction);
    List<BatterySample> MergedSamplesFor(string canonicalId);
    List<LinkCandidateInfo> LinkCandidatesFor(string canonicalId);
    List<(string Id, string Label)> LinkableDevicesFor(string canonicalId);
    string DescribeDeviceId(string id);
    bool LinkDevice(string secondaryId, string primaryId);
    bool UnlinkDevice(string secondaryId);
    void ShowSettings();
    void ShowDeviceManagement();
    void CheckForUpdates();
    void InstallAvailableUpdate();
    void CancelUpdate();
    void ExportDiagnostics();
    void ClearDiagnostics();
    void OnFlyoutHidden();
    void Quit();
}
