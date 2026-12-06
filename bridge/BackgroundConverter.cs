using System;
using System.Diagnostics;
using System.Drawing;
using System.IO;
using System.IO.Compression;
using System.Net;
using System.Reflection;
using System.Text;
using System.Threading;
using System.Threading.Tasks;
using System.Windows.Forms;

internal static class BackgroundConverter
{
    private const int FrameSize = 240 * 136 * 2;
    private const int FramesPerSecond = 30;
    private const int MaxFrames = 15 * FramesPerSecond;
    private const int TitleBytes = 96;
    private static readonly UTF8Encoding Utf8 = new UTF8Encoding(false);

    private static string L(string en, string cs, string ru, string ja)
    {
        return BridgeLanguage.Text(en, cs, ru, ja);
    }

    private static string WindowTitle
    {
        get { return L("Animated background", "Animované pozadí", "Анимированный фон", "アニメーション背景"); }
    }

    internal static async Task Run(Form owner, string pairingToken, int port,
        Func<IPAddress, bool> isLan, CancellationToken stopping)
    {
        string source;
        using (var video = new OpenFileDialog {
            Title = L("Choose a video", "Vyber video", "Выберите видео", "動画を選択"),
            Filter = "Video|*.mp4;*.webm;*.mov;*.mkv;*.avi;*.gif;*.m4v|All files|*.*"
        })
        {
            if (video.ShowDialog(owner) != DialogResult.OK) return;
            source = video.FileName;
        }

        string title;
        DialogResult action = ChooseTitle(owner, Path.GetFileNameWithoutExtension(source), out title);
        if (action == DialogResult.Cancel) return;
        bool send = action == DialogResult.Yes;
        string exportFolder = null;
        if (!send)
        {
            using (var folder = new FolderBrowserDialog {
                Description = L("Select an export folder", "Vyber složku pro export", "Выберите папку", "保存先を選択")
            })
            {
                if (folder.ShowDialog(owner) != DialogResult.OK) return;
                exportFolder = folder.SelectedPath;
            }
        }

        using (var cancellation = CancellationTokenSource.CreateLinkedTokenSource(stopping))
        using (var progress = Dialog(new Size(450, 145)))
        {
            var status = new Label { Left = 18, Top = 18, Width = 414, Height = 48,
                Text = L("Converting video…", "Převádím video…", "Преобразование видео…", "動画を変換中…") };
            var bar = new ProgressBar { Left = 18, Top = 73, Width = 414, Height = 12, Style = ProgressBarStyle.Marquee };
            var cancel = new Button { Left = 332, Top = 99, Width = 100, Height = 30, Text = CancelText };
            cancel.Click += delegate { cancellation.Cancel(); };
            progress.Controls.AddRange(new Control[] { status, bar, cancel });
            progress.FormClosing += delegate { cancellation.Cancel(); };
            var progressText = new Progress<string>(message => { if (!progress.IsDisposed) status.Text = message; });
            progress.Show(owner);
            string workspace = NewWorkspace();
            try
            {
                string clip = Path.Combine(workspace, "converted.pbg");
                await Task.Run(() => {
                    ConvertClip(source, title, clip, workspace, cancellation.Token);
                    byte[] digest = BackgroundTransfer.Digest(clip);
                    if (send)
                    {
                        BackgroundTransfer.Send(clip, digest, pairingToken, port, isLan,
                            active => ((IProgress<string>)progressText).Report(active ? SendingText : WaitingText),
                            cancellation.Token);
                        return;
                    }

                    string destination = Path.Combine(exportFolder, BackgroundTransfer.FileName(digest));
                    Export(clip, destination);
                }, cancellation.Token);
                progress.Close();
                string message = send
                    ? L("The PSP saved the background.", "PSP pozadí uložilo.", "PSP сохранила фон.", "PSPに背景を保存しました。")
                    : L("The background was exported to ", "Pozadí je exportované do ", "Фон экспортирован в ", "背景の保存先: ") + exportFolder;
                MessageBox.Show(owner, title + "\n\n" + message, WindowTitle);
            }
            catch (OperationCanceledException) { }
            finally
            {
                if (!progress.IsDisposed) progress.Close();
                CleanupWorkspace(workspace);
            }
        }
    }

    private static Form Dialog(Size size)
    {
        return new Form { Text = WindowTitle, ClientSize = size, StartPosition = FormStartPosition.CenterParent,
            Font = new Font("Segoe UI", 10f), AutoScaleMode = AutoScaleMode.Dpi, FormBorderStyle = FormBorderStyle.FixedDialog,
            MinimizeBox = false, MaximizeBox = false, ShowInTaskbar = false };
    }

    private static string CancelText
    {
        get { return L("Cancel", "Zrušit", "Отмена", "キャンセル"); }
    }

    private static string WaitingText
    {
        get {
            return L("On the PSP, open Animated background → Receive from Bridge.",
                "Na PSP vyber Animované pozadí → Přijmout z Bridge.",
                "На PSP выберите Анимированный фон → Получить из Bridge.",
                "PSPでアニメーション背景 → Bridgeから受信を選択してください。");
        }
    }

    private static string SendingText
    {
        get { return L("Sending over Wi-Fi…", "Odesílám přes Wi-Fi…", "Передача по Wi-Fi…", "Wi-Fiで送信中…"); }
    }

    private static DialogResult ChooseTitle(Form owner, string initial, out string title)
    {
        while (Utf8.GetByteCount(initial) > TitleBytes) initial = initial.Substring(0, initial.Length - 1);
        using (var form = Dialog(new Size(450, 122)))
        {
            var label = new Label { Left = 18, Top = 14, Width = 414, Height = 20,
                Text = L("Background name", "Název pozadí", "Название фона", "背景の名前") };
            var field = new TextBox { Left = 18, Top = 38, Width = 414, MaxLength = TitleBytes, Text = initial };
            var send = new Button { Left = 18, Top = 76, Width = 155, Height = 30, DialogResult = DialogResult.Yes,
                Text = L("Send over Wi-Fi", "Poslat přes Wi-Fi", "Отправить по Wi-Fi", "Wi-Fiで送信") };
            var export = new Button { Left = 181, Top = 76, Width = 143, Height = 30, DialogResult = DialogResult.No,
                Text = L("Export file", "Exportovat soubor", "Экспорт файла", "ファイルを出力") };
            var cancel = new Button { Left = 332, Top = 76, Width = 100, Height = 30,
                DialogResult = DialogResult.Cancel, Text = CancelText };
            form.Controls.AddRange(new Control[] { label, field, send, export, cancel });
            form.AcceptButton = send;
            form.CancelButton = cancel;
            form.FormClosing += delegate(object sender, FormClosingEventArgs arguments) {
                if (form.DialogResult != DialogResult.Yes && form.DialogResult != DialogResult.No) return;
                if (ValidTitle(field.Text.Trim())) return;
                arguments.Cancel = true;
                MessageBox.Show(form, L("Enter a shorter background name.", "Zadej kratší název pozadí.",
                    "Введите более короткое название.", "短い名前を入力してください。"), WindowTitle);
            };
            var result = form.ShowDialog(owner);
            title = field.Text.Trim();
            return result == DialogResult.Yes || result == DialogResult.No ? result : DialogResult.Cancel;
        }
    }

    private static bool ValidTitle(string title)
    {
        if (String.IsNullOrWhiteSpace(title) || Utf8.GetByteCount(title) > TitleBytes) return false;
        foreach (char symbol in title) if (Char.IsControl(symbol)) return false;
        return true;
    }

    internal static string NewWorkspace()
    {
        string folder = Path.Combine(Path.GetTempPath(), "SteamPSPBridge-background-" + Guid.NewGuid().ToString("N"));
        return Directory.CreateDirectory(folder).FullName;
    }

    private static void CleanupWorkspace(string workspace)
    {
        foreach (string name in new[] { "ffmpeg.exe", "frames.raw", "converted.pbg" })
        {
            try { File.Delete(Path.Combine(workspace, name)); }
            catch (IOException) { }
            catch (UnauthorizedAccessException) { }
        }
        try { Directory.Delete(workspace); }
        catch (IOException) { }
        catch (UnauthorizedAccessException) { }
    }

    private static void Export(string source, string destination)
    {
        if (File.Exists(destination))
        {
            if (BackgroundTransfer.FileName(BackgroundTransfer.Digest(destination)) == Path.GetFileName(destination)) return;
            throw new IOException("An existing file has the same output name. Choose a different folder.");
        }
        string temporary = destination + "." + Guid.NewGuid().ToString("N") + ".part";
        try
        {
            File.Copy(source, temporary);
            File.Move(temporary, destination);
        }
        finally { File.Delete(temporary); }
    }

    internal static void ConvertClip(string source, string title, string destination, string workspace,
        CancellationToken cancellation)
    {
        if (!ValidTitle(title)) throw new ArgumentException("Enter a valid background name.");
        string ffmpeg = Path.Combine(workspace, "ffmpeg.exe");
        string raw = Path.Combine(workspace, "frames.raw");
        using (var archive = Assembly.GetExecutingAssembly().GetManifestResourceStream("SPSPB.FFmpeg.gz"))
        {
            if (archive == null) throw new InvalidDataException("The embedded video converter is missing.");
            using (var contents = new GZipStream(archive, CompressionMode.Decompress))
            using (var exe = File.Create(ffmpeg))
                contents.CopyTo(exe);
        }
        cancellation.ThrowIfCancellationRequested();

        var start = new ProcessStartInfo(ffmpeg,
            "-nostdin -v error -y -protocol_whitelist file -i \"" + source + "\" -map 0:v:0 -an " +
            "-vf fps=" + FramesPerSecond + ",scale=240:136:force_original_aspect_ratio=increase:flags=lanczos,crop=240:136,setsar=1 " +
            "-frames:v " + MaxFrames + " -pix_fmt bgr565le -threads 1 -f rawvideo \"" + raw + "\"")
        { UseShellExecute = false, CreateNoWindow = true, RedirectStandardError = true };
        using (var process = Process.Start(start))
        {
            var errors = process.StandardError.ReadToEndAsync();
            var timer = Stopwatch.StartNew();
            while (!process.WaitForExit(200))
            {
                if (!cancellation.IsCancellationRequested && timer.Elapsed < TimeSpan.FromMinutes(2)) continue;
                try { process.Kill(); } catch (InvalidOperationException) { }
                process.WaitForExit();
                cancellation.ThrowIfCancellationRequested();
                throw new TimeoutException("Video conversion timed out.");
            }
            if (process.ExitCode != 0) throw new IOException(errors.GetAwaiter().GetResult().Trim());
        }

        long length = new FileInfo(raw).Length;
        if (length < FrameSize || length > MaxFrames * FrameSize || length % FrameSize != 0)
            throw new IOException("The video did not produce valid PSP frames.");
        int frames = (int)(length / FrameSize);
        byte[] name = Utf8.GetBytes(title);
        var positions = new uint[frames + 1];
        using (var pixels = new BinaryReader(File.OpenRead(raw)))
        using (var output = new BinaryWriter(File.Create(destination)))
        {
            output.Write(new byte[] { 80, 66, 71, 51 });
            output.Write(FramesPerSecond);
            output.Write(name.Length);
            output.Write(name);
            long startOfImage = output.BaseStream.Position;
            output.Write(new byte[] { 80, 66, 71, 49 });
            output.Write(frames);
            foreach (uint position in positions) output.Write(position);
            for (int i = 0; i < frames; i++)
            {
                cancellation.ThrowIfCancellationRequested();
                positions[i] = (uint)(output.BaseStream.Position - startOfImage);
                byte[] frame = pixels.ReadBytes(FrameSize);
                if (frame.Length != FrameSize) throw new EndOfStreamException();
                using (var deflate = new DeflateStream(output.BaseStream, CompressionLevel.Fastest, true))
                    deflate.Write(frame, 0, frame.Length);
            }
            positions[frames] = (uint)(output.BaseStream.Position - startOfImage);
            output.BaseStream.Position = startOfImage + 8;
            foreach (uint position in positions) output.Write(position);
        }
    }
}
