using Microsoft.UI.Dispatching;
using Microsoft.UI.Xaml;

namespace BatteryDisplay;

internal static class Program
{
    private static BatteryApplication? application;

    [STAThread]
    private static void Main(string[] args)
    {
        try
        {
            bool ipcMode = Array.IndexOf(args, "--ipc-pipe") >= 0;
            if (!ipcMode)
            {
                string? daemonExe = FindResidentDaemon();
                if (daemonExe is not null)
                {
                    MigrateLegacyAutoStart(daemonExe);
                    string? healthPath = GetStaticArgValue(args, "--update-health")?.Trim('"');
                    var start = new System.Diagnostics.ProcessStartInfo(daemonExe)
                    {
                        WorkingDirectory = Path.GetDirectoryName(daemonExe)!,
                        UseShellExecute = false
                    };
                    if (args.Contains("--show")) start.ArgumentList.Add("--show");
                    if (!string.IsNullOrWhiteSpace(healthPath))
                    {
                        start.ArgumentList.Add("--update-health");
                        start.ArgumentList.Add(healthPath);
                    }
                    using var daemon = System.Diagnostics.Process.Start(start);
                    if (!string.IsNullOrWhiteSpace(healthPath) && daemon is not null)
                    {
                        var deadline = DateTime.UtcNow.AddSeconds(15);
                        while (DateTime.UtcNow < deadline && !File.Exists(healthPath) && !daemon.HasExited)
                        {
                            Thread.Sleep(100);
                        }
                        if (File.Exists(healthPath)) Thread.Sleep(300);
                        else Environment.ExitCode = 1;
                    }
                    return;
                }
                NativeWindow.Error(AppBrand.DisplayName, "请运行根目录的 PeriRing.exe 启动常驻托盘。");
                Environment.ExitCode = 1;
                return;
            }

            WinRT.ComWrappersSupport.InitializeComWrappers();
            Application.Start(_ =>
            {
                var dispatcher = DispatcherQueue.GetForCurrentThread();
                SynchronizationContext.SetSynchronizationContext(new DispatcherQueueSynchronizationContext(dispatcher));
                application = new BatteryApplication(args);
            });
        }
        catch (Exception ex)
        {
            try { File.WriteAllText(Path.Combine(AppContext.BaseDirectory, "startup-error.txt"), ex.ToString()); }
            catch { }
            Environment.ExitCode = 1;
        }
    }

    private static string? GetStaticArgValue(string[] args, string flag)
    {
        int i = Array.IndexOf(args, flag);
        return (i >= 0 && i + 1 < args.Length) ? args[i + 1] : null;
    }

    private static string? FindResidentDaemon()
    {
        string baseDir = AppContext.BaseDirectory;
        string direct = Path.Combine(baseDir, "PeriRing.exe");
        if (File.Exists(direct)) return direct;
        string? parent = Directory.GetParent(baseDir.TrimEnd(Path.DirectorySeparatorChar, Path.AltDirectorySeparatorChar))?.FullName;
        if (parent is not null)
        {
            string up = Path.Combine(parent, "PeriRing.exe");
            if (File.Exists(up)) return up;
        }
        return null;
    }

    private static void MigrateLegacyAutoStart(string daemonExe)
    {
        try
        {
            using var key = Microsoft.Win32.Registry.CurrentUser.OpenSubKey(@"Software\Microsoft\Windows\CurrentVersion\Run", writable: true);
            if (key?.GetValue("BatteryDisplay") is string)
            {
                key.DeleteValue("BatteryDisplay", false);
                key.SetValue("PeriRing", $"\"{daemonExe}\"");
            }
        }
        catch { }
    }
}

public sealed partial class BatteryApplication : Application
{
    private readonly string[] args;
    private IpcFlyoutController? ipcController;

    public BatteryApplication(string[] args)
    {
        this.args = args;
        UnhandledException += (_, e) =>
        {
            try { File.WriteAllText(Path.Combine(AppContext.BaseDirectory, "ui-error.txt"), e.Exception.ToString()); }
            catch { }
        };
        InitializeComponent();
    }

    private string? GetArgValue(string flag)
    {
        int i = Array.IndexOf(args, flag);
        return (i >= 0 && i + 1 < args.Length) ? args[i + 1] : null;
    }

    private static (int X, int Y)? ParseAnchor(string? raw)
    {
        if (string.IsNullOrWhiteSpace(raw)) return null;
        var parts = raw.Split(',');
        return parts.Length == 2 && int.TryParse(parts[0], out int x) && int.TryParse(parts[1], out int y) ? (x, y) : null;
    }

    protected override void OnLaunched(LaunchActivatedEventArgs e)
    {
        try
        {
            string? pipeName = GetArgValue("--ipc-pipe");
            if (string.IsNullOrWhiteSpace(pipeName))
            {
                Environment.ExitCode = 1;
                Exit();
                return;
            }
            string token = GetArgValue("--ipc-token") ?? "";
            string page = GetArgValue("--page") ?? "devices";
            string? deviceId = GetArgValue("--device");
            var anchor = ParseAnchor(GetArgValue("--anchor"));
            int idleExit = int.TryParse(GetArgValue("--idle-exit-seconds"), out int sec) ? Math.Max(0, sec) : 0;
            ipcController = new IpcFlyoutController(pipeName, token, anchor, idleExit);
            if (!ipcController.ConnectAndStart(page, deviceId))
            {
                ipcController.Dispose();
                ipcController = null;
                Environment.ExitCode = 1;
                Exit();
            }
        }
        catch (Exception ex)
        {
            try { File.WriteAllText(Path.Combine(AppContext.BaseDirectory, "startup-error.txt"), ex.ToString()); }
            catch { }
            Environment.ExitCode = 1;
            Exit();
        }
    }
}
