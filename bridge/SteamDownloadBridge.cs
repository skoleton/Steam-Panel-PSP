using System;
using System.Collections.Concurrent;
using System.Collections.Generic;
using System.Diagnostics;
using System.Drawing;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Net;
using System.Net.NetworkInformation;
using System.Net.Sockets;
using System.Security.Cryptography;
using System.Text;
using System.Threading;
using System.Threading.Tasks;
using System.Windows.Forms;
using Microsoft.Win32;

[assembly: System.Reflection.AssemblyTitle("SteamPSPBridge")]
[assembly: System.Reflection.AssemblyProduct("SteamPSPBridge")]
[assembly: System.Reflection.AssemblyFileVersion(BridgeUpdater.VersionText + ".0")]

internal sealed class SteamDownloadBridge : ApplicationContext
{
    private const int Port = 47821;
    private const string StartupValue = "SteamPanelPSPDownloadBridge";
    private static readonly UTF8Encoding Utf8 = new UTF8Encoding(false);
    private static readonly string DataFolder = Path.Combine(
        Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "SteamPanelPSP");
    private readonly string token;
    private readonly UdpClient udp;
    private readonly NotifyIcon tray;
    private readonly Icon appIcon;
    private readonly ContextMenuStrip menu;
    private readonly ToolStripMenuItem pairing;
    private readonly ToolStripMenuItem startup;
    private readonly ToolStripMenuItem directStatus, launchSteam, steamStartupItem;
    private readonly ToolStripMenuItem autoPair, language, updateItem, quit;
    private readonly ToolStripMenuItem dashboardItem;
    private readonly System.Windows.Forms.Timer startupUpdate, dashboardTimer;
    private readonly EventWaitHandle dashboardSignal;
    private BridgeDashboard dashboard;
    private IPAddress[] dashboardAddresses = new IPAddress[0];
    private bool canLaunchSteam;
    private long lastPspPoll;
    private bool updateChecked;
    private readonly SteamLogonStartup steamStartup = new SteamLogonStartup();
    private readonly SteamLiveProgress direct;
    private readonly ManualResetEvent stopping = new ManualResetEvent(false);
    private readonly CancellationTokenSource backgroundStopping = new CancellationTokenSource();
    private readonly BlockingCollection<string> networkLog = new BlockingCollection<string>(1024);
    private readonly Thread logWriter, server;
    private int droppedLogLines;
    private volatile byte[] downloadSnapshot = Encode(null);
    private volatile string activeAccount = "";
    private long namedApp;
    private string appName;
    private long pairingUntil;
    private string pairedNonce;
    private IPAddress pairedAddress;
    private long repeatUntil;
    private bool restartingSteam;
    private sealed class AchievementSnapshot
    {
        internal byte[][] Pages;
        internal SteamAchievements.Entry[] Entries;
        internal int Revision;
    }
    private Task<AchievementSnapshot> achievementRefresh;
    private AchievementSnapshot achievements;
    private readonly Dictionary<string, Task<byte[]>> achievementIcons = new Dictionary<string, Task<byte[]>>();
    private string achievementsAccount = "", requestedAccount = "";
    private long nextAchievementRefresh;
    private readonly Stopwatch achievementClock = Stopwatch.StartNew();
    private int achievementRevision;

    [STAThread]
    private static void Main(string[] args)
    {
        if (args.Length > 0 && args[0] == "--apply-update") {
            BridgeUpdater.Apply(args);
            return;
        }
        bool showDashboard = !args.Contains("--tray");
        bool first;
        using (var instance = new Mutex(true, @"Local\SteamPanelPSPDownloadBridge", out first))
        using (var open = new EventWaitHandle(false, EventResetMode.AutoReset, @"Local\SteamPanelPSPDashboard"))
        {
            if (!first) {
                if (showDashboard) open.Set();
                return;
            }
            Application.EnableVisualStyles();
            try { Application.Run(new SteamDownloadBridge(open, showDashboard)); }
            catch (Exception e) { MessageBox.Show(e.Message, "SteamPSPBridge", MessageBoxButtons.OK, MessageBoxIcon.Error); }
        }
    }

    private SteamDownloadBridge(EventWaitHandle signal, bool showOnStart)
    {
        dashboardSignal = signal;
        token = ReadToken();
        udp = new UdpClient(new IPEndPoint(IPAddress.Any, Port));
        udp.Client.ReceiveBufferSize = 128 * 1024;
        udp.Client.SendBufferSize = 128 * 1024;
        menu = new ContextMenuStrip();
        menu.Items.Add(new ToolStripMenuItem("SteamPSPBridge") { Enabled = false });
        dashboardItem = new ToolStripMenuItem();
        dashboardItem.Click += delegate { ShowDashboard(); };
        menu.Items.Add(dashboardItem);
        menu.Items.Add(new ToolStripSeparator());
        autoPair = new ToolStripMenuItem();
        autoPair.Click += delegate
        {
            Interlocked.Exchange(ref pairingUntil, DateTime.UtcNow.AddSeconds(60).Ticks);
            tray.ShowBalloonTip(4500,
                L("Pairing enabled", "Párování povoleno", "Сопряжение разрешено", "ペアリングを許可しました"),
                L("Choose Pair automatically on PSP within 60 seconds.",
                  "Na PSP zvol Automaticky spárovat do 60 sekund.",
                  "Выберите автосопряжение на PSP в течение 60 секунд.",
                  "60秒以内に PSP で「自動ペアリング」を選んでください。"), ToolTipIcon.Info);
        };
        menu.Items.Add(autoPair);
        pairing = new ToolStripMenuItem();
        menu.Items.Add(pairing);
        startup = new ToolStripMenuItem();
        startup.Click += delegate { SetStartup(); };
        menu.Items.Add(startup);
        directStatus = new ToolStripMenuItem { Enabled = false };
        menu.Items.Add(directStatus);
        launchSteam = new ToolStripMenuItem();
        launchSteam.Click += async delegate { await StartExactSteam(); };
        menu.Items.Add(launchSteam);
        steamStartupItem = new ToolStripMenuItem();
        steamStartupItem.Click += delegate { SetSteamStartup(); };
        menu.Items.Add(steamStartupItem);
        menu.Items.Add(new ToolStripSeparator());
        language = new ToolStripMenuItem();
        for (int i = 0; i < BridgeLanguage.Names.Length; i++)
        {
            int index = i;
            var item = new ToolStripMenuItem(BridgeLanguage.Names[i]);
            item.Click += delegate
            {
                try { BridgeLanguage.Save(index); Localize(); }
                catch (Exception e) { MessageBox.Show(e.Message, "SteamPSPBridge"); }
            };
            language.DropDownItems.Add(item);
        }
        menu.Items.Add(language);
        updateItem = new ToolStripMenuItem();
        updateItem.Click += async delegate {
            updateChecked = true;
            updateItem.Enabled = false;
            bool restart = false;
            try { restart = await BridgeUpdater.CheckAndInstall(L); }
            catch (Exception e) { MessageBox.Show(e.Message, "SteamPSPBridge update"); }
            finally { updateItem.Enabled = true; }
            if (restart) ExitThread();
        };
        menu.Items.Add(updateItem);
        quit = new ToolStripMenuItem();
        quit.Click += delegate { ExitThread(); };
        menu.Items.Add(quit);
        menu.Opening += delegate { RefreshMenu(); };
        appIcon = Icon.ExtractAssociatedIcon(Application.ExecutablePath);
        tray = new NotifyIcon { Text = "SteamPSPBridge", Icon = appIcon ?? SystemIcons.Application,
            ContextMenuStrip = menu, Visible = true };
        tray.DoubleClick += delegate { ShowDashboard(); };
        direct = new SteamLiveProgress();
        Localize();
        logWriter = new Thread(WriteNetworkLog) { IsBackground = true, Name = "PSP Bridge log" };
        logWriter.Start();
        LogNetwork("session started port=" + Port);
        NormalizeStartup();
        new Thread(SampleSteam) { IsBackground = true, Name = "Steam status sampler" }.Start();
        server = new Thread(Serve) { IsBackground = true, Name = "PSP download feed" };
        server.Start();
        startupUpdate = new System.Windows.Forms.Timer { Interval = 2500 };
        startupUpdate.Tick += async delegate {
            startupUpdate.Stop();
            if (updateChecked) return;
            updateChecked = true;
            try {
                var version = await Task.Run(() => BridgeUpdater.CheckAtStartup());
                if (version == null || stopping.WaitOne(0)) return;
                string text = L("Version {0} is available. Use the tray menu to install it.",
                    "Je dostupná verze {0}. Nainstaluj ji z nabídky u hodin.",
                    "Доступна версия {0}. Установите её через меню значка.",
                    "バージョン {0} が利用できます。トレイメニューから更新できます。");
                tray.ShowBalloonTip(5000, "SteamPSPBridge", String.Format(text, version), ToolTipIcon.Info);
            }
            catch (Exception e) {
                if (!stopping.WaitOne(0)) LogNetwork("startup update check failed=" + e.GetType().Name);
            }
        };
        startupUpdate.Start();
        dashboardTimer = new System.Windows.Forms.Timer { Interval = 500 };
        dashboardTimer.Tick += delegate {
            if (dashboardSignal.WaitOne(0)) ShowDashboard();
            else if (dashboard != null && dashboard.Visible) RefreshDashboard();
        };
        dashboardTimer.Start();
        if (showOnStart) ShowDashboard();
    }

    private static string L(string en, string cs, string ru, string ja)
    {
        return BridgeLanguage.Text(en, cs, ru, ja);
    }

    private void Localize()
    {
        dashboardItem.Text = L("Open dashboard", "Otevřít ovládací panel", "Открыть панель", "パネルを開く");
        autoPair.Text = L("Enable automatic pairing", "Povolit automatické párování", "Разрешить автосопряжение", "自動ペアリングを許可");
        pairing.Text = L("Manual pairing code", "Ruční párovací kód", "Ручной код сопряжения", "手動ペアリングコード");
        startup.Text = L("Start bridge at Windows sign-in", "Spouštět bridge po přihlášení do Windows",
            "Запускать мост при входе в Windows", "Windows サインイン時にブリッジを起動");
        launchSteam.Text = L("Start Steam for exact progress", "Spustit Steam pro přesná procenta",
            "Запустить Steam для точного прогресса", "正確な進捗を取得するモードで Steam を起動");
        language.Text = L("Language", "Jazyk", "Язык", "言語");
        updateItem.Text = L("Check for updates", "Zkontrolovat aktualizace", "Проверить обновления", "更新を確認");
        quit.Text = L("Exit", "Ukončit", "Выход", "終了");
        for (int i = 0; i < language.DropDownItems.Count; i++)
            ((ToolStripMenuItem)language.DropDownItems[i]).Checked = i == BridgeLanguage.Selected;
        if (dashboard != null) dashboard.Localize();
    }

    private void ShowDashboard()
    {
        if (dashboard == null) {
            dashboard = new BridgeDashboard(appIcon);
            dashboard.Pair += () => autoPair.PerformClick();
            dashboard.ManualPair += ShowDashboardPairing;
            dashboard.Exact += async () => await StartExactSteam();
            dashboard.Updates += () => updateItem.PerformClick();
            dashboard.Logs += OpenBridgeLog;
            dashboard.Background += () => BackgroundConverter.Run(dashboard, token, Port, IsLan, backgroundStopping.Token);
            dashboard.Quit += () => ExitThread();
            dashboard.BridgeStartup += SetStartup;
            dashboard.SteamStartup += SetSteamStartup;
            dashboard.Language += index => language.DropDownItems[index].PerformClick();
        }
        dashboardAddresses = LocalAddresses();
        canLaunchSteam = File.Exists(Path.Combine(Steam.Root, "steam.exe"));
        RefreshDashboard();
        dashboard.Show();
        if (dashboard.WindowState == FormWindowState.Minimized) dashboard.WindowState = FormWindowState.Normal;
        dashboard.Activate();
    }

    private void ShowDashboardPairing()
    {
        var addresses = LocalAddresses();
        if (addresses.Length == 1) ShowCode(addresses[0]);
        else if (addresses.Length > 1) {
            var choices = new ContextMenuStrip();
            foreach (var ip in addresses) {
                var address = ip;
                choices.Items.Add(address.ToString(), null, delegate { ShowCode(address); });
            }
            choices.Closed += delegate { choices.Dispose(); };
            choices.Show(Cursor.Position);
        }
    }

    private void OpenBridgeLog()
    {
        string path = Path.Combine(DataFolder, "Bridge.log");
        try {
            if (File.Exists(path)) using (Process.Start(path)) { }
        }
        catch (Exception e) { MessageBox.Show(dashboard, e.Message, "SteamPSPBridge"); }
    }

    private void RefreshDashboard()
    {
        long now = DateTime.UtcNow.Ticks;
        long seen = Interlocked.Read(ref lastPspPoll);
        bool connected = seen > 0 && now - seen <= TimeSpan.FromSeconds(6).Ticks;
        int pairSeconds = (int)Math.Ceiling(Math.Max(0, Interlocked.Read(ref pairingUntil) - now) /
            (double)TimeSpan.TicksPerSecond);
        string snapshot = Utf8.GetString(downloadSnapshot);
        int line = snapshot.IndexOf('\n');
        string download = "", details = "";
        int percent = -1;
        if (line >= 0) {
            string[] fields = snapshot.Substring(0, line).Split(' ');
            int state, estimate, rate, eta;
            if (fields.Length == 6 && Int32.TryParse(fields[1], out state) && state > 0 &&
                Int32.TryParse(fields[2], out percent) && Int32.TryParse(fields[3], out estimate) &&
                Int32.TryParse(fields[4], out rate) && Int32.TryParse(fields[5], out eta)) {
                download = snapshot.Substring(line + 1);
                details = String.Format("{0:0.00} MB/s", rate / 1000.0);
                if (percent >= 0) details = String.Format("{0}{1:0.#}%   ·   {2}", estimate > 0 ? "~" : "", percent / 10.0, details);
                if (eta > 0) details += "   ·   " + TimeSpan.FromSeconds(eta).ToString(@"h\:mm\:ss");
            }
        }
        bool atSignIn;
        using (var key = StartupKey(false))
            atSignIn = key != null && OwnStartup(key.GetValue(StartupValue) as string);
        dashboard.RefreshStatus(connected, String.Join("  ·  ", dashboardAddresses.Take(2).Select(a => a.ToString())),
            pairSeconds, download, details, percent, direct.Current != null, canLaunchSteam && !restartingSteam,
            atSignIn, steamStartup.IsManaged, updateItem.Enabled);
    }

    private static string ReadToken()
    {
        Directory.CreateDirectory(DataFolder);
        string file = Path.Combine(DataFolder, "download-bridge.key");
        string existing = File.Exists(file) ? File.ReadAllText(file).Trim().ToLowerInvariant() : "";
        if (existing.Length == 24 && existing.All(c => "0123456789abcdef".Contains(c))) return existing;
        byte[] random = new byte[12];
        using (var generator = RandomNumberGenerator.Create()) generator.GetBytes(random);
        string created = Hex(random);
        File.WriteAllText(file, created, Utf8);
        return created;
    }

    private static string Hex(byte[] value) { return BitConverter.ToString(value).Replace("-", "").ToLowerInvariant(); }

    private static bool IsLan(IPAddress address)
    {
        if (address.AddressFamily != AddressFamily.InterNetwork) return false;
        var ip = address.GetAddressBytes();
        return ip[0] == 10 || (ip[0] == 172 && ip[1] >= 16 && ip[1] <= 31) ||
            (ip[0] == 192 && ip[1] == 168) || (ip[0] == 169 && ip[1] == 254);
    }

    private static IPAddress[] LocalAddresses()
    {
        return NetworkInterface.GetAllNetworkInterfaces()
            .Where(item => item.OperationalStatus == OperationalStatus.Up)
            .Select(item => item.GetIPProperties())
            .OrderByDescending(item => item.GatewayAddresses.Any(g => g.Address.AddressFamily == AddressFamily.InterNetwork))
            .SelectMany(item => item.UnicastAddresses).Select(item => item.Address)
            .Where(IsLan).Distinct().ToArray();
    }

    private static RegistryKey StartupKey(bool write)
    {
        return Registry.CurrentUser.OpenSubKey(@"Software\Microsoft\Windows\CurrentVersion\Run", write);
    }

    private string StartupCommand { get { return "\"" + Application.ExecutablePath + "\" --tray"; } }

    private bool OwnStartup(string value)
    {
        return String.Equals(value, StartupCommand, StringComparison.OrdinalIgnoreCase) ||
            String.Equals(value, "\"" + Application.ExecutablePath + "\"", StringComparison.OrdinalIgnoreCase);
    }

    private void NormalizeStartup()
    {
        try
        {
            using (var key = StartupKey(true))
            {
                if (key == null) return;
                string previous = key.GetValue(StartupValue) as string;
                if (OwnStartup(previous) && !String.Equals(previous, StartupCommand, StringComparison.OrdinalIgnoreCase))
                    key.SetValue(StartupValue, StartupCommand);
            }
        }
        catch (UnauthorizedAccessException) { LogNetwork("could not update the sign-in entry"); }
        catch (System.Security.SecurityException) { LogNetwork("could not update the sign-in entry"); }
        catch (IOException) { LogNetwork("could not update the sign-in entry"); }
    }

    private void SetStartup()
    {
        try
        {
            using (var key = StartupKey(true))
            {
                if (OwnStartup(key.GetValue(StartupValue) as string))
                    key.DeleteValue(StartupValue, false);
                else key.SetValue(StartupValue, StartupCommand);
            }
        }
        catch (Exception e) { MessageBox.Show(e.Message, "SteamPSPBridge"); }
    }

    private void RefreshMenu()
    {
        bool managed = steamStartup.IsManaged;
        steamStartupItem.Checked = managed;
        steamStartupItem.Text = managed && !steamStartup.IsApplied
            ? L("Steam exact progress at sign-in (setting changed)", "Spouštět Steam s přesnými procenty (nastavení změněno)",
                "Точный прогресс при входе (настройка изменена)", "サインイン時に正確な進捗を取得（設定が変更されました）")
            : L("Start Steam for exact progress at sign-in", "Spouštět Steam s přesnými procenty po přihlášení",
                "Запускать Steam с точным прогрессом при входе", "サインイン時に正確な進捗を取得するモードで Steam を起動");
        directStatus.Text = direct.Current != null
            ? L("Exact progress: active", "Přesná procenta: aktivní", "Точный прогресс: активен", "正確な進捗：有効")
            : L("Exact progress: unavailable", "Přesná procenta: nedostupná", "Точный прогресс: недоступен", "正確な進捗：利用不可");
        bool running = SteamRunning();
        launchSteam.Enabled = !restartingSteam && direct.Current == null && File.Exists(Path.Combine(Steam.Root, "steam.exe"));
        launchSteam.Text = running
            ? L("Restart Steam for exact progress", "Restartovat Steam pro přesná procenta",
                "Перезапустить Steam для точного прогресса", "正確な進捗を取得するモードで Steam を再起動")
            : L("Start Steam for exact progress", "Spustit Steam pro přesná procenta",
                "Запустить Steam для точного прогресса", "正確な進捗を取得するモードで Steam を起動");
        using (var key = StartupKey(false))
            startup.Checked = key != null && OwnStartup(key.GetValue(StartupValue) as string);
        foreach (ToolStripItem old in pairing.DropDownItems.Cast<ToolStripItem>().ToArray()) old.Dispose();
        foreach (var ip in LocalAddresses())
        {
            var address = ip;
            pairing.DropDownItems.Add(address.ToString(), null, delegate { ShowCode(address); });
        }
        pairing.Enabled = pairing.DropDownItems.Count > 0;
    }

    private void SetSteamStartup()
    {
        try
        {
            if (steamStartup.IsManaged) steamStartup.Disable();
            else
            {
                steamStartup.Enable(Path.Combine(Steam.Root, "steam.exe"));
                if (SteamRunning() && direct.Current == null)
                    tray.ShowBalloonTip(5000, "SteamPSPBridge",
                        L("Enabled for the next sign-in. Use Restart Steam for exact progress to activate it now.",
                          "Zapnuto pro další přihlášení. Pro okamžité použití zvol Restartovat Steam pro přesná procenta.",
                          "Включено для следующего входа. Для применения сейчас перезапустите Steam из меню.",
                          "次回のサインインから有効です。今使うにはメニューから Steam を再起動してください。"),
                        ToolTipIcon.Info);
            }
        }
        catch (Exception e) { MessageBox.Show(e.Message, "SteamPSPBridge"); }
    }

    private async Task StartExactSteam()
    {
        if (restartingSteam || direct.Current != null) return;
        restartingSteam = true;
        try
        {
            string executable = Path.Combine(Steam.Root, "steam.exe");
            if (SteamRunning())
            {
                using (Process.Start(executable, "-shutdown")) { }
                var elapsed = Stopwatch.StartNew();
                while (SteamRunning() && elapsed.ElapsedMilliseconds < 25000) await Task.Delay(250);
                if (SteamRunning()) throw new InvalidOperationException(L(
                    "Steam did not exit. Close any running game and try again.",
                    "Steam se neukončil. Zavři spuštěnou hru a zkus to znovu.",
                    "Steam не завершил работу. Закройте запущенную игру и повторите попытку.",
                    "Steam が終了しませんでした。実行中のゲームを閉じて再試行してください。"));
            }
            using (Process.Start(executable, SteamLogonStartup.DebugArgument)) { }
        }
        catch (Exception e) { MessageBox.Show(e.Message, "SteamPSPBridge"); }
        finally { restartingSteam = false; }
    }

    private void ShowCode(IPAddress address)
    {
        string code = Hex(address.GetAddressBytes()) + token;
        try { Clipboard.SetText(code); } catch (System.Runtime.InteropServices.ExternalException) { }
        MessageBox.Show(
            L("On PSP, use Settings → Bridge Customizations → Enter code manually.",
              "Na PSP zvol Nastavení → Přizpůsobení bridge → Zadat kód ručně.",
              "На PSP выберите Настройки → Настройки моста → Ввести код вручную.",
              "PSP の「設定」→「ブリッジのカスタマイズ」→「コードを手動で入力」を選んでください。") +
            "\n\n" + code.ToUpperInvariant() + "\n\n" +
            L("PC IP address: ", "IP počítače: ", "IP-адрес ПК: ", "PC の IP アドレス：") + address,
            L("PSP pairing code", "Párovací kód pro PSP", "Код сопряжения PSP", "PSP ペアリングコード"));
    }

    private void Serve()
    {
        var expected = Utf8.GetBytes("SPD1 " + token);
        long sequence = 0;
        while (true)
        {
            try
            {
                var remote = new IPEndPoint(IPAddress.Any, 0);
                byte[] request = udp.Receive(ref remote);
                if (!IsLan(remote.Address)) continue;
                string kind = RequestKind(request);
                if (kind == null) continue;
                long id = ++sequence;
                LogNetwork(String.Format(CultureInfo.InvariantCulture,
                    "rx id={0} type={1} from={2} bytes={3}", id, kind, remote, request.Length));
                switch (kind)
                {
                    case "SPD1":
                        if (Matches(expected, request)) {
                            Interlocked.Exchange(ref lastPspPoll, DateTime.UtcNow.Ticks);
                            SendReply(downloadSnapshot, remote, id);
                        } else
                            LogNetwork("ignored id=" + id + " reason=invalid_request_or_key");
                        break;
                    case "SPDA1":
                        TryAchievements(remote, request, id);
                        break;
                    case "SPDI1":
                        TryAchievementIcon(remote, request, id);
                        break;
                    case "SPDPAIR1":
                        TryPair(remote, request, id);
                        break;
                }
            }
            catch (ObjectDisposedException) { return; }
            catch (SocketException e)
            {
                if (e.SocketErrorCode == SocketError.Interrupted || e.SocketErrorCode == SocketError.OperationAborted) return;
                LogNetwork("socket error=" + e.SocketErrorCode + " code=" + e.NativeErrorCode);
                if (e.SocketErrorCode == SocketError.ConnectionReset) continue;
                Thread.Sleep(100);
            }
        }
    }

    private static readonly string[] RequestTypes = { "SPD1", "SPDA1", "SPDI1", "SPDPAIR1" };

    private static string RequestKind(byte[] request)
    {
        foreach (string type in RequestTypes)
        {
            if (request.Length <= type.Length || request[type.Length] != ' ') continue;
            int i = 0;
            while (i < type.Length && request[i] == type[i]) ++i;
            if (i == type.Length) return type;
        }
        return null;
    }

    private void SendReply(byte[] reply, IPEndPoint remote, long id)
    {
        try
        {
            int sent = udp.Send(reply, reply.Length, remote);
            LogNetwork(String.Format(CultureInfo.InvariantCulture,
                "tx id={0} to={1} bytes={2}", id, remote, sent));
        }
        catch (SocketException e)
        {
            LogNetwork("tx_failed id=" + id + " error=" + e.SocketErrorCode + " code=" + e.NativeErrorCode);
            throw;
        }
    }

    private void LogNetwork(string entry)
    {
        string line = DateTime.UtcNow.ToString("yyyy-MM-dd'T'HH:mm:ss.fff'Z'", CultureInfo.InvariantCulture) + " " + entry;
        if (!networkLog.TryAdd(line)) Interlocked.Increment(ref droppedLogLines);
    }

    private void WriteNetworkLog()
    {
        string path = Path.Combine(DataFolder, "Bridge.log");
        try
        {
            foreach (string first in networkLog.GetConsumingEnumerable())
            {
                var existing = new FileInfo(path);
                bool rotate = existing.Exists && existing.Length >= 2000000;
                if (rotate) File.Copy(path, path + ".1", true);
                using (var file = new FileStream(path, rotate ? FileMode.Create : FileMode.Append, FileAccess.Write, FileShare.Read))
                using (var writer = new StreamWriter(file, Utf8))
                {
                    int dropped = Interlocked.Exchange(ref droppedLogLines, 0);
                    if (dropped > 0) writer.WriteLine("dropped_log_lines=" + dropped);
                    writer.WriteLine(first);
                    string next;
                    while (networkLog.TryTake(out next)) writer.WriteLine(next);
                }
            }
        }
        catch (IOException e) { Trace.TraceWarning("SteamPSPBridge log: {0}", e.Message); }
        catch (UnauthorizedAccessException e) { Trace.TraceWarning("SteamPSPBridge log: {0}", e.Message); }
    }

    private bool TryAchievements(IPEndPoint remote, byte[] request, long id)
    {
        if (request.Length != 32 || request[30] != ' ' || request[31] < '0' || request[31] > '3') return false;
        var auth = new byte[30];
        Buffer.BlockCopy(request, 0, auth, 0, auth.Length);
        if (!Matches(Utf8.GetBytes("SPDA1 " + token), auth)) return false;
        int page = request[31] - '0';
        string account = activeAccount;
        if (achievementRefresh != null && achievementRefresh.IsCompleted)
        {
            if (achievementRefresh.Status == TaskStatus.RanToCompletion)
            {
                achievements = achievementRefresh.Result;
                achievementsAccount = requestedAccount;
            }
            else { var ignored = achievementRefresh.Exception; }
            achievementRefresh = null;
        }
        bool sameAccount = account == achievementsAccount;
        if (achievementRefresh == null && (achievements == null || !sameAccount ||
            achievementClock.ElapsedMilliseconds >= nextAchievementRefresh))
        {
            nextAchievementRefresh = achievementClock.ElapsedMilliseconds + 30000;
            requestedAccount = account;
            int revision = ++achievementRevision;
            achievementRefresh = Task.Run(() =>
            {
                var list = SteamAchievements.Latest(Steam.Root, account);
                return new AchievementSnapshot { Entries = list, Pages = EncodeAchievements(list, revision), Revision = revision };
            });
        }
        if (sameAccount && achievements != null)
            SendReply(achievements.Pages[page], remote, id);
        else LogNetwork("no_reply id=" + id + " reason=achievements_pending");
        return true;
    }

    private bool TryAchievementIcon(IPEndPoint remote, byte[] request, long id)
    {
        if (request.Length < 34 || request.Length > 46 ||
            !Encoding.ASCII.GetString(request, 0, 6).Equals("SPDI1 ", StringComparison.Ordinal)) return false;
        var auth = new byte[30];
        Buffer.BlockCopy(request, 0, auth, 0, auth.Length);
        if (!Matches(Utf8.GetBytes("SPDI1 " + token), auth)) return true;
        var args = Encoding.ASCII.GetString(request, 30, request.Length-30).Split(' ');
        int revision, index;
        if (args.Length != 3 || args[0].Length != 0 || !Int32.TryParse(args[1], out revision) ||
            !Int32.TryParse(args[2], out index) || achievements == null || revision != achievements.Revision ||
            index < 0 || index >= achievements.Entries.Length || activeAccount != achievementsAccount) return true;
        var item = achievements.Entries[index];
        string key = item.App.ToString(CultureInfo.InvariantCulture) + "/" + item.Icon;
        Task<byte[]> fetch;
        if (!achievementIcons.TryGetValue(key, out fetch))
        {
            if (achievementIcons.Count >= 64)
                foreach (var old in achievementIcons.Where(pair => pair.Value.IsCompleted).Select(pair => pair.Key).ToArray())
                    achievementIcons.Remove(old);
            fetch = Task.Run(() => SteamAchievements.IconPixels(Steam.Root, item));
            achievementIcons[key] = fetch;
        }
        if (!fetch.IsCompleted) {
            LogNetwork("no_reply id=" + id + " reason=icon_pending");
            return true;
        }
        byte[] pixels = fetch.Status == TaskStatus.RanToCompletion ? fetch.Result : new byte[0];
        if (fetch.IsFaulted) { var ignored = fetch.Exception; achievementIcons.Remove(key); }
        byte[] header = Utf8.GetBytes(String.Format(CultureInfo.InvariantCulture, "SPDI1 {0} {1}\n", revision, index));
        byte[] reply = new byte[header.Length + pixels.Length];
        Buffer.BlockCopy(header, 0, reply, 0, header.Length);
        Buffer.BlockCopy(pixels, 0, reply, header.Length, pixels.Length);
        SendReply(reply, remote, id);
        return true;
    }

    private static string WireText(string value)
    {
        string safe = new string((value ?? "").Where(c => !Char.IsControl(c)).Take(100).ToArray());
        int length = safe.Length;
        while (length > 0 && Utf8.GetByteCount(safe.Substring(0, length)) > 100)
        {
            length--;
            if (length > 0 && Char.IsHighSurrogate(safe[length-1])) length--;
        }
        return safe.Substring(0, length);
    }

    internal static byte[][] EncodeAchievements(SteamAchievements.Entry[] items, int revision)
    {
        var pages = new byte[4][];
        for (int page = 0; page < pages.Length; page++)
        {
            var message = new StringBuilder();
            message.AppendFormat(CultureInfo.InvariantCulture, "SPDA1 {0} {1} {2}\n", revision, page, items.Length);
            foreach (var item in items.Skip(page * 5).Take(5))
                message.Append(WireText(item.Title)).Append('\t').Append(WireText(item.Game)).Append('\n');
            pages[page] = Utf8.GetBytes(message.ToString());
        }
        return pages;
    }

    private bool TryPair(IPEndPoint remote, byte[] request, long id)
    {
        const string prefix = "SPDPAIR1 ";
        if (request.Length != prefix.Length + 16) return false;
        string text = Encoding.ASCII.GetString(request);
        if (!text.StartsWith(prefix, StringComparison.Ordinal)) return false;
        string nonce = text.Substring(prefix.Length);
        if (!nonce.All(c => "0123456789abcdef".Contains(c))) return true;

        long now = DateTime.UtcNow.Ticks;
        long allowed = Interlocked.Read(ref pairingUntil);
        if (now < allowed && Interlocked.CompareExchange(ref pairingUntil, 0, allowed) == allowed)
        {
            pairedAddress = remote.Address;
            pairedNonce = nonce;
            repeatUntil = now + TimeSpan.TicksPerSecond * 5;
        }
        if (now < repeatUntil && nonce == pairedNonce && remote.Address.Equals(pairedAddress))
        {
            byte[] answer = Utf8.GetBytes(prefix + nonce + " " + token);
            SendReply(answer, remote, id);
        }
        return true;
    }

    private static bool Matches(byte[] expected, byte[] request)
    {
        if (request.Length != expected.Length) return false;
        int diff = 0;
        for (int i = 0; i < expected.Length; ++i) diff |= expected[i] ^ request[i];
        return diff == 0;
    }

    private static bool SteamRunning()
    {
        var processes = Process.GetProcessesByName("steam");
        bool running = processes.Length > 0;
        foreach (var process in processes) process.Dispose();
        return running;
    }

    private void SampleSteam()
    {
        do
        {
            long started = achievementClock.ElapsedMilliseconds;
            try
            {
                activeAccount = Steam.ActiveId();
                downloadSnapshot = Sample();
            }
            catch (Exception e)
            {
                Trace.TraceWarning("SteamPSPBridge sampler: {0}", e);
            }
            int delay = (int)Math.Max(100, 1000 - (achievementClock.ElapsedMilliseconds - started));
            if (stopping.WaitOne(delay)) return;
        } while (true);
    }

    private byte[] Sample()
    {
        var live = direct.Current;
        if (live != null)
        {
            if (live.app == 0 || live.paused) return Encode(null);
            if (live.app != namedApp || String.IsNullOrEmpty(appName))
            {
                namedApp = live.app;
                try { appName = Steam.DownloadName(Steam.Root, live.app); }
                catch (IOException) { appName = null; }
                catch (UnauthorizedAccessException) { appName = null; }
            }
            return Encode(new Download
            {
                Name = appName ?? ("Steam App " + namedApp),
                ClientPercent = live.percent,
                ClientEta = live.eta,
                Mbps = Math.Max(0, live.bytesPerSecond) / 125000.0,
                Installing = live.bytesPerSecond <= 0 && live.diskBytesPerSecond > 0
            });
        }
        Download item = null;
        try
        {
            item = Steam.CurrentDownload(Steam.Root, DateTime.Now, SteamRunning());
        }
        catch (IOException) { }
        catch (UnauthorizedAccessException) { }
        return Encode(item);
    }

    internal static byte[] Encode(Download item)
    {
        if (item == null) return Utf8.GetBytes("SPD1 0 -1 0 0 0\n");
        int rate = (int)Math.Min(999999999, Math.Max(0, item.Mbps * 125));
        int eta = item.ClientEta.HasValue ? Math.Max(0, Math.Min(86401, item.ClientEta.Value)) :
            rate > 0 && !item.Installing && item.Total > item.Done
            ? (int)Math.Min(86401, Math.Ceiling((item.Total - item.Done) / (item.Mbps * 125000))) : 0;
        string name = new string((item.Name ?? "").Where(c => !Char.IsControl(c)).Take(75).ToArray());
        return Utf8.GetBytes(String.Format(CultureInfo.InvariantCulture, "SPD1 {0} {1} {2} {3} {4}\n{5}",
            item.Installing ? 2 : 1, item.ClientPercent.HasValue || item.Total > 0 ? (int)(item.ExactPercent * 10) : -1,
            item.Estimated ? 1 : 0, rate, eta, name));
    }

    protected override void ExitThreadCore()
    {
        stopping.Set();
        backgroundStopping.Cancel();
        startupUpdate.Dispose();
        dashboardTimer.Dispose();
        if (dashboard != null) dashboard.CloseForExit();
        tray.Visible = false;
        tray.Dispose();
        if (appIcon != null) appIcon.Dispose();
        menu.Dispose();
        udp.Close();
        if (server.Join(500)) {
            LogNetwork("session ended");
            networkLog.CompleteAdding();
            logWriter.Join(500);
        }
        direct.Dispose();
        base.ExitThreadCore();
    }
}
