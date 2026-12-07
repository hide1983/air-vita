// AirVita Assistant (Windows) - entry point
using System.Reflection;
using System.Windows.Forms;

namespace AirVitaSetup;

static class Program
{
    public static string Version =>
        (Assembly.GetExecutingAssembly().GetCustomAttribute<AssemblyInformationalVersionAttribute>()?.InformationalVersion ?? "1.0")
            .Split('+')[0];

    [STAThread]
    static int Main(string[] args)
    {
        // run again as administrator only to write Sunshine's configuration
        if (args.Length == 1 && args[0] == "--sunshine-upnp") return Sunshine.WriteUPnP();

        Lang.Init();
        Application.SetHighDpiMode(HighDpiMode.PerMonitorV2);
        Application.EnableVisualStyles();
        Application.SetCompatibleTextRenderingDefault(false);
        Application.Run(new MainForm());
        return 0;
    }
}
