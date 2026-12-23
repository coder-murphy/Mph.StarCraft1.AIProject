using System.IO;
using System.Text;
using System.Text.Json;
using System.Text.RegularExpressions;
using System.Windows;
using System.Windows.Media.Imaging;
using System.Windows.Threading;

namespace ScAiConfigurator;

public partial class MainWindow : Window
{
    private readonly DispatcherTimer _timer = new() { Interval = TimeSpan.FromSeconds(3) };
    private string? _clientDir;
    private HudWindow? _hud;

    public MainWindow()
    {
        InitializeComponent();
        LoadBackground();
        LoadConfig();
        _timer.Tick += (_, _) => RefreshState();
        _timer.Start();
        Loaded += (_, _) => RefreshState();
    }

    // ---------------------------------------------------------------- background

    private void LoadBackground()
    {
        try
        {
            var dir = Path.Combine(AppContext.BaseDirectory, "Assets", "Background");
            if (!Directory.Exists(dir)) return;
            var files = Directory.GetFiles(dir)
                .Where(f =>
                {
                    var e = Path.GetExtension(f).ToLowerInvariant();
                    return e is ".png" or ".jpg" or ".jpeg" or ".bmp" or ".gif";
                })
                .ToArray();
            if (files.Length == 0) return;
            var pick = files[Random.Shared.Next(files.Length)];
            var bmp = new BitmapImage();
            bmp.BeginInit();
            bmp.CacheOption = BitmapCacheOption.OnLoad;
            bmp.UriSource = new Uri(pick, UriKind.Absolute);
            bmp.EndInit();
            BackgroundImage.Source = bmp;
        }
        catch
        {
            // keep the gradient background
        }
    }

    // ---------------------------------------------------------------- config

    private static string ConfigPath => Path.Combine(AppContext.BaseDirectory, "config.json");

    private void LoadConfig()
    {
        try
        {
            if (File.Exists(ConfigPath))
            {
                using var doc = JsonDocument.Parse(File.ReadAllText(ConfigPath));
                if (doc.RootElement.TryGetProperty("clientDir", out var v))
                    _clientDir = v.GetString();
            }
        }
        catch
        {
            // ignore broken config
        }
        ClientDirBox.Text = _clientDir ?? "";
    }

    private void SaveConfig()
    {
        try
        {
            var json = JsonSerializer.Serialize(new { clientDir = _clientDir ?? "" },
                new JsonSerializerOptions { WriteIndented = true });
            File.WriteAllText(ConfigPath, json);
        }
        catch
        {
            // non-fatal
        }
    }

    private void BrowseClient_Click(object sender, RoutedEventArgs e)
    {
        var dlg = new Microsoft.Win32.OpenFolderDialog
        {
            Title = "选择 StarCraft 1.16.1 + BWAPI 客户端目录"
        };
        var cur = ClientDirBox.Text?.Trim();
        if (!string.IsNullOrWhiteSpace(cur) && Directory.Exists(cur)) dlg.InitialDirectory = cur;
        if (dlg.ShowDialog() == true)
        {
            _clientDir = dlg.FolderName;
            ClientDirBox.Text = _clientDir;
            SaveConfig();
            _hud?.UpdateClientDir(_clientDir);
            RefreshState();
        }
    }

    private bool TryGetClientDir(out string dir)
    {
        dir = ClientDirBox.Text?.Trim() ?? "";
        if (dir.Length > 0 && Directory.Exists(dir)) return true;
        StatusText.Text = "请先选择有效的 StarCraft 客户端目录。";
        return false;
    }

    private static string? FindRepoRoot()
    {
        var d = new DirectoryInfo(AppContext.BaseDirectory);
        for (int i = 0; i < 8 && d != null; ++i, d = d.Parent)
        {
            if (File.Exists(Path.Combine(d.FullName, "core", "MurphyAIModule.vcxproj")))
                return d.FullName;
        }
        return null;
    }

    // ---------------------------------------------------------------- actions

    private void Deploy_Click(object sender, RoutedEventArgs e)
    {
        if (!TryGetClientDir(out var dir)) return;
        try
        {
            var bwapiData = Path.Combine(dir, "bwapi-data");
            if (!Directory.Exists(bwapiData))
            {
                StatusText.Text = "该目录没有 bwapi-data，可能不是 BWAPI 客户端目录。";
                return;
            }
            var repo = FindRepoRoot();
            if (repo == null)
            {
                StatusText.Text = "找不到仓库根目录（请从仓库内的构建输出目录运行配置器）。";
                return;
            }
            var dll = Path.Combine(repo, "core", "Release", "Mph.StarCraft1.AIProject.dll");
            if (!File.Exists(dll))
            {
                StatusText.Text = "未找到 core\\Release\\Mph.StarCraft1.AIProject.dll，请先运行 tools\\build-core.ps1。";
                return;
            }

            var aiDir = Path.Combine(bwapiData, "AI");
            var plansDir = Path.Combine(aiDir, "plans");
            Directory.CreateDirectory(plansDir);
            Directory.CreateDirectory(Path.Combine(bwapiData, "write"));

            var destDll = Path.Combine(aiDir, "Mph.StarCraft1.AIProject.dll");
            var dllPending = false;
            try
            {
                File.Copy(dll, destDll, overwrite: true);
            }
            catch (IOException)
            {
                File.Copy(dll, destDll + ".new", overwrite: true);
                dllPending = true;
            }
            var plan = Path.Combine(repo, "plans", "coop_terran.json");
            if (File.Exists(plan))
                File.Copy(plan, Path.Combine(plansDir, "coop_terran.json"), overwrite: true);

            var ini = Path.Combine(bwapiData, "bwapi.ini");
            if (File.Exists(ini))
            {
                var text = File.ReadAllText(ini);
                if (!Regex.IsMatch(text, @"(?m)^ai\s*=\s*bwapi-data/AI/Mph\.StarCraft1\.AIProject\.dll"))
                {
                    var bak = ini + ".bak";
                    if (!File.Exists(bak)) File.Copy(ini, bak);
                    text = Regex.Replace(text, @"(?m)^ai\s*=.*$", "ai     = bwapi-data/AI/Mph.StarCraft1.AIProject.dll");
                    File.WriteAllText(ini, text);
                }
            }
            StatusText.Text = dllPending
                ? $"方案已更新；DLL 被游戏占用，新文件已放到 {destDll}.new（关掉游戏后重试部署）。"
                : $"部署完成：{destDll}";
        }
        catch (Exception ex)
        {
            StatusText.Text = "部署失败：" + ex.Message;
        }
    }

    private static string? FindChaoslauncherExe(string clientDir, string? repoRoot)
    {
        // Prefer a dedicated Chaoslauncher directory (with its companion Plugins/ and ogg/vorbis DLLs)
        // over a bare Chaoslauncher.exe in the StarCraft root, because Chaoslauncher recursively scans
        // subdirectories for *.bwl plugins and fails with Error 126 when companion DLLs are missing.
        var candidates = new List<string>();
        if (!string.IsNullOrEmpty(repoRoot))
            candidates.Add(Path.Combine(repoRoot, "Runtime", "BWAPI", "Release_Binary", "Chaoslauncher", "Chaoslauncher.exe"));
        candidates.Add(Path.Combine(clientDir, "Chaoslauncher", "Chaoslauncher.exe"));
        candidates.Add(Path.Combine(clientDir, "Chaoslauncher.exe"));

        foreach (var path in candidates)
        {
            if (File.Exists(path)) return path;
        }
        return null;
    }

    private void Launch_Click(object sender, RoutedEventArgs e)
    {
        if (!TryGetClientDir(out var dir)) return;
        var exe = FindChaoslauncherExe(dir, FindRepoRoot());
        if (exe == null)
        {
            StatusText.Text = "未找到 Chaoslauncher.exe（已检查 Runtime\\BWAPI\\Release_Binary\\Chaoslauncher、Chaoslauncher\\ 与客户端根目录）。";
            return;
        }
        try
        {
            var workDir = Path.GetDirectoryName(exe) ?? dir;
            System.Diagnostics.Process.Start(new System.Diagnostics.ProcessStartInfo(exe)
            {
                WorkingDirectory = workDir,
                UseShellExecute = true
            });
            StatusText.Text = $"已启动 Chaoslauncher：{exe}（注入需要管理员权限，建议以管理员运行本配置器）。";
        }
        catch (Exception ex)
        {
            StatusText.Text = "启动失败：" + ex.Message;
        }
    }

    private void OpenHud_Click(object sender, RoutedEventArgs e)
    {
        if (!TryGetClientDir(out var dir)) return;
        if (_hud == null || !_hud.IsLoaded)
        {
            _hud = new HudWindow(dir);
            _hud.Closed += (_, _) => _hud = null;
            _hud.Show();
        }
        else
        {
            _hud.UpdateClientDir(dir);
            _hud.Activate();
        }
        StatusText.Text = "已打开侧边态势窗（首次打开自动贴靠星际右侧，不会跟随游戏移动；可点右上角图标手动重新贴靠）。";
    }

    // ---------------------------------------------------------------- state panel

    private void RefreshState()
    {
        var dir = ClientDirBox.Text?.Trim();
        if (string.IsNullOrWhiteSpace(dir)) return;
        try
        {
            var writeDir = Path.Combine(dir, "bwapi-data", "write");
            var statePath = Path.Combine(writeDir, "state.json");
            if (!File.Exists(statePath))
            {
                StateText.Text = "（尚无对局数据）";
                return;
            }
            using var doc = JsonDocument.Parse(File.ReadAllText(statePath));
            var r = doc.RootElement;
            string G(string k) => r.TryGetProperty(k, out var v) ? v.ToString() : "?";

            var sb = new StringBuilder();
            sb.AppendLine($"游戏时间 : {G("seconds")}s  (frame {G("frame")})");
            sb.AppendLine($"资源     : {G("minerals")} 矿 / {G("gas")} 气");
            sb.AppendLine($"人口     : {G("supplyUsed")}/{G("supplyTotal")}");
            sb.AppendLine($"工兵     : {G("workers")} (采矿 {G("mineralWorkers")}, 采气 {G("gasWorkers")}, 空闲 {G("idleWorkers")})");
            sb.AppendLine($"军队人口 : {G("armySupply")}   威胁: {G("threatLevel")}");
            sb.AppendLine($"模式     : {G("mode")}   指令: {G("order")}");
            if (r.TryGetProperty("unfinished", out var uf) && uf.ValueKind == JsonValueKind.Array)
                sb.AppendLine($"未完工建筑: {uf.GetArrayLength()}");
            if (r.TryGetProperty("expansionSites", out var es) && es.ValueKind == JsonValueKind.Array)
                sb.AppendLine($"扩张候选 : {es.GetArrayLength()}   可见敌人: {G("visibleEnemies")}");

            var bb = Path.Combine(writeDir, "blackbox.json");
            if (File.Exists(bb))
            {
                using var bdoc = JsonDocument.Parse(File.ReadAllText(bb));
                if (bdoc.RootElement.TryGetProperty("events", out var ev) && ev.ValueKind == JsonValueKind.Array)
                {
                    var lines = ev.EnumerateArray().Select(x => x.GetString() ?? "").ToList();
                    sb.AppendLine();
                    sb.AppendLine("最近事件:");
                    foreach (var line in lines.TakeLast(8)) sb.AppendLine("  " + line);
                }
            }
            StateText.Text = sb.ToString();
        }
        catch (Exception ex)
        {
            StateText.Text = "（读取 state.json 失败：" + ex.Message + "）";
        }
    }
}
