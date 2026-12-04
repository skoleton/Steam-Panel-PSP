using System;
using System.Collections.Generic;
using System.IO;
using System.Net;
using System.Net.WebSockets;
using System.Text;
using System.Threading;
using System.Web.Script.Serialization;

internal sealed class SteamLiveProgress : IDisposable
{
    private const string ReadOverview = @"new Promise(resolve => {
        const api = globalThis.SteamClient?.Downloads;
        if (!api?.RegisterForDownloadOverview) return resolve(null);
        let hook, finished = false;
        const finish = value => {
            if (finished) return;
            finished = true;
            clearTimeout(timer);
            queueMicrotask(() => hook?.unregister());
            resolve(value);
        };
        const timer = setTimeout(() => finish(null), 1400);
        hook = api.RegisterForDownloadOverview(x => {
            if (String(x?.remote_client_id) !== '0') return;
            finish({ app: x.update_appid, percent: x.overall_percent_complete, state: x.update_state,
                paused: x.paused, eta: x.overall_estimated_time_remaining_sec,
                bytesPerSecond: x.update_network_bytes_per_second,
                diskBytesPerSecond: x.update_disc_bytes_per_second });
        });
    })";

    internal sealed class Overview
    {
        public long app { get; set; }
        public int percent { get; set; }
        public string state { get; set; }
        public bool paused { get; set; }
        public int eta { get; set; }
        public long bytesPerSecond { get; set; }
        public long diskBytesPerSecond { get; set; }
    }

    private readonly JavaScriptSerializer json = new JavaScriptSerializer();
    private readonly object sync = new object();
    private readonly ManualResetEvent stopping = new ManualResetEvent(false);
    private readonly Thread worker;
    private Overview current;
    private DateTime sampledAt;

    internal SteamLiveProgress()
    {
        worker = new Thread(Poll) { IsBackground = true, Name = "Steam direct download progress" };
        worker.Start();
    }

    internal Overview Current
    {
        get { lock (sync) return DateTime.UtcNow - sampledAt < TimeSpan.FromSeconds(4) ? current : null; }
    }

    private Uri FindTarget()
    {
        var request = (HttpWebRequest)WebRequest.Create("http://127.0.0.1:8080/json/list");
        request.Proxy = null;
        request.AllowAutoRedirect = false;
        request.Timeout = request.ReadWriteTimeout = 900;
        using (var response = request.GetResponse())
        using (var input = new StreamReader(response.GetResponseStream()))
        {
            foreach (var target in json.Deserialize<Dictionary<string, string>[]>(input.ReadToEnd()))
            {
                string title, page, endpoint;
                Uri uri;
                if (target.TryGetValue("title", out title) && title == "SharedJSContext" &&
                    target.TryGetValue("url", out page) && page.StartsWith("https://steamloopback.host/", StringComparison.Ordinal) &&
                    target.TryGetValue("webSocketDebuggerUrl", out endpoint) && Uri.TryCreate(endpoint, UriKind.Absolute, out uri) &&
                    uri.Scheme == "ws" && uri.Host == "127.0.0.1" && uri.Port == 8080 &&
                    uri.AbsolutePath.StartsWith("/devtools/page/", StringComparison.Ordinal))
                    return uri;
            }
        }
        return null;
    }

    private Overview Read(ClientWebSocket socket, int id)
    {
        var bytes = Encoding.UTF8.GetBytes(json.Serialize(new { id, method = "Runtime.evaluate",
            @params = new { expression = ReadOverview, awaitPromise = true, returnByValue = true } }));
        using (var limit = new CancellationTokenSource(2200))
        {
            socket.SendAsync(new ArraySegment<byte>(bytes), WebSocketMessageType.Text, true, limit.Token).GetAwaiter().GetResult();
            byte[] buffer = new byte[4096];
            using (var message = new MemoryStream())
            {
                while (true)
                {
                    var part = socket.ReceiveAsync(new ArraySegment<byte>(buffer), limit.Token).GetAwaiter().GetResult();
                    if (part.MessageType != WebSocketMessageType.Text || message.Length + part.Count > 65536) return null;
                    message.Write(buffer, 0, part.Count);
                    if (!part.EndOfMessage) continue;
                    var envelope = json.DeserializeObject(Encoding.UTF8.GetString(message.ToArray())) as Dictionary<string, object>;
                    message.SetLength(0);
                    object actual;
                    if (envelope == null || !envelope.TryGetValue("id", out actual) || !(actual is int) || (int)actual != id) continue;
                    var result = Child(Child(envelope, "result"), "result");
                    if (result == null || !result.TryGetValue("value", out actual) || actual == null) return null;
                    return json.ConvertToType<Overview>(actual);
                }
            }
        }
    }

    private static Dictionary<string, object> Child(Dictionary<string, object> parent, string key)
    {
        object item;
        return parent != null && parent.TryGetValue(key, out item) ? item as Dictionary<string, object> : null;
    }

    private void Poll()
    {
        while (!stopping.WaitOne(0))
        {
            try
            {
                var target = FindTarget();
                if (target != null)
                {
                    using (var socket = new ClientWebSocket())
                    {
                        socket.Options.Proxy = null;
                        using (var limit = new CancellationTokenSource(1500))
                            socket.ConnectAsync(target, limit.Token).GetAwaiter().GetResult();
                        for (int id = 1; !stopping.WaitOne(0); id++)
                        {
                            var start = DateTime.UtcNow;
                            var sample = Read(socket, id);
                            if (sample == null || sample.app < 0 || sample.percent < 0 || sample.percent > 100) break;
                            lock (sync)
                            {
                                current = sample;
                                sampledAt = DateTime.UtcNow;
                            }
                            int delay = Math.Max(0, 1000 - (int)(DateTime.UtcNow - start).TotalMilliseconds);
                            if (stopping.WaitOne(delay)) return;
                        }
                    }
                }
            }
            catch (Exception e) { if (!IsTransportError(e)) throw; }
            if (stopping.WaitOne(3500)) return;
        }
    }

    private static bool IsTransportError(Exception error)
    {
        return error is WebException || error is WebSocketException || error is IOException ||
            error is OperationCanceledException || error is InvalidOperationException ||
            error is ArgumentException || error is NotSupportedException;
    }

    public void Dispose()
    {
        stopping.Set();
        if (worker.Join(3500)) stopping.Dispose();
    }
}
