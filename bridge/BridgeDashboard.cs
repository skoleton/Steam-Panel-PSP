using System;
using System.Drawing;
using System.Reflection;
using System.Threading.Tasks;
using System.Windows.Forms;

internal sealed class BridgeDashboard : Form
{
    private static readonly Color Canvas = Color.FromArgb(15, 25, 38);
    private static readonly Color Card = Color.FromArgb(26, 42, 59);
    private static readonly Color Ink = Color.FromArgb(239, 247, 252);
    private static readonly Color Muted = Color.FromArgb(166, 190, 210);
    private static readonly Color Blue = Color.FromArgb(112, 203, 245);
    private static readonly Color Green = Color.FromArgb(131, 224, 172);
    private readonly Label linkTitle, linkDetail, steamTitle, steamDetail, pairingDetail;
    private readonly Panel progress;
    private int progressValue;
    private readonly Button autoPair, manualPair, exact, updates, logs, quit, background;
    private readonly CheckBox bridgeStartup, steamStartup;
    private readonly ComboBox languages;
    private readonly Label connectionHeading, steamHeading, pairingHeading, settingsHeading, languageLabel;
    private bool syncing, closingForExit;

    internal event Action Pair, ManualPair, Exact, Updates, Logs, Quit, BridgeStartup, SteamStartup;
    internal event Func<Task> Background;
    internal event Action<int> Language;

    internal BridgeDashboard(Icon icon)
    {
        Text = "SteamPSPBridge";
        if (icon != null) Icon = icon;
        StartPosition = FormStartPosition.CenterScreen;
        AutoScaleMode = AutoScaleMode.Dpi;
        Font = new Font("Segoe UI", 10f);
        ClientSize = new Size(830, 500);
        MinimumSize = new Size(740, 530);
        BackColor = Canvas;
        ForeColor = Ink;

        var root = new TableLayoutPanel { Dock = DockStyle.Fill, ColumnCount = 1, RowCount = 3,
            Padding = new Padding(23, 16, 23, 16), BackColor = Canvas };
        root.RowStyles.Add(new RowStyle(SizeType.Absolute, 69));
        root.RowStyles.Add(new RowStyle(SizeType.Percent, 100));
        root.RowStyles.Add(new RowStyle(SizeType.Absolute, 44));
        Controls.Add(root);

        var header = new FlowLayoutPanel { Dock = DockStyle.Fill, WrapContents = false, Margin = new Padding(0) };
        using (var artwork = Assembly.GetExecutingAssembly().GetManifestResourceStream("SPSPB.Dashboard.png")) {
            if (artwork != null) using (var source = Image.FromStream(artwork)) {
                var iconBitmap = new Bitmap(source);
                header.Controls.Add(new PictureBox { Size = new Size(46, 46), SizeMode = PictureBoxSizeMode.Zoom,
                    Image = iconBitmap, Margin = new Padding(0, 3, 10, 0) });
                Disposed += delegate { iconBitmap.Dispose(); };
            }
        }
        var title = TextLabel("SteamPSPBridge", 25, FontStyle.Bold, Ink);
        title.Margin = new Padding(0, 0, 0, 0);
        header.Controls.Add(title);
        root.Controls.Add(header, 0, 0);

        var grid = new TableLayoutPanel { Dock = DockStyle.Fill, ColumnCount = 2, RowCount = 2, Margin = new Padding(0) };
        grid.ColumnStyles.Add(new ColumnStyle(SizeType.Percent, 50));
        grid.ColumnStyles.Add(new ColumnStyle(SizeType.Percent, 50));
        grid.RowStyles.Add(new RowStyle(SizeType.Percent, 43));
        grid.RowStyles.Add(new RowStyle(SizeType.Percent, 57));
        root.Controls.Add(grid, 0, 1);
        var connection = AddCard(grid, 0, 0);
        var steam = AddCard(grid, 1, 0);
        var pairing = AddCard(grid, 0, 1);
        var settings = AddCard(grid, 1, 1);

        connectionHeading = AddHeading(connection);
        linkTitle = AddText(connection, 16, FontStyle.Bold, Ink);
        linkDetail = AddText(connection, 10, FontStyle.Regular, Muted);
        steamHeading = AddHeading(steam);
        steamTitle = AddText(steam, 13, FontStyle.Bold, Ink);
        steamDetail = AddText(steam, 10, FontStyle.Regular, Muted);
        progress = new Panel { Width = 285, Height = 6, BackColor = Canvas, Visible = false,
            Margin = new Padding(0, 5, 0, 0) };
        progress.Paint += delegate(object sender, PaintEventArgs e) {
            using (var fill = new SolidBrush(Blue))
                e.Graphics.FillRectangle(fill, 0, 0, progress.Width * progressValue / 1000, progress.Height);
        };
        steam.Controls.Add(progress);

        pairingHeading = AddHeading(pairing);
        pairingDetail = AddText(pairing, 10, FontStyle.Regular, Muted);
        autoPair = AddButton(pairing, true, () => { if (Pair != null) Pair(); });
        manualPair = AddButton(pairing, false, () => { if (ManualPair != null) ManualPair(); });

        settingsHeading = AddHeading(settings);
        exact = AddButton(settings, false, () => { if (Exact != null) Exact(); });
        bridgeStartup = AddCheck(settings, () => { if (BridgeStartup != null) BridgeStartup(); });
        steamStartup = AddCheck(settings, () => { if (SteamStartup != null) SteamStartup(); });
        var languageRow = new FlowLayoutPanel { AutoSize = true, WrapContents = false, Margin = new Padding(0) };
        languageLabel = TextLabel("", 10, FontStyle.Regular, Muted);
        languageLabel.Margin = new Padding(0, 4, 8, 0);
        languageRow.Controls.Add(languageLabel);
        languages = new ComboBox { DropDownStyle = ComboBoxStyle.DropDownList, Width = 128,
            BackColor = Canvas, ForeColor = Ink, FlatStyle = FlatStyle.Flat };
        languages.Items.AddRange(BridgeLanguage.Names);
        languages.SelectedIndexChanged += delegate {
            if (!syncing && Language != null && languages.SelectedIndex >= 0) Language(languages.SelectedIndex);
        };
        languageRow.Controls.Add(languages);
        settings.Controls.Add(languageRow);

        var footer = new FlowLayoutPanel { Dock = DockStyle.Fill, WrapContents = false, Margin = new Padding(0, 6, 0, 0) };
        var version = TextLabel("v" + BridgeUpdater.VersionText, 10, FontStyle.Regular, Muted);
        version.Margin = new Padding(2, 8, 17, 0);
        footer.Controls.Add(version);
        updates = AddButton(footer, false, () => { if (Updates != null) Updates(); });
        logs = AddButton(footer, false, () => { if (Logs != null) Logs(); });
        quit = AddButton(footer, false, () => { if (Quit != null) Quit(); });
        background = AddButton(footer, false, async () => {
            background.Enabled = false;
            try { if (Background != null) await Background(); }
            catch (Exception error) { MessageBox.Show(this, error.Message, "Animated background"); }
            finally { if (!background.IsDisposed) background.Enabled = true; }
        });
        root.Controls.Add(footer, 0, 2);
        Localize();
    }

    private static string L(string en, string cs, string ru, string ja)
    {
        return BridgeLanguage.Text(en, cs, ru, ja);
    }

    internal void Localize()
    {
        connectionHeading.Text = L("PSP connection", "Připojení PSP", "Подключение PSP", "PSP の接続");
        steamHeading.Text = L("Steam download", "Stahování na Steamu", "Загрузки Steam", "Steam のダウンロード");
        pairingHeading.Text = L("Pair a PSP", "Spárovat PSP", "Сопряжение PSP", "PSP とペアリング");
        settingsHeading.Text = L("Settings", "Nastavení", "Настройки", "設定");
        autoPair.Text = L("Pair automatically", "Automaticky spárovat", "Автосопряжение", "自動ペアリング");
        manualPair.Text = L("Manual pairing code", "Ruční párovací kód", "Ручной код сопряжения", "手動ペアリングコード");
        bridgeStartup.Text = L("Start Bridge at Windows sign-in", "Spustit Bridge při přihlášení", "Запускать мост при входе", "ログイン時に Bridge を起動");
        steamStartup.Text = L("Start Steam for exact progress", "Spustit Steam s přesnými procenty", "Запускать Steam для точного прогресса", "正確な進捗で Steam を起動");
        languageLabel.Text = L("Language", "Jazyk", "Язык", "言語");
        updates.Text = L("Check for updates", "Zkontrolovat aktualizace", "Проверить обновления", "更新を確認");
        logs.Text = L("Open log", "Otevřít log", "Открыть журнал", "ログを開く");
        background.Text = L("Convert background", "Převést pozadí", "Конвертировать фон", "背景を変換");
        quit.Text = L("Exit Bridge", "Ukončit Bridge", "Выйти из моста", "Bridge を終了");
        syncing = true;
        languages.SelectedIndex = BridgeLanguage.Selected;
        syncing = false;
    }

    internal void RefreshStatus(bool connected, string address, int pairSeconds, string download,
        string details, int percent, bool exactRunning, bool canExact, bool atSignIn, bool exactAtSignIn, bool canUpdate)
    {
        linkTitle.Text = connected ? L("PSP connected", "PSP připojeno", "PSP подключена", "PSP 接続済み") :
            L("Waiting for PSP", "Čekám na PSP", "Ожидание PSP", "PSP を待っています");
        linkTitle.ForeColor = connected ? Green : Ink;
        linkDetail.Text = address;
        pairingDetail.Text = pairSeconds > 0
            ? String.Format(L("Pair from the PSP within {0} s.", "Na PSP zahaj párování do {0} s.",
                "Начните сопряжение на PSP в течение {0} с.", "残り {0} 秒以内に PSP で接続してください。"), pairSeconds)
            : L("Use the Bridge menu on the PSP.", "Na PSP otevři nastavení Bridge.",
                "Откройте настройки моста на PSP.", "PSP の Bridge 設定を開きます。");
        pairingDetail.ForeColor = pairSeconds > 0 ? Blue : Muted;
        autoPair.Enabled = manualPair.Enabled = address.Length > 0;
        steamTitle.Text = download.Length > 0 ? download :
            L("No active download", "Žádné aktivní stahování", "Нет активных загрузок", "ダウンロードなし");
        steamDetail.Text = details.Length > 0 ? details : exactRunning
            ? L("Exact progress active", "Přesná procenta aktivní", "Точный прогресс включён", "正確な進捗が有効")
            : L("Waiting for Steam download activity", "Čekám na stahování ze Steamu", "Ожидание загрузок Steam", "Steam のダウンロードを待っています");
        progress.Visible = percent >= 0;
        if (percent >= 0 && progressValue != percent) {
            progressValue = Math.Min(1000, percent);
            progress.Invalidate();
        }
        exact.Text = exactRunning ? L("Exact progress active", "Přesná procenta aktivní", "Точный прогресс включён", "正確な進捗が有効") :
            L("Enable exact progress", "Zapnout přesná procenta", "Включить точный прогресс", "正確な進捗を有効にする");
        exact.Enabled = canExact && !exactRunning;
        updates.Enabled = canUpdate;
        syncing = true;
        bridgeStartup.Checked = atSignIn;
        steamStartup.Checked = exactAtSignIn;
        syncing = false;
    }

    protected override void OnFormClosing(FormClosingEventArgs e)
    {
        if (!closingForExit && e.CloseReason == CloseReason.UserClosing) {
            e.Cancel = true;
            Hide();
        }
        base.OnFormClosing(e);
    }

    internal void CloseForExit()
    {
        closingForExit = true;
        Close();
    }

    private static FlowLayoutPanel AddCard(TableLayoutPanel grid, int column, int row)
    {
        var panel = new FlowLayoutPanel { Dock = DockStyle.Fill, FlowDirection = FlowDirection.TopDown, WrapContents = false,
            Padding = new Padding(15, 11, 12, 9), Margin = new Padding(3), BackColor = Card };
        grid.Controls.Add(panel, column, row);
        return panel;
    }

    private static Label TextLabel(string text, float size, FontStyle weight, Color color)
    {
        return new Label { Text = text, AutoSize = true, ForeColor = color, Font = new Font("Segoe UI", size, weight),
            Margin = new Padding(0, 0, 0, 4), MaximumSize = new Size(320, 0) };
    }

    private static Label AddHeading(Control parent)
    {
        return AddText(parent, 11, FontStyle.Bold, Blue);
    }

    private static Label AddText(Control parent, float size, FontStyle weight, Color color)
    {
        var label = TextLabel("", size, weight, color);
        parent.Controls.Add(label);
        return label;
    }

    private static Button AddButton(Control parent, bool primary, Action action)
    {
        var button = new DashboardButton { AutoSize = true, AutoSizeMode = AutoSizeMode.GrowAndShrink, FlatStyle = FlatStyle.Flat,
            Height = 31, MinimumSize = new Size(0, 30), Padding = new Padding(9, 0, 9, 0),
            BackColor = primary ? Color.FromArgb(38, 103, 148) : Color.FromArgb(38, 60, 80),
            ForeColor = Ink, Margin = new Padding(0, 1, 7, 5), UseVisualStyleBackColor = false };
        button.FlatAppearance.BorderSize = 0;
        button.Click += delegate { action(); };
        parent.Controls.Add(button);
        return button;
    }

    private sealed class DashboardButton : Button
    {
        protected override void OnPaint(PaintEventArgs e)
        {
            if (Enabled) { base.OnPaint(e); return; }
            e.Graphics.Clear(BackColor);
            TextRenderer.DrawText(e.Graphics, Text, Font, ClientRectangle, Muted,
                TextFormatFlags.HorizontalCenter | TextFormatFlags.VerticalCenter | TextFormatFlags.NoPadding);
        }
    }

    private CheckBox AddCheck(Control parent, Action action)
    {
        var check = new CheckBox { AutoSize = true, ForeColor = Ink, Margin = new Padding(0, 0, 0, 4) };
        check.Click += delegate { if (!syncing) action(); };
        parent.Controls.Add(check);
        return check;
    }
}
