// AirVita Assistant (Windows) - VitaShell's FTP server (ftpvita, port 1337)
using System.Net;
using System.Net.NetworkInformation;
using System.Net.Sockets;
using System.Text;
using static AirVitaSetup.Lang;

namespace AirVitaSetup;

/// One control connection to ftpvita. It knows a small set of commands (no
/// EPSV, no NLST) plus VitaShell's own "PROM <vpk>" (installs a package).
sealed class FtpControl : IDisposable
{
    public const int Port = 1337;
    readonly TcpClient tcp;
    readonly NetworkStream stream;
    readonly List<byte> buffer = new();
    readonly string ip;

    FtpControl(TcpClient tcp, string ip)
    {
        this.tcp = tcp;
        this.ip = ip;
        stream = tcp.GetStream();
    }

    public static async Task<FtpControl> Open(string ip, int timeoutMs = 4000)
    {
        if (!IPAddress.TryParse(ip, out var addr) || addr.AddressFamily != AddressFamily.InterNetwork)
            throw new InstallError(L($"Adresse invalide : {ip}", $"Invalid address: {ip}"));
        var tcp = new TcpClient(AddressFamily.InterNetwork) { NoDelay = true };
        using var cts = new CancellationTokenSource(timeoutMs);
        try
        {
            await tcp.ConnectAsync(addr, Port, cts.Token);
        }
        catch (OperationCanceledException)
        {
            tcp.Dispose();
            throw new InstallError(L($"Pas de réponse de {ip}:{Port}", $"No answer from {ip}:{Port}"));
        }
        catch (SocketException e)
        {
            tcp.Dispose();
            throw new InstallError(L($"Connexion à {ip}:{Port} impossible : {e.Message}", $"Cannot connect to {ip}:{Port}: {e.Message}"));
        }
        var c = new FtpControl(tcp, ip);
        try
        {
            await c.Login();
        }
        catch
        {
            c.Dispose();
            throw;
        }
        return c;
    }

    public void Dispose()
    {
        try { tcp.Dispose(); } catch { }
    }

    /// one complete reply ("123 text", or a "123-..." block)
    public async Task<(int Code, string Text)> ReadReply(double timeoutSeconds)
    {
        var lines = new List<string>();
        var deadline = DateTime.UtcNow.AddSeconds(timeoutSeconds);
        var chunk = new byte[1024];
        while (true)
        {
            int nl = buffer.IndexOf(10);
            if (nl >= 0)
            {
                var bytes = buffer.GetRange(0, nl).ToArray();
                buffer.RemoveRange(0, nl + 1);
                var line = Encoding.UTF8.GetString(bytes).TrimEnd('\r');
                lines.Add(line);
                // last line: three digits then a space (or nothing)
                if (line.Length >= 3 && char.IsDigit(line[0]) && char.IsDigit(line[1]) && char.IsDigit(line[2])
                    && (line.Length == 3 || line[3] == ' '))
                    return (int.Parse(line[..3]), string.Join(" | ", lines));
                continue;
            }
            var left = deadline - DateTime.UtcNow;
            if (left <= TimeSpan.Zero)
                throw new InstallError(L("La Vita ne répond plus (délai dépassé)", "The Vita does not answer any more (timeout)"));
            using var cts = new CancellationTokenSource(left);
            int n;
            try
            {
                n = await stream.ReadAsync(chunk, cts.Token);
            }
            catch (OperationCanceledException)
            {
                throw new InstallError(L("La Vita ne répond plus (délai dépassé)", "The Vita does not answer any more (timeout)"));
            }
            catch (IOException e)
            {
                throw new InstallError(L($"Erreur réseau : {e.Message}", $"Network error: {e.Message}"));
            }
            if (n <= 0) throw new InstallError(L("La Vita a fermé la connexion FTP", "The Vita closed the FTP connection"));
            buffer.AddRange(chunk.AsSpan(0, n).ToArray());
        }
    }

    public async Task<(int Code, string Text)> Send(string command, double timeoutSeconds = 15)
    {
        var bytes = Encoding.UTF8.GetBytes(command + "\r\n");
        try
        {
            await stream.WriteAsync(bytes);
        }
        catch (IOException)
        {
            throw new InstallError(L($"Envoi de « {command} » impossible", $"Cannot send \"{command}\""));
        }
        return await ReadReply(timeoutSeconds);
    }

    /// greeting + anonymous login (ftpvita accepts any user)
    async Task Login()
    {
        var hello = await ReadReply(5);
        if (hello.Code != 220)
            throw new InstallError(L($"Réponse inattendue du serveur FTP : {hello.Text}", $"Unexpected answer from the FTP server: {hello.Text}"));
        var user = await Send("USER anonymous");
        if (user.Code == 331 || user.Code == 332)
        {
            var pass = await Send("PASS airvita");
            if (pass.Code / 100 != 2)
                throw new InstallError(L($"Connexion FTP refusée : {pass.Text}", $"FTP login refused: {pass.Text}"));
        }
        else if (user.Code / 100 != 2)
        {
            throw new InstallError(L($"Connexion FTP refusée : {user.Text}", $"FTP login refused: {user.Text}"));
        }
    }

    /// PASV, then connects the data socket right away (ftpvita accepts it
    /// when the transfer command comes)
    public async Task<TcpClient> OpenData()
    {
        var r = await Send("PASV");
        if (r.Code != 227) throw new InstallError(L($"Mode passif refusé : {r.Text}", $"Passive mode refused: {r.Text}"));
        int open = r.Text.IndexOf('('), close = r.Text.IndexOf(')', Math.Max(open, 0));
        var parts = open >= 0 && close > open
            ? r.Text[(open + 1)..close].Split(',').Select(s => s.Trim()).ToArray()
            : Array.Empty<string>();
        if (parts.Length != 6 || !parts.All(p => int.TryParse(p, out _)))
            throw new InstallError(L($"Réponse PASV illisible : {r.Text}", $"Unreadable PASV answer: {r.Text}"));
        int port = int.Parse(parts[4]) * 256 + int.Parse(parts[5]);
        // the address of the control connection: the one in the reply can be wrong
        var data = new TcpClient(AddressFamily.InterNetwork) { NoDelay = true };
        using var cts = new CancellationTokenSource(5000);
        try
        {
            await data.ConnectAsync(IPAddress.Parse(ip), port, cts.Token);
        }
        catch (Exception e) when (e is OperationCanceledException or SocketException)
        {
            data.Dispose();
            throw new InstallError(L($"Connexion de données impossible ({ip}:{port})", $"Cannot open the data connection ({ip}:{port})"));
        }
        return data;
    }
}

/// Transfers and commands, each on its own connection (as the Mac installer)
sealed class VitaFtp
{
    public string Ip { get; }
    public VitaFtp(string ip) => Ip = ip.Trim();

    /// the server answers and accepts the login: null = OK, else the reason
    public async Task<string?> Check()
    {
        try
        {
            using var c = await FtpControl.Open(Ip);
            try { await c.Send("QUIT", 2); } catch { }
            return null;
        }
        catch (Exception e)
        {
            return e.Message;
        }
    }

    /// remotePath like "ux0:/data/AirVita.vpk"
    public async Task Upload(Stream source, string remotePath, Action<double>? progress = null)
    {
        using var c = await FtpControl.Open(Ip);
        await c.Send("TYPE I");
        using (var data = await c.OpenData())
        {
            var r = await c.Send("STOR /" + remotePath, 30);
            if (r.Code / 100 != 1)
                throw new InstallError(L($"Envoi vers {remotePath} refusé : {r.Text}", $"Sending to {remotePath} refused: {r.Text}"));
            var ds = data.GetStream();
            var buf = new byte[64 * 1024];
            long total = source.CanSeek ? source.Length : 0, sent = 0;
            int n;
            while ((n = await source.ReadAsync(buf)) > 0)
            {
                using var cts = new CancellationTokenSource(TimeSpan.FromSeconds(60));
                await ds.WriteAsync(buf.AsMemory(0, n), cts.Token);
                sent += n;
                if (total > 0) progress?.Invoke((double)sent / total);
            }
            data.Client.Shutdown(SocketShutdown.Send);
        }
        var done = await c.ReadReply(120);
        if (done.Code / 100 != 2)
            throw new InstallError(L($"Envoi vers {remotePath} incomplet : {done.Text}", $"Sending to {remotePath} not finished: {done.Text}"));
        try { await c.Send("QUIT", 2); } catch { }
    }

    public async Task UploadFile(string localPath, string remotePath, Action<double>? progress = null)
    {
        await using var f = File.OpenRead(localPath);
        await Upload(f, remotePath, progress);
    }

    public async Task UploadText(string text, string remotePath)
    {
        using var m = new MemoryStream(new UTF8Encoding(false).GetBytes(text));
        await Upload(m, remotePath);
    }

    public async Task UploadBytes(byte[] bytes, string remotePath)
    {
        using var m = new MemoryStream(bytes);
        await Upload(m, remotePath);
    }

    /// null if the file does not exist (or cannot be read)
    public async Task<byte[]?> Download(string remotePath)
    {
        try
        {
            using var c = await FtpControl.Open(Ip);
            await c.Send("TYPE I");
            using var data = await c.OpenData();
            var r = await c.Send("RETR /" + remotePath, 20);
            if (r.Code / 100 != 1) return null;
            using var m = new MemoryStream();
            using (var cts = new CancellationTokenSource(TimeSpan.FromSeconds(20)))
                await data.GetStream().CopyToAsync(m, cts.Token);
            var done = await c.ReadReply(10);
            if (done.Code / 100 != 2) return null;
            try { await c.Send("QUIT", 2); } catch { }
            return m.ToArray();
        }
        catch
        {
            return null;
        }
    }

    public async Task<string?> DownloadText(string remotePath)
    {
        var b = await Download(remotePath);
        return b == null ? null : Decode(b);
    }

    /// UTF-8, else Latin-1 (taiHEN files edited by hand)
    public static string Decode(byte[] b)
    {
        try
        {
            return new UTF8Encoding(false, true).GetString(b);
        }
        catch (DecoderFallbackException)
        {
            return Encoding.Latin1.GetString(b);
        }
    }

    /// one raw command (PROM, DELE, MKD...) on its own connection
    public async Task<(bool Ok, string Text)> Command(string cmd, double timeoutSeconds = 30)
    {
        try
        {
            using var c = await FtpControl.Open(Ip);
            var r = await c.Send(cmd, timeoutSeconds);
            try { await c.Send("QUIT", 2); } catch { }
            return (r.Code / 100 == 2, r.Text);
        }
        catch (Exception e)
        {
            return (false, e.Message);
        }
    }

    /// path like "/ux0:/data/AirVita"; an existing directory is fine
    public Task MakeDirectory(string path) => Command("MKD " + path);
}

/// IPv4 networks of this PC
static class LocalNet
{
    public sealed record Net(uint Ip, uint Mask, bool HasGateway);

    public static List<Net> Networks()
    {
        var list = new List<Net>();
        foreach (var ni in NetworkInterface.GetAllNetworkInterfaces())
        {
            if (ni.OperationalStatus != OperationalStatus.Up || ni.NetworkInterfaceType == NetworkInterfaceType.Loopback) continue;
            IPInterfaceProperties props;
            try { props = ni.GetIPProperties(); } catch { continue; }
            bool gw = props.GatewayAddresses.Any(g => g.Address.AddressFamily == AddressFamily.InterNetwork && !g.Address.Equals(IPAddress.Any));
            foreach (var u in props.UnicastAddresses)
            {
                if (u.Address.AddressFamily != AddressFamily.InterNetwork || u.IPv4Mask == null) continue;
                uint ip = ToUInt(u.Address), mask = ToUInt(u.IPv4Mask);
                if (ip >> 16 == 0xA9FE) continue;   // 169.254.x.x
                list.Add(new Net(ip, mask, gw));
            }
        }
        // networks with a router first (the home Wi-Fi / Ethernet)
        return list.OrderByDescending(n => n.HasGateway).ToList();
    }

    public static uint ToUInt(IPAddress a)
    {
        var b = a.GetAddressBytes();
        return (uint)(b[0] << 24 | b[1] << 16 | b[2] << 8 | b[3]);
    }

    public static string ToText(uint ip) => $"{ip >> 24 & 255}.{ip >> 16 & 255}.{ip >> 8 & 255}.{ip & 255}";

    /// this PC's address, on the Vita's network if possible
    public static string PcAddress(string? near = null)
    {
        var nets = Networks();
        if (near != null && IPAddress.TryParse(near, out var n) && n.AddressFamily == AddressFamily.InterNetwork)
        {
            uint v = ToUInt(n);
            var same = nets.FirstOrDefault(x => (x.Ip & x.Mask) == (v & x.Mask));
            if (same != null) return ToText(same.Ip);
        }
        return nets.Count > 0 ? ToText(nets[0].Ip) : "";
    }
}

/// Finds VitaShell's FTP screen: hosts answering "220" on port 1337
static class VitaScanner
{
    public static async Task<List<string>> Scan(Action<double> progress)
    {
        var candidates = new List<uint>();
        foreach (var net in LocalNet.Networks())
        {
            uint mask = Math.Max(net.Mask, 0xFFFFFF00);   // at most the /24 around this PC
            uint baseIp = net.Ip & mask, count = ~mask;
            for (uint h = 1; h < count; h++)
                if (baseIp + h != net.Ip && !candidates.Contains(baseIp + h)) candidates.Add(baseIp + h);
        }
        var found = new List<string>();
        const int batch = 128;
        for (int i = 0; i < candidates.Count; i += batch)
        {
            var slice = candidates.Skip(i).Take(batch).ToList();
            var results = await Task.WhenAll(slice.Select(Probe));
            found.AddRange(results.Where(r => r != null)!);
            progress(Math.Min(1.0, (double)(i + slice.Count) / Math.Max(candidates.Count, 1)));
        }
        return found;
    }

    static async Task<string?> Probe(uint host)
    {
        var ip = LocalNet.ToText(host);
        using var tcp = new TcpClient(AddressFamily.InterNetwork);
        try
        {
            using var cts = new CancellationTokenSource(2500);
            await tcp.ConnectAsync(IPAddress.Parse(ip), FtpControl.Port, cts.Token);
            var buf = new byte[128];
            int n = await tcp.GetStream().ReadAsync(buf, cts.Token);
            return n >= 3 && Encoding.ASCII.GetString(buf, 0, n).StartsWith("220") ? ip : null;
        }
        catch
        {
            return null;
        }
    }
}

/// ux0:/data/AirVita/config.txt (key=value)
static class AirVitaConfig
{
    public static List<(string Key, string Value)> Parse(string text) =>
        text.Replace("\r\n", "\n").Split('\n')
            .Where(l => l.Contains('=') && !l.StartsWith('#'))
            .Select(l => (l[..l.IndexOf('=')], l[(l.IndexOf('=') + 1)..]))
            .ToList();

    public static string Update(string text, IDictionary<string, string> values)
    {
        var pairs = Parse(text);
        foreach (var (key, value) in values)
        {
            int i = pairs.FindIndex(p => p.Key == key);
            if (i >= 0) pairs[i] = (key, value); else pairs.Add((key, value));
        }
        return string.Concat(pairs.Select(p => $"{p.Key}={p.Value}\n"));
    }
}

/// taiHEN's config.txt
static class TaiConfig
{
    /// Bluetooth controller plugin of AirVita 1.03 and earlier (kernel)
    public const string OldBluetoothPlugin = "vita_ns_controller.skprx";

    static bool Active(string line, string name) =>
        line.Contains(name, StringComparison.OrdinalIgnoreCase) && !line.TrimStart().StartsWith('#');

    public static bool HasOldBluetoothPlugin(string text) =>
        text.Split('\n').Any(l => Active(l, OldBluetoothPlugin));

    public static string RemoveOldBluetoothPlugin(string text)
    {
        var nl = text.Contains("\r\n") ? "\r\n" : "\n";
        return string.Join(nl, text.Split(nl).Where(l => !Active(l, OldBluetoothPlugin)));
    }
}

/// "key = value" files with [sections] (moonlight.conf, sunshine.conf):
/// changes top-level keys, keeps everything else
static class IniConfig
{
    public static string Update(string text, IDictionary<string, string> values)
    {
        var nl = text.Contains("\r\n") ? "\r\n" : "\n";
        var lines = text.Split(nl).ToList();
        while (lines.Count > 0 && string.IsNullOrWhiteSpace(lines[^1])) lines.RemoveAt(lines.Count - 1);
        var remaining = new Dictionary<string, string>(values);
        int firstSection = lines.FindIndex(l => l.TrimStart().StartsWith('['));
        if (firstSection < 0) firstSection = lines.Count;
        for (int i = 0; i < firstSection; i++)
        {
            var line = lines[i].Trim();
            int eq = line.IndexOf('=');
            if (line.StartsWith('#') || eq < 0) continue;
            var key = line[..eq].Trim();
            if (remaining.Remove(key, out var v)) lines[i] = $"{key} = {v}";
        }
        lines.InsertRange(firstSection, remaining.Keys.OrderBy(k => k, StringComparer.Ordinal).Select(k => $"{k} = {remaining[k]}"));
        return string.Join(nl, lines) + nl;
    }
}
