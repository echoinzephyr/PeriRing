namespace BatteryDisplay;

internal sealed record ProviderState(string Name, string Coverage, string Verification, int DeviceCount = 0, string? Warning = null);

internal sealed record UpdateResult(bool Success, bool Available, string Message, string? LatestVersion = null, Uri? ReleasePage = null);

internal sealed record BatterySample(DateTimeOffset Time, int Percent, int? VendorPercent, bool Charging, bool StartsSegment)
{
    public int Level(bool preferVendor) => preferVendor ? VendorPercent ?? Percent : Percent;
}

internal sealed record BatteryJournalDevice(string Id, string Name, string Transport, List<BatterySample> Samples);

internal sealed record BatteryStats(DateTimeOffset? LastChargedAt, double? DischargeRatePerHour, TimeSpan? EstimatedRemaining, int SampleCount);

internal static class BatteryJournal
{
    public static readonly TimeSpan Retention = TimeSpan.FromDays(7);

    public static BatteryStats Summarize(IReadOnlyList<BatterySample> samples, bool preferVendor)
    {
        if (samples.Count == 0) return new(null, null, null, 0);
        DateTimeOffset? lastCharged = null;
        double dischargeHours = 0;
        double dischargeDrop = 0;
        for (int i = 0; i < samples.Count; i++)
        {
            var current = samples[i];
            int currentLevel = current.Level(preferVendor);
            if (current.Charging || currentLevel == 100) lastCharged = current.Time;
            if (i == 0 || current.StartsSegment) continue;
            var previous = samples[i - 1];
            if (previous.Charging || current.Charging) continue;
            double hours = (current.Time - previous.Time).TotalHours;
            int drop = previous.Level(preferVendor) - currentLevel;
            if (hours > 0 && drop >= 0)
            {
                dischargeHours += hours;
                dischargeDrop += drop;
            }
        }
        double? rate = dischargeHours >= 1.0 && dischargeDrop >= 2 ? dischargeDrop / dischargeHours : null;
        var latest = samples[^1];
        int latestLevel = latest.Level(preferVendor);
        TimeSpan? remaining = rate is > 0.05 && !latest.Charging && latestLevel > 0
            ? TimeSpan.FromHours(Math.Min(720, latestLevel / rate.Value))
            : null;
        return new(lastCharged, rate, remaining, samples.Count);
    }
}

internal static class UpdateService
{
    public const string Repository = "https://github.com/echoinzephyr/PeriRing";
}

internal sealed record Peripheral(string Id, string Name, bool Connected, int? Battery, string Source, string Transport = "蓝牙", bool Charging = false,
    int? Gauge = null, string? LevelDescription = null, string? Note = null, int? VendorDisplay = null, bool UseVendorDisplay = false,
    string? ConnectionId = null, bool ReceiverPresent = false, bool IsCached = false, DateTimeOffset? BatteryUpdatedAt = null, string? Alias = null,
    int? SecondaryBattery = null, int? CaseBattery = null, bool PinnedToTaskbar = false, string AutoIcon = "auto", string CustomIcon = "auto",
    int CustomLowThreshold = 0, bool SupportsAliasOverride = true)
{
    public string DisplayName => Alias ?? (Name.StartsWith("迈从 · ", StringComparison.Ordinal) ? Name[5..] : Name);
    public static bool SupportsAlias(string id) => !id.StartsWith("xinput:", StringComparison.Ordinal);
    public bool IsPresent => Connected || IsCached && ReceiverPresent;
    public bool CanShow => IsPresent && (Battery.HasValue || Gauge.HasValue || Charging);
    public int? DisplayBattery => UseVendorDisplay ? VendorDisplay ?? Battery : Battery;
    public int? GaugeValue => DisplayBattery ?? Gauge;
    public string State => IsCached ? "休眠中 / 显示上次电量" + (BatteryUpdatedAt is DateTimeOffset time ? $"（{time:MM-dd HH:mm}）" : "")
        : Note ?? (!Connected ? Battery.HasValue ? "已断开 / 上次读数" : "已断开 / 暂无数据"
        : Battery.HasValue ? Charging ? "正在充电" : "已连接" : "已连接 / 未上报电量");
    public string Level => LevelDescription ?? (DisplayBattery.HasValue ? $"{DisplayBattery}%" : "—");
    public string TooltipLevel => Level + (IsCached ? "（上次）" : "");
}

internal sealed class Preferences
{
    public const int DefaultLowBatteryThreshold = 20;
    public const int MaxAliasLength = 40;
    internal static readonly int[] LowBatteryThresholds = [10, 15, 20, 25, 30, 35, 40, 45, 50];
    internal static readonly string[] TrayIconStyles = ["Segmented", "Concentric", "DotRing"];

    public HashSet<string> HiddenDevices { get; set; } = [];
    public bool LowBatteryAlerts { get; set; } = true;
    public int LowBatteryThreshold { get; set; } = DefaultLowBatteryThreshold;
    public bool FullChargeAlerts { get; set; }
    public bool FullscreenDnd { get; set; } = true;
    public string Language { get; set; } = "auto";
    public Dictionary<string, string> DeviceAliases { get; set; } = new(StringComparer.Ordinal);
    public Dictionary<string, string> DeviceLinks { get; set; } = new(StringComparer.Ordinal);
    public bool RingIcons { get; set; } = true;
    public string TrayIconStyle { get; set; } = "";
    public bool ConcentricColorRings { get; set; }
    public string EffectiveTrayIconStyle => NormalizeTrayIconStyle(TrayIconStyle, RingIcons);

    internal static string NormalizeTrayIconStyle(string? style, bool ringIcons) => style switch
    {
        "Segmented" or "Concentric" or "DotRing" => style,
        "Number" => "DotRing",
        _ => ringIcons ? "Segmented" : "DotRing"
    };

    public void SetTrayIconStyle(string style)
    {
        TrayIconStyle = NormalizeTrayIconStyle(style, true);
        RingIcons = TrayIconStyle != "DotRing";
    }

    public bool PreferVendorDisplay { get; set; } = true;
    public string Theme { get; set; } = "System";
    public List<string> DeviceOrder { get; set; } = [];
    public double PopupWidth { get; set; } = 450;
    public double PopupHeight { get; set; }
    public int RefreshSeconds { get; set; } = 60;
    public bool AutomaticUpdates { get; set; } = true;
    public bool DebugMode { get; set; }

    public static string? NormalizeAlias(string? value)
    {
        string? alias = value?.Trim();
        return !string.IsNullOrEmpty(alias) && alias.Length <= MaxAliasLength && !alias.Any(char.IsControl) ? alias : null;
    }

    public string ResolveCanonicalId(string id)
    {
        if (DeviceLinks.Count == 0) return id;
        string current = id;
        var visited = new HashSet<string>(StringComparer.Ordinal) { current };
        while (DeviceLinks.TryGetValue(current, out var next) && visited.Add(next))
            current = next;
        return current;
    }

    public List<string> LinkedIdsFor(string canonicalId)
    {
        string root = ResolveCanonicalId(canonicalId);
        var ids = new List<string> { root };
        foreach (var (secondary, _) in DeviceLinks)
            if (ResolveCanonicalId(secondary) == root && !ids.Contains(secondary, StringComparer.Ordinal))
                ids.Add(secondary);
        return ids;
    }

    public bool IsLow(int? level) => level is int value && value <= LowBatteryThreshold;

    public void Save() { }
}
