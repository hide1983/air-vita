// AirVita Assistant (Windows) - languages and saved settings
using System.Globalization;
using System.Text.Json;

namespace AirVitaSetup;

/// French / English, switchable at any time (like the Mac installer)
static class Lang
{
    public static bool En { get; set; }
    public static string Code => En ? "en" : "fr";

    /// text in the current language
    public static string L(string fr, string en) => En ? en : fr;

    /// first launch: the language of Windows
    public static void Init()
    {
        var saved = Settings.Get("lang");
        En = saved switch
        {
            "en" => true,
            "fr" => false,
            _ => CultureInfo.CurrentUICulture.TwoLetterISOLanguageName != "fr",
        };
    }
}

/// %APPDATA%\AirVita\assistant.json: what the user typed last time
static class Settings
{
    static readonly string Dir = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.ApplicationData), "AirVita");
    static readonly string FilePath = Path.Combine(Dir, "assistant.json");
    static Dictionary<string, string>? values;

    static Dictionary<string, string> Values
    {
        get
        {
            if (values != null) return values;
            try
            {
                values = JsonSerializer.Deserialize<Dictionary<string, string>>(File.ReadAllText(FilePath)) ?? new();
            }
            catch
            {
                values = new();
            }
            return values;
        }
    }

    public static string Get(string key, string fallback = "") =>
        Values.TryGetValue(key, out var v) ? v : fallback;

    public static void Set(string key, string value)
    {
        Values[key] = value;
        try
        {
            Directory.CreateDirectory(Dir);
            var tmp = FilePath + ".tmp";
            File.WriteAllText(tmp, JsonSerializer.Serialize(Values, new JsonSerializerOptions { WriteIndented = true }));
            File.Move(tmp, FilePath, true);
        }
        catch
        {
            // best effort: only remembers the fields for next time
        }
    }
}

sealed class InstallError : Exception
{
    public InstallError(string message) : base(message) { }
}
