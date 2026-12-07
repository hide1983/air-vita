// AirVita Assistant (Windows) - AirVita Pad adapter (ESP32-S3)
using System.Diagnostics;
using System.Globalization;
using System.Net;
using System.Net.Sockets;
using System.Security.Cryptography;
using System.Text;
using System.Text.RegularExpressions;
using Microsoft.Win32;
using static AirVitaSetup.Lang;

namespace AirVitaSetup;

static class PadFlasher
{
    /// "avcfg" sector of the adapter's partition table
    public const string ConfigOffset = "0x290000";
    const int ConfigLimit = 0x290000;

    /// the merged image can be padded with 0xFF up to 4 MB, over the Wi-Fi
    /// sector: keep only what holds data (rounded to 4 KB sectors)
    public static byte[] TrimmedFirmware(byte[] data)
    {
        int last = Array.FindLastIndex(data, b => b != 0xFF);
        if (last < 0) throw new InstallError(L("Programme de l'adaptateur vide", "Adapter firmware is empty"));
        int size = (last + 1 + 0xFFF) & ~0xFFF;
        if (size > ConfigLimit)
            throw new InstallError(L("Programme de l'adaptateur trop gros (il déborde sur le secteur Wi-Fi à 0x290000)",
                                     "Adapter firmware too big (it overlaps the Wi-Fi sector at 0x290000)"));
        return data.AsSpan(0, Math.Min(size, data.Length)).ToArray();
    }

    public static uint Crc32(ReadOnlySpan<byte> bytes)
    {
        uint crc = 0xFFFFFFFF;
        foreach (var b in bytes)
        {
            crc ^= b;
            for (int k = 0; k < 8; k++) crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1)));
        }
        return ~crc;
    }

    /// 4 KB sector read by the firmware at boot ("AVCFG02"). Layout: magic 8,
    /// box SSID 33 @8, box password 65 @41, name 32 @106, own SSID 33 @138,
    /// own password 65 @171, CRC-32 of the 236 first bytes @236 (little endian).
    public static byte[] ConfigSector(string ssid, string password, string name, string apSSID, string apPassword)
    {
        var b = new byte[4096];
        Array.Fill(b, (byte)0xFF, 240, 4096 - 240);
        void Put(string text, int offset, int max)
        {
            var bytes = Encoding.UTF8.GetBytes(text);
            Array.Copy(bytes, 0, b, offset, Math.Min(bytes.Length, max));
        }
        Put("AVCFG02", 0, 7);
        Put(ssid, 8, 32);
        Put(password, 41, 64);
        Put(name, 106, 31);
        Put(apSSID, 138, 32);
        Put(apPassword, 171, 64);
        uint crc = Crc32(b.AsSpan(0, 236));
        b[236] = (byte)crc;
        b[237] = (byte)(crc >> 8);
        b[238] = (byte)(crc >> 16);
        b[239] = (byte)(crc >> 24);
        return b;
    }

    /// a password for the board's own Wi-Fi, easy to type on the Vita
    public static string NewAPPassword()
    {
        const string letters = "abcdefghjkmnpqrstuvwxyz23456789";
        return "airvita-" + new string(Enumerable.Range(0, 6).Select(_ => letters[RandomNumberGenerator.GetInt32(letters.Length)]).ToArray());
    }

    /// esptool's progress, any version: "... 42 %", "(42 %)", "42.1%"
    public static double? Progress(string line)
    {
        var m = Regex.Match(line, @"([0-9]{1,3}(\.[0-9]+)?) ?%");
        if (!m.Success) return null;
        if (!double.TryParse(m.Groups[1].Value, NumberStyles.Float, CultureInfo.InvariantCulture, out var v) || v > 100) return null;
        return v / 100;
    }

    /// what to tell a person when esptool fails
    public static string Explain(string output)
    {
        var o = output.ToLowerInvariant();
        if (o.Contains("failed to connect") || o.Contains("no serial data received") || o.Contains("timed out waiting for packet"))
            return L("La carte ne répond pas. Maintiens le bouton BOOT, appuie sur RESET (ou débranche/rebranche la carte en gardant BOOT appuyé), relâche BOOT, puis recommence.",
                     "The board does not answer. Hold the BOOT button, press RESET (or unplug/replug the board while holding BOOT), release BOOT, then try again.");
        if (o.Contains("could not open port") || o.Contains("access is denied") || o.Contains("permissionerror") || o.Contains("resource busy"))
            return L("Le port est occupé : ferme Arduino IDE ou tout moniteur série, puis recommence.",
                     "The port is busy: close Arduino IDE or any serial monitor, then try again.");
        if ((o.Contains("this chip is esp32") && !o.Contains("esp32-s3")) || o.Contains("wrong chip") || o.Contains("unexpected chip"))
            return L("Ce n'est pas un ESP32-S3 : il faut une carte ESP32-S3 (USB natif).",
                     "This is not an ESP32-S3: an ESP32-S3 board (native USB) is needed.");
        if (o.Contains("filenotfounderror") || o.Contains("the system cannot find the file") || o.Contains("does not exist"))
            return L("La carte n'est plus sur ce port : rebranche-la, puis « Actualiser ».",
                     "The board is not on this port any more: plug it in again, then \"Refresh\".");
        var lines = output.Split('\n', '\r').Select(l => l.Trim())
            .Where(l => l.Length > 0 && !l.StartsWith("esptool v", StringComparison.OrdinalIgnoreCase)
                        && !l.StartsWith("esptool.py v", StringComparison.OrdinalIgnoreCase)).ToList();
        var reason = lines.LastOrDefault(l =>
        {
            var x = l.ToLowerInvariant();
            return x.Contains("error") || x.Contains("fatal") || x.Contains("failed") || x.Contains("errno")
                || x.Contains("invalid") || x.Contains("unrecognized") || x.Contains("usage:");
        }) ?? lines.LastOrDefault() ?? L("esptool s'est arrêté sans message", "esptool stopped without a message");
        return L($"Programmation impossible : {reason}", $"Programming failed: {reason}");
    }

    public sealed record SerialPortInfo(string Port, string Description, int Score)
    {
        public override string ToString() => Description.Length > 0 ? $"{Port} – {Description}" : Port;
    }

    /// COM ports, USB-serial bridges and Espressif boards first
    public static List<SerialPortInfo> Ports()
    {
        var names = new Dictionary<string, (string Desc, int Score)>(StringComparer.OrdinalIgnoreCase);
        try
        {
            using var map = Registry.LocalMachine.OpenSubKey(@"HARDWARE\DEVICEMAP\SERIALCOMM");
            foreach (var v in map?.GetValueNames() ?? Array.Empty<string>())
                if (map!.GetValue(v) is string com && com.StartsWith("COM", StringComparison.OrdinalIgnoreCase))
                    names[com] = ("", 0);
        }
        catch { }
        // friendly names of USB devices that have a COM port
        try
        {
            using var usb = Registry.LocalMachine.OpenSubKey(@"SYSTEM\CurrentControlSet\Enum\USB");
            foreach (var dev in usb?.GetSubKeyNames() ?? Array.Empty<string>())
            {
                using var dk = usb!.OpenSubKey(dev);
                foreach (var inst in dk?.GetSubKeyNames() ?? Array.Empty<string>())
                {
                    using var ik = dk!.OpenSubKey(inst);
                    using var pk = ik?.OpenSubKey("Device Parameters");
                    if (pk?.GetValue("PortName") is not string com || !names.ContainsKey(com)) continue;
                    var desc = ik!.GetValue("FriendlyName") as string ?? ik.GetValue("DeviceDesc") as string ?? "";
                    int semi = desc.LastIndexOf(';');   // "@usbser.inf,%...%;USB Serial Device"
                    if (desc.StartsWith('@') && semi >= 0) desc = desc[(semi + 1)..];
                    var d = dev.ToUpperInvariant();
                    int score = d.Contains("VID_303A") ? 3                            // Espressif (native USB, BOOT mode)
                              : d.Contains("VID_1A86") || d.Contains("VID_10C4") || d.Contains("VID_0403") ? 3   // CH340, CP210x, FTDI
                              : 1;
                    names[com] = (desc, score);
                }
            }
        }
        catch { }
        return names.Select(kv => new SerialPortInfo(kv.Key.ToUpperInvariant(), kv.Value.Desc, kv.Value.Score))
            .OrderByDescending(p => p.Score)
            .ThenBy(p => int.TryParse(p.Port.AsSpan(3), out var n) ? n : 999)
            .ToList();
    }

    /// the "AVPAD-STATUS ..." part of a log line
    public static string? StatusPart(string line)
    {
        int k = line.IndexOf("AVPAD-STATUS", StringComparison.Ordinal);
        return k < 0 ? null : line[k..];
    }

    /// the board's last status line, in plain words
    public static string ExplainStatus(string line)
    {
        string Value(string key)
        {
            int k = line.IndexOf(key + "=", StringComparison.Ordinal);
            if (k < 0) return "";
            var rest = line[(k + key.Length + 1)..];
            if (rest.StartsWith('"'))
            {
                int end = rest.IndexOf('"', 1);
                return end < 0 ? rest[1..] : rest[1..end];
            }
            int sp = rest.IndexOf(' ');
            return sp < 0 ? rest : rest[..sp];
        }
        string wifi = Value("wifi"), ssid = Value("ssid"), ip = Value("ip");
        var text = ssid.Length == 0 ? L("Pas de box configurée", "No router configured")
                                    : L($"Box « {ssid} » : {wifi}", $"Router \"{ssid}\": {wifi}");
        if (ip != "-" && ip.Length > 0) text += L($", adresse {ip}, signal {Value("rssi")} dBm", $", address {ip}, signal {Value("rssi")} dBm");
        text += Value("usb") == "1" ? L(" · reconnue par le PC", " · seen by the PC") : L(" · pas reconnue par le PC (prise USB native ?)", " · not seen by the PC (native USB port?)");
        text += Value("vita") == "1" ? L(" · la Vita envoie ses touches", " · the Vita sends its buttons") : L(" · rien reçu de la Vita", " · nothing received from the Vita");
        if (line.Contains("(config.h)")) text += L(" · Wi-Fi de config.h (pas celui de l'assistant)", " · Wi-Fi from config.h (not the assistant's one)");
        var ap = Value("ap");
        if (ap.Length > 0)
        {
            int.TryParse(Value("stations"), out var n);
            text += L($" · Wi-Fi de la carte « {ap} » : {n} appareil(s) connecté(s)", $" · board's own Wi-Fi \"{ap}\": {n} device(s) connected");
            text += Value("via") switch
            {
                "box" => L(" · la Vita passe par la box", " · the Vita goes through the router"),
                "own" => L(" · la Vita passe par le Wi-Fi de la carte", " · the Vita goes through the board's Wi-Fi"),
                _ => "",
            };
        }
        return text;
    }

    public sealed record FoundPad(string Ip, string Name, string State);

    /// adapters answering "AVPAD? 2" on the networks of this PC (as the Vita looks for them)
    public static async Task<List<FoundPad>> FindOnNetwork(double seconds = 3.0)
    {
        using var s = new UdpClient(AddressFamily.InterNetwork) { EnableBroadcast = true };
        s.Client.Bind(new IPEndPoint(IPAddress.Any, 0));
        var targets = new List<IPAddress> { IPAddress.Broadcast };
        foreach (var net in LocalNet.Networks())
            if (net.Mask != 0xFFFFFFFF) targets.Add(IPAddress.Parse(LocalNet.ToText(net.Ip | ~net.Mask)));
        var probe = Encoding.ASCII.GetBytes("AVPAD? 2\n");
        var found = new Dictionary<string, FoundPad>();
        var end = DateTime.UtcNow.AddSeconds(seconds);
        var nextProbe = DateTime.UtcNow;
        while (DateTime.UtcNow < end)
        {
            if (DateTime.UtcNow >= nextProbe)
            {
                foreach (var t in targets)
                {
                    try { await s.SendAsync(probe, new IPEndPoint(t, 47821)); } catch { }
                }
                nextProbe = DateTime.UtcNow.AddSeconds(0.7);
            }
            UdpReceiveResult r;
            try
            {
                using var cts = new CancellationTokenSource(250);
                r = await s.ReceiveAsync(cts.Token);
            }
            catch
            {
                continue;
            }
            var text = Encoding.UTF8.GetString(r.Buffer).Trim();
            var ip = r.RemoteEndPoint.Address.ToString();
            if (text.StartsWith("AVPAD! 2 "))
            {
                // "AVPAD! 2 <port> <paired> <name>"
                var parts = text.Split(' ', 5);
                var name = parts.Length > 4 ? parts[4] : "AirVita Pad";
                if (name.EndsWith("(Mac)")) continue;   // a Mac's virtual controller, not a board
                var state = found.TryGetValue(ip, out var old) ? old.State
                          : parts.Length > 3 && parts[3] == "0" ? L("pas encore appairé", "not paired yet") : "";
                found[ip] = new FoundPad(ip, name, state);
            }
            else if (text.StartsWith("AVPAD! 1 "))
            {
                var parts = text.Split(' ', 4);
                found[ip] = new FoundPad(ip, parts.Length > 3 ? parts[3] : "AirVita Pad",
                                         L("programme trop ancien : reprogrammer la carte", "old firmware: program the board again"));
            }
            else if (text.StartsWith("AVPAD"))
            {
                found[ip] = new FoundPad(ip, found.TryGetValue(ip, out var old) ? old.Name : "AirVita Pad", text);
            }
        }
        return found.Values.OrderBy(p => p.Ip, StringComparer.Ordinal).ToList();
    }

    /// what the board sends over its USB network card (UDP 47822, broadcast)
    public static async Task<(List<string> Lines, string? Error)> ReadNetLog(double seconds)
    {
        UdpClient s;
        try
        {
            s = new UdpClient(AddressFamily.InterNetwork);
            s.Client.SetSocketOption(SocketOptionLevel.Socket, SocketOptionName.ReuseAddress, true);
            s.Client.Bind(new IPEndPoint(IPAddress.Any, 47822));
        }
        catch
        {
            return (new(), L("port UDP 47822 occupé (un autre journal est ouvert ?)", "UDP port 47822 busy (another log open?)"));
        }
        using (s)
        {
            var lines = new List<string>();
            var end = DateTime.UtcNow.AddSeconds(seconds);
            while (DateTime.UtcNow < end)
            {
                try
                {
                    using var cts = new CancellationTokenSource(250);
                    var r = await s.ReceiveAsync(cts.Token);
                    lines.AddRange(Encoding.UTF8.GetString(r.Buffer).Split('\n').Select(l => l.Trim()).Where(l => l.Length > 0));
                }
                catch { }
            }
            return (lines, null);
        }
    }
}

/// Nearby Wi-Fi networks through "netsh wlan" (its labels are translated:
/// only the shape of the lines is used)
static class WifiScan
{
    public sealed record Network(string Ssid, int Signal, bool Has24GHz, bool Current)
    {
        public int Bars => Signal >= 75 ? 3 : Signal >= 50 ? 2 : Signal >= 25 ? 1 : 0;
        public override string ToString()
        {
            var bars = new string('▮', Bars) + new string('▯', 3 - Bars);
            var extra = (Current ? L(" · ce PC", " · this PC") : "") + (Has24GHz ? "" : L(" · 5 GHz seulement (ne marche pas)", " · 5 GHz only (will not work)"));
            return $"{bars}  {Ssid}{extra}";
        }
    }

    static Encoding ConsoleEncoding()
    {
        try
        {
            Encoding.RegisterProvider(CodePagesEncodingProvider.Instance);
            return Encoding.GetEncoding(CultureInfo.CurrentCulture.TextInfo.OEMCodePage);
        }
        catch
        {
            return Encoding.UTF8;
        }
    }

    public static async Task<(int Status, string Output)> Netsh(params string[] args)
    {
        var psi = new ProcessStartInfo("netsh")
        {
            UseShellExecute = false,
            CreateNoWindow = true,
            RedirectStandardOutput = true,
            RedirectStandardError = true,
            StandardOutputEncoding = ConsoleEncoding(),
            StandardErrorEncoding = ConsoleEncoding(),
        };
        foreach (var a in args) psi.ArgumentList.Add(a);
        try
        {
            using var p = Process.Start(psi)!;
            var outTask = p.StandardOutput.ReadToEndAsync();
            var errTask = p.StandardError.ReadToEndAsync();
            await p.WaitForExitAsync();
            return (p.ExitCode, await outTask + await errTask);
        }
        catch (Exception e)
        {
            return (-1, e.Message);
        }
    }

    static (string Key, string Value)? Split(string line)
    {
        int k = line.IndexOf(" : ", StringComparison.Ordinal);
        if (k < 0) return null;
        return (line[..k].Trim(), line[(k + 3)..].Trim());
    }

    /// the network this PC is connected to (the "SSID" line, not "BSSID")
    public static async Task<string?> CurrentSsid()
    {
        var (_, output) = await Netsh("wlan", "show", "interfaces");
        foreach (var line in output.Split('\n'))
        {
            var kv = Split(line.TrimEnd('\r'));
            if (kv != null && kv.Value.Key == "SSID" && kv.Value.Value.Length > 0) return kv.Value.Value;
        }
        return null;
    }

    /// "netsh wlan show networks mode=bssid" output, any language
    public static List<Network> Parse(string output, string? current)
    {
        var best = new Dictionary<string, (int Signal, bool Has24)>();
        string? ssid = null;
        foreach (var raw in output.Split('\n'))
        {
            var line = raw.TrimEnd('\r');
            var m = Regex.Match(line, @"^SSID \d+ : ?(.*)$");
            if (m.Success)
            {
                ssid = m.Groups[1].Value.Trim();
                if (ssid.Length == 0) ssid = null;   // hidden network
                else if (!best.ContainsKey(ssid)) best[ssid] = (0, false);
                continue;
            }
            if (ssid == null) continue;
            var kv = Split(line);
            if (kv == null) continue;
            var v = kv.Value.Value;
            var sig = Regex.Match(v, @"^(\d{1,3})\s*%$");
            if (sig.Success)
            {
                int s = int.Parse(sig.Groups[1].Value);
                best[ssid] = (Math.Max(best[ssid].Signal, s), best[ssid].Has24);
                continue;
            }
            if (v.Contains("GHz") && v.StartsWith("2"))   // "Band : 2.4 GHz" (Windows 11)
            {
                best[ssid] = (best[ssid].Signal, true);
                continue;
            }
            // channel line, under a BSSID (more indented than "Number of BSSIDs")
            int indent = line.Length - line.TrimStart().Length;
            if (indent >= 8 && int.TryParse(v, out var ch) && ch >= 1 && ch <= 14)
                best[ssid] = (best[ssid].Signal, true);
        }
        if (current != null && !best.ContainsKey(current)) best[current] = (100, true);
        return best.Select(kv => new Network(kv.Key, kv.Value.Signal, kv.Value.Has24, kv.Key == current))
            .OrderByDescending(n => n.Current).ThenByDescending(n => n.Has24GHz).ThenByDescending(n => n.Signal).ToList();
    }

    public static async Task<(List<Network> Networks, string? Error)> Scan()
    {
        var (status, output) = await Netsh("wlan", "show", "networks", "mode=bssid");
        var current = await CurrentSsid();
        var list = Parse(output, current);
        if (list.Count == 0)
        {
            var o = output.ToLowerInvariant();
            if (o.Contains("location") || o.Contains("localisation") || o.Contains("ms-settings:privacy-location"))
                return (list, L("Windows cache les Wi-Fi tant que la localisation est désactivée : Paramètres > Confidentialité et sécurité > Localisation (bouton « Réglages de localisation »). Sinon, tape le nom à la main.",
                                "Windows hides the Wi-Fi networks while location is off: Settings > Privacy & security > Location (\"Location settings\" button). Otherwise, type the name by hand."));
            if (status != 0 || o.Contains("wlansvc") || o.Contains("no wireless"))
                return (list, L("Pas de Wi-Fi sur ce PC (ou service WLAN arrêté) : tape le nom du Wi-Fi à la main.",
                                "No Wi-Fi on this PC (or WLAN service stopped): type the Wi-Fi name by hand."));
            return (list, L("Aucun Wi-Fi trouvé.", "No Wi-Fi found."));
        }
        return (list, null);
    }

    /// the password Windows keeps for this Wi-Fi (may need the assistant run as administrator)
    public static async Task<string?> SavedPassword(string ssid)
    {
        var (status, output) = await Netsh("wlan", "show", "profile", "name=" + ssid, "key=clear");
        if (status != 0) return null;
        string[] labels = { "Key Content", "Contenu de la clé", "Contenu de la cle", "Schlüsselinhalt", "Contenido de la clave",
                            "Contenuto chiave", "Conteúdo da Chave", "Sleutelinhoud" };
        foreach (var raw in output.Split('\n'))
        {
            var kv = Split(raw.TrimEnd('\r'));
            if (kv == null) continue;
            if (labels.Any(l => kv.Value.Key.Equals(l, StringComparison.OrdinalIgnoreCase)) && kv.Value.Value.Length > 0)
                return kv.Value.Value;
        }
        return null;
    }
}
