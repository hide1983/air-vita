// AirVita Assistant (Windows): installs AirVita on the PS Vita, programs the
// AirVita Pad adapter (ESP32-S3) and prepares PC games through Sunshine.
// Same steps and texts as the Mac installer (AirVita/installer), minus what
// only exists on a Mac (AirPlay screen mirroring of the computer, Mac agent).
using System.Drawing;
using System.Text;
using System.Windows.Forms;
using static AirVitaSetup.Lang;

namespace AirVitaSetup;

enum Step { Welcome, Vita, Pad, Pc, Done }

sealed class MainForm : Form
{
    // ---- look ----
    static readonly Color Accent = Color.FromArgb(0, 112, 210);
    static readonly Color Sidebar = Color.FromArgb(243, 245, 248);
    static readonly Color Ok = Color.FromArgb(22, 140, 60);
    static readonly Color Bad = Color.FromArgb(196, 43, 28);
    static readonly Color Muted = Color.FromArgb(96, 100, 108);
    readonly Font titleFont = new("Segoe UI Semibold", 16f);
    readonly Font headFont = new("Segoe UI Semibold", 10.5f);
    readonly Font bodyFont = new("Segoe UI", 9.75f);

    // ---- layout ----
    readonly Panel nav = new() { Dock = DockStyle.Left, Width = 210, BackColor = Sidebar, Padding = new Padding(12) };
    readonly Panel page = new() { Dock = DockStyle.Fill, Padding = new Padding(24, 18, 24, 8) };
    readonly Panel bottom = new() { Dock = DockStyle.Bottom, Height = 170, Padding = new Padding(24, 6, 24, 12) };
    readonly TextBox logBox = new() { Multiline = true, ReadOnly = true, ScrollBars = ScrollBars.Vertical, Dock = DockStyle.Fill, BackColor = Color.White };
    readonly ProgressBar bar = new() { Dock = DockStyle.Top, Height = 8, Style = ProgressBarStyle.Continuous, Visible = false };
    readonly Label busyLabel = new() { Dock = DockStyle.Top, Height = 24, ForeColor = Muted, TextAlign = ContentAlignment.MiddleLeft };

    // ---- state ----
    Step step = Step.Welcome;
    bool busy;
    string? errorText;

    // Vita
    string vitaIP = Settings.Get("vitaIP");
    bool? vitaReachable;
    List<string> foundVitas = new();
    bool vitaDone, bluetoothPluginRemoved;
    string screenName = Settings.Get("screenName", "PS Vita");
    bool sound = Settings.Get("sound", "1") == "1";

    // adapter
    List<PadFlasher.SerialPortInfo> padPorts = new();
    string padPort = "";
    List<WifiScan.Network> wifiNetworks = new();
    string? wifiMessage;
    string padSSID = Settings.Get("padSSID");
    string padPassword = "";
    bool padOpenNetwork;
    string padName = Settings.Get("padName", "AirVita Pad");
    string padAPSSID = Settings.Get("padAPSSID", "AirVita-Pad");
    string padAPPassword = Settings.Get("padAPPassword", PadFlasher.NewAPPassword());
    bool padDone;
    string? padFound, padStatus;

    // PC games (Sunshine)
    StreamPreset preset = Enum.TryParse<StreamPreset>(Settings.Get("preset"), out var p) ? p : StreamPreset.Balanced;
    string remoteHost = Settings.Get("remoteHost");
    bool sunshineUPnP = true;
    bool moonlightApp;
    bool pcDone;
    string sunshineUser = Settings.Get("sunshineUser");
    string sunshinePassword = "";
    string pairCode = "";

    static string Payload(string name) => Path.Combine(AppContext.BaseDirectory, name);
    static string Vpk => Payload("AirVita.vpk");
    static string PadFirmware => Payload("airvita_pad.bin");
    static string Esptool => Payload(Path.Combine("esptool", "esptool.exe"));
    static bool PadFirmwareAvailable => File.Exists(PadFirmware) && File.Exists(Esptool);

    VitaFtp Ftp => new(vitaIP);

    public MainForm()
    {
        Text = L("Assistant AirVita", "AirVita Assistant") + " " + Program.Version;
        Font = bodyFont;
        ClientSize = new Size(980, 700);
        MinimumSize = new Size(860, 620);
        StartPosition = FormStartPosition.CenterScreen;
        BackColor = Color.White;
        try { Icon = Icon.ExtractAssociatedIcon(Environment.ProcessPath!); } catch { }

        bottom.Controls.Add(logBox);
        bottom.Controls.Add(bar);
        bottom.Controls.Add(busyLabel);
        Controls.Add(page);
        Controls.Add(bottom);
        Controls.Add(nav);

        // labels are wrapped to the window's width: lay out again after a resize
        var lastState = WindowState;
        ResizeEnd += (_, _) => { if (!busy) Rebuild(); };
        SizeChanged += (_, _) =>
        {
            if (WindowState == lastState) return;
            lastState = WindowState;
            if (!busy && WindowState != FormWindowState.Minimized) Rebuild();
        };

        Shown += (_, _) =>
        {
            Say(L($"Assistant AirVita {Program.Version} pour Windows", $"AirVita Assistant {Program.Version} for Windows"));
            if (!File.Exists(Vpk)) Say(L("⚠ AirVita.vpk manque à côté de l'assistant : réinstalle-le.", "⚠ AirVita.vpk is missing next to the assistant: install it again."));
            RefreshPorts();
            Rebuild();
        };
    }

    // ================= helpers =================

    void Say(string line)
    {
        if (logBox.TextLength > 0) logBox.AppendText(Environment.NewLine);
        logBox.AppendText(line);
    }

    void SetBusyText(string text) => busyLabel.Text = text;

    void SetProgress(double? v)
    {
        if (v == null)
        {
            bar.Visible = false;
            return;
        }
        bar.Visible = true;
        bar.Value = Math.Clamp((int)(v.Value * 1000), 0, 1000);
    }

    /// background-safe progress (from esptool's or a download's thread)
    void Post(Action a)
    {
        if (IsDisposed) return;
        if (InvokeRequired) BeginInvoke(a); else a();
    }

    async void Run(string title, Func<Task> work)
    {
        if (busy) return;
        busy = true;
        errorText = null;
        bar.Maximum = 1000;
        SetBusyText(title + "…");
        Say("▶ " + title);
        Rebuild();
        try
        {
            await work();
        }
        catch (Exception e)
        {
            errorText = e.Message;
            Say("✖ " + e.Message);
        }
        busy = false;
        SetBusyText("");
        SetProgress(null);
        Rebuild();
    }

    // ---- page building ----

    FlowLayoutPanel column = new();

    void Rebuild()
    {
        SuspendLayout();
        Text = L("Assistant AirVita", "AirVita Assistant") + " " + Program.Version;
        BuildNav();
        page.Controls.Clear();
        column = new FlowLayoutPanel
        {
            Dock = DockStyle.Fill,
            FlowDirection = FlowDirection.TopDown,
            WrapContents = false,
            AutoScroll = true,
            Enabled = !busy,
        };
        page.Controls.Add(column);
        switch (step)
        {
            case Step.Welcome: PageWelcome(); break;
            case Step.Vita: PageVita(); break;
            case Step.Pad: PagePad(); break;
            case Step.Pc: PagePc(); break;
            case Step.Done: PageDone(); break;
        }
        if (errorText != null) Para("✖ " + errorText, Bad);
        ResumeLayout(true);
    }

    int Width0 => Math.Max(400, page.ClientSize.Width - page.Padding.Horizontal - SystemInformation.VerticalScrollBarWidth - 8);

    void Title(string text) => column.Controls.Add(new Label
    {
        Text = text, Font = titleFont, AutoSize = true, Margin = new Padding(0, 0, 0, 10),
    });

    void Head(string text) => column.Controls.Add(new Label
    {
        Text = text, Font = headFont, AutoSize = true, Margin = new Padding(0, 14, 0, 4),
    });

    Label Para(string text, Color? color = null)
    {
        var l = new Label
        {
            Text = text, AutoSize = true, MaximumSize = new Size(Width0, 0), Margin = new Padding(0, 2, 0, 6),
            ForeColor = color ?? Color.Black,
        };
        column.Controls.Add(l);
        return l;
    }

    FlowLayoutPanel Row(params Control[] controls)
    {
        var r = new FlowLayoutPanel
        {
            FlowDirection = FlowDirection.LeftToRight, AutoSize = true, WrapContents = true,
            MaximumSize = new Size(Width0, 0), Margin = new Padding(0, 2, 0, 4),
        };
        foreach (var c in controls)
        {
            if (c is Label) c.Margin = new Padding(0, 7, 6, 0);
            r.Controls.Add(c);
        }
        column.Controls.Add(r);
        return r;
    }

    Button Btn(string text, Action onClick, bool primary = false, bool enabled = true)
    {
        var b = new Button
        {
            Text = text, AutoSize = true, AutoSizeMode = AutoSizeMode.GrowAndShrink, Padding = new Padding(10, 3, 10, 3),
            Margin = new Padding(0, 2, 8, 2), Enabled = enabled, UseVisualStyleBackColor = !primary,
        };
        if (primary)
        {
            b.BackColor = Accent;
            b.ForeColor = Color.White;
            b.FlatStyle = FlatStyle.Flat;
            b.FlatAppearance.BorderSize = 0;
        }
        b.Click += (_, _) => onClick();
        return b;
    }

    static Label Lbl(string text) => new() { Text = text, AutoSize = true };

    static TextBox Field(string value, int width, Action<string> changed, bool secret = false)
    {
        var t = new TextBox { Text = value, Width = width, UseSystemPasswordChar = secret };
        t.TextChanged += (_, _) => changed(t.Text);
        return t;
    }

    static CheckBox Check(string text, bool value, Action<bool> changed)
    {
        var c = new CheckBox { Text = text, Checked = value, AutoSize = true, Margin = new Padding(0, 4, 12, 4) };
        c.CheckedChanged += (_, _) => changed(c.Checked);
        return c;
    }

    void NextButton(Step next) => Row(Btn(L("Continuer →", "Continue →"), () => { step = next; errorText = null; Rebuild(); }));

    // ---- side bar ----

    void BuildNav()
    {
        nav.Controls.Clear();
        var list = new FlowLayoutPanel { Dock = DockStyle.Fill, FlowDirection = FlowDirection.TopDown, WrapContents = false };
        list.Controls.Add(new Label { Text = "AirVita", Font = new Font("Segoe UI Semibold", 15f), AutoSize = true, Margin = new Padding(4, 4, 0, 14) });
        foreach (Step s in Enum.GetValues<Step>())
        {
            bool done = s switch { Step.Vita => vitaDone, Step.Pad => padDone, Step.Pc => pcDone, _ => false };
            var b = new Button
            {
                Text = (done ? "✔  " : "     ") + StepTitle(s),
                Width = 180, Height = 36, TextAlign = ContentAlignment.MiddleLeft, FlatStyle = FlatStyle.Flat,
                BackColor = s == step ? Color.FromArgb(220, 232, 247) : Sidebar,
                ForeColor = done ? Ok : Color.Black, Enabled = !busy, Margin = new Padding(0, 1, 0, 1),
                Font = s == step ? headFont : bodyFont,
            };
            b.FlatAppearance.BorderSize = 0;
            var target = s;
            b.Click += (_, _) => { step = target; errorText = null; Rebuild(); };
            list.Controls.Add(b);
        }
        var langRow = new FlowLayoutPanel { Dock = DockStyle.Bottom, Height = 40, FlowDirection = FlowDirection.LeftToRight };
        foreach (var (code, label) in new[] { ("fr", "Français"), ("en", "English") })
        {
            var b = new Button
            {
                Text = label, Width = 86, Height = 30, FlatStyle = FlatStyle.Flat, Enabled = !busy,
                BackColor = Lang.Code == code ? Accent : Color.White, ForeColor = Lang.Code == code ? Color.White : Color.Black,
            };
            b.Click += (_, _) =>
            {
                Lang.En = code == "en";
                Settings.Set("lang", code);
                Rebuild();
            };
            langRow.Controls.Add(b);
        }
        nav.Controls.Add(list);
        nav.Controls.Add(langRow);
    }

    static string StepTitle(Step s) => s switch
    {
        Step.Welcome => L("Bienvenue", "Welcome"),
        Step.Vita => "PS Vita",
        Step.Pad => L("Manette Wi-Fi", "Wi-Fi controller"),
        Step.Pc => L("Jeux du PC", "PC games"),
        _ => L("Terminé", "Done"),
    };

    // ================= Welcome =================

    void PageWelcome()
    {
        Title(L("Bienvenue dans AirVita", "Welcome to AirVita"));
        Para(L("Cet assistant prépare tout, sans commande à taper :",
               "This assistant sets everything up, with no command to type:"));
        Para(L("• installe AirVita sur la PS Vita (par le Wi-Fi, avec VitaShell) ;\n" +
               "• programme l'adaptateur AirVita Pad (ESP32-S3) : la Vita devient une manette pour le PC ;\n" +
               "• prépare les jeux du PC sur la Vita, à la maison ou à distance, avec Sunshine et le client Moonlight intégré à AirVita.",
               "• installs AirVita on the PS Vita (over Wi-Fi, with VitaShell);\n" +
               "• programs the AirVita Pad adapter (ESP32-S3): the Vita becomes a controller for the PC;\n" +
               "• prepares PC games on the Vita, at home or away, with Sunshine and the Moonlight client built into AirVita."));
        Head(L("Ce qu'il faut", "What you need"));
        Para(L("• une PS Vita modifiée (HENkaku / Enso) avec VitaShell ;\n• la Vita et ce PC sur le même Wi-Fi ;\n" +
               "• pour la manette : une carte ESP32-S3 et un câble USB ;\n• pour les jeux du PC : Sunshine (gratuit), l'assistant donne le lien.",
               "• a modded PS Vita (HENkaku / Enso) with VitaShell;\n• the Vita and this PC on the same Wi-Fi;\n" +
               "• for the controller: an ESP32-S3 board and a USB cable;\n• for PC games: Sunshine (free), the assistant gives the link."));
        Head(L("Différence avec la version Mac", "Difference with the Mac version"));
        Para(L("Windows ne sait pas envoyer son écran en AirPlay : la recopie d'écran du PC n'est pas disponible. Un iPhone ou un iPad peut toujours afficher son écran sur la Vita avec AirVita. Pour les jeux du PC, on passe par Sunshine (meilleure qualité, et ça marche aussi loin de la maison).",
               "Windows cannot send its screen over AirPlay: mirroring the PC's screen is not available. An iPhone or iPad can still show its screen on the Vita with AirVita. For PC games, Sunshine is used instead (better quality, and it also works away from home)."), Muted);
        NextButton(Step.Vita);
        Row(Lbl(L("Soutenir le projet :", "Support the project:")), Link("buymeacoffee.com/hide1983", "https://buymeacoffee.com/hide1983"));
    }

    static LinkLabel Link(string text, string url)
    {
        var l = new LinkLabel { Text = text, AutoSize = true };
        l.LinkClicked += (_, _) => Sunshine.Open(url);
        return l;
    }

    // ================= PS Vita =================

    void PageVita()
    {
        Title(L("Installer AirVita sur la PS Vita", "Install AirVita on the PS Vita"));
        Para(L("1. Sur la Vita, ouvre VitaShell et appuie sur SELECT : l'écran FTP affiche une adresse (par exemple 192.168.1.42).\n" +
               "2. Clique sur « Rechercher la Vita » (ou tape l'adresse), puis sur « Installer ».",
               "1. On the Vita, open VitaShell and press SELECT: the FTP screen shows an address (for example 192.168.1.42).\n" +
               "2. Click \"Find the Vita\" (or type the address), then \"Install\"."));
        var ipBox = Field(vitaIP, 150, v => { vitaIP = v.Trim(); vitaReachable = null; });
        Row(Lbl(L("Adresse de la Vita :", "Vita address:")), ipBox,
            Btn(L("Rechercher la Vita", "Find the Vita"), ScanVita),
            Btn(L("Vérifier", "Check"), () => Run(L("Vérification de la connexion", "Checking the connection"), RequireVita)));
        if (foundVitas.Count > 1)
        {
            var r = Row(Lbl(L("Trouvées :", "Found:")));
            foreach (var ip in foundVitas)
                r.Controls.Add(Btn(ip, () => { vitaIP = ip; Run(L("Vérification de la connexion", "Checking the connection"), CheckVita); }));
        }
        if (vitaReachable == true) Para(L($"✔ VitaShell répond à {vitaIP}", $"✔ VitaShell answers at {vitaIP}"), Ok);
        else if (vitaReachable == false) Para(L("✖ Pas de réponse : VitaShell est-il sur son écran FTP (SELECT) ? La Vita est-elle sur le même Wi-Fi ?",
                                                "✖ No answer: is VitaShell on its FTP screen (SELECT)? Is the Vita on the same Wi-Fi?"), Bad);

        Head(L("Réglages", "Settings"));
        Row(Lbl(L("Nom de l'écran (vu par l'iPhone / l'iPad) :", "Screen name (seen by the iPhone / iPad):")),
            Field(screenName, 180, v => screenName = v));
        Row(Check(L("Son sur la Vita", "Sound on the Vita"), sound, v => sound = v));

        Row(Btn(L("Installer AirVita sur la Vita", "Install AirVita on the Vita"), InstallOnVita, primary: true),
            Btn(L("Enregistrer seulement les réglages", "Save the settings only"), SaveSettingsOnly));
        if (vitaDone) Para(L("✔ PS Vita prête. AirVita est sur l'écran d'accueil de la Vita.", "✔ PS Vita ready. AirVita is on the Vita's home screen."), Ok);
        if (bluetoothPluginRemoved)
            Para(L("⚠ L'ancien plugin manette Bluetooth a été retiré : redémarre la Vita.", "⚠ The old Bluetooth controller plugin was removed: restart the Vita."), Bad);
        NextButton(Step.Pad);
    }

    void ScanVita() => Run(L("Recherche de la PS Vita sur le réseau", "Looking for the PS Vita on the network"), async () =>
    {
        SetProgress(0);
        var found = await VitaScanner.Scan(v => Post(() => SetProgress(v)));
        SetProgress(null);
        foundVitas = found;
        if (found.Count == 0)
            throw new InstallError(L("Aucune PS Vita trouvée. Vérifie que VitaShell affiche bien l'écran FTP (bouton SELECT) et que la Vita est sur le même Wi-Fi que le PC, ou tape l'adresse affichée par VitaShell.",
                                     "No PS Vita found. Check that VitaShell shows its FTP screen (SELECT button) and that the Vita is on the same Wi-Fi as the PC, or type the address shown by VitaShell."));
        vitaIP = found[0];
        Say(L($"PS Vita trouvée : {vitaIP}", $"PS Vita found: {vitaIP}"));
        await CheckVita();
    });

    async Task CheckVita()
    {
        Settings.Set("vitaIP", vitaIP);
        var problem = await Ftp.Check();
        vitaReachable = problem == null;
        Say(problem == null ? L($"Connexion FTP à {vitaIP} : OK", $"FTP connection to {vitaIP}: OK")
                            : L($"Connexion FTP à {vitaIP} impossible : {problem}", $"FTP connection to {vitaIP} failed: {problem}"));
    }

    async Task RequireVita()
    {
        if (vitaIP.Length == 0)
            throw new InstallError(L("Tape l'adresse affichée par VitaShell (SELECT), ou clique sur « Rechercher la Vita ».",
                                     "Type the address shown by VitaShell (SELECT), or click \"Find the Vita\"."));
        Settings.Set("vitaIP", vitaIP);
        var problem = await Ftp.Check();
        vitaReachable = problem == null;
        if (problem != null)
            throw new InstallError(L($"La PS Vita ne répond pas ({problem}). Ouvre VitaShell, appuie sur SELECT, et vérifie l'adresse {vitaIP}.",
                                     $"The PS Vita does not answer ({problem}). Open VitaShell, press SELECT, and check the address {vitaIP}."));
        Say(L($"Connexion FTP à {vitaIP} : OK", $"FTP connection to {vitaIP}: OK"));
    }

    void InstallOnVita() => Run(L("Installation sur la PS Vita", "Installing on the PS Vita"), async () =>
    {
        await RequireVita();
        if (!File.Exists(Vpk))
            throw new InstallError(L("Fichier manquant à côté de l'assistant : AirVita.vpk", "File missing next to the assistant: AirVita.vpk"));
        var ftp = Ftp;

        // 1. the application
        SetBusyText(L("Envoi d'AirVita (quelques secondes)...", "Sending AirVita (a few seconds)..."));
        SetProgress(0);
        await ftp.UploadFile(Vpk, "ux0:/data/AirVita.vpk", v => Post(() => SetProgress(v)));
        SetProgress(null);
        Say(L("AirVita.vpk envoyé", "AirVita.vpk sent"));
        SetBusyText(L("Installation d'AirVita sur la Vita (jusqu'à une minute)...", "Installing AirVita on the Vita (up to a minute)..."));
        var prom = await ftp.Command("PROM ux0:/data/AirVita.vpk", 300);
        if (!prom.Ok)
            throw new InstallError(L($"VitaShell n'a pas pu installer AirVita ({prom.Text}). Vérifie que VitaShell est à jour et toujours sur son écran FTP, puis réessaie.",
                                     $"VitaShell could not install AirVita ({prom.Text}). Check that VitaShell is up to date and still on its FTP screen, then try again."));
        Say(L($"AirVita installé ({prom.Text})", $"AirVita installed ({prom.Text})"));
        await ftp.Command("DELE /ux0:/data/AirVita.vpk");

        // 2. the controller is the Wi-Fi adapter: remove the old Bluetooth plugin
        SetBusyText(L("Vérification de l'ancien plugin Bluetooth...", "Checking for the old Bluetooth plugin..."));
        await RemoveOldBluetoothPlugin(ftp);

        // 3. settings
        await WriteSettings(ftp);
        vitaDone = true;
        Say(L("✔ PS Vita prête", "✔ PS Vita ready"));
    });

    /// AirVita 1.03 and earlier installed a Bluetooth controller plugin (kernel):
    /// out of taiHEN's configuration (a backup is kept), then deleted
    async Task RemoveOldBluetoothPlugin(VitaFtp ftp)
    {
        foreach (var dir in new[] { "ux0:/tai", "ur0:/tai" })
        {
            var data = await ftp.Download($"{dir}/config.txt");
            if (data == null) continue;
            var text = VitaFtp.Decode(data);
            if (!TaiConfig.HasOldBluetoothPlugin(text)) continue;
            if (await ftp.Download($"{dir}/config_avant_airvita.txt") == null)
            {
                await ftp.UploadBytes(data, $"{dir}/config_avant_airvita.txt");
                Say(L($"Sauvegarde : {dir}/config_avant_airvita.txt", $"Backup: {dir}/config_avant_airvita.txt"));
            }
            await ftp.UploadText(TaiConfig.RemoveOldBluetoothPlugin(text), $"{dir}/config.txt");
            Say(L($"Ancien plugin Bluetooth retiré de {dir}/config.txt", $"Old Bluetooth plugin removed from {dir}/config.txt"));
            bluetoothPluginRemoved = true;
        }
        var dele = await ftp.Command($"DELE /ur0:/tai/{TaiConfig.OldBluetoothPlugin}");
        if (dele.Ok)
        {
            Say(L("Ancien plugin Bluetooth supprimé (ur0:tai)", "Old Bluetooth plugin deleted (ur0:tai)"));
            bluetoothPluginRemoved = true;
        }
        if (bluetoothPluginRemoved)
            Say(L("Redémarre la Vita pour finir de retirer le plugin Bluetooth.", "Restart the Vita to finish removing the Bluetooth plugin."));
    }

    async Task UpdateVitaConfig(VitaFtp ftp, Dictionary<string, string> values)
    {
        var current = await ftp.DownloadText("ux0:/data/AirVita/config.txt") ?? "";
        await ftp.MakeDirectory("/ux0:/data/AirVita");
        await ftp.UploadText(AirVitaConfig.Update(current, values), "ux0:/data/AirVita/config.txt");
    }

    async Task WriteSettings(VitaFtp ftp)
    {
        var name = string.IsNullOrWhiteSpace(screenName) ? "PS Vita" : screenName.Trim().Replace("\n", " ");
        Settings.Set("screenName", name);
        Settings.Set("sound", sound ? "1" : "0");
        await UpdateVitaConfig(ftp, new()
        {
            ["name"] = name,
            ["audio"] = sound ? "1" : "0",
            ["lang"] = Lang.Code,
            ["pad_ip"] = "",   // the adapter is found by broadcast (router or its own Wi-Fi)
        });
        Say(L("Réglages d'AirVita enregistrés", "AirVita settings saved"));
    }

    void SaveSettingsOnly() => Run(L("Enregistrement des réglages sur la Vita", "Saving the settings on the Vita"), async () =>
    {
        await RequireVita();
        await WriteSettings(Ftp);
    });

    // ================= Wi-Fi controller (adapter) =================

    void RefreshPorts()
    {
        padPorts = PadFlasher.Ports();
        if (padPort.Length == 0 || !padPorts.Any(p => p.Port == padPort)) padPort = padPorts.FirstOrDefault()?.Port ?? "";
    }

    void PagePad()
    {
        Title(L("Manette Wi-Fi (adaptateur AirVita Pad)", "Wi-Fi controller (AirVita Pad adapter)"));
        Para(L("Une carte ESP32-S3 branchée au PC se présente comme une manette PS4 filaire ; la Vita lui envoie ses touches par le Wi-Fi. Les jeux du PC la voient comme une vraie manette.",
               "An ESP32-S3 board plugged into the PC shows up as a wired PS4 controller; the Vita sends it its buttons over Wi-Fi. PC games see it as a real controller."));
        if (!PadFirmwareAvailable)
            Para(L("✖ Le programme de l'adaptateur ou esptool manque à côté de l'assistant : réinstalle-le.",
                   "✖ The adapter firmware or esptool is missing next to the assistant: install it again."), Bad);

        Head(L("1. La carte", "1. The board"));
        Para(L("Branche la carte au PC par sa prise UART / COM (pour la programmer). Si elle n'apparaît pas : maintiens BOOT pendant le branchement, ou installe le pilote CH340 / CP210x de la carte.",
               "Plug the board into the PC by its UART / COM port (to program it). If it does not show up: hold BOOT while plugging it in, or install the board's CH340 / CP210x driver."), Muted);
        var combo = new ComboBox { DropDownStyle = ComboBoxStyle.DropDownList, Width = 340 };
        foreach (var port in padPorts) combo.Items.Add(port);
        combo.SelectedItem = padPorts.FirstOrDefault(x => x.Port == padPort);
        combo.SelectedIndexChanged += (_, _) => padPort = (combo.SelectedItem as PadFlasher.SerialPortInfo)?.Port ?? "";
        Row(Lbl(L("Port :", "Port:")), padPorts.Count > 0 ? combo : Lbl(L("aucune carte trouvée", "no board found")),
            Btn(L("Actualiser", "Refresh"), () => { RefreshPorts(); Rebuild(); }));

        Head(L("2. Le Wi-Fi de la maison (box)", "2. The home Wi-Fi (router)"));
        Para(L("Le Wi-Fi où la Vita et le PC se trouvent (2,4 GHz). Laisse vide pour utiliser seulement le Wi-Fi de la carte (sans box).",
               "The Wi-Fi the Vita and the PC are on (2.4 GHz). Leave empty to use only the board's own Wi-Fi (no router)."), Muted);
        var ssidBox = new ComboBox { DropDownStyle = ComboBoxStyle.DropDown, Width = 300, Text = padSSID };
        foreach (var n in wifiNetworks) ssidBox.Items.Add(n);
        ssidBox.TextChanged += (_, _) => padSSID = ssidBox.SelectedItem is WifiScan.Network sel && ssidBox.Text == sel.ToString() ? sel.Ssid : ssidBox.Text;
        ssidBox.SelectedIndexChanged += (_, _) =>
        {
            if (ssidBox.SelectedItem is WifiScan.Network sel)
            {
                padSSID = sel.Ssid;
                BeginInvoke(() => ssidBox.Text = sel.Ssid);
            }
        };
        Row(Lbl(L("Nom du Wi-Fi :", "Wi-Fi name:")), ssidBox, Btn(L("Rechercher les Wi-Fi", "Find Wi-Fi networks"), ScanWifi));
        if (wifiMessage != null)
        {
            Para(wifiMessage, Muted);
            if (wifiMessage.Contains("ocalisation") || wifiMessage.Contains("ocation"))
                Row(Btn(L("Réglages de localisation", "Location settings"), () => Sunshine.Open("ms-settings:privacy-location")));
        }
        var pw = Field(padPassword, 220, v => padPassword = v, secret: true);
        var show = Check(L("Afficher", "Show"), false, v => pw.UseSystemPasswordChar = !v);
        Row(Lbl(L("Mot de passe :", "Password:")), pw, show,
            Btn(L("Mot de passe enregistré dans Windows", "Password saved in Windows"), FillWifiPassword));
        Row(Check(L("Réseau sans mot de passe", "Network without a password"), padOpenNetwork, v => padOpenNetwork = v));

        Head(L("3. Le Wi-Fi de la carte (en déplacement, sans box)", "3. The board's own Wi-Fi (travelling, no router)"));
        Row(Lbl(L("Nom :", "Name:")), Field(padAPSSID, 160, v => padAPSSID = v),
            Lbl(L("Mot de passe :", "Password:")), Field(padAPPassword, 160, v => padAPPassword = v),
            Btn(L("Nouveau", "New"), () => { padAPPassword = PadFlasher.NewAPPassword(); Rebuild(); }));
        Row(Lbl(L("Nom de l'adaptateur :", "Adapter name:")), Field(padName, 160, v => padName = v));

        Head(L("4. Programmer", "4. Program"));
        Row(Btn(L("Programmer l'adaptateur", "Program the adapter"), () => FlashPad(true), primary: true, enabled: PadFirmwareAvailable),
            Btn(L("Changer seulement le Wi-Fi", "Change the Wi-Fi only"), () => FlashPad(false), enabled: PadFirmwareAvailable));
        Para(L("« Changer seulement le Wi-Fi » garde la Vita déjà associée. Après la programmation, branche la carte par sa prise USB native (celle de la manette).",
               "\"Change the Wi-Fi only\" keeps the Vita already paired. After programming, plug the board by its native USB port (the controller one)."), Muted);

        Head(L("5. Vérifier", "5. Check"));
        Row(Btn(L("Trouver l'adaptateur et régler la Vita", "Find the adapter and set the Vita"), CheckPadOnNetwork),
            Btn(L("Journal de la carte", "Board log"), ReadPadLog));
        if (padFound != null) Para(L("✔ Adaptateur trouvé : ", "✔ Adapter found: ") + padFound, Ok);
        if (padStatus != null) Para(padStatus);
        if (padDone) Para(L($"Sur la Vita, en déplacement : rejoins le Wi-Fi « {padAPSSID} » (mot de passe {padAPPassword}).",
                            $"On the Vita, when travelling: join the Wi-Fi \"{padAPSSID}\" (password {padAPPassword})."), Muted);
        NextButton(Step.Pc);
    }

    void ScanWifi() => Run(L("Recherche des Wi-Fi", "Looking for Wi-Fi networks"), async () =>
    {
        var (list, error) = await WifiScan.Scan();
        wifiNetworks = list;
        wifiMessage = error;
        if (string.IsNullOrWhiteSpace(padSSID))
        {
            var pick = list.FirstOrDefault(n => n.Current && n.Has24GHz) ?? list.FirstOrDefault(n => n.Has24GHz);
            if (pick != null) padSSID = pick.Ssid;
        }
        Say(L($"{list.Count} Wi-Fi trouvé(s)", $"{list.Count} Wi-Fi network(s) found"));
    });

    void FillWifiPassword()
    {
        var ssid = padSSID.Trim();
        if (ssid.Length == 0)
        {
            errorText = L("Choisis ou tape d'abord le nom du Wi-Fi.", "Pick or type the Wi-Fi name first.");
            Rebuild();
            return;
        }
        Run(L($"Lecture du mot de passe enregistré de « {ssid} »", $"Reading the saved password of \"{ssid}\""), async () =>
        {
            var pw = await WifiScan.SavedPassword(ssid);
            if (string.IsNullOrEmpty(pw))
                throw new InstallError(L("Mot de passe introuvable dans Windows (ce PC ne s'est jamais connecté à ce Wi-Fi, ou il faut lancer l'assistant en administrateur) : tape-le à la main.",
                                         "Password not found in Windows (this PC never joined this Wi-Fi, or the assistant must run as administrator): type it by hand."));
            padPassword = pw;
            Say(L($"Mot de passe de « {ssid} » repris de Windows", $"Password of \"{ssid}\" taken from Windows"));
        });
    }

    void FlashPad(bool full) => Run(full ? L("Programmation de l'adaptateur AirVita Pad", "Programming the AirVita Pad adapter")
                                         : L("Nouveau Wi-Fi pour l'adaptateur", "New Wi-Fi for the adapter"), async () =>
    {
        var ssid = padSSID.Trim();
        var name = padName.Trim();
        var apSSID = padAPSSID.Trim();
        if (Encoding.UTF8.GetByteCount(ssid) > 32) throw new InstallError(L("Nom du Wi-Fi trop long (32 caractères au plus).", "Wi-Fi name too long (32 characters at most)."));
        if (apSSID.Length == 0 || Encoding.UTF8.GetByteCount(apSSID) > 32)
            throw new InstallError(L("Nom du Wi-Fi de la carte : 1 à 32 caractères.", "Name of the board's Wi-Fi: 1 to 32 characters."));
        int apLen = Encoding.UTF8.GetByteCount(padAPPassword);
        if (apLen < 8 || apLen > 63) throw new InstallError(L("Mot de passe du Wi-Fi de la carte : 8 à 63 caractères.", "Password of the board's Wi-Fi: 8 to 63 characters."));
        string password = padPassword;
        if (ssid.Length == 0 || padOpenNetwork)
        {
            password = "";
        }
        else
        {
            if (password.Length == 0)
                throw new InstallError(L("Tape le mot de passe du Wi-Fi (ou « Mot de passe enregistré dans Windows »). Réseau sans mot de passe : coche la case.",
                                         "Type the Wi-Fi password (or \"Password saved in Windows\"). Network without a password: tick the box."));
            int n = Encoding.UTF8.GetByteCount(password);
            if (n < 8 || n > 64) throw new InstallError(L("Mot de passe Wi-Fi : entre 8 et 64 caractères.", "Wi-Fi password: 8 to 64 characters."));
        }
        if (padPort.Length == 0)
            throw new InstallError(L("Aucune carte trouvée : branche-la (prise UART/COM), puis « Actualiser ».", "No board found: plug it in (UART/COM port), then \"Refresh\"."));
        if (!PadFirmwareAvailable)
            throw new InstallError(L("Le programme de l'adaptateur ou esptool manque à côté de l'assistant.", "The adapter firmware or esptool is missing next to the assistant."));
        Settings.Set("padSSID", ssid);
        Settings.Set("padName", name);
        Settings.Set("padAPSSID", apSSID);
        Settings.Set("padAPPassword", padAPPassword);

        var tmp = Path.Combine(Path.GetTempPath(), "airvita-pad-" + Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(tmp);
        try
        {
            var sector = Path.Combine(tmp, "avcfg.bin");
            await File.WriteAllBytesAsync(sector, PadFlasher.ConfigSector(ssid, password, name.Length == 0 ? "AirVita Pad" : name, apSSID, padAPPassword));
            var args = new List<string> { "--chip", "esp32s3", "--port", padPort, "--baud", "460800", "write_flash" };
            if (full)
            {
                var image = Path.Combine(tmp, "airvita_pad.bin");
                await File.WriteAllBytesAsync(image, PadFlasher.TrimmedFirmware(await File.ReadAllBytesAsync(PadFirmware)));
                args.AddRange(new[] { "0x0", image });
            }
            args.AddRange(new[] { PadFlasher.ConfigOffset, sector });

            SetProgress(0);
            SetBusyText(L("Connexion à la carte...", "Connecting to the board..."));
            Say("esptool " + string.Join(" ", args));
            var result = await Tools.RunLines(Esptool, args, line => Post(() =>
            {
                var prog = PadFlasher.Progress(line);
                if (prog != null)
                {
                    SetProgress(prog);
                    SetBusyText(L($"Écriture dans la carte... {(int)(prog * 100)} %", $"Writing to the board... {(int)(prog * 100)} %"));
                }
                else if (line.Trim().Length > 0)
                {
                    Say("  " + line.Trim());
                }
            }), new Dictionary<string, string> { ["PYTHONUNBUFFERED"] = "1" });
            SetProgress(null);
            if (result.Status != 0) throw new InstallError(PadFlasher.Explain(result.Output));
        }
        finally
        {
            try { Directory.Delete(tmp, true); } catch { }
        }
        padDone = true;
        var box = ssid.Length == 0 ? L("sans box", "no router") : L($"box « {ssid} »", $"router \"{ssid}\"");
        Say(full ? L($"✔ Adaptateur programmé ({box}, Wi-Fi de la carte « {apSSID} »)", $"✔ Adapter programmed ({box}, board's Wi-Fi \"{apSSID}\")")
                 : L($"✔ Nouveaux réglages Wi-Fi enregistrés dans l'adaptateur ({box}, Wi-Fi de la carte « {apSSID} »)", $"✔ New Wi-Fi settings saved in the adapter ({box}, board's Wi-Fi \"{apSSID}\")"));
        Say(L($"Sur la Vita, en déplacement : rejoins « {apSSID} » (mot de passe {padAPPassword}).", $"On the Vita, when travelling: join \"{apSSID}\" (password {padAPPassword})."));
    });

    /// looks for the adapter like the Vita does; then sets the Vita to the Wi-Fi controller
    void CheckPadOnNetwork() => Run(L("Recherche de l'adaptateur sur le Wi-Fi", "Looking for the adapter on the Wi-Fi"), async () =>
    {
        padFound = null;
        var list = await PadFlasher.FindOnNetwork();
        if (list.Count == 0)
            throw new InstallError(L("Aucun adaptateur ne répond sur le réseau de ce PC. Regarde le voyant de la carte : rouge = pas connectée au Wi-Fi (mot de passe, réseau 5 GHz seulement, ou réseau « invité » : refais « Changer seulement le Wi-Fi ») ; bleu ou violet = connectée, mais pas au même réseau que ce PC. Le pare-feu de Windows peut aussi bloquer la réponse (réseau « public »).",
                                     "No adapter answers on this PC's network. Look at the board's LED: red = not connected to the Wi-Fi (password, 5 GHz-only network, or \"guest\" network: run \"Change the Wi-Fi only\" again); blue or purple = connected, but not to the same network as this PC. The Windows firewall can also block the answer (\"public\" network)."));
        foreach (var x in list)
            Say(L($"Adaptateur « {x.Name} » à {x.Ip}", $"Adapter \"{x.Name}\" at {x.Ip}") + (x.State.Length > 0 ? $" ({x.State})" : ""));
        var pad = list[0];
        padFound = L($"« {pad.Name} » à {pad.Ip}", $"\"{pad.Name}\" at {pad.Ip}");
        padDone = true;
        if (pad.State.StartsWith("AVPAD- "))
            Say(L("Il est associé à une autre Vita : maintiens BOOT 3 s sur la carte pour l'oublier.", "It is paired with another Vita: hold BOOT 3 s on the board to forget it."));

        if (vitaIP.Length == 0 || await Ftp.Check() != null)
        {
            Say(L("Pour la Vita : ouvre VitaShell (SELECT) et refais cette vérification, elle y enregistrera la manette Wi-Fi.",
                  "For the Vita: open VitaShell (SELECT) and run this check again, it will set the Wi-Fi controller there."));
            return;
        }
        await UpdateVitaConfig(Ftp, new() { ["pad"] = "wifi", ["pad_ip"] = "" });
        Say(L("✔ Vita réglée : manette Wi-Fi, adaptateur trouvé automatiquement (box ou Wi-Fi de la carte). Relance AirVita.",
              "✔ Vita set: Wi-Fi controller, adapter found automatically (router or board's Wi-Fi). Restart AirVita."));
    });

    void ReadPadLog() => Run(L("Lecture du journal de la carte", "Reading the board's log"), async () =>
    {
        padStatus = null;
        var (lines, error) = await PadFlasher.ReadNetLog(7);
        if (lines.Count == 0)
            throw new InstallError(L($"La carte n'a rien envoyé. Elle doit être branchée au PC par sa prise USB native (pas en mode BOOT) ; Windows doit la voir comme carte réseau (Windows 10 récent ou 11). {error}",
                                     $"The board sent nothing. It must be plugged into the PC by its native USB port (not in BOOT mode); Windows must see it as a network card (recent Windows 10 or 11). {error}"));
        Say(L("Journal de la carte :", "Board log:"));
        foreach (var l in lines.TakeLast(12)) Say(L("  carte : ", "  board: ") + l);
        var status = lines.LastOrDefault(l => l.Contains("AVPAD-STATUS"));
        if (status != null && PadFlasher.StatusPart(status) is string s)
        {
            padStatus = PadFlasher.ExplainStatus(s);
            Say(padStatus);
        }
        else
        {
            Say(L("Pas encore de ligne d'état : reprogramme la carte avec cette version de l'assistant.", "No status line yet: program the board again with this version of the assistant."));
        }
    });

    // ================= PC games (Sunshine) =================

    void PagePc()
    {
        Title(L("Jeux du PC sur la Vita (Sunshine)", "PC games on the Vita (Sunshine)"));
        Para(L("Sunshine (gratuit) envoie l'image d'un jeu du PC ; AirVita la reçoit avec son client Moonlight intégré (page « Jouer à distance »), à la maison comme loin de chez toi. Sous Windows, Sunshine a sa propre manette virtuelle : les touches de la Vita arrivent directement dans le jeu, l'adaptateur n'est pas nécessaire pour ça.",
               "Sunshine (free) sends the picture of a PC game; AirVita receives it with its built-in Moonlight client (\"Remote play\" page), at home as well as away. On Windows, Sunshine has its own virtual controller: the Vita's buttons go straight into the game, the adapter is not needed for that."));

        Head(L("1. Sunshine sur ce PC", "1. Sunshine on this PC"));
        if (Sunshine.Installed)
        {
            Para(L("✔ Sunshine est installé.", "✔ Sunshine is installed."), Ok);
            Row(Btn(L("Ouvrir Sunshine", "Open Sunshine"), () => Sunshine.Open(Sunshine.WebUI)));
        }
        else
        {
            Para(L("Sunshine n'est pas installé. Télécharge « Sunshine-Windows-AMD64-installer.exe », installe-le et accepte le pilote de manette virtuelle (ViGEmBus). Puis ouvre Sunshine et crée ton identifiant.",
                   "Sunshine is not installed. Download \"Sunshine-Windows-AMD64-installer.exe\", install it and accept the virtual controller driver (ViGEmBus). Then open Sunshine and create your login."), Bad);
            Row(Btn(L("Télécharger Sunshine", "Download Sunshine"), () => Sunshine.Open(Sunshine.DownloadPage)),
                Btn(L("J'ai fini : vérifier", "Done: check again"), Rebuild));
        }

        Head(L("2. Qualité de l'image", "2. Picture quality"));
        foreach (StreamPreset sp in Enum.GetValues<StreamPreset>())
        {
            var rb = new RadioButton { Text = Presets.Title(sp), Checked = preset == sp, AutoSize = true, Margin = new Padding(0, 2, 0, 2) };
            var value = sp;
            rb.CheckedChanged += (_, _) => { if (rb.Checked) preset = value; };
            column.Controls.Add(rb);
        }

        Head(L("3. Jouer loin de la maison", "3. Playing away from home"));
        Para(L("L'adresse Internet de ta box (laisser vide pour jouer seulement à la maison).",
               "Your router's Internet address (leave empty to play at home only)."), Muted);
        Row(Lbl(L("Adresse de la box :", "Router address:")), Field(remoteHost, 220, v => remoteHost = v.Trim()),
            Btn(L("Trouver mon adresse Internet", "Find my Internet address"), FindPublicIP));
        Row(Check(L("Laisser Sunshine ouvrir les ports de la box (UPnP, demande l'autorisation administrateur)",
                    "Let Sunshine open the router's ports (UPnP, asks for administrator permission)"), sunshineUPnP, v => sunshineUPnP = v));
        var pc = LocalNet.PcAddress(vitaIP);
        Para(L($"Sinon, ouvre ces ports dans la box vers ce PC ({pc}) : TCP {Sunshine.PortsTCP} ; UDP {Sunshine.PortsUDP}. N'ouvre jamais le port 47990.",
               $"Otherwise, forward these ports on the router to this PC ({pc}): TCP {Sunshine.PortsTCP}; UDP {Sunshine.PortsUDP}. Never forward port 47990."), Muted);

        Head(L("4. Préparer la Vita", "4. Set up the Vita"));
        Row(Check(L("Installer aussi l'appli Vita Moonlight (secours, téléchargée chez son auteur)", "Also install the Vita Moonlight app (fallback, downloaded from its author)"),
                  moonlightApp, v => moonlightApp = v));
        Row(Btn(L("Préparer la Vita pour les jeux du PC", "Set up the Vita for PC games"), InstallPcOnVita, primary: true));
        if (vitaIP.Length == 0) Para(L("Trouve d'abord la Vita à l'étape « PS Vita ».", "Find the Vita first in the \"PS Vita\" step."), Muted);
        if (pcDone) Para(L("✔ Vita prête : AirVita > Jouer à distance > Maison.", "✔ Vita ready: AirVita > Remote play > Home."), Ok);

        Head(L("5. Appairer la Vita avec Sunshine (une seule fois)", "5. Pair the Vita with Sunshine (once)"));
        Para(L("Sur la Vita : AirVita > Jouer à distance > Maison. La Vita affiche un code à 4 chiffres : tape-le ici avec ton identifiant Sunshine (ou directement dans Sunshine > PIN).",
               "On the Vita: AirVita > Remote play > Home. The Vita shows a 4-digit code: type it here with your Sunshine login (or straight into Sunshine > PIN)."), Muted);
        Row(Lbl(L("Identifiant :", "Login:")), Field(sunshineUser, 130, v => sunshineUser = v.Trim()),
            Lbl(L("Mot de passe :", "Password:")), Field(sunshinePassword, 130, v => sunshinePassword = v, secret: true),
            Lbl(L("Code :", "Code:")), Field(pairCode, 60, v => pairCode = v.Trim()),
            Btn(L("Appairer", "Pair"), PairWithSunshine));
        NextButton(Step.Done);
    }

    void FindPublicIP() => Run(L("Recherche de l'adresse Internet de la box", "Looking for the router's Internet address"), async () =>
    {
        var ip = await Sunshine.PublicIP();
        remoteHost = ip;
        Say(L($"Adresse Internet de la box : {ip}", $"Router's Internet address: {ip}"));
    });

    void InstallPcOnVita() => Run(L("Préparation de la Vita pour les jeux du PC", "Setting up the Vita for PC games"), async () =>
    {
        var host = remoteHost.Trim();
        if (host.Contains(' ') || host.Contains('/'))
            throw new InstallError(L("Adresse invalide : mettre seulement l'adresse IP ou le nom (sans http://)", "Invalid address: enter only the IP address or the name (without http://)"));
        await RequireVita();
        Settings.Set("remoteHost", host);
        Settings.Set("preset", preset.ToString());
        var ftp = Ftp;
        var values = Presets.Values(preset);

        // 1. optional: the separate Moonlight app
        if (moonlightApp)
        {
            SetBusyText(L($"Téléchargement de {Sunshine.MoonlightName}...", $"Downloading {Sunshine.MoonlightName}..."));
            SetProgress(0);
            string vpk;
            try
            {
                vpk = await Sunshine.Download(Sunshine.MoonlightVpk, "moonlight.vpk", v => Post(() => SetProgress(v)));
            }
            catch (Exception e) when (e is not InstallError)
            {
                throw new InstallError(L($"Téléchargement de {Sunshine.MoonlightName} impossible : {e.Message}", $"Cannot download {Sunshine.MoonlightName}: {e.Message}"));
            }
            try
            {
                SetBusyText(L($"Envoi de {Sunshine.MoonlightName} à la Vita...", $"Sending {Sunshine.MoonlightName} to the Vita..."));
                await ftp.UploadFile(vpk, "ux0:/data/moonlight.vpk", v => Post(() => SetProgress(v)));
            }
            finally
            {
                try { Directory.Delete(Path.GetDirectoryName(vpk)!, true); } catch { }
            }
            SetProgress(null);
            SetBusyText(L($"Installation de {Sunshine.MoonlightName} sur la Vita (jusqu'à une minute)...", $"Installing {Sunshine.MoonlightName} on the Vita (up to a minute)..."));
            var prom = await ftp.Command("PROM ux0:/data/moonlight.vpk", 300);
            await ftp.Command("DELE /ux0:/data/moonlight.vpk");
            if (!prom.Ok) throw new InstallError(L($"VitaShell n'a pas pu installer {Sunshine.MoonlightName} ({prom.Text}).", $"VitaShell could not install {Sunshine.MoonlightName} ({prom.Text})."));
            Say(L($"✔ {Sunshine.MoonlightName} installé ({Sunshine.MoonlightTitleID})", $"✔ {Sunshine.MoonlightName} installed ({Sunshine.MoonlightTitleID})"));
            var conf = await ftp.DownloadText(Sunshine.MoonlightConfig) ?? "";
            var mv = new Dictionary<string, string>(values) { ["enable_remote_stream_optimization"] = "2" };
            await ftp.MakeDirectory("/ux0:/data/moonlight");
            await ftp.UploadText(IniConfig.Update(conf, mv), Sunshine.MoonlightConfig);
            Say(L($"Réglages de {Sunshine.MoonlightName} : {Presets.Title(preset)}", $"{Sunshine.MoonlightName} settings: {Presets.Title(preset)}"));
        }

        // 2. Sunshine: let the box open its ports
        if (sunshineUPnP)
        {
            if (Sunshine.Installed)
            {
                try { Say(await Sunshine.EnableUPnP()); }
                catch (InstallError e) { Say("⚠ " + e.Message); }
            }
            else
            {
                Say(L("Sunshine n'est pas encore installé : l'ouverture automatique des ports sera à refaire après l'avoir installé.",
                      "Sunshine is not installed yet: run this again after installing it to enable automatic port opening."));
            }
        }

        // 3. AirVita's built-in Moonlight client: this PC at home, the box away
        var pc = LocalNet.PcAddress(vitaIP);
        var cfg = new Dictionary<string, string>
        {
            ["mac_ip"] = pc,   // "home" address of Sunshine (no Mac agent to find it on Windows)
            ["remote_pad_host"] = host,
            ["stream_fps"] = values["fps"],
            ["stream_bitrate_internet"] = values["bitrate"],
            ["stream_bitrate"] = preset == StreamPreset.Quality ? "10000" : "8000",
            ["stream_gamepad"] = "1",   // Sunshine on Windows has a virtual controller
            ["lang"] = Lang.Code,
        };
        if (moonlightApp) cfg["moonlight_titleid"] = Sunshine.MoonlightTitleID;
        await UpdateVitaConfig(ftp, cfg);
        Say(L($"Réglages enregistrés : Sunshine à la maison = {pc}" + (host.Length > 0 ? $", à distance = {host}" : ""),
              $"Settings saved: Sunshine at home = {pc}" + (host.Length > 0 ? $", away = {host}" : "")));
        pcDone = true;
        Say(L("✔ Vita prête pour les jeux du PC : AirVita > Jouer à distance.", "✔ Vita ready for PC games: AirVita > Remote play."));
    });

    void PairWithSunshine()
    {
        if (sunshineUser.Length == 0 || sunshinePassword.Length == 0 || pairCode.Length < 4 || !pairCode.All(char.IsDigit))
        {
            errorText = L("Tape l'identifiant et le mot de passe de Sunshine, et le code à 4 chiffres affiché par la Vita.",
                          "Type Sunshine's login and password, and the 4-digit code shown by the Vita.");
            Rebuild();
            return;
        }
        Run(L("Appairage avec Sunshine", "Pairing with Sunshine"), async () =>
        {
            Settings.Set("sunshineUser", sunshineUser);
            var name = string.IsNullOrWhiteSpace(screenName) ? "PS Vita" : screenName.Trim();
            Say(await Sunshine.SendPin(sunshineUser, sunshinePassword, pairCode, name));
            pairCode = "";
        });
    }

    // ================= Done =================

    void PageDone()
    {
        Title(L("Terminé", "Done"));
        Para((vitaDone ? "✔ " : "○ ") + L("AirVita installé sur la PS Vita", "AirVita installed on the PS Vita"), vitaDone ? Ok : Muted);
        Para((padDone ? "✔ " : "○ ") + L("Adaptateur manette programmé", "Controller adapter programmed"), padDone ? Ok : Muted);
        Para((pcDone ? "✔ " : "○ ") + L("Vita prête pour les jeux du PC", "Vita ready for PC games"), pcDone ? Ok : Muted);
        Head(L("Et maintenant", "What next"));
        Para(L("• Manette : branche l'adaptateur au PC par sa prise USB native, lance AirVita sur la Vita : elle trouve l'adaptateur toute seule.\n" +
               "• Jeux du PC : lance Sunshine, puis sur la Vita AirVita > Jouer à distance > Maison (ou Internet).\n" +
               "• iPhone / iPad : Centre de contrôle > Recopie de l'écran > le nom de ta Vita.\n" +
               "• Tu peux relancer cet assistant à tout moment (menu Démarrer > AirVita) pour changer le Wi-Fi ou mettre à jour.",
               "• Controller: plug the adapter into the PC by its native USB port, start AirVita on the Vita: it finds the adapter by itself.\n" +
               "• PC games: start Sunshine, then on the Vita AirVita > Remote play > Home (or Internet).\n" +
               "• iPhone / iPad: Control Center > Screen Mirroring > your Vita's name.\n" +
               "• You can run this assistant again at any time (Start menu > AirVita) to change the Wi-Fi or update."));
        Row(Link(L("Page du projet", "Project page"), "https://github.com/hide1983/air-vita"),
            Link(L("☕ Soutenir le projet", "☕ Support the project"), "https://buymeacoffee.com/hide1983"));
        Row(Btn(L("Fermer", "Close"), Close, primary: true));
    }
}
