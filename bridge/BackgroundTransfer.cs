using System;
using System.Diagnostics;
using System.IO;
using System.Net;
using System.Net.Sockets;
using System.Security.Cryptography;
using System.Text;
using System.Threading;

internal static class BackgroundTransfer
{
    private const int FileLimit = 32 * 1024 * 1024;
    private const int ChunkSize = 16 * 1024;
    private static readonly byte[] Magic = Encoding.ASCII.GetBytes("SPB1");

    internal static byte[] Digest(string file)
    {
        using (var input = File.OpenRead(file))
        using (var sha = SHA256.Create())
            return sha.ComputeHash(input);
    }

    internal static string FileName(byte[] digest)
    {
        return "custom-" + BitConverter.ToString(digest, 0, 16).Replace("-", "").ToLowerInvariant() + ".pbg";
    }

    internal static void Send(string path, byte[] digest, string token, int port, Func<IPAddress, bool> isLan,
        Action<bool> progress, CancellationToken cancellation)
    {
        long length = new FileInfo(path).Length;
        if (length < 16 || length > FileLimit) throw new InvalidDataException("Invalid background size.");
        var listener = new TcpListener(IPAddress.Any, port);
        listener.ExclusiveAddressUse = true;
        var timer = Stopwatch.StartNew();
        byte[] key = Encoding.ASCII.GetBytes(token.ToLowerInvariant());
        try
        {
            listener.Start(2);
            while (timer.Elapsed < TimeSpan.FromMinutes(3))
            {
                cancellation.ThrowIfCancellationRequested();
                progress(false);
                while (!listener.Pending() && timer.Elapsed < TimeSpan.FromMinutes(3))
                {
                    if (cancellation.WaitHandle.WaitOne(120)) cancellation.ThrowIfCancellationRequested();
                }
                if (!listener.Pending()) break;
                using (var client = listener.AcceptTcpClient())
                {
                    var remote = (IPEndPoint)client.Client.RemoteEndPoint;
                    if (!isLan(remote.Address)) continue;
                    client.ReceiveTimeout = 8000;
                    client.SendTimeout = 10000;
                    using (cancellation.Register(client.Close))
                    {
                        try
                        {
                            using (var connection = client.GetStream())
                                if (SendTo(connection, path, (int)length, digest, key, progress, cancellation)) return;
                        }
                        catch (IOException) { cancellation.ThrowIfCancellationRequested(); }
                        catch (SocketException) { cancellation.ThrowIfCancellationRequested(); }
                        catch (ObjectDisposedException) { cancellation.ThrowIfCancellationRequested(); throw; }
                    }
                }
            }
            throw new TimeoutException("The PSP did not confirm receipt. Start the transfer again.");
        }
        finally { listener.Stop(); }
    }

    private static bool SendTo(Stream connection, string path, int length, byte[] digest, byte[] key,
        Action<bool> progress, CancellationToken cancellation)
    {
        byte[] hello = ReadExactly(connection, 20);
        for (int i = 0; i < Magic.Length; i++)
            if (hello[i] != Magic[i]) return false;
        byte[] nonces = new byte[32];
        Buffer.BlockCopy(hello, 4, nonces, 0, 16);
        byte[] challenge = new byte[16];
        using (var random = RandomNumberGenerator.Create()) random.GetBytes(challenge);
        Buffer.BlockCopy(challenge, 0, nonces, 16, 16);
        Buffer.BlockCopy(challenge, 0, hello, 4, 16);
        connection.Write(hello, 0, hello.Length);

        using (var hmac = new HMACSHA256(key))
        {
            if (!TagsMatch(ReadExactly(connection, 32), Mac(hmac, (byte)'R', nonces, null))) return false;
            progress(true);
            byte[] header = new byte[36];
            for (int i = 0; i < 4; i++) header[i] = (byte)(length >> (i * 8));
            Buffer.BlockCopy(digest, 0, header, 4, 32);
            byte[] signed = Mac(hmac, (byte)'H', nonces, header);
            connection.Write(header, 0, header.Length);
            connection.Write(signed, 0, signed.Length);
            byte[] buffer = new byte[ChunkSize];
            using (var file = File.OpenRead(path))
            {
                int count;
                var elapsed = Stopwatch.StartNew();
                while ((count = file.Read(buffer, 0, buffer.Length)) != 0)
                {
                    cancellation.ThrowIfCancellationRequested();
                    if (elapsed.Elapsed > TimeSpan.FromMinutes(2)) throw new IOException("Background transfer timed out.");
                    connection.Write(buffer, 0, count);
                }
            }
            return TagsMatch(ReadExactly(connection, 32), Mac(hmac, (byte)'A', nonces, digest));
        }
    }

    private static byte[] ReadExactly(Stream stream, int length)
    {
        var bytes = new byte[length];
        for (int offset = 0; offset < length;)
        {
            int amount = stream.Read(bytes, offset, length - offset);
            if (amount == 0) throw new EndOfStreamException();
            offset += amount;
        }
        return bytes;
    }

    private static byte[] Mac(HMACSHA256 hmac, byte role, byte[] nonces, byte[] extra)
    {
        byte[] payload = new byte[1 + nonces.Length + (extra == null ? 0 : extra.Length)];
        payload[0] = role;
        Buffer.BlockCopy(nonces, 0, payload, 1, nonces.Length);
        if (extra != null) Buffer.BlockCopy(extra, 0, payload, 1 + nonces.Length, extra.Length);
        return hmac.ComputeHash(payload);
    }

    private static bool TagsMatch(byte[] a, byte[] b)
    {
        int different = 0;
        for (int i = 0; i < 32; i++) different |= a[i] ^ b[i];
        return different == 0;
    }
}
