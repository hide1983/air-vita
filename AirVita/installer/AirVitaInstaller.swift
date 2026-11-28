// AirVita Installer - installe AirVita sur la PS Vita et l'agent sur le Mac,
// sans aucune connaissance technique.
//
// Tout ce qu'il faut est dans l'application (Contents/Resources) :
//   AirVita.vpk                  l'application Vita
//   vita_ns_controller.skprx     le plugin manette Bluetooth
//   airvita-agent                l'agent du Mac
// make_release.sh compile ces fichiers et fabrique l'application.
//
// Côté Vita, on passe par le serveur FTP de VitaShell (bouton SELECT,
// port 1337) : envoi des fichiers avec curl, installation du VPK avec la
// commande FTP « PROM » de VitaShell, ajout du plugin dans la configuration
// de taiHEN (une copie de sauvegarde est gardée).
//
// Copyright (c) 2026 AirVita contributors. GPL-3.0-or-later.

import SwiftUI
import AppKit
import Darwin

// MARK: - Shell

struct ShellResult {
    let status: Int32
    let output: String
}

func runProcess(_ path: String, _ args: [String]) async -> ShellResult {
    await withCheckedContinuation { (cont: CheckedContinuation<ShellResult, Never>) in
        DispatchQueue.global(qos: .userInitiated).async {
            let p = Process()
            p.executableURL = URL(fileURLWithPath: path)
            p.arguments = args
            let pipe = Pipe()
            p.standardOutput = pipe
            p.standardError = pipe
            do {
                try p.run()
            } catch {
                cont.resume(returning: ShellResult(status: -1, output: "\(error.localizedDescription)"))
                return
            }
            let data = pipe.fileHandleForReading.readDataToEndOfFile()
            p.waitUntilExit()
            cont.resume(returning: ShellResult(status: p.terminationStatus,
                                               output: String(decoding: data, as: UTF8.self)))
        }
    }
}

struct InstallError: LocalizedError {
    let message: String
    init(_ message: String) { self.message = message }
    var errorDescription: String? { message }
}

// MARK: - FTP (VitaShell, port 1337) through /usr/bin/curl

struct VitaFTP {
    let ip: String
    static let port = 1337

    private func url(_ path: String) -> String { "ftp://\(ip):\(VitaFTP.port)/\(path)" }

    /// The FTP server answers (VitaShell is on its FTP screen).
    func check() async -> Bool {
        let r = await runProcess("/usr/bin/curl", ["-s", "--max-time", "6", "--list-only", url("ux0:/")])
        return r.status == 0
    }

    /// remoteDir like "ux0:/data" (no trailing slash)
    func upload(_ local: URL, to remoteDir: String) async throws {
        let r = await runProcess("/usr/bin/curl", ["-s", "-S", "--ftp-method", "nocwd", "--ftp-create-dirs",
                                                   "--max-time", "900", "-T", local.path, url(remoteDir + "/")])
        if r.status != 0 {
            throw InstallError("Envoi de \(local.lastPathComponent) vers \(remoteDir) impossible (curl \(r.status)) \(r.output)")
        }
    }

    /// nil if the file does not exist
    func download(_ remotePath: String) async -> Data? {
        let tmp = FileManager.default.temporaryDirectory.appendingPathComponent(UUID().uuidString)
        defer { try? FileManager.default.removeItem(at: tmp) }
        let r = await runProcess("/usr/bin/curl", ["-s", "--ftp-method", "nocwd", "--max-time", "20",
                                                   "-o", tmp.path, url(remotePath)])
        if r.status != 0 { return nil }
        return try? Data(contentsOf: tmp)
    }

    func uploadData(_ data: Data, name: String, to remoteDir: String) async throws {
        let dir = FileManager.default.temporaryDirectory.appendingPathComponent(UUID().uuidString)
        try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: dir) }
        let file = dir.appendingPathComponent(name)
        try data.write(to: file)
        try await upload(file, to: remoteDir)
    }

    /// Raw FTP command (PROM, DELE...), sent before a directory listing.
    func command(_ cmd: String, timeout: Int = 30) async -> ShellResult {
        await runProcess("/usr/bin/curl", ["-s", "-S", "--max-time", "\(timeout)", "--list-only",
                                           "-o", "/dev/null", "-Q", cmd, url("ux0:/")])
    }
}

// MARK: - Finding the Vita on the network

enum VitaScanner {
    /// IPv4 addresses of this Mac with their netmask (Wi-Fi / Ethernet)
    static func localNetworks() -> [(ip: UInt32, mask: UInt32)] {
        var result: [(UInt32, UInt32)] = []
        var ifaddr: UnsafeMutablePointer<ifaddrs>?
        guard getifaddrs(&ifaddr) == 0, let first = ifaddr else { return [] }
        defer { freeifaddrs(ifaddr) }
        var ptr: UnsafeMutablePointer<ifaddrs>? = first
        while let p = ptr {
            let flags = Int32(p.pointee.ifa_flags)
            if let a = p.pointee.ifa_addr, a.pointee.sa_family == UInt8(AF_INET),
               let m = p.pointee.ifa_netmask,
               (flags & IFF_UP) != 0, (flags & IFF_LOOPBACK) == 0 {
                let ip = a.withMemoryRebound(to: sockaddr_in.self, capacity: 1) { UInt32(bigEndian: $0.pointee.sin_addr.s_addr) }
                let mask = m.withMemoryRebound(to: sockaddr_in.self, capacity: 1) { UInt32(bigEndian: $0.pointee.sin_addr.s_addr) }
                // skip link-local 169.254.x.x
                if ip >> 16 != 0xA9FE { result.append((ip, mask)) }
            }
            ptr = p.pointee.ifa_next
        }
        return result
    }

    static func ipString(_ ip: UInt32) -> String {
        "\((ip >> 24) & 255).\((ip >> 16) & 255).\((ip >> 8) & 255).\(ip & 255)"
    }

    /// Hosts answering an FTP greeting on port 1337 (VitaShell).
    static func scan(progress: @escaping (Double) -> Void) -> [String] {
        var candidates: [UInt32] = []
        for net in localNetworks() {
            // at most the /24 around this Mac
            let mask = max(net.mask, 0xFFFF_FF00)
            let base = net.ip & mask
            let count = ~mask
            if count < 2 { continue }
            for host in 1..<count where base + host != net.ip {
                candidates.append(base + host)
            }
        }
        var found: [String] = []
        let batch = 100   // stays far below the 256 open files of an app
        var done = 0
        var start = 0
        while start < candidates.count {
            let slice = Array(candidates[start..<min(start + batch, candidates.count)])
            found += probe(slice)
            start += batch
            done += slice.count
            progress(Double(done) / Double(max(candidates.count, 1)))
        }
        return found
    }

    private static func probe(_ hosts: [UInt32]) -> [String] {
        var fds: [Int32] = []
        var addrs: [UInt32] = []
        for host in hosts {
            let fd = socket(AF_INET, SOCK_STREAM, 0)
            if fd < 0 { continue }
            _ = fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK)
            var addr = sockaddr_in()
            addr.sin_len = UInt8(MemoryLayout<sockaddr_in>.size)
            addr.sin_family = sa_family_t(AF_INET)
            addr.sin_port = in_port_t(UInt16(VitaFTP.port).bigEndian)
            addr.sin_addr.s_addr = host.bigEndian
            _ = withUnsafePointer(to: &addr) {
                $0.withMemoryRebound(to: sockaddr.self, capacity: 1) {
                    connect(fd, $0, socklen_t(MemoryLayout<sockaddr_in>.size))
                }
            }
            fds.append(fd)
            addrs.append(host)
        }
        defer { for fd in fds { close(fd) } }

        // wait for the connections, then for the "220" greeting
        var connected = Set<Int>()
        var greeted: [String] = []
        let deadline = Date().addingTimeInterval(2.5)
        var pending = Set(0..<fds.count)
        while !pending.isEmpty && Date() < deadline {
            let indexes = Array(pending)
            var pfds = indexes.map { pollfd(fd: fds[$0], events: Int16(connected.contains($0) ? POLLIN : POLLOUT), revents: 0) }
            let n = poll(&pfds, nfds_t(pfds.count), 200)
            if n <= 0 { continue }
            for (k, pfd) in pfds.enumerated() where pfd.revents != 0 {
                let i = indexes[k]
                if !connected.contains(i) {
                    var err: Int32 = 0
                    var len = socklen_t(MemoryLayout<Int32>.size)
                    getsockopt(fds[i], SOL_SOCKET, SO_ERROR, &err, &len)
                    if err == 0 && (pfd.revents & Int16(POLLOUT)) != 0 { connected.insert(i) } else { pending.remove(i) }
                } else {
                    var buf = [UInt8](repeating: 0, count: 128)
                    let r = recv(fds[i], &buf, buf.count, 0)
                    if r > 0, String(decoding: buf[0..<r], as: UTF8.self).hasPrefix("220") {
                        greeted.append(ipString(addrs[i]))
                    }
                    pending.remove(i)
                }
            }
        }
        return greeted
    }
}

// MARK: - taiHEN configuration

enum TaiConfig {
    static let pluginName = "vita_ns_controller.skprx"
    static let pluginLine = "ur0:tai/vita_ns_controller.skprx"

    /// Adds (or moves) the plugin line under *KERNEL; keeps everything else.
    static func addPlugin(to text: String) -> String {
        let newline = text.contains("\r\n") ? "\r\n" : "\n"
        var lines = text.components(separatedBy: newline)
        lines.removeAll { $0.lowercased().contains(pluginName) && !$0.trimmingCharacters(in: .whitespaces).hasPrefix("#") }
        if let k = lines.firstIndex(where: { $0.trimmingCharacters(in: .whitespaces) == "*KERNEL" }) {
            lines.insert(pluginLine, at: k + 1)
        } else {
            lines.insert(contentsOf: ["*KERNEL", pluginLine], at: 0)
        }
        return lines.joined(separator: newline)
    }

    static func hasPlugin(_ text: String) -> Bool {
        text.components(separatedBy: .newlines).contains {
            $0.lowercased().contains(pluginName) && !$0.trimmingCharacters(in: .whitespaces).hasPrefix("#")
        }
    }
}

// MARK: - AirVita config.txt (key=value)

enum AirVitaConfig {
    static func parse(_ text: String) -> [(String, String)] {
        text.components(separatedBy: .newlines).compactMap { line in
            guard let eq = line.firstIndex(of: "="), !line.hasPrefix("#") else { return nil }
            return (String(line[..<eq]), String(line[line.index(after: eq)...]))
        }
    }

    static func update(_ text: String, with values: [String: String]) -> String {
        var pairs = parse(text)
        for (key, value) in values {
            if let i = pairs.firstIndex(where: { $0.0 == key }) { pairs[i].1 = value } else { pairs.append((key, value)) }
        }
        return pairs.map { "\($0.0)=\($0.1)" }.joined(separator: "\n") + "\n"
    }
}

// MARK: - Model

enum Step: Int, CaseIterable, Identifiable {
    case welcome, vita, mac, settings, done
    var id: Int { rawValue }
    var title: String {
        switch self {
        case .welcome: return "Bienvenue"
        case .vita: return "PS Vita"
        case .mac: return "Mac"
        case .settings: return "Réglages"
        case .done: return "Terminé"
        }
    }
    var icon: String {
        switch self {
        case .welcome: return "hand.wave"
        case .vita: return "gamecontroller"
        case .mac: return "desktopcomputer"
        case .settings: return "slider.horizontal.3"
        case .done: return "checkmark.seal"
        }
    }
}

@MainActor
final class InstallerModel: ObservableObject {
    @Published var step: Step = .welcome
    @Published var vitaIP: String = UserDefaults.standard.string(forKey: "vitaIP") ?? ""
    @Published var log: [String] = []
    @Published var busy = false
    @Published var busyText = ""
    @Published var scanProgress: Double?
    @Published var foundVitas: [String] = []
    @Published var vitaReachable: Bool?
    @Published var vitaDone = false
    @Published var macDone = false
    @Published var agentRunning = false
    @Published var errorText: String?

    // options
    @Published var installBluetoothPlugin = true
    @Published var screenName = "PS Vita"
    @Published var sound = true
    @Published var wifiPad = false
    @Published var autoMirror = false

    let resources = Bundle.main.resourceURL ?? URL(fileURLWithPath: ".")
    var vpk: URL { resources.appendingPathComponent("AirVita.vpk") }
    var plugin: URL { resources.appendingPathComponent("vita_ns_controller.skprx") }
    var agent: URL { resources.appendingPathComponent("airvita-agent") }

    var ftp: VitaFTP { VitaFTP(ip: vitaIP.trimmingCharacters(in: .whitespaces)) }

    init() {
        Task { await refreshAgentState() }
    }

    func say(_ line: String) {
        log.append(line)
    }

    func perform(_ text: String, _ work: @escaping () async throws -> Void) {
        guard !busy else { return }
        busy = true
        busyText = text
        errorText = nil
        say("▶︎ \(text)")
        Task {
            do {
                try await work()
            } catch {
                errorText = error.localizedDescription
                say("✖︎ \(error.localizedDescription)")
            }
            busy = false
            busyText = ""
        }
    }

    // MARK: Vita

    func scan() {
        perform("Recherche de la PS Vita sur le réseau") {
            self.scanProgress = 0
            let found = await withCheckedContinuation { (cont: CheckedContinuation<[String], Never>) in
                DispatchQueue.global(qos: .userInitiated).async {
                    let r = VitaScanner.scan { p in
                        Task { @MainActor in self.scanProgress = p }
                    }
                    cont.resume(returning: r)
                }
            }
            self.scanProgress = nil
            self.foundVitas = found
            if let first = found.first {
                self.vitaIP = first
                self.say("PS Vita trouvée : \(first)")
                await self.checkVita()
            } else {
                throw InstallError("Aucune PS Vita trouvée. Vérifie que VitaShell affiche bien l'écran FTP (bouton SELECT) et que la Vita est sur le même Wi-Fi que le Mac, ou tape l'adresse affichée par VitaShell.")
            }
        }
    }

    func checkVita() async {
        UserDefaults.standard.set(vitaIP, forKey: "vitaIP")
        vitaReachable = await ftp.check()
        say(vitaReachable == true ? "Connexion FTP à \(vitaIP) : OK" : "Pas de réponse FTP de \(vitaIP)")
    }

    func installOnVita() {
        perform("Installation sur la PS Vita") {
            let ftp = self.ftp
            guard await ftp.check() else {
                throw InstallError("La PS Vita ne répond pas. Ouvre VitaShell, appuie sur SELECT, et vérifie l'adresse \(self.vitaIP).")
            }
            for file in [self.vpk] + (self.installBluetoothPlugin ? [self.plugin] : []) {
                guard FileManager.default.fileExists(atPath: file.path) else {
                    throw InstallError("Fichier manquant dans l'application : \(file.lastPathComponent)")
                }
            }

            // 1. the application
            self.busyText = "Envoi d'AirVita (quelques secondes)..."
            try await ftp.upload(self.vpk, to: "ux0:/data")
            self.say("AirVita.vpk envoyé")
            self.busyText = "Installation d'AirVita sur la Vita (jusqu'à une minute)..."
            let prom = await ftp.command("PROM ux0:/data/AirVita.vpk", timeout: 300)
            if prom.status != 0 {
                throw InstallError("VitaShell n'a pas pu installer AirVita (\(prom.output.trimmingCharacters(in: .whitespacesAndNewlines))). Vérifie que VitaShell est à jour et toujours sur son écran FTP, puis réessaie.")
            }
            self.say("AirVita installé")
            _ = await ftp.command("DELE ux0:/data/AirVita.vpk")

            // 2. the Bluetooth controller plugin
            if self.installBluetoothPlugin {
                self.busyText = "Installation du plugin manette..."
                try await ftp.upload(self.plugin, to: "ur0:/tai")
                self.say("Plugin copié dans ur0:tai")
                try await self.updateTaiConfig(ftp)
            }

            // 3. AirVita settings
            try await self.writeSettings(ftp)
            self.vitaDone = true
            self.say("✔︎ PS Vita prête")
        }
    }

    /// taiHEN reads ux0:tai/config.txt if it exists, otherwise ur0:tai/config.txt
    private func updateTaiConfig(_ ftp: VitaFTP) async throws {
        var dir = "ux0:/tai"
        var data = await ftp.download("ux0:/tai/config.txt")
        if data == nil {
            dir = "ur0:/tai"
            data = await ftp.download("ur0:/tai/config.txt")
        }
        guard let data, let text = String(data: data, encoding: .utf8) ?? String(data: data, encoding: .isoLatin1) else {
            throw InstallError("Configuration de taiHEN introuvable (ur0:tai/config.txt). HENkaku/Enso est-il bien installé ?")
        }
        if TaiConfig.hasPlugin(text) && text.contains(TaiConfig.pluginLine) {
            say("Le plugin est déjà dans \(dir)/config.txt")
            return
        }
        // keep the original once
        if await ftp.download("\(dir)/config_avant_airvita.txt") == nil {
            try await ftp.uploadData(data, name: "config_avant_airvita.txt", to: dir)
            say("Sauvegarde : \(dir)/config_avant_airvita.txt")
        }
        let updated = TaiConfig.addPlugin(to: text)
        try await ftp.uploadData(Data(updated.utf8), name: "config.txt", to: dir)
        say("Plugin ajouté à \(dir)/config.txt")
    }

    private func writeSettings(_ ftp: VitaFTP) async throws {
        let current = await ftp.download("ux0:/data/AirVita/config.txt").flatMap { String(data: $0, encoding: .utf8) } ?? ""
        let name = screenName.trimmingCharacters(in: .whitespaces).isEmpty ? "PS Vita" : screenName
        let text = AirVitaConfig.update(current, with: [
            "name": name.replacingOccurrences(of: "\n", with: " "),
            "audio": sound ? "1" : "0",
            "pad": wifiPad ? "wifi" : "bt",
            "auto_mirror": autoMirror ? "1" : "0",
        ])
        try await ftp.uploadData(Data(text.utf8), name: "config.txt", to: "ux0:/data/AirVita")
        say("Réglages d'AirVita enregistrés")
    }

    func saveSettingsOnly() {
        perform("Enregistrement des réglages sur la Vita") {
            guard await self.ftp.check() else {
                throw InstallError("La PS Vita ne répond pas : ouvre VitaShell et appuie sur SELECT.")
            }
            try await self.writeSettings(self.ftp)
        }
    }

    // MARK: Mac

    var agentDir: URL {
        FileManager.default.homeDirectoryForCurrentUser.appendingPathComponent("Library/Application Support/AirVita")
    }
    var plistURL: URL {
        FileManager.default.homeDirectoryForCurrentUser.appendingPathComponent("Library/LaunchAgents/com.airvita.agent.plist")
    }
    var guiDomain: String { "gui/\(getuid())" }

    func refreshAgentState() async {
        let r = await runProcess("/bin/launchctl", ["print", "\(guiDomain)/com.airvita.agent"])
        agentRunning = r.status == 0 && r.output.contains("state = running")
        if agentRunning { macDone = true }
    }

    func installOnMac() {
        perform("Installation de l'agent sur le Mac") {
            let fm = FileManager.default
            guard fm.fileExists(atPath: self.agent.path) else {
                throw InstallError("Fichier manquant dans l'application : airvita-agent")
            }
            try fm.createDirectory(at: self.agentDir, withIntermediateDirectories: true)
            try fm.createDirectory(at: self.plistURL.deletingLastPathComponent(), withIntermediateDirectories: true)
            let logs = fm.homeDirectoryForCurrentUser.appendingPathComponent("Library/Logs")
            try fm.createDirectory(at: logs, withIntermediateDirectories: true)

            _ = await runProcess("/bin/launchctl", ["bootout", "\(self.guiDomain)/com.airvita.agent"])
            let dest = self.agentDir.appendingPathComponent("airvita-agent")
            try? fm.removeItem(at: dest)
            try fm.copyItem(at: self.agent, to: dest)
            try fm.setAttributes([.posixPermissions: 0o755], ofItemAtPath: dest.path)
            // a downloaded app marks its files as "from the Internet": launchd would refuse them
            _ = await runProcess("/usr/bin/xattr", ["-d", "com.apple.quarantine", dest.path])

            let logFile = logs.appendingPathComponent("airvita-agent.log").path
            let plist: [String: Any] = [
                "Label": "com.airvita.agent",
                "ProgramArguments": [dest.path],
                "RunAtLoad": true,
                "KeepAlive": true,
                "ProcessType": "Interactive",
                "StandardErrorPath": logFile,
                "StandardOutPath": logFile,
            ]
            let data = try PropertyListSerialization.data(fromPropertyList: plist, format: .xml, options: 0)
            try data.write(to: self.plistURL)

            try await Task.sleep(nanoseconds: 800_000_000)
            let boot = await runProcess("/bin/launchctl", ["bootstrap", self.guiDomain, self.plistURL.path])
            if boot.status != 0 {
                self.say("launchctl : \(boot.output.trimmingCharacters(in: .whitespacesAndNewlines))")
            }
            try await Task.sleep(nanoseconds: 1_000_000_000)
            await self.refreshAgentState()
            if !self.agentRunning {
                throw InstallError("L'agent ne démarre pas. Journal : ~/Library/Logs/airvita-agent.log")
            }
            self.macDone = true
            self.say("✔︎ Agent installé et démarré")
        }
    }

    func uninstallFromMac() {
        perform("Désinstallation de l'agent") {
            _ = await runProcess("/bin/launchctl", ["bootout", "\(self.guiDomain)/com.airvita.agent"])
            try? FileManager.default.removeItem(at: self.plistURL)
            try? FileManager.default.removeItem(at: self.agentDir.appendingPathComponent("airvita-agent"))
            await self.refreshAgentState()
            self.macDone = false
            self.say("Agent désinstallé (apps.txt et autorisations gardés)")
        }
    }

    func openAccessibilitySettings() {
        if let url = URL(string: "x-apple.systempreferences:com.apple.preference.security?Privacy_Accessibility") {
            NSWorkspace.shared.open(url)
        }
    }

    func revealAgentInFinder() {
        NSWorkspace.shared.activateFileViewerSelecting([agentDir.appendingPathComponent("airvita-agent")])
    }

    func openAppsList() {
        let apps = agentDir.appendingPathComponent("apps.txt")
        if !FileManager.default.fileExists(atPath: apps.path) {
            try? FileManager.default.createDirectory(at: agentDir, withIntermediateDirectories: true)
            try? "Safari\nSteam\nMusic\n".write(to: apps, atomically: true, encoding: .utf8)
        }
        NSWorkspace.shared.open(apps)
    }
}

// MARK: - Views

struct ContentView: View {
    @EnvironmentObject var model: InstallerModel
    @State private var showLog = false

    var body: some View {
        HStack(spacing: 0) {
            sidebar
            Divider()
            VStack(spacing: 0) {
                ScrollView {
                    VStack(alignment: .leading, spacing: 16) {
                        page
                    }
                    .padding(28)
                    .frame(maxWidth: .infinity, alignment: .leading)
                }
                Divider()
                footer
            }
        }
    }

    var sidebar: some View {
        VStack(alignment: .leading, spacing: 4) {
            Text("AirVita").font(.title2.bold()).padding(.bottom, 12)
            ForEach(Step.allCases) { s in
                Button {
                    model.step = s
                } label: {
                    HStack {
                        Image(systemName: done(s) ? "checkmark.circle.fill" : s.icon)
                            .foregroundColor(done(s) ? .green : .accentColor)
                            .frame(width: 22)
                        Text(s.title)
                        Spacer()
                    }
                    .padding(.vertical, 6)
                    .padding(.horizontal, 8)
                    .background(model.step == s ? Color.accentColor.opacity(0.15) : Color.clear)
                    .cornerRadius(6)
                }
                .buttonStyle(.plain)
            }
            Spacer()
        }
        .padding(16)
        .frame(width: 190)
    }

    func done(_ s: Step) -> Bool {
        switch s {
        case .vita: return model.vitaDone
        case .mac: return model.macDone
        default: return false
        }
    }

    @ViewBuilder var page: some View {
        switch model.step {
        case .welcome: WelcomePage()
        case .vita: VitaPage()
        case .mac: MacPage()
        case .settings: SettingsPage()
        case .done: DonePage()
        }
    }

    var footer: some View {
        VStack(alignment: .leading, spacing: 8) {
            if model.busy {
                HStack {
                    ProgressView().controlSize(.small)
                    Text(model.busyText).foregroundColor(.secondary)
                }
            }
            if let e = model.errorText {
                Label(e, systemImage: "exclamationmark.triangle.fill").foregroundColor(.orange)
                    .fixedSize(horizontal: false, vertical: true)
            }
            DisclosureGroup("Détails", isExpanded: $showLog) {
                ScrollViewReader { proxy in
                    ScrollView {
                        VStack(alignment: .leading, spacing: 2) {
                            ForEach(Array(model.log.enumerated()), id: \.offset) { i, line in
                                Text(line).font(.system(.caption, design: .monospaced)).id(i)
                            }
                        }
                        .frame(maxWidth: .infinity, alignment: .leading)
                        .textSelection(.enabled)
                    }
                    .frame(height: 110)
                    .onChange(of: model.log.count) { n in proxy.scrollTo(n - 1) }
                }
            }
        }
        .padding(.horizontal, 28)
        .padding(.vertical, 12)
    }
}

struct NextButton: View {
    @EnvironmentObject var model: InstallerModel
    let to: Step
    var body: some View {
        Button("Continuer") { model.step = to }
            .keyboardShortcut(.defaultAction)
            .disabled(model.busy)
    }
}

struct WelcomePage: View {
    var body: some View {
        Text("Bienvenue !").font(.largeTitle.bold())
        Text("Cet assistant installe AirVita : ta PS Vita devient un écran pour ton Mac (recopie d'écran AirPlay, avec le son) et une manette pour tes jeux.")
            .fixedSize(horizontal: false, vertical: true)
        GroupBox("Il te faut") {
            VStack(alignment: .leading, spacing: 6) {
                Label("Une PS Vita avec HENkaku ou Enso (firmware 3.60 à 3.74) et VitaShell", systemImage: "gamecontroller")
                Label("La Vita et le Mac sur le même réseau Wi-Fi", systemImage: "wifi")
                Label("Environ 5 minutes", systemImage: "clock")
            }
            .frame(maxWidth: .infinity, alignment: .leading)
            .padding(4)
        }
        Text("Rien n'est effacé sur ta Vita : une copie de sauvegarde de sa configuration est gardée.")
            .foregroundColor(.secondary)
        NextButton(to: .vita)
    }
}

struct VitaPage: View {
    @EnvironmentObject var model: InstallerModel

    var body: some View {
        Text("Installer sur la PS Vita").font(.largeTitle.bold())
        GroupBox("1. Sur la Vita") {
            VStack(alignment: .leading, spacing: 6) {
                Text("• Ouvre **VitaShell**.")
                Text("• Appuie sur **SELECT** : une fenêtre « FTP » s'affiche avec une adresse (par exemple 192.168.1.23:1337).")
                Text("• Laisse cette fenêtre ouverte pendant l'installation, et la Vita allumée.")
            }
            .frame(maxWidth: .infinity, alignment: .leading)
            .padding(4)
        }
        GroupBox("2. Trouver la Vita") {
            VStack(alignment: .leading, spacing: 10) {
                HStack {
                    Button("Rechercher automatiquement") { model.scan() }
                        .disabled(model.busy)
                    if let p = model.scanProgress {
                        ProgressView(value: p).frame(width: 140)
                    }
                }
                HStack {
                    Text("ou adresse affichée par VitaShell :")
                    TextField("192.168.1.23", text: $model.vitaIP)
                        .textFieldStyle(.roundedBorder)
                        .frame(width: 150)
                        .onSubmit { Task { await model.checkVita() } }
                    Button("Tester") { Task { await model.checkVita() } }
                        .disabled(model.busy || model.vitaIP.isEmpty)
                    if let ok = model.vitaReachable {
                        Image(systemName: ok ? "checkmark.circle.fill" : "xmark.circle.fill")
                            .foregroundColor(ok ? .green : .red)
                    }
                }
                if model.foundVitas.count > 1 {
                    Picker("Plusieurs Vita trouvées :", selection: $model.vitaIP) {
                        ForEach(model.foundVitas, id: \.self) { Text($0).tag($0) }
                    }
                    .frame(width: 320)
                }
            }
            .frame(maxWidth: .infinity, alignment: .leading)
            .padding(4)
        }
        GroupBox("3. Installer") {
            VStack(alignment: .leading, spacing: 10) {
                Toggle("Installer aussi le plugin manette Bluetooth", isOn: $model.installBluetoothPlugin)
                Text("Inutile si tu utilises l'adaptateur Wi-Fi AirVita Pad.")
                    .font(.caption).foregroundColor(.secondary)
                Button(model.vitaDone ? "Réinstaller sur la Vita" : "Installer sur la Vita") { model.installOnVita() }
                    .disabled(model.busy || model.vitaIP.isEmpty)
                    .controlSize(.large)
            }
            .frame(maxWidth: .infinity, alignment: .leading)
            .padding(4)
        }
        if model.vitaDone {
            Label("C'est installé. Ne redémarre pas encore la Vita, termine d'abord l'étape Mac.", systemImage: "checkmark.circle.fill")
                .foregroundColor(.green)
            NextButton(to: .mac)
        }
    }
}

struct MacPage: View {
    @EnvironmentObject var model: InstallerModel

    var body: some View {
        Text("Installer sur le Mac").font(.largeTitle.bold())
        Text("Un petit programme, l'agent AirVita, tourne discrètement sur le Mac. Il permet à la Vita de lancer la recopie d'écran, d'ouvrir et de fermer des applications, et de les mettre en plein écran.")
            .fixedSize(horizontal: false, vertical: true)
        GroupBox("1. Installer l'agent") {
            VStack(alignment: .leading, spacing: 10) {
                HStack {
                    Button(model.macDone ? "Réinstaller l'agent" : "Installer l'agent") { model.installOnMac() }
                        .disabled(model.busy)
                        .controlSize(.large)
                    Image(systemName: model.agentRunning ? "checkmark.circle.fill" : "circle.dashed")
                        .foregroundColor(model.agentRunning ? .green : .secondary)
                    Text(model.agentRunning ? "L'agent tourne" : "Pas encore installé")
                        .foregroundColor(.secondary)
                }
            }
            .frame(maxWidth: .infinity, alignment: .leading)
            .padding(4)
        }
        GroupBox("2. Autoriser l'agent") {
            VStack(alignment: .leading, spacing: 8) {
                Text("macOS demande ton accord pour que l'agent puisse piloter les fenêtres et la recopie d'écran.")
                    .fixedSize(horizontal: false, vertical: true)
                Text("• Clique sur le bouton ci-dessous, puis sur **+**, et choisis **airvita-agent** (bouton « Afficher dans le Finder » pour le trouver). Active l'interrupteur.")
                    .fixedSize(horizontal: false, vertical: true)
                HStack {
                    Button("Ouvrir Confidentialité > Accessibilité") { model.openAccessibilitySettings() }
                    Button("Afficher l'agent dans le Finder") { model.revealAgentInFinder() }
                        .disabled(!model.macDone)
                }
                Text("La première fois que la Vita se connecte, le Mac affiche aussi une fenêtre « AirVita » : clique sur Autoriser.")
                    .font(.caption).foregroundColor(.secondary)
                    .fixedSize(horizontal: false, vertical: true)
            }
            .frame(maxWidth: .infinity, alignment: .leading)
            .padding(4)
        }
        GroupBox("Applications favorites") {
            HStack {
                Text("Les applications que la Vita peut ouvrir en un toucher.")
                Spacer()
                Button("Modifier la liste") { model.openAppsList() }
            }
            .padding(4)
        }
        HStack {
            if model.macDone { NextButton(to: .settings) }
            Spacer()
            Button("Désinstaller l'agent") { model.uninstallFromMac() }
                .disabled(model.busy || !model.macDone)
        }
    }
}

struct SettingsPage: View {
    @EnvironmentObject var model: InstallerModel

    var body: some View {
        Text("Réglages").font(.largeTitle.bold())
        Form {
            TextField("Nom de l'écran sur le Mac", text: $model.screenName)
            Toggle("Jouer le son du Mac sur la Vita", isOn: $model.sound)
            Picker("Manette", selection: $model.wifiPad) {
                Text("Bluetooth").tag(false)
                Text("Wi-Fi (adaptateur AirVita Pad)").tag(true)
            }
            Toggle("Lancer la recopie automatiquement à l'ouverture d'AirVita", isOn: $model.autoMirror)
        }
        .frame(maxWidth: 520)
        Text("Ces réglages sont envoyés à la Vita pendant l'installation. Pour les changer plus tard, ouvre VitaShell, appuie sur SELECT, puis :")
            .foregroundColor(.secondary)
            .fixedSize(horizontal: false, vertical: true)
        HStack {
            Button("Envoyer les réglages à la Vita") { model.saveSettingsOnly() }
                .disabled(model.busy || model.vitaIP.isEmpty)
            NextButton(to: .done)
        }
    }
}

struct DonePage: View {
    @EnvironmentObject var model: InstallerModel

    var body: some View {
        Text("Presque fini !").font(.largeTitle.bold())
        GroupBox("Dernière étape sur la Vita") {
            VStack(alignment: .leading, spacing: 6) {
                Text("1. Ferme la fenêtre FTP de VitaShell (bouton ○ ou ✕).")
                if model.installBluetoothPlugin {
                    Text("2. **Redémarre la Vita** (maintiens le bouton d'alimentation > Éteindre, puis rallume-la) pour activer le plugin manette.")
                }
                Text("\(model.installBluetoothPlugin ? 3 : 2). Lance **AirVita** depuis l'écran d'accueil.")
            }
            .frame(maxWidth: .infinity, alignment: .leading)
            .padding(4)
        }
        GroupBox("Utilisation") {
            VStack(alignment: .leading, spacing: 6) {
                Text("• Recopie : touche **LANCER LA RECOPIE** sur la Vita, ou sur le Mac : Centre de contrôle > Recopie de l'écran > « \(model.screenName) ».")
                Text("• Son : choisis « \(model.screenName) » dans Réglages Système > Son > Sortie si besoin.")
                Text("• Manette Bluetooth : la première fois, touche **MAINTENIR : JUMELER** sur la Vita, puis ajoute « Wireless Controller » dans Réglages Système > Bluetooth du Mac.")
                Text("• Quitter AirVita : maintiens SELECT + START 2 secondes.")
            }
            .fixedSize(horizontal: false, vertical: true)
            .frame(maxWidth: .infinity, alignment: .leading)
            .padding(4)
        }
        Button("Quitter l'assistant") { NSApp.terminate(nil) }
    }
}

@main
struct AirVitaInstallerApp: App {
    @StateObject private var model = InstallerModel()

    var body: some Scene {
        WindowGroup("Installer AirVita") {
            ContentView()
                .environmentObject(model)
                .frame(minWidth: 820, minHeight: 600)
        }
    }
}
