using System;
using System.Diagnostics;
using System.IO;
using System.Linq;
using System.Net;
using System.Security.Cryptography;
using System.Text;
using System.Text.RegularExpressions;
using System.Threading.Tasks;
using System.Web.Script.Serialization;
using System.Windows.Forms;

internal static class BridgeUpdater
{
    internal const string VersionText = "1.5.0";
    private const string Api = "https://api.github.com/repos/skoleton/Steam-Panel-PSP/releases/latest";
    private const string AssetRoot = "https://github.com/skoleton/Steam-Panel-PSP/releases/download/";
    private const int Limit = 16 * 1024 * 1024;
    internal sealed class Release { public string tag_name { get; set; } public Asset[] assets { get; set; } }
    internal sealed class Asset
    {
        public string name { get; set; }
        public string browser_download_url { get; set; }
        public string digest { get; set; }
        public int size { get; set; }
    }

    private static Release ReadLatest()
    {
        return new JavaScriptSerializer().Deserialize<Release>(
            Encoding.UTF8.GetString(DownloadBytes(Api, 65536)));
    }

    private static Version ReleaseVersion(Release release)
    {
        Version published;
        if (release == null || !Regex.IsMatch(release.tag_name ?? "", @"\Av?[0-9]{1,3}\.[0-9]{1,3}\.[0-9]{1,3}\z") ||
            !Version.TryParse(release.tag_name.TrimStart('v'), out published)) return null;
        return published;
    }

    private static Asset WindowsAsset(Release release)
    {
        return (release.assets ?? new Asset[0]).FirstOrDefault(a => a.name == "SteamPSPBridge.exe" &&
            (a.browser_download_url ?? "").StartsWith(AssetRoot, StringComparison.Ordinal) &&
            a.size >= 64 && a.size <= Limit && ValidDigest(a.digest));
    }

    internal static Version CheckAtStartup()
    {
        var release = ReadLatest();
        var published = ReleaseVersion(release);
        return published != null && published.CompareTo(new Version(VersionText)) > 0 &&
            WindowsAsset(release) != null ? published : null;
    }

    internal static async Task<bool> CheckAndInstall(Func<string, string, string, string, string> translate)
    {
        var release = await Task.Run(() => ReadLatest());
        var published = ReleaseVersion(release);
        if (published == null)
        {
            MessageBox.Show(translate("No compatible update on GitHub yet.", "Na GitHubu zatím není kompatibilní aktualizace.",
                "На GitHub ещё нет совместимого обновления.", "対応する更新はまだありません。"), "SteamPSPBridge");
            return false;
        }
        if (published.CompareTo(new Version(VersionText)) <= 0)
        {
            MessageBox.Show(translate("You have the latest version.", "Máš nejnovější verzi.",
                "Установлена последняя версия.", "最新バージョンです。"), "SteamPSPBridge");
            return false;
        }
        Asset asset = WindowsAsset(release);
        if (asset == null) throw new InvalidDataException("This release has no verified Windows update.");
        string prompt = translate("Download and install version {0}?", "Stáhnout a nainstalovat verzi {0}?",
            "Скачать и установить версию {0}?", "バージョン {0} をダウンロードしてインストールしますか？");
        if (MessageBox.Show(String.Format(prompt, published), "SteamPSPBridge",
            MessageBoxButtons.YesNo, MessageBoxIcon.Question) != DialogResult.Yes) return false;

        string folder = Path.Combine(Path.GetTempPath(), "SteamPSPBridge-" + Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(folder);
        string next = Path.Combine(folder, "new.exe");
        string helper = Path.Combine(folder, "apply.exe");
        string live = Application.ExecutablePath;
        try
        {
            await Task.Run(() =>
            {
                using (var file = File.Create(next)) Download(asset.browser_download_url, file, asset.size, asset.size);
                Verify(next, asset.digest);
                File.Copy(live, helper);
            });
            string args = String.Format("--apply-update {0} \"{1}\" \"{2}\" {3}",
                Process.GetCurrentProcess().Id, live, next, asset.digest);
            using (Process.Start(new ProcessStartInfo(helper, args) { UseShellExecute = false })) { }
            return true;
        }
        catch
        {
            if (File.Exists(next)) File.Delete(next);
            if (File.Exists(helper)) File.Delete(helper);
            throw;
        }
    }

    private static bool ValidDigest(string digest)
    {
        return digest != null && digest.Length == 71 && digest.StartsWith("sha256:", StringComparison.Ordinal) &&
            digest.Skip(7).All(Uri.IsHexDigit);
    }

    private static void Verify(string path, string digest)
    {
        using (var sha = SHA256.Create())
        using (var file = File.OpenRead(path))
        {
            if (file.ReadByte() != 'M' || file.ReadByte() != 'Z') throw new InvalidDataException("Invalid Windows executable.");
            file.Position = 0;
            string actual = BitConverter.ToString(sha.ComputeHash(file)).Replace("-", "");
            if (!ValidDigest(digest) || !String.Equals(actual, digest.Substring(7), StringComparison.OrdinalIgnoreCase))
                throw new InvalidDataException("Update checksum does not match.");
        }
    }

    private static byte[] DownloadBytes(string url, int limit)
    {
        using (var buffer = new MemoryStream())
        {
            Download(url, buffer, limit, 0);
            return buffer.ToArray();
        }
    }

    private static void Download(string url, Stream target, int limit, int expected)
    {
        var uri = new Uri(url);
        var timer = Stopwatch.StartNew();
        for (int redirects = 0; redirects < 5; ++redirects)
        {
            if (uri.Scheme != "https" || (uri.Host != "api.github.com" && uri.Host != "github.com" &&
                uri.Host != "release-assets.githubusercontent.com" && uri.Host != "objects.githubusercontent.com"))
                throw new InvalidDataException("Unexpected update download host.");
            ServicePointManager.SecurityProtocol |= SecurityProtocolType.Tls12;
            var request = (HttpWebRequest)WebRequest.Create(uri);
            request.AllowAutoRedirect = false;
            request.UserAgent = "SteamPSPBridge-Updater/" + VersionText;
            request.Timeout = request.ReadWriteTimeout = 15000;
            using (var response = (HttpWebResponse)request.GetResponse())
            {
                int status = (int)response.StatusCode;
                if (status >= 300 && status < 400 && response.Headers["Location"] != null)
                {
                    uri = new Uri(uri, response.Headers["Location"]);
                    continue;
                }
                if (status != 200 || response.ContentLength > limit) throw new InvalidDataException("Invalid GitHub response.");
                using (var stream = response.GetResponseStream())
                {
                    byte[] data = new byte[16384];
                    int count, total = 0;
                    while ((count = stream.Read(data, 0, data.Length)) > 0)
                    {
                        total += count;
                        if (total > limit || timer.Elapsed.TotalMinutes >= 3)
                            throw new IOException("Update exceeded the download limit.");
                        target.Write(data, 0, count);
                    }
                    if (expected > 0 && total != expected) throw new IOException("Update download is incomplete.");
                }
                return;
            }
        }
        throw new IOException("Too many GitHub redirects.");
    }

    internal static void Apply(string[] args)
    {
        int parent;
        if (args.Length != 5 || !Int32.TryParse(args[1], out parent)) return;
        string live = args[2], next = args[3], digest = args[4], backup = live + ".bak";
        string replacement = live + ".update";
        bool copied = false;
        bool replaced = false;
        bool parentExited = false;
        try
        {
            try
            {
                using (var previous = Process.GetProcessById(parent))
                    if (!previous.WaitForExit(15000)) throw new IOException("SteamPSPBridge did not close.");
            }
            catch (ArgumentException) { }
            parentExited = true;
            Verify(next, digest);
            File.Copy(next, replacement, false);
            copied = true;
            Verify(replacement, digest);
            File.Replace(replacement, live, backup);
            replaced = true;
            using (Process.Start(new ProcessStartInfo(live, "--tray") { UseShellExecute = false })) { }
            try { File.Delete(next); } catch (IOException) { }
        }
        catch (Exception e)
        {
            string error = e.Message;
            if (parentExited) {
                try {
                    if (replaced) File.Replace(backup, live, null);
                    using (Process.Start(new ProcessStartInfo(live, "--tray") { UseShellExecute = false })) { }
                }
                catch (Exception restartError) { error += "\n" + restartError.Message; }
            }
            MessageBox.Show(error, "SteamPSPBridge update", MessageBoxButtons.OK, MessageBoxIcon.Error);
        }
        finally
        {
            if (copied && File.Exists(replacement)) File.Delete(replacement);
        }
    }
}
