using System.Buffers.Binary;
using System.Collections.Concurrent;
using System.IO.Pipes;
using System.Text;
using System.Text.Json;
using Microsoft.UI.Dispatching;
using Microsoft.UI.Xaml;

namespace BatteryDisplay;

internal sealed class IpcFlyoutController : IFlyoutController, IDisposable
{
    private readonly DispatcherQueue dispatcher = DispatcherQueue.GetForCurrentThread();
    private readonly string pipeName;
    private readonly string authToken;
    private readonly int idleExitSeconds;
    private readonly SemaphoreSlim writeLock = new(1, 1);
    private readonly ConcurrentDictionary<long, TaskCompletionSource<(bool Ok, JsonElement Data)>> pending = new();
    private readonly Dictionary<string, (List<BatterySample> Samples, DateTimeOffset FetchedAt)> historyCache = new(StringComparer.Ordinal);
    private readonly Dictionary<string, (List<LinkCandidateInfo> Items, DateTimeOffset FetchedAt)> linkCache = new(StringComparer.Ordinal);
    private readonly CancellationTokenSource lifetime = new();
    private readonly DispatcherQueueTimer? idleExitTimer;

    private NamedPipeClientStream? pipe;
    private FlyoutWindow? window;
    private long nextId = 1;
    private bool quitting;
    private bool disposed;

    public bool IsIpcMode => true;
    public string AppVersion { get; private set; } = "2.0.0";
    public Preferences Preferences { get; } = new();
    public List<Peripheral> Devices { get; private set; } = [];
    public List<Peripheral> PresentedDevices => Devices;
    public List<Peripheral> ManagedDevices => Devices.Where(d => d.Battery.HasValue || d.Gauge.HasValue || d.Charging || d.IsPresent).ToList();
    public List<Peripheral> TrayDevices => Devices.Where(d => d.CanShow && !Preferences.HiddenDevices.Contains(d.Id)).ToList();
    public List<ProviderState> Providers { get; private set; } = [];
    public List<BatteryJournalDevice> JournalDevices { get; private set; } = [];
    public CatalogStatsInfo? CatalogStats { get; private set; }
    public bool Refreshing { get; private set; }
    public string? Error { get; private set; }
    public bool CheckingUpdates { get; private set; }
    public bool InstallingUpdate { get; private set; }
    public UpdateResult? Update { get; private set; }
    public string UpdateStatus { get; private set; } = "";
    public int UpdateProgressPercent { get; private set; }
    public bool IsAutoStartEnabled { get; private set; }
    public (int X, int Y)? AnchorOverride { get; private set; }

    public IpcFlyoutController(string pipeName, string authToken, (int X, int Y)? anchor, int idleExitSeconds = 0)
    {
        this.pipeName = StripPipePrefix(pipeName);
        this.authToken = authToken;
        AnchorOverride = anchor;
        this.idleExitSeconds = Math.Max(0, idleExitSeconds);
        if (this.idleExitSeconds > 0)
        {
            idleExitTimer = dispatcher.CreateTimer();
            idleExitTimer.Interval = TimeSpan.FromSeconds(this.idleExitSeconds);
            idleExitTimer.IsRepeating = false;
            idleExitTimer.Tick += (_, _) => ExitUiProcess();
        }
    }

    private static string StripPipePrefix(string fullPipe)
    {
        const string prefix = @"\\.\pipe\";
        return fullPipe.StartsWith(prefix, StringComparison.OrdinalIgnoreCase)
            ? fullPipe[prefix.Length..]
            : fullPipe;
    }

    public bool ConnectAndStart(string initialPage, string? initialDeviceId)
    {
        try
        {
            pipe = new NamedPipeClientStream(".", pipeName, PipeDirection.InOut, PipeOptions.Asynchronous);
            pipe.Connect(4000);
        }
        catch
        {
            return false;
        }

        _ = Task.Run(() => ReadLoopAsync(lifetime.Token));

        var auth = SendCommandSync("auth", new Dictionary<string, object?> { ["token"] = authToken }, 4000);
        if (!auth.Ok) return false;
        ApplySnapshotElement(auth.Data);

        window = new FlyoutWindow(this);
        NavigateAndShow(initialPage, initialDeviceId, AnchorOverride);
        return true;
    }

    private void NavigateAndShow(string? page, string? deviceId, (int X, int Y)? anchor)
    {
        idleExitTimer?.Stop();
        if (anchor.HasValue) AnchorOverride = anchor;
        if (window is null) return;

        switch ((page ?? "devices").ToLowerInvariant())
        {
            case "settings": window.ShowSettings(); break;
            case "manage": window.ShowDeviceManagement(); break;
            case "support": window.ShowSupport(); break;
            case "updates": window.ShowUpdates(); break;
            case "diagnostics": window.ShowDiagnosticsPage(); break;
            case "device" when !string.IsNullOrWhiteSpace(deviceId):
                window.ShowDeviceDetail(deviceId);
                break;
            default: window.ShowDevices(); break;
        }
        window.ShowFlyout();
    }

    private async Task ReadLoopAsync(CancellationToken ct)
    {
        var lenBuf = new byte[4];
        try
        {
            while (!ct.IsCancellationRequested && pipe is { IsConnected: true })
            {
                if (!await ReadExactAsync(pipe, lenBuf, ct)) break;
                uint len = BinaryPrimitives.ReadUInt32LittleEndian(lenBuf);
                if (len == 0 || len > 4 * 1024 * 1024) break;
                var payload = new byte[len];
                if (!await ReadExactAsync(pipe, payload, ct)) break;
                HandleIncomingMessage(Encoding.UTF8.GetString(payload));
            }
        }
        catch (OperationCanceledException) { }
        catch (IOException) { }
        catch (ObjectDisposedException) { }
        finally
        {
            foreach (var kv in pending)
                kv.Value.TrySetResult((false, default));
            pending.Clear();
            if (!quitting)
                dispatcher.TryEnqueue(ExitUiProcess);
        }
    }

    private static async Task<bool> ReadExactAsync(Stream stream, byte[] buffer, CancellationToken ct)
    {
        int offset = 0;
        while (offset < buffer.Length)
        {
            int read = await stream.ReadAsync(buffer.AsMemory(offset, buffer.Length - offset), ct);
            if (read == 0) return false;
            offset += read;
        }
        return true;
    }

    private void HandleIncomingMessage(string json)
    {
        using var doc = JsonDocument.Parse(json);
        var root = doc.RootElement;
        string type = root.TryGetProperty("type", out var t) ? t.GetString() ?? "" : "";
        if (type == "response")
        {
            long id = root.TryGetProperty("id", out var idEl) ? idEl.GetInt64() : 0;
            bool ok = root.TryGetProperty("ok", out var okEl) && okEl.GetBoolean();
            JsonElement data = root.TryGetProperty("data", out var dEl) ? dEl.Clone() : default;
            if (pending.TryRemove(id, out var tcs))
                tcs.TrySetResult((ok, data));
            return;
        }
        if (type == "event")
        {
            string ev = root.TryGetProperty("event", out var evEl) ? evEl.GetString() ?? "" : "";
            if (ev == "snapshot_changed" && root.TryGetProperty("snapshot", out var snapEl))
            {
                var clone = snapEl.Clone();
                dispatcher.TryEnqueue(() =>
                {
                    if (quitting) return;
                    ApplySnapshotElement(clone);
                    historyCache.Clear();
                    linkCache.Clear();
                    window?.UpdateView();
                });
            }
            else if (ev == "navigate")
            {
                string page = root.TryGetProperty("page", out var pEl) ? pEl.GetString() ?? "devices" : "devices";
                string? devId = root.TryGetProperty("deviceId", out var dEl) ? dEl.GetString() : null;
                (int X, int Y)? anchor = null;
                if (root.TryGetProperty("anchorX", out var ax) && root.TryGetProperty("anchorY", out var ay))
                    anchor = (ax.GetInt32(), ay.GetInt32());
                dispatcher.TryEnqueue(() =>
                {
                    if (!quitting) NavigateAndShow(page, devId, anchor);
                });
            }
            else if (ev == "hide")
            {
                dispatcher.TryEnqueue(() =>
                {
                    if (!quitting) window?.HideFlyoutNow();
                });
            }
            else if (ev == "shutdown")
            {
                dispatcher.TryEnqueue(ExitUiProcess);
            }
        }
    }

    private async Task<(bool Ok, JsonElement Data)> SendCommandAsync(string cmd, Dictionary<string, object?>? args = null, int timeoutMs = 4000)
    {
        if (pipe is null || !pipe.IsConnected || quitting) return (false, default);
        long id = Interlocked.Increment(ref nextId);
        var dict = args is null ? new Dictionary<string, object?>() : new Dictionary<string, object?>(args);
        dict["id"] = id;
        dict["cmd"] = cmd;

        var tcs = new TaskCompletionSource<(bool Ok, JsonElement Data)>(TaskCreationOptions.RunContinuationsAsynchronously);
        pending[id] = tcs;

        try
        {
            byte[] payload = JsonSerializer.SerializeToUtf8Bytes(dict);
            byte[] header = new byte[4];
            BinaryPrimitives.WriteUInt32LittleEndian(header, (uint)payload.Length);
            await writeLock.WaitAsync(lifetime.Token);
            try
            {
                await pipe.WriteAsync(header, lifetime.Token);
                await pipe.WriteAsync(payload, lifetime.Token);
                await pipe.FlushAsync(lifetime.Token);
            }
            finally { writeLock.Release(); }

            using var cts = new CancellationTokenSource(timeoutMs);
            using var reg = cts.Token.Register(() => tcs.TrySetResult((false, default)));
            return await tcs.Task;
        }
        catch
        {
            pending.TryRemove(id, out _);
            return (false, default);
        }
    }

    private (bool Ok, JsonElement Data) SendCommandSync(string cmd, Dictionary<string, object?>? args = null, int timeoutMs = 4000) =>
        Task.Run(() => SendCommandAsync(cmd, args, timeoutMs)).GetAwaiter().GetResult();

    private void ApplySnapshotElement(JsonElement snap)
    {
        if (snap.ValueKind != JsonValueKind.Object) return;
        if (snap.TryGetProperty("version", out var v)) AppVersion = v.GetString() ?? AppVersion;
        Refreshing = snap.TryGetProperty("refreshing", out var r) && r.GetBoolean();
        string err = snap.TryGetProperty("lastError", out var e) ? e.GetString() ?? "" : "";
        Error = string.IsNullOrWhiteSpace(err) ? null : err;

        if (snap.TryGetProperty("preferences", out var p) && p.ValueKind == JsonValueKind.Object)
        {
            if (p.TryGetProperty("trayStyle", out var ts)) Preferences.SetTrayIconStyle(ts.GetString() ?? "Segmented");
            if (p.TryGetProperty("concentricColorRings", out var ccr)) Preferences.ConcentricColorRings = ccr.GetBoolean();
            if (p.TryGetProperty("preferVendorDisplay", out var pvd)) Preferences.PreferVendorDisplay = pvd.GetBoolean();
            if (p.TryGetProperty("theme", out var th)) Preferences.Theme = th.GetString() ?? "System";
            if (p.TryGetProperty("language", out var lg)) Preferences.Language = lg.GetString() ?? "auto";
            if (p.TryGetProperty("lowBatteryAlerts", out var lba)) Preferences.LowBatteryAlerts = lba.GetBoolean();
            if (p.TryGetProperty("lowBatteryThreshold", out var lbt)) Preferences.LowBatteryThreshold = lbt.GetInt32();
            if (p.TryGetProperty("fullChargeAlerts", out var fca)) Preferences.FullChargeAlerts = fca.GetBoolean();
            if (p.TryGetProperty("fullscreenDnd", out var fsd)) Preferences.FullscreenDnd = fsd.GetBoolean();
            if (p.TryGetProperty("autoStart", out var ast)) IsAutoStartEnabled = ast.GetBoolean();
            if (p.TryGetProperty("automaticUpdates", out var au)) Preferences.AutomaticUpdates = au.GetBoolean();
            if (p.TryGetProperty("debugMode", out var dm)) Preferences.DebugMode = dm.GetBoolean();
            if (p.TryGetProperty("refreshSeconds", out var rs)) Preferences.RefreshSeconds = rs.GetInt32();
            if (p.TryGetProperty("popupWidth", out var pw) && pw.GetInt32() > 0) Preferences.PopupWidth = pw.GetInt32();
            if (p.TryGetProperty("popupHeight", out var ph) && ph.GetInt32() > 0) Preferences.PopupHeight = ph.GetInt32();
        }

        if (snap.TryGetProperty("devices", out var devs) && devs.ValueKind == JsonValueKind.Array)
        {
            var list = new List<Peripheral>();
            var hidden = new HashSet<string>(StringComparer.Ordinal);
            var aliases = new Dictionary<string, string>(StringComparer.Ordinal);
            foreach (var d in devs.EnumerateArray())
            {
                string id = GetStr(d, "id");
                string name = GetStr(d, "name");
                string alias = GetStr(d, "alias");
                string source = GetStr(d, "source");
                string levelDesc = GetStr(d, "levelDescription");
                string note = GetStr(d, "note");
                string transport = MapTransport(GetStr(d, "transport"));
                string autoIcon = GetStr(d, "autoIcon", "auto");
                string customIcon = GetStr(d, "customIcon", "auto");
                int batRaw = GetInt(d, "battery", -1);
                int gaugeRaw = GetInt(d, "gauge", -1);
                int vendorRaw = GetInt(d, "vendorDisplay", -1);
                int secRaw = GetInt(d, "secondaryBattery", -1);
                int caseRaw = GetInt(d, "caseBattery", -1);
                bool connected = GetBool(d, "connected");
                bool receiverPresent = GetBool(d, "receiverPresent");
                bool charging = GetBool(d, "charging");
                bool isCached = GetBool(d, "isCached");
                bool isHidden = GetBool(d, "hiddenFromTray");
                bool pinnedToTaskbar = GetBool(d, "pinnedToTaskbar");
                bool supportsAlias = GetBool(d, "supportsAlias", true);
                int customLow = GetInt(d, "customLowThreshold", 0);
                long updMs = GetLong(d, "updatedUnixMs", 0);

                if (isHidden) hidden.Add(id);
                if (!string.IsNullOrWhiteSpace(alias)) aliases[id] = alias;

                list.Add(new Peripheral(
                    Id: id,
                    Name: name,
                    Connected: connected,
                    Battery: batRaw >= 0 ? batRaw : null,
                    Source: source,
                    Transport: transport,
                    Charging: charging,
                    Gauge: gaugeRaw >= 0 ? gaugeRaw : null,
                    LevelDescription: string.IsNullOrWhiteSpace(levelDesc) ? null : levelDesc,
                    Note: string.IsNullOrWhiteSpace(note) ? null : note,
                    VendorDisplay: vendorRaw >= 0 ? vendorRaw : null,
                    UseVendorDisplay: Preferences.PreferVendorDisplay,
                    ConnectionId: null,
                    ReceiverPresent: receiverPresent,
                    IsCached: isCached,
                    BatteryUpdatedAt: updMs > 0 ? DateTimeOffset.FromUnixTimeMilliseconds(updMs) : null,
                    Alias: string.IsNullOrWhiteSpace(alias) ? null : alias,
                    SecondaryBattery: secRaw >= 0 ? secRaw : null,
                    CaseBattery: caseRaw >= 0 ? caseRaw : null,
                    PinnedToTaskbar: pinnedToTaskbar,
                    AutoIcon: autoIcon,
                    CustomIcon: customIcon,
                    CustomLowThreshold: customLow,
                    SupportsAliasOverride: supportsAlias
                ));
            }
            Preferences.HiddenDevices = hidden;
            Preferences.DeviceAliases = aliases;
            Devices = list;
        }

        if (snap.TryGetProperty("providers", out var provs) && provs.ValueKind == JsonValueKind.Array)
        {
            var list = new List<ProviderState>();
            foreach (var pEl in provs.EnumerateArray())
            {
                string warn = GetStr(pEl, "warning");
                list.Add(new ProviderState(
                    GetStr(pEl, "name"),
                    GetStr(pEl, "coverage"),
                    GetStr(pEl, "verification"),
                    GetInt(pEl, "deviceCount", 0),
                    string.IsNullOrWhiteSpace(warn) ? null : warn));
            }
            Providers = list;
        }

        if (snap.TryGetProperty("journalDevices", out var jds) && jds.ValueKind == JsonValueKind.Array)
        {
            var list = new List<BatteryJournalDevice>();
            foreach (var jEl in jds.EnumerateArray())
            {
                list.Add(new BatteryJournalDevice(
                    GetStr(jEl, "id"),
                    GetStr(jEl, "name"),
                    MapTransport(GetStr(jEl, "transport")),
                    []));
            }
            JournalDevices = list;
        }

        if (snap.TryGetProperty("catalogStats", out var cs) && cs.ValueKind == JsonValueKind.Object)
        {
            CatalogStats = new CatalogStatsInfo(
                GetInt(cs, "brandCount", 0),
                GetInt(cs, "deviceEntryCount", 0),
                GetInt(cs, "oemPlatformCount", 0),
                GetInt(cs, "customEntryCount", 0));
        }

        if (snap.TryGetProperty("updateInfo", out var u) && u.ValueKind == JsonValueKind.Object)
        {
            string state = GetStr(u, "state", "idle");
            string latest = GetStr(u, "latestVersion");
            string url = GetStr(u, "releaseUrl");
            string msg = GetStr(u, "message");
            int prog = GetInt(u, "progressPercent", 0);
            bool hasUpd = GetBool(u, "hasUpdate");

            CheckingUpdates = state == "checking";
            InstallingUpdate = state is "downloading" or "verifying" or "installing";
            UpdateProgressPercent = prog;
            UpdateStatus = state switch
            {
                "checking" => "正在检查新版本…",
                "downloading" => $"正在下载更新 ({prog}%)…",
                "verifying" => "正在校验 SHA-256…",
                "installing" => "正在安装更新…",
                _ => msg
            };
            Uri.TryCreate(url, UriKind.Absolute, out var releaseUri);
            Update = state == "idle"
                ? null
                : new UpdateResult(
                    Success: state != "error",
                    Available: hasUpd,
                    Message: string.IsNullOrWhiteSpace(msg) ? UpdateStatus : msg,
                    LatestVersion: string.IsNullOrWhiteSpace(latest) ? null : latest,
                    ReleasePage: releaseUri);
        }
    }

    private static string MapTransport(string code) => code switch
    {
        "bluetooth" => "蓝牙",
        "usb_24g" => "2.4G",
        "usb_wired" => "USB",
        "nearlink" => "星闪",
        "controller" => "手柄",
        _ => "无线"
    };

    private static string GetStr(JsonElement el, string prop, string fallback = "") =>
        el.TryGetProperty(prop, out var v) && v.ValueKind == JsonValueKind.String ? v.GetString() ?? fallback : fallback;
    private static int GetInt(JsonElement el, string prop, int fallback = 0) =>
        el.TryGetProperty(prop, out var v) && v.ValueKind == JsonValueKind.Number ? v.GetInt32() : fallback;
    private static long GetLong(JsonElement el, string prop, long fallback = 0) =>
        el.TryGetProperty(prop, out var v) && v.ValueKind == JsonValueKind.Number ? v.GetInt64() : fallback;
    private static bool GetBool(JsonElement el, string prop, bool fallback = false) =>
        el.TryGetProperty(prop, out var v) && (v.ValueKind == JsonValueKind.True || v.ValueKind == JsonValueKind.False) ? v.GetBoolean() : fallback;

    private void RefreshSnapshotAsync()
    {
        _ = Task.Run(async () =>
        {
            var res = await SendCommandAsync("get_snapshot");
            if (res.Ok)
            {
                dispatcher.TryEnqueue(() =>
                {
                    if (quitting) return;
                    ApplySnapshotElement(res.Data);
                    window?.UpdateView();
                });
            }
        });
    }

    public void Refresh()
    {
        Refreshing = true;
        window?.UpdateView();
        _ = SendCommandAsync("request_scan", new() { ["forceNow"] = true });
    }

    public void NotifyDeviceChanged() { }

    public void Save()
    {
        var prefs = new Dictionary<string, object?>
        {
            ["trayStyle"] = Preferences.EffectiveTrayIconStyle,
            ["concentricColorRings"] = Preferences.ConcentricColorRings,
            ["preferVendorDisplay"] = Preferences.PreferVendorDisplay,
            ["theme"] = Preferences.Theme,
            ["language"] = Preferences.Language,
            ["lowBatteryAlerts"] = Preferences.LowBatteryAlerts,
            ["lowBatteryThreshold"] = Preferences.LowBatteryThreshold,
            ["fullChargeAlerts"] = Preferences.FullChargeAlerts,
            ["fullscreenDnd"] = Preferences.FullscreenDnd,
            ["automaticUpdates"] = Preferences.AutomaticUpdates,
            ["debugMode"] = Preferences.DebugMode,
            ["refreshSeconds"] = Preferences.RefreshSeconds,
            ["popupWidth"] = (int)Math.Round(Preferences.PopupWidth),
            ["popupHeight"] = (int)Math.Round(Preferences.PopupHeight)
        };
        _ = SendCommandAsync("save_preferences", new() { ["preferences"] = prefs });
        window?.ApplySettings();
    }

    public void SetStartup(bool enabled)
    {
        IsAutoStartEnabled = enabled;
        _ = SendCommandAsync("set_autostart", new() { ["enabled"] = enabled });
    }

    public void SetLowBatteryAlerts(bool enabled)
    {
        Preferences.LowBatteryAlerts = enabled;
        Save();
    }

    public void SetLowBatteryThreshold(int threshold)
    {
        Preferences.LowBatteryThreshold = threshold;
        Save();
    }

    public void SetFullChargeAlerts(bool enabled)
    {
        Preferences.FullChargeAlerts = enabled;
        Save();
    }

    public void SetFullscreenDnd(bool enabled)
    {
        Preferences.FullscreenDnd = enabled;
        Save();
    }

    public void SetLanguage(string language)
    {
        Preferences.Language = language;
        Save();
    }

    public string TestBatteryNotification()
    {
        _ = SendCommandAsync("test_notification");
        return "已通过常驻托盘进程发送系统测试通知。若未看到横幅，请检查通知中心。";
    }

    public void ToggleDevice(string id, bool visible)
    {
        if (visible) Preferences.HiddenDevices.Remove(id);
        else Preferences.HiddenDevices.Add(id);
        _ = SendCommandAsync("set_hidden", new() { ["deviceId"] = id, ["hidden"] = !visible });
        RefreshSnapshotAsync();
    }

    public void SetDevicePinned(string id, bool pinned)
    {
        _ = SendCommandAsync("set_pinned", new() { ["deviceId"] = id, ["pinned"] = pinned });
        RefreshSnapshotAsync();
    }

    public bool SetDeviceAlias(string id, string? alias)
    {
        var res = SendCommandSync("set_alias", new() { ["deviceId"] = id, ["alias"] = alias ?? "" });
        if (res.Ok) RefreshSnapshotAsync();
        return res.Ok;
    }

    public bool SetDeviceIcon(string id, string iconCode)
    {
        var res = SendCommandSync("set_icon", new() { ["deviceId"] = id, ["icon"] = iconCode });
        if (res.Ok) RefreshSnapshotAsync();
        return res.Ok;
    }

    public bool SetDeviceThreshold(string id, int threshold)
    {
        var res = SendCommandSync("set_threshold", new() { ["deviceId"] = id, ["threshold"] = threshold });
        if (res.Ok) RefreshSnapshotAsync();
        return res.Ok;
    }

    public void SetOrder(IEnumerable<string> ids)
    {
        var list = ids.Distinct(StringComparer.Ordinal).ToList();
        _ = SendCommandAsync("reorder_devices", new() { ["ids"] = list });
        RefreshSnapshotAsync();
    }

    public void MoveDevice(string id, int direction)
    {
        var ids = ManagedDevices.Select(d => d.Id).ToList();
        int index = ids.IndexOf(id);
        int target = index + direction;
        if (index < 0 || target < 0 || target >= ids.Count) return;
        (ids[index], ids[target]) = (ids[target], ids[index]);
        SetOrder(ids);
    }

    public List<BatterySample> MergedSamplesFor(string canonicalId)
    {
        if (historyCache.TryGetValue(canonicalId, out var cached) &&
            (DateTimeOffset.UtcNow - cached.FetchedAt).TotalSeconds < 10)
        {
            return cached.Samples;
        }
        var res = SendCommandSync("get_history", new() { ["deviceId"] = canonicalId, ["hours"] = 168 });
        var list = new List<BatterySample>();
        if (res.Ok && res.Data.ValueKind == JsonValueKind.Object &&
            res.Data.TryGetProperty("samples", out var arr) && arr.ValueKind == JsonValueKind.Array)
        {
            foreach (var s in arr.EnumerateArray())
            {
                long ts = GetLong(s, "timestampUnixMs", 0);
                int bat = GetInt(s, "battery", -1);
                int vend = GetInt(s, "vendorDisplay", -1);
                bool chg = GetBool(s, "charging");
                bool gap = GetBool(s, "gapBefore");
                if (ts > 0 && bat >= 0)
                {
                    list.Add(new BatterySample(
                        DateTimeOffset.FromUnixTimeMilliseconds(ts),
                        bat,
                        vend >= 0 ? vend : null,
                        chg,
                        gap));
                }
            }
        }
        historyCache[canonicalId] = (list, DateTimeOffset.UtcNow);
        return list;
    }

    public List<LinkCandidateInfo> LinkCandidatesFor(string canonicalId)
    {
        if (linkCache.TryGetValue(canonicalId, out var cached) &&
            (DateTimeOffset.UtcNow - cached.FetchedAt).TotalSeconds < 10)
        {
            return cached.Items;
        }
        var res = SendCommandSync("get_link_candidates", new() { ["deviceId"] = canonicalId });
        var list = new List<LinkCandidateInfo>();
        if (res.Ok && res.Data.ValueKind == JsonValueKind.Array)
        {
            foreach (var item in res.Data.EnumerateArray())
            {
                list.Add(new LinkCandidateInfo(
                    GetStr(item, "id"),
                    GetStr(item, "label"),
                    GetBool(item, "isLinked"),
                    GetBool(item, "isSuggested")));
            }
        }
        linkCache[canonicalId] = (list, DateTimeOffset.UtcNow);
        return list;
    }

    public List<(string Id, string Label)> LinkableDevicesFor(string canonicalId) =>
        LinkCandidatesFor(canonicalId)
            .Where(c => !c.IsLinked)
            .Select(c => (c.Id, c.IsSuggested ? $"{c.Label}（推荐）" : c.Label))
            .ToList();

    public string DescribeDeviceId(string id)
    {
        var live = Devices.FirstOrDefault(d => d.Id == id);
        if (live is not null) return $"{live.Name}（{live.Transport}）";
        var history = JournalDevices.FirstOrDefault(d => d.Id == id);
        if (history is not null) return $"{history.Name}（{history.Transport}）";
        return id;
    }

    public bool LinkDevice(string secondaryId, string primaryId)
    {
        var res = SendCommandSync("link_device", new() { ["secondaryId"] = secondaryId, ["primaryId"] = primaryId });
        if (res.Ok)
        {
            linkCache.Clear();
            historyCache.Clear();
            RefreshSnapshotAsync();
        }
        return res.Ok;
    }

    public bool UnlinkDevice(string secondaryId)
    {
        var res = SendCommandSync("unlink_device", new() { ["secondaryId"] = secondaryId });
        if (res.Ok)
        {
            linkCache.Clear();
            historyCache.Clear();
            RefreshSnapshotAsync();
        }
        return res.Ok;
    }

    public void ShowSettings() { window?.ShowSettings(); window?.ShowFlyout(); }
    public void ShowDeviceManagement() { window?.ShowDeviceManagement(); window?.ShowFlyout(); }
    public void CheckForUpdates()
    {
        window?.ShowUpdates();
        _ = SendCommandAsync("check_updates", new() { ["autoInstall"] = false });
    }

    public void InstallAvailableUpdate() => _ = SendCommandAsync("install_update");

    public void CancelUpdate() => _ = SendCommandAsync("cancel_update");

    public void ExportDiagnostics()
    {
        _ = Task.Run(async () =>
        {
            var res = await SendCommandAsync("export_diagnostics", null, 45000);
            if (res.Ok && res.Data.ValueKind == JsonValueKind.String)
            {
                string? zip = res.Data.GetString();
                if (!string.IsNullOrWhiteSpace(zip))
                {
                    try
                    {
                        System.Diagnostics.Process.Start(new System.Diagnostics.ProcessStartInfo("explorer.exe", "/select,\"" + zip + "\"") { UseShellExecute = true });
                    }
                    catch { }
                }
            }
        });
    }

    public void ClearDiagnostics() => _ = SendCommandAsync("cleanup_diagnostics");

    public void OnFlyoutHidden()
    {
        if (quitting) return;
        SendCommandSync("notify_hidden", null, 300);
        if (idleExitSeconds > 0 && idleExitTimer is not null)
        {
            idleExitTimer.Stop();
            idleExitTimer.Start();
            return;
        }
        ExitUiProcess();
    }

    public void Quit()
    {
        if (quitting) return;
        SendCommandSync("quit_app", null, 1500);
        ExitUiProcess();
    }

    private void ExitUiProcess()
    {
        if (quitting) return;
        quitting = true;
        Dispose();
        try { Application.Current.Exit(); }
        catch { }
        _ = Task.Delay(250).ContinueWith(_ => Environment.Exit(0));
    }

    public void Dispose()
    {
        if (disposed) return;
        disposed = true;
        idleExitTimer?.Stop();
        lifetime.Cancel();
        if (window is not null)
        {
            window.AllowClose = true;
            try { window.Close(); } catch { }
            window = null;
        }
        try { pipe?.Dispose(); } catch { }
        pipe = null;
        writeLock.Dispose();
        lifetime.Dispose();
    }
}
