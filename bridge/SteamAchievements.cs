using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Text;
using System.Drawing;
using System.Drawing.Drawing2D;
using System.Net;
using System.Text.RegularExpressions;
using Microsoft.Win32;

internal static class SteamAchievements
{
    static SteamAchievements()
    {
        ServicePointManager.SecurityProtocol |= SecurityProtocolType.Tls12;
    }

    internal sealed class Entry
    {
        internal uint App, Time;
        internal string Group, Bit, Title, Game, Icon;
    }

    private static FileStream Open(string path)
    {
        return File.Open(path, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete);
    }

    private static string CString(BinaryReader reader)
    {
        var bytes = new List<byte>();
        byte b;
        while ((b = reader.ReadByte()) != 0)
        {
            if (bytes.Count == 65536) throw new InvalidDataException();
            bytes.Add(b);
        }
        return Encoding.UTF8.GetString(bytes.ToArray());
    }

    private static Dictionary<string, object> Read(BinaryReader reader, string[] strings = null, int depth = 0)
    {
        if (depth > 32) throw new InvalidDataException();
        var values = new Dictionary<string, object>(StringComparer.OrdinalIgnoreCase);
        while (true)
        {
            byte type = reader.ReadByte();
            if (type == 8) return values;
            string key;
            if (strings == null) key = CString(reader);
            else
            {
                uint index = reader.ReadUInt32();
                if (index >= strings.Length) throw new InvalidDataException();
                key = strings[index];
            }
            object value;
            switch (type)
            {
                case 0: value = Read(reader, strings, depth + 1); break;
                case 1: value = CString(reader); break;
                case 2: case 3: case 4: case 6: value = reader.ReadUInt32(); break;
                case 7: case 10: value = reader.ReadUInt64(); break;
                default: throw new InvalidDataException();
            }
            values[key] = value;
        }
    }

    private static object Get(object value, string key)
    {
        var map = value as Dictionary<string, object>;
        object item;
        return map != null && map.TryGetValue(key, out item) ? item : null;
    }

    private static Dictionary<uint, string> GameNames(string root, HashSet<uint> wanted)
    {
        var names = new Dictionary<uint, string>();
        try
        {
            using (var stream = Open(Path.Combine(root, "appcache", "appinfo.vdf")))
            using (var file = new BinaryReader(stream))
            {
                uint version = file.ReadUInt32();
                if (version < 0x07564427 || version > 0x07564429) return names;
                file.ReadUInt32();
                string[] strings = null;
                if (version == 0x07564429)
                {
                    long offset = file.ReadInt64();
                    if (offset < 16 || offset >= stream.Length) return names;
                    stream.Position = offset;
                    uint count = file.ReadUInt32();
                    if (count > 500000) return names;
                    strings = new string[count];
                    for (int i = 0; i < strings.Length; i++) strings[i] = CString(file);
                    stream.Position = 16;
                }
                while (names.Count < wanted.Count && stream.Position + 8 < stream.Length)
                {
                    uint app = file.ReadUInt32();
                    if (app == 0) break;
                    uint size = file.ReadUInt32();
                    int header = version == 0x07564427 ? 40 : 60;
                    long end = stream.Position + size;
                    if (size < header || end > stream.Length) break;
                    if (wanted.Contains(app))
                    {
                        stream.Position += header;
                        var payload = file.ReadBytes((int)(size - header));
                        using (var kv = new BinaryReader(new MemoryStream(payload)))
                        {
                            try
                            {
                                string name = Get(Get(Get(Read(kv, strings), "appinfo"), "common"), "name") as string;
                                if (!String.IsNullOrEmpty(name)) names[app] = name;
                            }
                            catch (IOException) { }
                            catch (InvalidDataException) { }
                        }
                    }
                    stream.Position = end;
                }
            }
        }
        catch (IOException) { }
        catch (UnauthorizedAccessException) { }
        return names;
    }

    internal static Entry[] Latest(string root, string steamId)
    {
        ulong id;
        if (String.IsNullOrEmpty(root) || !UInt64.TryParse(steamId, out id)) return new Entry[0];
        string folder = Path.Combine(root, "appcache", "stats");
        if (!Directory.Exists(folder)) return new Entry[0];
        var recent = new List<Entry>();
        string prefix = "UserGameStats_" + (uint)id + "_";
        string language = Registry.GetValue(@"HKEY_CURRENT_USER\Software\Valve\Steam", "Language", "english") as string;
        foreach (string path in Directory.EnumerateFiles(folder, prefix + "*.bin"))
        {
            uint app;
            if (!UInt32.TryParse(Path.GetFileNameWithoutExtension(path).Substring(prefix.Length), out app)) continue;
            try
            {
                using (var file = new BinaryReader(Open(path)))
                {
                    var cache = Get(Read(file), "cache") as Dictionary<string, object>;
                    if (cache == null) continue;
                    foreach (var group in cache)
                    {
                        var times = Get(group.Value, "AchievementTimes") as Dictionary<string, object>;
                        var unlocked = Get(group.Value, "data");
                        if (times == null || !(unlocked is uint)) continue;
                        foreach (var time in times)
                        {
                            int bit;
                            if (!(time.Value is uint) || (uint)time.Value == 0 ||
                                !Int32.TryParse(time.Key, out bit) || bit < 0 || bit >= 32 ||
                                (((uint)unlocked >> bit) & 1) == 0) continue;
                            recent.Add(new Entry { App = app, Group = group.Key, Bit = time.Key, Time = (uint)time.Value });
                        }
                    }
                }
            }
            catch (IOException) { }
            catch (InvalidDataException) { }
            catch (UnauthorizedAccessException) { }
        }
        var top = recent.OrderByDescending(item => item.Time).ThenBy(item => item.App)
            .ThenBy(item => item.Group, StringComparer.Ordinal).ThenBy(item => item.Bit, StringComparer.Ordinal).Take(20).ToArray();
        var ids = new HashSet<uint>(top.Select(item => item.App));
        var names = GameNames(root, ids);
        foreach (uint app in ids)
        {
            string appId = app.ToString(CultureInfo.InvariantCulture), game;
            if (!names.TryGetValue(app, out game))
            {
                try { game = Steam.DownloadName(root, app); } catch (IOException) { game = "Steam App " + appId; }
            }
            object stats = null;
            try
            {
                using (var file = new BinaryReader(Open(Path.Combine(folder, "UserGameStatsSchema_" + appId + ".bin"))))
                    stats = Get(Get(Read(file), appId), "stats");
            }
            catch (IOException) { }
            catch (InvalidDataException) { }
            catch (UnauthorizedAccessException) { }
            foreach (var item in top.Where(entry => entry.App == app))
            {
                object bit = Get(Get(Get(stats, item.Group), "bits"), item.Bit);
                object display = Get(bit, "display");
                object title = Get(display, "name");
                item.Title = title as string ?? Get(title, language ?? "english") as string ??
                    Get(title, "english") as string ?? Get(bit, "name") as string ?? ("Achievement " + item.Group + "." + item.Bit);
                item.Game = game;
                item.Icon = Get(display, "icon") as string;
            }
        }
        return top;
    }

    internal static byte[] IconPixels(string root, Entry item)
    {
        string file = item.Icon ?? "";
        if (!Regex.IsMatch(file, @"\A[a-fA-F0-9]{40}\.(jpg|jpeg|png)\z", RegexOptions.IgnoreCase))
            return new byte[0];
        string app = item.App.ToString(CultureInfo.InvariantCulture);
        string local = Path.Combine(root, "appcache", "librarycache", app, file);
        try
        {
            if (File.Exists(local))
                using (var stream = Open(local)) return ResizeIcon(stream);
            var request = (HttpWebRequest)WebRequest.Create(
                "https://shared.fastly.steamstatic.com/community_assets/images/apps/" + app + "/" + file);
            request.AllowAutoRedirect = false;
            request.Timeout = request.ReadWriteTimeout = 2400;
            using (var response = request.GetResponse())
            using (var input = response.GetResponseStream())
            using (var data = new MemoryStream())
            {
                var buffer = new byte[4096];
                int count;
                while ((count = input.Read(buffer, 0, buffer.Length)) > 0)
                {
                    if (data.Length + count > 262144) return new byte[0];
                    data.Write(buffer, 0, count);
                }
                data.Position = 0;
                return ResizeIcon(data);
            }
        }
        catch (WebException) { }
        catch (IOException) { }
        catch (ArgumentException) { }
        catch (UnauthorizedAccessException) { }
        return new byte[0];
    }

    private static byte[] ResizeIcon(Stream input)
    {
        const int size = 24;
        using (var image = Image.FromStream(input))
        using (var thumb = new Bitmap(size, size))
        {
            using (var g = Graphics.FromImage(thumb))
            {
                g.Clear(Color.FromArgb(25, 43, 61));
                g.InterpolationMode = InterpolationMode.HighQualityBicubic;
                g.DrawImage(image, 0, 0, size, size);
            }
            var pixels = new byte[size*size*2];
            for (int y = 0; y < size; y++)
                for (int x = 0; x < size; x++)
                {
                    Color color = thumb.GetPixel(x, y);
                    int packed = ((color.R >> 3) << 11) | ((color.G >> 2) << 5) | (color.B >> 3);
                    int i = 2*(y*size+x);
                    pixels[i] = (byte)packed;
                    pixels[i+1] = (byte)(packed >> 8);
                }
            return pixels;
        }
    }
}
