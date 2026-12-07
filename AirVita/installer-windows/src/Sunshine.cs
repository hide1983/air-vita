// AirVita Assistant (Windows) - PC games through Sunshine + AirVita's built-in Moonlight client
using System.Diagnostics;
using System.Net;
using System.Net.Http.Headers;
using System.Security.Principal;
using System.Text;
using System.Text.Json;
using static AirVitaSetup.Lang;

namespace AirVitaSetup;

/// Stream quality (same presets as the Mac installer)
enum StreamPreset { Mobile, Balanced, Quality }

static class Presets
{
    public static string Title(StreamPreset p) => p switch
    {
        StreamPreset.Mobile => L("4G / connexion lente : 960×544, 30 i/s, 3 Mb/s", "4G / slow connection: 960×544, 30 fps, 3 Mb/s"),
        StreamPreset.Balanced => L("Équilibré : 960×544, 60 i/s, 5 Mb/s", "Balanced: 960×544, 60 fps, 5 Mb/s"),
        _ => L("Qualité (bon Wi-Fi) : 1280×720, 60 i/s, 10 Mb/s", "Quality (good Wi-Fi): 1280×720, 60 fps, 10 Mb/s"),
    };

    public static Dictionary<string, string> Values(StreamPreset p) => p switch
    {
        StreamPreset.Mobile => new() { ["width"] = "960", ["height"] = "544", ["fps"] = "30", ["bitrate"] = "3000" },
        StreamPreset.Balanced => new() { ["width"] = "960", ["height"] = "544", ["fps"] = "60", ["bitrate"] = "5000" },
        _ => new() { ["width"] = "1280", ["height"] = "720", ["fps"] = "60", ["bitrate"] = "10000" },
    };
}

static class Sunshine
{
    public const string DownloadPage = "https://github.com/LizardByte/Sunshine/releases/latest";
    public const string WebUI = "https://localhost:47990";
    public const string PortsTCP = "47984, 47989, 48010";
    public const string PortsUDP = "47998-48000, 48002, 48010";

    /// the separate Moonlight app (fallback if AirVita's built-in client has a problem)
    public const string MoonlightName = "Vita Moonlight";
    public const string MoonlightTitleID = "XYZZ00002";
    public const string MoonlightVpk = "https://github.com/xyzz/vita-moonlight/releases/latest/download/moonlight.vpk";
    public const string MoonlightConfig = "ux0:/data/moonlight/moonlight.conf";

    static string ProgramFiles => Environment.GetFolderPath(Environment.SpecialFolder.ProgramFiles);
    public static string Folder => Path.Combine(ProgramFiles, "Sunshine");
    public static string Exe => Path.Combine(Folder, "sunshine.exe");
    public static string ConfigFile => Path.Combine(Folder, "config", "sunshine.conf");
    public static bool Installed => File.Exists(Exe);

    public static void Open(string url)
    {
        try { Process.Start(new ProcessStartInfo(url) { UseShellExecute = true }); } catch { }
    }

    /// "upnp = enabled": Sunshine asks the box to open its ports. The file is in
    /// Program Files: written by a copy of this assistant run as administrator.
    public static async Task<string> EnableUPnP()
    {
        var current = File.Exists(ConfigFile) ? await File.ReadAllTextAsync(ConfigFile) : "";
        if (IniConfig.Update(current, new Dictionary<string, string> { ["upnp"] = "enabled" }) == current)
            return L("Sunshine : ouverture automatique des ports déjà activée", "Sunshine: automatic port opening already enabled");
        int code;
        if (IsAdmin())
        {
            code = WriteUPnP();
        }
        else
        {
            var psi = new ProcessStartInfo(Environment.ProcessPath!, "--sunshine-upnp") { UseShellExecute = true, Verb = "runas" };
            try
            {
                using var p = Process.Start(psi)!;
                await p.WaitForExitAsync();
                code = p.ExitCode;
            }
            catch (System.ComponentModel.Win32Exception)
            {
                throw new InstallError(L("Autorisation refusée : Sunshine n'ouvrira pas les ports tout seul (tu peux les ouvrir dans la box, voir plus bas).",
                                         "Permission refused: Sunshine will not open the ports by itself (you can open them on the router, see below)."));
            }
        }
        if (code != 0)
            throw new InstallError(L($"Écriture de {ConfigFile} impossible (code {code})", $"Cannot write {ConfigFile} (code {code})"));
        return L("Sunshine : ouverture automatique des ports activée (upnp = enabled). Redémarre Sunshine pour l'appliquer.",
                 "Sunshine: automatic port opening enabled (upnp = enabled). Restart Sunshine to apply it.");
    }

    static bool IsAdmin()
    {
        using var id = WindowsIdentity.GetCurrent();
        return new WindowsPrincipal(id).IsInRole(WindowsBuiltInRole.Administrator);
    }

    /// "--sunshine-upnp" (elevated): 0 = done
    public static int WriteUPnP()
    {
        try
        {
            Directory.CreateDirectory(Path.GetDirectoryName(ConfigFile)!);
            var current = File.Exists(ConfigFile) ? File.ReadAllText(ConfigFile) : "";
            var updated = IniConfig.Update(current, new Dictionary<string, string> { ["upnp"] = "enabled" });
            if (updated == current) return 0;
            // keep the original once
            var backup = ConfigFile + ".avant-airvita";
            if (File.Exists(ConfigFile) && !File.Exists(backup)) File.Copy(ConfigFile, backup);
            File.WriteAllText(ConfigFile + ".tmp", updated, new UTF8Encoding(false));
            File.Move(ConfigFile + ".tmp", ConfigFile, true);
            return 0;
        }
        catch
        {
            return 1;
        }
    }

    /// Types the code shown by the Vita into Sunshine (what the Mac agent does
    /// with SUNPIN): POST /api/pin, with the CSRF token of recent versions
    public static async Task<string> SendPin(string user, string password, string pin, string deviceName)
    {
        using var handler = new HttpClientHandler
        {
            // Sunshine's own certificate, on this PC only
            ServerCertificateCustomValidationCallback = (req, _, _, _) => req.RequestUri?.IsLoopback == true,
        };
        using var http = new HttpClient(handler) { Timeout = TimeSpan.FromSeconds(6) };
        http.DefaultRequestHeaders.Authorization = new AuthenticationHeaderValue("Basic",
            Convert.ToBase64String(Encoding.UTF8.GetBytes($"{user}:{password}")));
        string? token = null;
        try
        {
            var t = await http.GetAsync(WebUI + "/api/csrf-token");
            if (t.StatusCode == HttpStatusCode.Unauthorized)
                throw new InstallError(L("Identifiant Sunshine refusé.", "Sunshine login refused."));
            if (t.IsSuccessStatusCode)
            {
                using var doc = JsonDocument.Parse(await t.Content.ReadAsStringAsync());
                foreach (var p in doc.RootElement.EnumerateObject())
                    if (p.Name.EndsWith("token", StringComparison.OrdinalIgnoreCase) && p.Value.ValueKind == JsonValueKind.String)
                        token = p.Value.GetString();
            }
        }
        catch (HttpRequestException)
        {
            throw new InstallError(L("Sunshine ne répond pas sur ce PC : lance-le d'abord.", "Sunshine does not answer on this PC: start it first."));
        }
        catch (TaskCanceledException)
        {
            throw new InstallError(L("Sunshine ne répond pas sur ce PC : lance-le d'abord.", "Sunshine does not answer on this PC: start it first."));
        }
        catch (JsonException) { }

        var body = JsonSerializer.Serialize(new { pin, name = deviceName });
        string last = "";
        // the Vita's request can reach Sunshine a little after the code shows
        for (int i = 0; i < 15; i++)
        {
            using var req = new HttpRequestMessage(HttpMethod.Post, WebUI + "/api/pin")
            {
                Content = new StringContent(body, Encoding.UTF8, "application/json"),
            };
            if (token != null) req.Headers.Add("X-CSRF-Token", token);
            try
            {
                var r = await http.SendAsync(req);
                last = await r.Content.ReadAsStringAsync();
                if (r.StatusCode == HttpStatusCode.Unauthorized)
                    throw new InstallError(L("Identifiant Sunshine refusé.", "Sunshine login refused."));
                if (last.Contains("true")) return L("✔︎ Code accepté par Sunshine : la Vita est appairée.", "✔︎ Code accepted by Sunshine: the Vita is paired.");
            }
            catch (HttpRequestException e)
            {
                last = e.Message;
            }
            catch (TaskCanceledException)
            {
                last = "timeout";
            }
            await Task.Delay(1000);
        }
        throw new InstallError(L($"Sunshine n'a pas pris le code ({Short(last)}). Tape-le dans Sunshine > PIN.",
                                 $"Sunshine did not take the code ({Short(last)}). Type it in Sunshine > PIN."));
    }

    static string Short(string s)
    {
        s = s.Replace('\n', ' ').Trim();
        return s.Length > 80 ? s[..80] : s;
    }

    public static async Task<string> PublicIP()
    {
        using var http = new HttpClient { Timeout = TimeSpan.FromSeconds(10) };
        var ip = (await http.GetStringAsync("https://api.ipify.org")).Trim();
        if (ip.Split('.').Length != 4) throw new InstallError(L("Adresse Internet introuvable", "Internet address not found"));
        return ip;
    }

    public static async Task<string> Download(string url, string fileName, Action<double>? progress = null)
    {
        var dir = Path.Combine(Path.GetTempPath(), "airvita-" + Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(dir);
        var path = Path.Combine(dir, fileName);
        using var http = new HttpClient { Timeout = TimeSpan.FromMinutes(5) };
        using var r = await http.GetAsync(url, HttpCompletionOption.ResponseHeadersRead);
        r.EnsureSuccessStatusCode();
        long total = r.Content.Headers.ContentLength ?? 0, got = 0;
        await using var src = await r.Content.ReadAsStreamAsync();
        await using var dst = File.Create(path);
        var buf = new byte[81920];
        int n;
        while ((n = await src.ReadAsync(buf)) > 0)
        {
            await dst.WriteAsync(buf.AsMemory(0, n));
            got += n;
            if (total > 0) progress?.Invoke((double)got / total);
        }
        return path;
    }
}
