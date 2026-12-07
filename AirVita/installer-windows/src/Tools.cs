// AirVita Assistant (Windows) - running a helper program (esptool) line by line
using System.Diagnostics;
using System.Text;

namespace AirVitaSetup;

static class Tools
{
    /// Runs a program and calls onLine for each line; "\r" ends a line too
    /// (esptool redraws its progress with it). Returns the exit code and all the output.
    public static async Task<(int Status, string Output)> RunLines(string exe, IEnumerable<string> args,
        Action<string> onLine, IDictionary<string, string>? env = null)
    {
        var psi = new ProcessStartInfo(exe)
        {
            UseShellExecute = false,
            CreateNoWindow = true,
            RedirectStandardOutput = true,
            RedirectStandardError = true,
            StandardOutputEncoding = Encoding.UTF8,
            StandardErrorEncoding = Encoding.UTF8,
            WorkingDirectory = Path.GetDirectoryName(exe) ?? "",
        };
        foreach (var a in args) psi.ArgumentList.Add(a);
        if (env != null) foreach (var (k, v) in env) psi.Environment[k] = v;
        var all = new StringBuilder();
        var gate = new object();
        using var p = new Process { StartInfo = psi };
        try
        {
            p.Start();
        }
        catch (Exception e)
        {
            return (-1, e.Message);
        }

        async Task Pump(StreamReader reader)
        {
            var line = new StringBuilder();
            var buf = new char[1024];
            int n;
            while ((n = await reader.ReadAsync(buf, 0, buf.Length)) > 0)
            {
                for (int i = 0; i < n; i++)
                {
                    char c = buf[i];
                    if (c == '\n' || c == '\r')
                    {
                        if (line.Length > 0)
                        {
                            var l = line.ToString();
                            line.Clear();
                            lock (gate) all.AppendLine(l);
                            onLine(l);
                        }
                    }
                    else
                    {
                        line.Append(c);
                    }
                }
            }
            if (line.Length > 0)
            {
                lock (gate) all.AppendLine(line.ToString());
                onLine(line.ToString());
            }
        }

        await Task.WhenAll(Pump(p.StandardOutput), Pump(p.StandardError), p.WaitForExitAsync());
        return (p.ExitCode, all.ToString());
    }
}
