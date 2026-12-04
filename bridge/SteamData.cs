using System;
using System.IO;
using System.Text;
using System.Text.RegularExpressions;
using System.Collections.Generic;
using System.Linq;
using System.Net;
using System.Globalization;
using System.Web.Script.Serialization;
using Microsoft.Win32;

internal sealed class Friend
{
    public string steamid { get; set; }
    public string personaname { get; set; }
    public int personastate { get; set; }
    public string gameextrainfo { get; set; }
    public string gameid { get; set; }
    public string avatar { get; set; }
    public bool Playing { get { return !String.IsNullOrEmpty(gameid) || !String.IsNullOrEmpty(gameextrainfo); } }
}

internal sealed class Download
{
    public string Name;
    public long Done, Total;
    public double Mbps;
    public bool Installing, Estimated;
    public int? ClientPercent, ClientEta;
    public double ExactPercent { get { return ClientPercent.HasValue ? ClientPercent.Value : Total <= 0 ? 0 : Math.Min(100, 100.0 * Done / Total); } }
    public int Percent { get { return (int)ExactPercent; } }
}

internal static class Steam
{
    internal static readonly string Root = (Registry.GetValue(@"HKEY_CURRENT_USER\Software\Valve\Steam", "SteamPath", "") as string ?? "").Replace('/', '\\');
    private static readonly Regex Pair = new Regex(@"(?m)^\s*""([^""\r\n]+)""[ \t]+""((?:\\.|[^""\r\n])*)""", RegexOptions.Compiled);
    private static readonly Regex Event = new Regex(@"^\[([^\]]+)\] AppID (\d+) App update changed : (.*)$", RegexOptions.Compiled);
    private static readonly Regex Started = new Regex(@"^\[([^\]]+)\] AppID (\d+) update started : download (\d+)/(\d+)", RegexOptions.Compiled);
    private static readonly Regex Rate = new Regex(@"^\[([^\]]+)\] Current download rate: ([\d.]+) Mbps", RegexOptions.Compiled);
    private static readonly Regex Aggregate = new Regex(@"^\[([^\]]+)\] stats: \(Invalid, 0\) : (\d+) Bytes, (\d+) sec", RegexOptions.Compiled);

    private sealed class TransferMeasurement
    {
        internal DateTime End;
        internal long Bytes, Seconds;
    }

    private static bool LogTime(Match line, out DateTime stamp)
    {
        return DateTime.TryParseExact(line.Groups[1].Value, "yyyy-MM-dd HH:mm:ss",
            CultureInfo.InvariantCulture, DateTimeStyles.None, out stamp);
    }

    private static double EstimateFromRates(DateTime from, DateTime to, List<KeyValuePair<DateTime, double>> rates)
    {
        double result = 0, last = 0;
        DateTime lastTime = DateTime.MinValue;
        foreach (var sample in rates)
        {
            if (sample.Key > from)
            {
                var until = sample.Key < to ? sample.Key : to;
                var first = sample.Key.AddSeconds(-90);
                if (first < from) first = from;
                if (until > first) result += (until - first).TotalSeconds * sample.Value * 125000;
                from = until;
                if (from >= to) return result;
            }
            last = sample.Value;
            lastTime = sample.Key;
        }
        var expires = lastTime.AddSeconds(90);
        if (to > expires) to = expires;
        if (to > from) result += (to - from).TotalSeconds * last * 125000;
        return result;
    }

    internal static string ActiveId()
    {
        var user = Registry.GetValue(@"HKEY_CURRENT_USER\Software\Valve\Steam\ActiveProcess", "ActiveUser", 0);
        if (!(user is int) || (int)user == 0) return "";
        return (76561197960265728L + unchecked((uint)(int)user)).ToString(CultureInfo.InvariantCulture);
    }

    private static bool IsId(string id) { return Regex.IsMatch(id ?? "", @"^\d{17}$"); }

    internal static Friend[] Friends(string key, string id)
    {
        var list = Get<FriendListResponse>("GetFriendList/v1/", key, "&relationship=friend&steamid=" + id);
        if (list == null || list.friendslist == null)
            throw new InvalidOperationException("Steam nezpřístupnil seznam přátel. Zkontroluj soukromí profilu.");
        var ids = (list.friendslist.friends ?? new Friend[0]).Select(f => f.steamid)
            .Where(IsId).Distinct().ToArray();
        var online = new List<Friend>();
        for (int i = 0; i < ids.Length; i += 100)
        {
            var group = String.Join(",", ids.Skip(i).Take(100));
            var summaries = Get<PlayerResponse>("GetPlayerSummaries/v2/", key, "&steamids=" + group);
            if (summaries == null || summaries.response == null || summaries.response.players == null)
                throw new InvalidOperationException("Steam neposlal stav přátel.");
            online.AddRange(summaries.response.players.Where(f => f.personastate > 0 || f.Playing));
        }
        return online.OrderByDescending(f => f.Playing).ThenBy(f => f.personaname, StringComparer.CurrentCultureIgnoreCase).ToArray();
    }

    private static T Get<T>(string endpoint, string key, string arguments)
    {
        var url = "https://api.steampowered.com/ISteamUser/" + endpoint + "?key=" + Uri.EscapeDataString(key) + arguments;
        var request = (HttpWebRequest)WebRequest.Create(url);
        request.AllowAutoRedirect = false;
        request.Timeout = 10000;
        request.ReadWriteTimeout = 10000;
        try
        {
            using (var response = request.GetResponse())
            using (var reader = new StreamReader(response.GetResponseStream()))
                return new JavaScriptSerializer().Deserialize<T>(reader.ReadToEnd());
        }
        catch (WebException e)
        {
            var response = e.Response as HttpWebResponse;
            if (response != null)
            {
                var status = response.StatusCode;
                response.Close();
                if (status == HttpStatusCode.Unauthorized || status == HttpStatusCode.Forbidden)
                    throw new InvalidOperationException("Steam odmítl přístup. Zkontroluj API klíč a viditelnost seznamu přátel.");
            }
            throw new InvalidOperationException("Steam API je momentálně nedostupné.");
        }
    }

    private sealed class FriendListResponse { public FriendList friendslist { get; set; } }
    private sealed class FriendList { public Friend[] friends { get; set; } }
    private sealed class PlayerResponse { public PlayerList response { get; set; } }
    private sealed class PlayerList { public Friend[] players { get; set; } }

    private static string ReadShared(string path, bool tail)
    {
        using (var file = File.Open(path, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete))
        {
            if (tail && file.Length > 524288) file.Position = file.Length - 524288;
            using (var reader = new StreamReader(file)) return reader.ReadToEnd();
        }
    }

    private static long Number(string value)
    {
        long number;
        return Int64.TryParse(value, NumberStyles.None, CultureInfo.InvariantCulture, out number) ? number : 0;
    }

    private static string Value(string text, string field)
    {
        foreach (Match pair in Pair.Matches(text))
            if (String.Equals(pair.Groups[1].Value, field, StringComparison.OrdinalIgnoreCase))
                return pair.Groups[2].Value.Replace(@"\\", @"\").Replace("\\\"", "\"");
        return "";
    }

    private static IEnumerable<string> Manifests(string root, string appId)
    {
        var libraries = new List<string> { root };
        var registry = Path.Combine(root, "steamapps", "libraryfolders.vdf");
        if (File.Exists(registry))
            foreach (Match path in Pair.Matches(ReadShared(registry, false)))
                if (path.Groups[1].Value == "path") libraries.Add(path.Groups[2].Value.Replace(@"\\", @"\"));
        foreach (var library in libraries.Distinct(StringComparer.OrdinalIgnoreCase))
        {
            var manifest = Path.Combine(library, "steamapps", "appmanifest_" + appId + ".acf");
            if (File.Exists(manifest)) yield return manifest;
        }
    }

    internal static string DownloadName(string root, long appId)
    {
        string id = appId.ToString(CultureInfo.InvariantCulture);
        foreach (var manifest in Manifests(root, id))
        {
            string name = Value(ReadShared(manifest, false), "name");
            if (name.Length != 0) return name;
        }
        return "Steam App " + id;
    }

    internal static Download CurrentDownload(string root, DateTime now, bool running)
    {
        if (String.IsNullOrWhiteSpace(root) || !running) return null;
        string active = "", state = "", pendingApp = "";
        DateTime anchor = DateTime.MinValue, rateTime = DateTime.MinValue;
        long anchorDone = 0, anchorTotal = 0;
        double mbps = 0;
        var rates = new List<KeyValuePair<DateTime, double>>();
        var measurements = new List<TransferMeasurement>();
        var log = ReadShared(Path.Combine(root, "logs", "content_log.txt"), true);
        foreach (var line in log.Split('\n'))
        {
            var change = Event.Match(line.TrimEnd('\r'));
            if (change.Success)
            {
                string app = change.Groups[2].Value, flags = change.Groups[3].Value;
                if (flags.Contains("Running Update"))
                {
                    if (app != active)
                    {
                        if (app != pendingApp) { anchor = DateTime.MinValue; anchorDone = anchorTotal = 0; }
                        rateTime = DateTime.MinValue;
                        mbps = 0;
                        rates.Clear();
                        measurements.Clear();
                    }
                    active = app;
                    state = flags;
                }
                else if (active == app) { active = state = ""; rateTime = DateTime.MinValue; mbps = 0; }
                continue;
            }
            var begin = Started.Match(line);
            DateTime stamp;
            if (begin.Success && LogTime(begin, out stamp))
            {
                pendingApp = begin.Groups[2].Value;
                anchor = stamp;
                anchorDone = Number(begin.Groups[3].Value);
                anchorTotal = Number(begin.Groups[4].Value);
                continue;
            }
            var rate = Rate.Match(line);
            if (rate.Success && active != "" && state.Contains("Downloading") && LogTime(rate, out stamp))
            {
                rateTime = stamp;
                Double.TryParse(rate.Groups[2].Value, NumberStyles.AllowDecimalPoint, CultureInfo.InvariantCulture, out mbps);
                rates.Add(new KeyValuePair<DateTime, double>(stamp, mbps));
                continue;
            }
            var aggregate = Aggregate.Match(line);
            if (aggregate.Success && active != "" && state.Contains("Downloading") && LogTime(aggregate, out stamp))
            {
                long seconds = Number(aggregate.Groups[3].Value);
                if (seconds > 0 && seconds <= 86400)
                    measurements.Add(new TransferMeasurement
                    {
                        End = stamp, Seconds = seconds, Bytes = Number(aggregate.Groups[2].Value)
                    });
            }
        }
        if (active == "") return null;
        var result = new Download { Name = "Steam App " + active, Done = anchorDone, Total = anchorTotal,
            Installing = !state.Contains("Downloading") && (state.Contains("Staging") || state.Contains("Committing") || state.Contains("Verifying")) };
        if (pendingApp != active) result.Done = result.Total = 0;
        foreach (var manifest in Manifests(root, active))
        {
            var text = ReadShared(manifest, false);
            var name = Value(text, "name");
            if (name != "") result.Name = name;
            var total = Number(Value(text, result.Installing ? "BytesToStage" : "BytesToDownload"));
            if (total <= 0) continue;
            var done = Number(Value(text, result.Installing ? "BytesStaged" : "BytesDownloaded"));
            var written = File.GetLastWriteTime(manifest);
            if (result.Installing || result.Total <= 0 || (written > anchor && done >= result.Done))
            {
                result.Total = total;
                result.Done = done;
                anchor = written;
            }
            break;
        }
        if (!result.Installing && state.Contains("Downloading"))
        {
            if (now <= rateTime.AddSeconds(90)) result.Mbps = mbps;
            if (anchor != DateTime.MinValue && now > anchor && result.Total > result.Done)
            {
                DateTime cursor = anchor;
                double extra = 0;
                foreach (var measurement in measurements)
                {
                    if (measurement.End <= cursor || measurement.End > now) continue;
                    DateTime start = measurement.End.AddSeconds(-measurement.Seconds);
                    if (start > cursor) extra += EstimateFromRates(cursor, start, rates);
                    else start = cursor;
                    extra += measurement.Bytes * ((measurement.End - start).TotalSeconds / measurement.Seconds);
                    cursor = measurement.End;
                }
                extra += EstimateFromRates(cursor, now, rates);
                long counted = (long)Math.Min(result.Total - result.Done - 1, Math.Max(0, extra));
                result.Done += counted;
                result.Estimated = counted > 0;
            }
        }
        return result;
    }
}


