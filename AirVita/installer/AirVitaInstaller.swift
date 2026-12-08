// AirVita Installer - installe AirVita sur la PS Vita et l'agent sur le Mac,
// sans aucune connaissance technique.
//
// Tout ce qu'il faut est dans l'application (Contents/Resources) :
//   AirVita.vpk                  l'application Vita
//   airvita-agent                l'agent du Mac
//   airvita_remote_pad.suprx     le plugin manette pour Moonlight (jeu à distance)
//   airvita_pad.bin, esptool/    le programme de l'adaptateur ESP32-S3 et l'outil qui l'écrit
// make_release.sh compile ces fichiers et fabrique l'application.
//
// Côté Vita, on passe par le serveur FTP de VitaShell (bouton SELECT,
// port 1337) : envoi des fichiers avec curl, installation du VPK avec la
// commande FTP « PROM » de VitaShell. La manette passe par l'adaptateur
// ESP32-S3 (Wi-Fi) : l'ancien plugin manette Bluetooth, s'il est là, est
// retiré de la configuration de taiHEN (une copie de sauvegarde est gardée).
//
// Copyright (c) 2026 AirVita contributors. GPL-3.0-or-later.

import SwiftUI
import AppKit
import Darwin
import CoreWLAN
import CoreLocation
import CryptoKit

// MARK: - Language (French / English, can be changed at any time)

final class Lang: ObservableObject, @unchecked Sendable {
    static let shared = Lang()

    @Published var en: Bool {
        didSet {
            UserDefaults.standard.set(en ? "en" : "fr", forKey: "lang")
            Lang.writeAgentLanguage(en)
        }
    }

    init() {
        if let saved = UserDefaults.standard.string(forKey: "lang") {
            en = saved == "en"
        } else {
            en = !(Locale.preferredLanguages.first ?? "fr").hasPrefix("fr")
        }
    }

    var code: String { en ? "en" : "fr" }

    /// language of the agent's dialogs on the Mac (it reads lang.txt each time)
    static func writeAgentLanguage(_ en: Bool) {
        let dir = FileManager.default.homeDirectoryForCurrentUser
            .appendingPathComponent("Library/Application Support/AirVita")
        try? FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        try? Data((en ? "en\n" : "fr\n").utf8).write(to: dir.appendingPathComponent("lang.txt"))
    }
}

/// text in the current language
func L(_ fr: String, _ en: String) -> String { Lang.shared.en ? en : fr }

/// same, as a Text (keeps the **bold** markdown)
func LT(_ fr: String, _ en: String) -> Text { Text(LocalizedStringKey(L(fr, en))) }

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

/// Like runProcess, with every line of output (\n or \r) given as it comes
func runProcessLines(_ path: String, _ args: [String], environment: [String: String] = [:],
                     onLine: @escaping @Sendable (String) -> Void) async -> ShellResult {
    await withCheckedContinuation { (cont: CheckedContinuation<ShellResult, Never>) in
        DispatchQueue.global(qos: .userInitiated).async {
            let p = Process()
            p.executableURL = URL(fileURLWithPath: path)
            p.arguments = args
            if !environment.isEmpty {
                p.environment = ProcessInfo.processInfo.environment.merging(environment) { _, new in new }
            }
            let pipe = Pipe()
            p.standardOutput = pipe
            p.standardError = pipe
            do {
                try p.run()
            } catch {
                cont.resume(returning: ShellResult(status: -1, output: "\(error.localizedDescription)"))
                return
            }
            var all = Data()
            var pending = Data()
            let handle = pipe.fileHandleForReading
            while true {
                let chunk = handle.availableData
                if chunk.isEmpty { break }
                all.append(chunk)
                pending.append(chunk)
                while let k = pending.firstIndex(where: { $0 == 10 || $0 == 13 }) {
                    let line = String(decoding: pending[pending.startIndex..<k], as: UTF8.self)
                    pending.removeSubrange(pending.startIndex...k)
                    if !line.isEmpty { onLine(line) }
                }
            }
            p.waitUntilExit()
            cont.resume(returning: ShellResult(status: p.terminationStatus, output: String(decoding: all, as: UTF8.self)))
        }
    }
}

struct InstallError: LocalizedError {
    let message: String
    init(_ message: String) { self.message = message }
    var errorDescription: String? { message }
}

// MARK: - FTP control connection (login, PROM, DELE, MKD)

/// Minimal FTP control client. VitaShell's server (ftpvita) knows only a
/// small set of commands (no NLST, no EPSV): commands are sent directly here,
/// and curl is used only for the transfers (STOR / RETR).
final class FTPControl {
    private var fd: Int32 = -1
    private var buffer = [UInt8]()

    init(ip: String, port: Int, timeout: Int32 = 4000) throws {
        fd = socket(AF_INET, SOCK_STREAM, 0)
        if fd < 0 { throw InstallError(L("socket : \(String(cString: strerror(errno)))", "socket: \(String(cString: strerror(errno)))")) }
        var one: Int32 = 1
        setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, socklen_t(MemoryLayout<Int32>.size))
        let flags = fcntl(fd, F_GETFL, 0)
        _ = fcntl(fd, F_SETFL, flags | O_NONBLOCK)

        var addr = sockaddr_in()
        addr.sin_len = UInt8(MemoryLayout<sockaddr_in>.size)
        addr.sin_family = sa_family_t(AF_INET)
        addr.sin_port = in_port_t(UInt16(port).bigEndian)
        guard inet_pton(AF_INET, ip, &addr.sin_addr) == 1 else {
            closeSocket()
            throw InstallError(L("Adresse invalide : \(ip)", "Invalid address: \(ip)"))
        }
        let r = withUnsafePointer(to: &addr) {
            $0.withMemoryRebound(to: sockaddr.self, capacity: 1) {
                connect(fd, $0, socklen_t(MemoryLayout<sockaddr_in>.size))
            }
        }
        if r != 0 && errno != EINPROGRESS {
            let e = String(cString: strerror(errno))
            closeSocket()
            throw InstallError(L("Connexion à \(ip):\(port) impossible : \(e)", "Cannot connect to \(ip):\(port): \(e)"))
        }
        var pfd = pollfd(fd: fd, events: Int16(POLLOUT), revents: 0)
        var err: Int32 = 0
        var len = socklen_t(MemoryLayout<Int32>.size)
        if poll(&pfd, 1, timeout) <= 0 || getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &len) != 0 || err != 0 {
            closeSocket()
            throw InstallError(L("Pas de réponse de \(ip):\(port)", "No answer from \(ip):\(port)") + (err != 0 ? " (\(String(cString: strerror(err))))" : ""))
        }
        _ = fcntl(fd, F_SETFL, flags & ~O_NONBLOCK)
    }

    private func closeSocket() {
        if fd >= 0 { close(fd) }
        fd = -1
    }

    deinit {
        closeSocket()
    }

    /// One complete reply ("123 text", or a multi-line "123-..." block).
    func readReply(timeout: TimeInterval) throws -> (code: Int, text: String) {
        let deadline = Date().addingTimeInterval(timeout)
        var lines: [String] = []
        while true {
            if let nl = buffer.firstIndex(of: 10) {
                var lineBytes = Array(buffer[..<nl])
                buffer.removeSubrange(...nl)
                if lineBytes.last == 13 { lineBytes.removeLast() }
                let line = String(decoding: lineBytes, as: UTF8.self)
                lines.append(line)
                // final line: three digits followed by a space (or nothing)
                let chars = Array(line)
                if chars.count >= 3, chars[0...2].allSatisfy({ $0.isNumber }),
                   chars.count == 3 || chars[3] == " " {
                    return (Int(String(chars[0...2])) ?? 0, lines.joined(separator: " | "))
                }
                continue
            }
            let left = deadline.timeIntervalSinceNow
            if left <= 0 { throw InstallError(L("La Vita ne répond plus (délai dépassé)", "The Vita does not answer any more (timeout)")) }
            var pfd = pollfd(fd: fd, events: Int16(POLLIN), revents: 0)
            let n = poll(&pfd, 1, Int32(min(left, 2) * 1000))
            if n < 0 { throw InstallError(L("Erreur réseau : \(String(cString: strerror(errno)))", "Network error: \(String(cString: strerror(errno)))")) }
            if n == 0 { continue }
            var chunk = [UInt8](repeating: 0, count: 1024)
            let r = recv(fd, &chunk, chunk.count, 0)
            if r <= 0 { throw InstallError(L("La Vita a fermé la connexion FTP", "The Vita closed the FTP connection")) }
            buffer += chunk[0..<r]
        }
    }

    func send(_ command: String, timeout: TimeInterval = 15) throws -> (code: Int, text: String) {
        let bytes = Array((command + "\r\n").utf8)
        let sent = bytes.withUnsafeBytes { Darwin.send(fd, $0.baseAddress, bytes.count, 0) }
        if sent != bytes.count { throw InstallError(L("Envoi de « \(command) » impossible", "Cannot send \"\(command)\"")) }
        return try readReply(timeout: timeout)
    }

    /// Greeting + anonymous login (ftpvita accepts any user).
    func login() throws {
        let hello = try readReply(timeout: 5)
        guard hello.code == 220 else { throw InstallError(L("Réponse inattendue du serveur FTP : \(hello.text)", "Unexpected answer from the FTP server: \(hello.text)")) }
        let user = try send("USER anonymous")
        if user.code == 331 || user.code == 332 {
            let pass = try send("PASS airvita")
            guard pass.code / 100 == 2 else { throw InstallError(L("Connexion FTP refusée : \(pass.text)", "FTP login refused: \(pass.text)")) }
        } else if user.code / 100 != 2 {
            throw InstallError(L("Connexion FTP refusée : \(user.text)", "FTP login refused: \(user.text)"))
        }
    }

    /// Runs a sequence of commands on a fresh connection, off the main thread.
    static func run(ip: String, _ commands: [(String, TimeInterval)]) async throws -> [(code: Int, text: String)] {
        try await withCheckedThrowingContinuation { (cont: CheckedContinuation<[(code: Int, text: String)], Error>) in
            DispatchQueue.global(qos: .userInitiated).async {
                do {
                    let c = try FTPControl(ip: ip, port: VitaFTP.port)
                    try c.login()
                    var replies: [(code: Int, text: String)] = []
                    for (cmd, timeout) in commands {
                        replies.append(try c.send(cmd, timeout: timeout))
                    }
                    _ = try? c.send("QUIT", timeout: 2)
                    cont.resume(returning: replies)
                } catch {
                    cont.resume(throwing: error)
                }
            }
        }
    }
}

// MARK: - FTP (VitaShell, port 1337): transfers through /usr/bin/curl

struct VitaFTP {
    let ip: String
    static let port = 1337

    private func url(_ path: String) -> String { "ftp://\(ip):\(VitaFTP.port)/\(path)" }

    /// Transfers: no CWD (paths like "ux0:/data" are sent whole), no EPSV.
    private var curlBase: [String] { ["-s", "-S", "--disable-epsv", "--ftp-method", "nocwd"] }

    /// The FTP server answers and accepts the login. nil = OK, else the reason.
    func check() async -> String? {
        do {
            _ = try await FTPControl.run(ip: ip, [])
            return nil
        } catch {
            return error.localizedDescription
        }
    }

    /// remoteDir like "ux0:/data" (no trailing slash)
    func upload(_ local: URL, to remoteDir: String) async throws {
        let r = await runProcess("/usr/bin/curl", curlBase + ["--max-time", "900", "-T", local.path, url(remoteDir + "/")])
        if r.status != 0 {
            throw InstallError(L("Envoi de \(local.lastPathComponent) vers \(remoteDir) impossible (curl \(r.status)) \(r.output.trimmingCharacters(in: .whitespacesAndNewlines))", "Cannot send \(local.lastPathComponent) to \(remoteDir) (curl \(r.status)) \(r.output.trimmingCharacters(in: .whitespacesAndNewlines))"))
        }
    }

    /// nil if the file does not exist
    func download(_ remotePath: String) async -> Data? {
        let tmp = FileManager.default.temporaryDirectory.appendingPathComponent(UUID().uuidString)
        defer { try? FileManager.default.removeItem(at: tmp) }
        let r = await runProcess("/usr/bin/curl", curlBase + ["--max-time", "20", "-o", tmp.path, url(remotePath)])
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

    /// One raw FTP command (PROM, DELE, MKD...) on its own connection.
    func command(_ cmd: String, timeout: TimeInterval = 30) async -> (ok: Bool, text: String) {
        do {
            let r = try await FTPControl.run(ip: ip, [(cmd, timeout)])
            let reply = r.first ?? (code: 0, text: "")
            return (reply.code / 100 == 2, reply.text)
        } catch {
            return (false, error.localizedDescription)
        }
    }

    /// Creates a directory (ftp path like "/ux0:/data/AirVita"); an existing one is fine.
    func makeDirectory(_ path: String) async {
        _ = await command("MKD \(path)")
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
    /// Bluetooth controller plugin of AirVita 1.03 and earlier (kernel)
    static let oldBluetoothPlugin = "vita_ns_controller.skprx"

    /// Removes the old Bluetooth plugin line(s); keeps everything else.
    static func removeOldBluetoothPlugin(from text: String) -> String {
        let newline = text.contains("\r\n") ? "\r\n" : "\n"
        var lines = text.components(separatedBy: newline)
        lines.removeAll { $0.lowercased().contains(oldBluetoothPlugin) && !$0.trimmingCharacters(in: .whitespaces).hasPrefix("#") }
        return lines.joined(separator: newline)
    }

    static func hasOldBluetoothPlugin(_ text: String) -> Bool {
        hasLine(text, name: oldBluetoothPlugin)
    }

    static func hasLine(_ text: String, name: String) -> Bool {
        text.components(separatedBy: .newlines).contains {
            $0.lowercased().contains(name.lowercased()) && !$0.trimmingCharacters(in: .whitespaces).hasPrefix("#")
        }
    }

    /// Adds (or moves) a plugin line under a section such as "*XYZZ00002"
    /// (a user plugin loaded in that application); keeps everything else.
    static func addLine(_ line: String, name: String, section: String, to text: String) -> String {
        let newline = text.contains("\r\n") ? "\r\n" : "\n"
        var lines = text.components(separatedBy: newline)
        lines.removeAll { $0.lowercased().contains(name.lowercased()) && !$0.trimmingCharacters(in: .whitespaces).hasPrefix("#") }
        if let k = lines.firstIndex(where: { $0.trimmingCharacters(in: .whitespaces).uppercased() == section.uppercased() }) {
            lines.insert(line, at: k + 1)
        } else {
            while let last = lines.last, last.trimmingCharacters(in: .whitespaces).isEmpty { lines.removeLast() }
            lines.append(contentsOf: [section, line, ""])
        }
        return lines.joined(separator: newline)
    }
}

// MARK: - Remote play (Moonlight + Sunshine)

/// A Moonlight build for the Vita that the installer can download
struct MoonlightPackage: Identifiable, Hashable {
    let titleID: String
    let name: String
    let detail: String
    let vpk: URL
    let fileName: String
    /// INI file read by the app ("key = value"), nil when unknown
    let configPath: String?
    var id: String { titleID }
}

/// Stream quality written into Moonlight's settings
enum StreamPreset: String, CaseIterable, Identifiable {
    case mobile, balanced, quality
    var id: String { rawValue }
    var title: String {
        switch self {
        case .mobile: return L("4G / connexion lente : 960×544, 30 i/s, 3 Mb/s", "4G / slow connection: 960×544, 30 fps, 3 Mb/s")
        case .balanced: return L("Équilibré : 960×544, 60 i/s, 5 Mb/s", "Balanced: 960×544, 60 fps, 5 Mb/s")
        case .quality: return L("Qualité (bon Wi-Fi) : 1280×720, 60 i/s, 10 Mb/s", "Quality (good Wi-Fi): 1280×720, 60 fps, 10 Mb/s")
        }
    }
    var values: [String: String] {
        switch self {
        case .mobile: return ["width": "960", "height": "544", "fps": "30", "bitrate": "3000"]
        case .balanced: return ["width": "960", "height": "544", "fps": "60", "bitrate": "5000"]
        case .quality: return ["width": "1280", "height": "720", "fps": "60", "bitrate": "10000"]
        }
    }
}

/// "key = value" files with [sections] (moonlight.conf, sunshine.conf):
/// changes top-level keys, keeps everything else
enum IniConfig {
    static func update(_ text: String, with values: [String: String]) -> String {
        var lines = text.components(separatedBy: "\n")
        while let last = lines.last, last.trimmingCharacters(in: .whitespaces).isEmpty { lines.removeLast() }
        var remaining = values
        let firstSection = lines.firstIndex { $0.trimmingCharacters(in: .whitespaces).hasPrefix("[") } ?? lines.count
        for i in 0..<firstSection {
            let line = lines[i].trimmingCharacters(in: .whitespaces)
            guard !line.hasPrefix("#"), let eq = line.firstIndex(of: "=") else { continue }
            let key = line[..<eq].trimmingCharacters(in: .whitespaces)
            if let value = remaining.removeValue(forKey: key) { lines[i] = "\(key) = \(value)" }
        }
        let added = remaining.keys.sorted().map { "\($0) = \(remaining[$0]!)" }
        lines.insert(contentsOf: added, at: firstSection)
        return lines.joined(separator: "\n") + "\n"
    }
}

enum RemotePlay {
    static var packages: [MoonlightPackage] { [
        MoonlightPackage(
            titleID: "XYZZ00002", name: L("Vita Moonlight 1.0 (officiel)", "Vita Moonlight 1.0 (official)"),
            detail: L("La version de référence, mise à jour en novembre 2026 : nouvelle interface (l'ancienne reste disponible), latence réduite. Recommandé.",
                      "The reference version, updated in November 2026: new interface (the old one is still available), lower latency. Recommended."),
            vpk: URL(string: "https://github.com/xyzz/vita-moonlight/releases/latest/download/moonlight.vpk")!,
            fileName: "moonlight.vpk", configPath: "ux0:/data/moonlight/moonlight.conf"),
        MoonlightPackage(
            titleID: "VMOON0001", name: L("VitaMoon 1.0 « Nouvelle Lune »", "VitaMoon 1.0 \"New Moon\""),
            detail: L("Variante pensée pour Sunshine, avec reconnexion automatique. S'installe à côté de Moonlight sans le remplacer. Réglages à faire dans l'application.",
                      "A variant made for Sunshine, with automatic reconnection. Installs next to Moonlight without replacing it. Settings are made in the app."),
            vpk: URL(string: "https://github.com/LouisF37/VitaMoon/releases/download/v1.0.0/vitamoon-v1.0.0.vpk")!,
            fileName: "vitamoon-v1.0.0.vpk", configPath: nil),
    ] }
    static var moonlightTitleID: String { packages[0].titleID }
    static let sunshinePage = URL(string: "https://github.com/LizardByte/Sunshine/releases/latest")!
    static let sunshineWebUI = URL(string: "https://localhost:47990")!
    static let pluginName = "airvita_remote_pad.suprx"
    static let pluginLine = "ur0:tai/airvita_remote_pad.suprx"
    static let padPort = 47820

    /// Ports to forward on the home box, towards the Mac (Sunshine)
    static let sunshineTCP = "47984, 47989, 48010"
    static let sunshineUDP = "47998-48000, 48002, 48010"

    /// adds `line` under `section` (created at the end if needed),
    /// leaving the same line in other sections alone
    static func insert(_ line: String, in section: String, text: String) -> String {
        let newline = text.contains("\r\n") ? "\r\n" : "\n"
        var lines = text.components(separatedBy: newline)
        if let k = lines.firstIndex(where: { $0.trimmingCharacters(in: .whitespaces).uppercased() == section.uppercased() }) {
            var j = k + 1
            while j < lines.count && !lines[j].trimmingCharacters(in: .whitespaces).hasPrefix("*") {
                if lines[j].trimmingCharacters(in: .whitespaces) == line { return text }
                j += 1
            }
            lines.insert(line, at: k + 1)
        } else {
            while let last = lines.last, last.trimmingCharacters(in: .whitespaces).isEmpty { lines.removeLast() }
            lines.append(contentsOf: [section, line, ""])
        }
        return lines.joined(separator: newline)
    }

    /// Sunshine login for the agent (SUNPIN: types the Vita's PIN into Sunshine)
    static var sunshineNetrc: URL {
        FileManager.default.homeDirectoryForCurrentUser
            .appendingPathComponent("Library/Application Support/AirVita/sunshine.netrc")
    }

    static var sunshineConfig: URL {
        FileManager.default.homeDirectoryForCurrentUser.appendingPathComponent(".config/sunshine/sunshine.conf")
    }

    static var sunshineInstalled: Bool {
        ["/Applications/Sunshine.app", NSHomeDirectory() + "/Applications/Sunshine.app"]
            .contains { FileManager.default.fileExists(atPath: $0) }
    }

    /// Address of the Mac on the local network (for the port forwarding rules)
    static func macLocalIP() -> String {
        for (ip, _) in VitaScanner.localNetworks() {
            return VitaScanner.ipString(ip)
        }
        return "?"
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

// MARK: - Installed applications (favorites picker)

struct MacApp: Identifiable, Hashable {
    let path: String
    let name: String
    var id: String { path }
}

enum AppCatalog {
    /// Applications of this Mac: /Applications (and its folders), the Apple
    /// applications, ~/Applications and the Steam games.
    static func find() -> [MacApp] {
        let fm = FileManager.default
        let home = fm.homeDirectoryForCurrentUser.path
        let roots = ["/Applications", "/System/Applications", home + "/Applications",
                     home + "/Library/Application Support/Steam/steamapps/common"]
        var seen = Set<String>()
        var apps: [MacApp] = []

        func add(_ path: String) {
            guard path.hasSuffix(".app"), !seen.contains(path) else { return }
            seen.insert(path)
            var name = fm.displayName(atPath: path)
            if name.hasSuffix(".app") { name = String(name.dropLast(4)) }
            name = name.replacingOccurrences(of: "|", with: " ").replacingOccurrences(of: "\n", with: " ")
            apps.append(MacApp(path: path, name: name))
        }

        for root in roots {
            guard let items = try? fm.contentsOfDirectory(atPath: root) else { continue }
            for item in items where !item.hasPrefix(".") {
                let path = root + "/" + item
                if item.hasSuffix(".app") {
                    add(path)
                    continue
                }
                // one level of folders: Utilities, game folders, app suites...
                var isDir: ObjCBool = false
                if fm.fileExists(atPath: path, isDirectory: &isDir), isDir.boolValue,
                   let sub = try? fm.contentsOfDirectory(atPath: path) {
                    for s in sub where s.hasSuffix(".app") { add(path + "/" + s) }
                }
            }
        }
        return apps.sorted { $0.name.localizedCaseInsensitiveCompare($1.name) == .orderedAscending }
    }
}

// MARK: - AirVita Pad (ESP32-S3) programming

enum PadFlasher {
    /// "avcfg" sector of esp32-pad/airvita_pad/partitions.csv
    static let configOffset = "0x290000"

    /// Arduino's "merged" image is padded with 0xFF up to the whole 4 MB, over
    /// the Wi-Fi sector: keep only what holds data (rounded to 4 KB sectors)
    static func trimmedFirmware(_ data: Data) throws -> Data {
        let limit = 0x290000
        guard let last = data.lastIndex(where: { $0 != 0xFF }) else {
            throw InstallError(L("Programme de l'adaptateur vide", "Adapter firmware is empty"))
        }
        let used = data.distance(from: data.startIndex, to: last) + 1
        let size = (used + 0xFFF) & ~0xFFF
        guard size <= limit else {
            throw InstallError(L("Programme de l'adaptateur trop gros (il déborde sur le secteur Wi-Fi à 0x290000)", "Adapter firmware too big (it overlaps the Wi-Fi sector at 0x290000)"))
        }
        return data.prefix(min(size, data.count))
    }

    /// what the board prints on its UART port (115200 bauds) for a few seconds;
    /// opening the port usually restarts the board, so its start-up shows too
    static func readLog(port: String, seconds: Double) -> (lines: [String], error: String?) {
        let fd = open(port, O_RDWR | O_NOCTTY | O_NONBLOCK)
        guard fd >= 0 else { return ([], L("port \(port) impossible à ouvrir (\(String(cString: strerror(errno))))", "cannot open port \(port) (\(String(cString: strerror(errno))))")) }
        defer { close(fd) }
        var t = termios()
        tcgetattr(fd, &t)
        cfmakeraw(&t)
        cfsetispeed(&t, speed_t(B115200))
        cfsetospeed(&t, speed_t(B115200))
        t.c_cflag |= tcflag_t(CLOCAL | CREAD)
        tcsetattr(fd, TCSANOW, &t)
        // leave EN (reset) and IO0 (boot mode) alone: DTR and RTS off
        var bits: Int32 = TIOCM_DTR | TIOCM_RTS
        let TIOCMBIC_: UInt = 0x8004_746B   /* _IOW('t', 107, int), not imported into Swift */
        _ = withUnsafeMutablePointer(to: &bits) { ioctl(fd, TIOCMBIC_, $0) }

        var lines: [String] = []
        var pending = Data()
        let end = Date().addingTimeInterval(seconds)
        var buf = [UInt8](repeating: 0, count: 512)
        while Date() < end {
            let n = read(fd, &buf, buf.count)
            if n > 0 {
                pending.append(contentsOf: buf[0..<n])
                while let k = pending.firstIndex(of: 10) {
                    let line = String(decoding: pending[pending.startIndex..<k], as: UTF8.self)
                        .trimmingCharacters(in: .whitespacesAndNewlines)
                    pending.removeSubrange(pending.startIndex...k)
                    if !line.isEmpty { lines.append(line) }
                }
            } else {
                usleep(50_000)
            }
        }
        return (lines, nil)
    }

    /// what the board sends to the Mac over its USB network card (UDP 47822,
    /// broadcast): the adapter firmware has no serial port on single-port boards
    static func readNetLog(seconds: Double) -> (lines: [String], error: String?) {
        let s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP)
        guard s >= 0 else { return ([], L("socket UDP impossible", "cannot open a UDP socket")) }
        defer { close(s) }
        var one: Int32 = 1
        setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, socklen_t(MemoryLayout<Int32>.size))
        setsockopt(s, SOL_SOCKET, SO_REUSEPORT, &one, socklen_t(MemoryLayout<Int32>.size))
        var a = sockaddr_in()
        a.sin_len = UInt8(MemoryLayout<sockaddr_in>.size)
        a.sin_family = sa_family_t(AF_INET)
        a.sin_port = UInt16(47822).bigEndian
        a.sin_addr.s_addr = INADDR_ANY
        let bound = withUnsafePointer(to: &a) {
            $0.withMemoryRebound(to: sockaddr.self, capacity: 1) { bind(s, $0, socklen_t(MemoryLayout<sockaddr_in>.size)) }
        }
        guard bound == 0 else {
            return ([], L("port UDP 47822 occupé (un autre journal est ouvert ?)", "UDP port 47822 busy (another log open?)"))
        }
        var tv = timeval(tv_sec: 0, tv_usec: 250_000)
        setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, socklen_t(MemoryLayout<timeval>.size))
        var lines: [String] = []
        var buf = [UInt8](repeating: 0, count: 2048)
        let end = Date().addingTimeInterval(seconds)
        while Date() < end {
            let n = recv(s, &buf, buf.count, 0)
            if n > 0 {
                for l in String(decoding: buf[0..<n], as: UTF8.self).split(separator: "\n") {
                    let t = l.trimmingCharacters(in: .whitespacesAndNewlines)
                    if !t.isEmpty { lines.append(t) }
                }
            }
        }
        return (lines, nil)
    }

    /// the "AVPAD-STATUS ..." part of a log line (after the log prefix, if any)
    static func statusPart(_ line: String) -> String? {
        guard let r = line.range(of: "AVPAD-STATUS") else { return nil }
        return String(line[r.lowerBound...])
    }

    /// the board's last status line, in plain words
    static func explainStatus(_ line: String) -> String {
        func value(_ key: String) -> String {
            guard let r = line.range(of: key + "=") else { return "" }
            let rest = line[r.upperBound...]
            if rest.first == "\"" {
                return String(rest.dropFirst().prefix { $0 != "\"" })
            }
            return String(rest.prefix { $0 != " " })
        }
        let wifi = value("wifi"), ssid = value("ssid"), ip = value("ip")
        var text = ssid.isEmpty ? L("Pas de box configurée", "No router configured")
                                : L("Box « \(ssid) » : \(wifi)", "Router \"\(ssid)\": \(wifi)")
        if ip != "-" && !ip.isEmpty { text += L(", adresse \(ip), signal \(value("rssi")) dBm", ", address \(ip), signal \(value("rssi")) dBm") }
        text += value("usb") == "1" ? L(" · reconnue par le Mac", " · seen by the Mac") : L(" · pas reconnue par le Mac (prise USB native ?)", " · not seen by the Mac (native USB port?)")
        text += value("vita") == "1" ? L(" · la Vita envoie ses touches", " · the Vita sends its buttons") : L(" · rien reçu de la Vita", " · nothing received from the Vita")
        if line.contains("(config.h)") { text += L(" · Wi-Fi de config.h (pas celui de l'assistant)", " · Wi-Fi from config.h (not the installer's one)") }
        let ap = value("ap")
        if !ap.isEmpty {
            let n = Int(value("stations")) ?? 0
            text += L(" · Wi-Fi de la carte « \(ap) » : \(n) appareil(s) connecté(s)", " · board's own Wi-Fi \"\(ap)\": \(n) device(s) connected")
            switch value("via") {
            case "box": text += L(" · la Vita passe par la box", " · the Vita goes through the router")
            case "own": text += L(" · la Vita passe par le Wi-Fi de la carte", " · the Vita goes through the board's Wi-Fi")
            default: break
            }
        }
        return text
    }

    /// adapters answering "AVPAD? 2" on the Wi-Fi (as the Vita looks for them)
    static func findOnNetwork(seconds: Double = 3.0) -> [(ip: String, name: String, state: String)] {
        let s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP)
        guard s >= 0 else { return [] }
        defer { close(s) }
        var one: Int32 = 1
        setsockopt(s, SOL_SOCKET, SO_BROADCAST, &one, socklen_t(MemoryLayout<Int32>.size))
        var tv = timeval(tv_sec: 0, tv_usec: 250_000)
        setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, socklen_t(MemoryLayout<timeval>.size))

        var targets: [UInt32] = [0xFFFF_FFFF]
        for net in VitaScanner.localNetworks() where net.mask != 0xFFFF_FFFF {
            targets.append(net.ip | ~net.mask)
        }
        let probe = Array("AVPAD? 2\n".utf8)
        func send(to ip: UInt32) {
            var a = sockaddr_in()
            a.sin_len = UInt8(MemoryLayout<sockaddr_in>.size)
            a.sin_family = sa_family_t(AF_INET)
            a.sin_port = UInt16(47821).bigEndian
            a.sin_addr.s_addr = ip.bigEndian
            _ = withUnsafePointer(to: &a) {
                $0.withMemoryRebound(to: sockaddr.self, capacity: 1) {
                    sendto(s, probe, probe.count, 0, $0, socklen_t(MemoryLayout<sockaddr_in>.size))
                }
            }
        }

        var found: [String: (name: String, state: String)] = [:]
        let end = Date().addingTimeInterval(seconds)
        var nextProbe = Date()
        while Date() < end {
            if Date() >= nextProbe {
                targets.forEach(send)
                nextProbe = Date().addingTimeInterval(0.7)
            }
            var buf = [UInt8](repeating: 0, count: 256)
            var from = sockaddr_in()
            var len = socklen_t(MemoryLayout<sockaddr_in>.size)
            let n = withUnsafeMutablePointer(to: &from) {
                $0.withMemoryRebound(to: sockaddr.self, capacity: 1) { recvfrom(s, &buf, buf.count, 0, $0, &len) }
            }
            guard n > 0 else { continue }
            let text = String(decoding: buf[0..<n], as: UTF8.self).trimmingCharacters(in: .whitespacesAndNewlines)
            let ip = VitaScanner.ipString(UInt32(bigEndian: from.sin_addr.s_addr))
            if text.hasPrefix("AVPAD! 2 ") {
                // "AVPAD! 2 <port> <paired> <name>"
                let parts = text.split(separator: " ", maxSplits: 4).map(String.init)
                let name = parts.count > 4 ? parts[4] : "AirVita Pad"
                if name.hasSuffix("(Mac)") { continue }   // a Mac's virtual controller (airvita-vpad), not a board
                found[ip] = (name, found[ip]?.state ?? (parts.count > 3 && parts[3] == "0" ? L("pas encore appairé", "not paired yet") : ""))
            } else if text.hasPrefix("AVPAD! 1 ") {
                // older firmware: "AVPAD! 1 <port> <name>"
                let parts = text.split(separator: " ", maxSplits: 3).map(String.init)
                found[ip] = (parts.count > 3 ? parts[3] : "AirVita Pad",
                             L("programme trop ancien : reprogrammer la carte", "old firmware: program the board again"))
            } else if text.hasPrefix("AVPAD") {
                found[ip] = (found[ip]?.name ?? "AirVita Pad", text)
            }
        }
        return found.map { (ip: $0.key, name: $0.value.name, state: $0.value.state) }.sorted { $0.ip < $1.ip }
    }

    /// serial ports where a board can be: USB-serial bridges first
    static func ports() -> [String] {
        let names = (try? FileManager.default.contentsOfDirectory(atPath: "/dev")) ?? []
        func score(_ n: String) -> Int {
            let l = n.lowercased()
            if l.contains("usbserial") || l.contains("wchusbserial") || l.contains("slab") { return 3 }
            if l.contains("usbmodem") { return 2 }
            return 0
        }
        return names.filter { $0.hasPrefix("cu.") }
            .filter { !$0.contains("Bluetooth") && !$0.contains("debug-console") && !$0.lowercased().contains("wlan") }
            .sorted { score($0) != score($1) ? score($0) > score($1) : $0 < $1 }
            .map { "/dev/" + $0 }
    }

    static func crc32(_ bytes: [UInt8]) -> UInt32 {
        var crc: UInt32 = 0xFFFF_FFFF
        for b in bytes {
            crc ^= UInt32(b)
            for _ in 0..<8 { crc = (crc >> 1) ^ (0xEDB8_8320 & (0 &- (crc & 1))) }
        }
        return ~crc
    }

    /// 4 KB sector read by the firmware at boot ("AVCFG02"): the box's Wi-Fi
    /// (empty: no box), the adapter's name, then the board's own Wi-Fi
    /// (travelling, no router): SSID[33], password[65]; CRC-32 of the 236
    /// first bytes. Layout: magic 8, box SSID 33 @8, box password 65 @41,
    /// name 32 @106, own SSID 33 @138, own password 65 @171, CRC @236.
    static func configSector(ssid: String, password: String, name: String, apSSID: String, apPassword: String) -> Data {
        var b = [UInt8](repeating: 0, count: 240)
        func put(_ text: String, at offset: Int, max: Int) {
            let bytes = Array(text.utf8.prefix(max))
            for (i, c) in bytes.enumerated() { b[offset + i] = c }
        }
        put("AVCFG02", at: 0, max: 7)
        put(ssid, at: 8, max: 32)
        put(password, at: 41, max: 64)
        put(name, at: 106, max: 31)
        put(apSSID, at: 138, max: 32)
        put(apPassword, at: 171, max: 64)
        let crc = crc32(Array(b[0..<236]))
        b[236] = UInt8(crc & 0xFF)
        b[237] = UInt8((crc >> 8) & 0xFF)
        b[238] = UInt8((crc >> 16) & 0xFF)
        b[239] = UInt8((crc >> 24) & 0xFF)
        return Data(b + [UInt8](repeating: 0xFF, count: 4096 - b.count))
    }

    /// a password for the board's own Wi-Fi, easy to type on the Vita
    static func newAPPassword() -> String {
        let letters = Array("abcdefghjkmnpqrstuvwxyz23456789")
        return "airvita-" + String((0..<6).map { _ in letters.randomElement()! })
    }

    /// esptool's progress, any version: "... 42 %", "(42 %)", "42.1%"
    static func progress(in line: String) -> Double? {
        guard let r = line.range(of: #"([0-9]{1,3}(\.[0-9]+)?) ?%"#, options: .regularExpression) else { return nil }
        let number = line[r].filter { "0123456789.".contains($0) }
        guard let v = Double(number), v <= 100 else { return nil }
        return v / 100
    }

    /// what to tell a person when esptool fails
    static func explain(_ output: String) -> String {
        let o = output.lowercased()
        if o.contains("failed to connect") || o.contains("no serial data received") || o.contains("timed out waiting for packet") {
            return L("La carte ne répond pas. Maintiens le bouton BOOT, appuie sur RESET (ou débranche/rebranche la carte en gardant BOOT appuyé), relâche BOOT, puis recommence.", "The board does not answer. Hold the BOOT button, press RESET (or unplug/replug the board while holding BOOT), release BOOT, then try again.")
        }
        if o.contains("resource busy") || o.contains("could not open port") || o.contains("permission denied") {
            return L("Le port est occupé : ferme Arduino IDE ou tout moniteur série, puis recommence.", "The port is busy: close Arduino IDE or any serial monitor, then try again.")
        }
        if o.contains("this chip is esp32") && !o.contains("esp32-s3") || o.contains("wrong chip") || o.contains("unexpected chip") {
            return L("Ce n'est pas un ESP32-S3 : il faut une carte ESP32-S3 (USB natif).", "This is not an ESP32-S3: an ESP32-S3 board (native USB) is needed.")
        }
        if o.contains("does not exist") || o.contains("no such file or directory") {
            return L("La carte n'est plus sur ce port : rebranche-la, puis « Actualiser ».", "The board is not on this port any more: plug it in again, then \"Refresh\".")
        }
        // the real reason, not the banner ("esptool v5.x") that may come last
        let lines = output.split(whereSeparator: { $0 == "\n" || $0 == "\r" })
            .map { $0.trimmingCharacters(in: .whitespaces) }
            .filter { !$0.isEmpty && !$0.lowercased().hasPrefix("esptool v") && !$0.lowercased().hasPrefix("esptool.py v") }
        let reason = lines.last(where: { l in
            let x = l.lowercased()
            return x.contains("error") || x.contains("fatal") || x.contains("failed") || x.contains("errno")
                || x.contains("invalid") || x.contains("unrecognized") || x.contains("usage:")
        }) ?? lines.last ?? L("esptool s'est arrêté sans message", "esptool stopped without a message")
        return L("Programmation impossible : \(reason)", "Programming failed: \(reason)")
    }
}

// MARK: - Nearby Wi-Fi networks (for the adapter)

struct WifiNetwork: Identifiable, Hashable {
    let ssid: String
    let rssi: Int          /* dBm, best access point */
    let has24GHz: Bool     /* the ESP32-S3 (and the Vita) only use 2.4 GHz */
    let current: Bool      /* the Mac is connected to it */
    var id: String { ssid }

    /// 0...3 bars
    var bars: Int { rssi >= -55 ? 3 : rssi >= -67 ? 2 : rssi >= -80 ? 1 : 0 }
}

/// macOS only gives Wi-Fi names to apps allowed to use the location
/// (Réglages Système > Confidentialité > Service de localisation)
final class WifiScanner: NSObject, CLLocationManagerDelegate {
    private let manager = CLLocationManager()
    private var waiting: [(Bool) -> Void] = []

    override init() {
        super.init()
        manager.delegate = self
    }

    private static func allowed(_ s: CLAuthorizationStatus) -> Bool {
        s == .authorizedAlways   // on macOS "when in use" is reported as always
    }

    /// asks once; calls back with true when names can be read
    func authorize(_ done: @escaping (Bool) -> Void) {
        let status = manager.authorizationStatus
        if Self.allowed(status) { done(true); return }
        if status == .denied || status == .restricted { done(false); return }
        waiting.append(done)
        manager.requestWhenInUseAuthorization()
    }

    func locationManagerDidChangeAuthorization(_ m: CLLocationManager) {
        let status = m.authorizationStatus
        guard status != .notDetermined else { return }
        let callbacks = waiting
        waiting.removeAll()
        callbacks.forEach { $0(Self.allowed(status)) }
    }

    /// blocking (a few seconds): run it off the main thread
    static func scan() -> (networks: [WifiNetwork], error: String?) {
        guard let iface = CWWiFiClient.shared().interface() else { return ([], L("pas d'interface Wi-Fi sur ce Mac", "no Wi-Fi interface on this Mac")) }
        guard iface.powerOn() else { return ([], L("le Wi-Fi du Mac est éteint", "the Mac's Wi-Fi is off")) }
        let current = iface.ssid()
        let found: Set<CWNetwork>
        do {
            found = try iface.scanForNetworks(withName: nil)
        } catch {
            return ([], L("recherche impossible : \(error.localizedDescription)", "scan failed: \(error.localizedDescription)"))
        }
        var best: [String: (rssi: Int, has24: Bool)] = [:]
        for n in found {
            guard let ssid = n.ssid, !ssid.isEmpty else { continue }
            let is24 = n.wlanChannel?.channelBand == .band2GHz
            let old = best[ssid]
            best[ssid] = (max(old?.rssi ?? -200, n.rssiValue), (old?.has24 ?? false) || is24)
        }
        if let c = current, best[c] == nil {
            /* connected network missing from the scan: keep it, band unknown */
            best[c] = (iface.rssiValue(), iface.wlanChannel()?.channelBand != .band5GHz)
        }
        if best.isEmpty && !found.isEmpty {
            return ([], L("macOS cache les noms des Wi-Fi : autorise « Installer AirVita » dans Réglages Système > Confidentialité et sécurité > Service de localisation", "macOS hides the Wi-Fi names: allow \"Installer AirVita\" in System Settings > Privacy & Security > Location Services"))
        }
        let list = best.map { WifiNetwork(ssid: $0.key, rssi: $0.value.rssi, has24GHz: $0.value.has24, current: $0.key == current) }
            .sorted { a, b in
                if a.current != b.current { return a.current }
                if a.has24GHz != b.has24GHz { return a.has24GHz }
                return a.rssi > b.rssi
            }
        return (list, nil)
    }
}

enum Step: Int, CaseIterable, Identifiable {
    case welcome, vita, mac, settings, pad, remote, done
    var id: Int { rawValue }
    var title: String {
        switch self {
        case .welcome: return L("Bienvenue", "Welcome")
        case .vita: return "PS Vita"
        case .mac: return "Mac"
        case .settings: return L("Réglages", "Settings")
        case .pad: return L("Manette Wi-Fi", "Wi-Fi controller")
        case .remote: return L("À distance", "Remote")
        case .done: return L("Terminé", "Done")
        }
    }
    var icon: String {
        switch self {
        case .welcome: return "hand.wave"
        case .vita: return "gamecontroller"
        case .mac: return "desktopcomputer"
        case .settings: return "slider.horizontal.3"
        case .pad: return "dot.radiowaves.left.and.right"
        case .remote: return "globe"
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
    @Published var approvedVitas: [ApprovedVita] = []

    // options
    /// the old Bluetooth plugin was removed: the Vita must restart
    @Published var bluetoothPluginRemoved = false
    @Published var screenName = "PS Vita"
    @Published var sound = true
    @Published var autoMirror = false

    // remote play (Moonlight on the Vita, Sunshine on the Mac)
    @Published var remoteHost: String = UserDefaults.standard.string(forKey: "remoteHost") ?? ""
    @Published var remotePort: String = UserDefaults.standard.string(forKey: "remotePort") ?? "47820"
    @Published var selectedPackages: Set<String> = [RemotePlay.packages[0].titleID]
    @Published var tilePackage = RemotePlay.packages[0].titleID
    @Published var streamPreset: StreamPreset = .balanced
    @Published var sunshineUPnP = true

    // AirVita Pad (ESP32-S3)
    @Published var padSSID: String = UserDefaults.standard.string(forKey: "padSSID") ?? ""
    @Published var padPassword = ""
    @Published var padName: String = UserDefaults.standard.string(forKey: "padName") ?? "AirVita Pad"
    @Published var padPorts: [String] = []
    @Published var padPort = ""
    @Published var padProgress: Double?
    @Published var padDone = false
    @Published var padFound: String?
    @Published var padOpenNetwork = false
    /// the board's own Wi-Fi (no router: travelling)
    @Published var padAPSSID: String = UserDefaults.standard.string(forKey: "padAPSSID") ?? "AirVita-Pad"
    @Published var padAPPassword: String = UserDefaults.standard.string(forKey: "padAPPassword") ?? PadFlasher.newAPPassword()
    @Published var padStatus: String?
    @Published var wifiNetworks: [WifiNetwork] = []
    @Published var wifiScanning = false
    @Published var wifiMessage: String?
    private let wifiScanner = WifiScanner()
    @Published var sunshineUser = ""
    @Published var sunshinePassword = ""
    @Published var sunshineLoginSaved = FileManager.default.fileExists(atPath: RemotePlay.sunshineNetrc.path)
    @Published var remoteDone = false
    @Published var publicIP: String?

    // favorite applications (apps.txt of the agent)
    static let maxFavorites = 12
    @Published var installedApps: [MacApp] = []
    @Published var favorites: [MacApp] = []
    @Published var showAppPicker = false
    private var iconCache: [String: NSImage] = [:]

    let resources = Bundle.main.resourceURL ?? URL(fileURLWithPath: ".")
    var vpk: URL { resources.appendingPathComponent("AirVita.vpk") }
    var agent: URL { resources.appendingPathComponent("airvita-agent") }
    /// the Mac's virtual controller, signed with Apple's Virtual HID authorization
    var virtualPad: URL { resources.deletingLastPathComponent().appendingPathComponent("Helpers/AirVita Pad.app") }
    var remotePlugin: URL { resources.appendingPathComponent(RemotePlay.pluginName) }
    var padFirmware: URL { resources.appendingPathComponent("airvita_pad.bin") }
    var esptool: URL { resources.appendingPathComponent("esptool/esptool") }
    var virtualPadAvailable: Bool { FileManager.default.fileExists(atPath: virtualPad.path) }
    var padFirmwareAvailable: Bool {
        FileManager.default.fileExists(atPath: padFirmware.path) && FileManager.default.isExecutableFile(atPath: esptool.path)
    }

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
        perform(L("Recherche de la PS Vita sur le réseau", "Looking for the PS Vita on the network")) {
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
                self.say(L("PS Vita trouvée : \(first)", "PS Vita found: \(first)"))
                await self.checkVita()
            } else {
                throw InstallError(L("Aucune PS Vita trouvée. Vérifie que VitaShell affiche bien l'écran FTP (bouton SELECT) et que la Vita est sur le même Wi-Fi que le Mac, ou tape l'adresse affichée par VitaShell.", "No PS Vita found. Check that VitaShell shows its FTP screen (SELECT button) and that the Vita is on the same Wi-Fi as the Mac, or type the address shown by VitaShell."))
            }
        }
    }

    func checkVita() async {
        UserDefaults.standard.set(vitaIP, forKey: "vitaIP")
        let problem = await ftp.check()
        vitaReachable = problem == nil
        say(problem == nil ? L("Connexion FTP à \(vitaIP) : OK", "FTP connection to \(vitaIP): OK") : L("Connexion FTP à \(vitaIP) impossible : \(problem!)", "FTP connection to \(vitaIP) failed: \(problem!)"))
    }

    func installOnVita() {
        perform(L("Installation sur la PS Vita", "Installing on the PS Vita")) {
            let ftp = self.ftp
            if let problem = await ftp.check() {
                throw InstallError(L("La PS Vita ne répond pas (\(problem)). Ouvre VitaShell, appuie sur SELECT, et vérifie l'adresse \(self.vitaIP).", "The PS Vita does not answer (\(problem)). Open VitaShell, press SELECT, and check the address \(self.vitaIP)."))
            }
            for file in [self.vpk] {
                guard FileManager.default.fileExists(atPath: file.path) else {
                    throw InstallError(L("Fichier manquant dans l'application : \(file.lastPathComponent)", "File missing in the application: \(file.lastPathComponent)"))
                }
            }

            // 1. the application
            self.busyText = L("Envoi d'AirVita (quelques secondes)...", "Sending AirVita (a few seconds)...")
            try await ftp.upload(self.vpk, to: "ux0:/data")
            self.say(L("AirVita.vpk envoyé", "AirVita.vpk sent"))
            self.busyText = L("Installation d'AirVita sur la Vita (jusqu'à une minute)...", "Installing AirVita on the Vita (up to a minute)...")
            let prom = await ftp.command("PROM ux0:/data/AirVita.vpk", timeout: 300)
            if !prom.ok {
                throw InstallError(L("VitaShell n'a pas pu installer AirVita (\(prom.text)). Vérifie que VitaShell est à jour et toujours sur son écran FTP, puis réessaie.", "VitaShell could not install AirVita (\(prom.text)). Check that VitaShell is up to date and still on its FTP screen, then try again."))
            }
            self.say(L("AirVita installé (\(prom.text))", "AirVita installed (\(prom.text))"))
            _ = await ftp.command("DELE /ux0:/data/AirVita.vpk")

            // 2. the controller is the Wi-Fi adapter: remove the old Bluetooth plugin
            self.busyText = L("Vérification de l'ancien plugin Bluetooth...", "Checking for the old Bluetooth plugin...")
            try await self.removeOldBluetoothPlugin(ftp)

            // 3. AirVita settings
            try await self.writeSettings(ftp)
            self.vitaDone = true
            self.say(L("✔︎ PS Vita prête", "✔︎ PS Vita ready"))
        }
    }

    /// AirVita 1.03 and earlier installed a Bluetooth controller plugin (kernel).
    /// The controller is the Wi-Fi adapter now: take the plugin out of taiHEN's
    /// configuration (ux0:tai and ur0:tai, a backup is kept) and delete it.
    private func removeOldBluetoothPlugin(_ ftp: VitaFTP) async throws {
        for dir in ["ux0:/tai", "ur0:/tai"] {
            guard let data = await ftp.download("\(dir)/config.txt"),
                  let text = String(data: data, encoding: .utf8) ?? String(data: data, encoding: .isoLatin1),
                  TaiConfig.hasOldBluetoothPlugin(text) else { continue }
            if await ftp.download("\(dir)/config_avant_airvita.txt") == nil {
                try await ftp.uploadData(data, name: "config_avant_airvita.txt", to: dir)
                say(L("Sauvegarde : \(dir)/config_avant_airvita.txt", "Backup: \(dir)/config_avant_airvita.txt"))
            }
            try await ftp.uploadData(Data(TaiConfig.removeOldBluetoothPlugin(from: text).utf8), name: "config.txt", to: dir)
            say(L("Ancien plugin Bluetooth retiré de \(dir)/config.txt", "Old Bluetooth plugin removed from \(dir)/config.txt"))
            bluetoothPluginRemoved = true
        }
        let dele = await ftp.command("DELE /ur0:/tai/\(TaiConfig.oldBluetoothPlugin)")
        if dele.ok {
            say(L("Ancien plugin Bluetooth supprimé (ur0:tai)", "Old Bluetooth plugin deleted (ur0:tai)"))
            bluetoothPluginRemoved = true
        }
        if bluetoothPluginRemoved {
            say(L("Redémarre la Vita pour finir de retirer le plugin Bluetooth.", "Restart the Vita to finish removing the Bluetooth plugin."))
        }
    }

    private func editTaiConfig(_ ftp: VitaFTP, already: (String) -> Bool, change: (String) -> String,
                               what: String) async throws {
        var dir = "ux0:/tai"
        var data = await ftp.download("ux0:/tai/config.txt")
        if data == nil {
            dir = "ur0:/tai"
            data = await ftp.download("ur0:/tai/config.txt")
        }
        guard let data, let text = String(data: data, encoding: .utf8) ?? String(data: data, encoding: .isoLatin1) else {
            throw InstallError(L("Configuration de taiHEN introuvable (ur0:tai/config.txt). HENkaku/Enso est-il bien installé ?", "taiHEN configuration not found (ur0:tai/config.txt). Is HENkaku/Enso installed?"))
        }
        if already(text) {
            say(L("\(what) : déjà dans \(dir)/config.txt", "\(what): already in \(dir)/config.txt"))
            return
        }
        // keep the original once
        if await ftp.download("\(dir)/config_avant_airvita.txt") == nil {
            try await ftp.uploadData(data, name: "config_avant_airvita.txt", to: dir)
            say(L("Sauvegarde : \(dir)/config_avant_airvita.txt", "Backup: \(dir)/config_avant_airvita.txt"))
        }
        try await ftp.uploadData(Data(change(text).utf8), name: "config.txt", to: dir)
        say(L("\(what) : ajouté à \(dir)/config.txt", "\(what): added to \(dir)/config.txt"))
    }

    private func writeSettings(_ ftp: VitaFTP) async throws {
        let current = await ftp.download("ux0:/data/AirVita/config.txt").flatMap { String(data: $0, encoding: .utf8) } ?? ""
        let name = screenName.trimmingCharacters(in: .whitespaces).isEmpty ? "PS Vita" : screenName
        let text = AirVitaConfig.update(current, with: [
            "name": name.replacingOccurrences(of: "\n", with: " "),
            "audio": sound ? "1" : "0",
            "auto_mirror": autoMirror ? "1" : "0",
            "lang": Lang.shared.code,
            "pad_ip": "",   /* the adapter now has two addresses (router, own Wi-Fi): found by broadcast */
        ])
        await ftp.makeDirectory("/ux0:/data/AirVita")
        try await ftp.uploadData(Data(text.utf8), name: "config.txt", to: "ux0:/data/AirVita")
        say(L("Réglages d'AirVita enregistrés", "AirVita settings saved"))
    }

    func saveSettingsOnly() {
        perform(L("Enregistrement des réglages sur la Vita", "Saving the settings on the Vita")) {
            if let problem = await self.ftp.check() {
                throw InstallError(L("La PS Vita ne répond pas (\(problem)) : ouvre VitaShell et appuie sur SELECT.", "The PS Vita does not answer (\(problem)): open VitaShell and press SELECT."))
            }
            try await self.writeSettings(self.ftp)
        }
    }

    // MARK: AirVita Pad

    /// nearby networks, the Mac's own first; fills the name if still empty
    func scanWifi() {
        guard !wifiScanning else { return }
        wifiScanning = true
        wifiMessage = nil
        wifiScanner.authorize { allowed in
            Task { @MainActor in
                if !allowed {
                    self.wifiMessage = L("Pour voir les noms des Wi-Fi, macOS demande l'accès à la localisation : Réglages Système > Confidentialité et sécurité > Service de localisation > Installer AirVita. Sinon, tape le nom à la main.", "To see the Wi-Fi names, macOS asks for location access: System Settings > Privacy & Security > Location Services > Installer AirVita. Otherwise, type the name by hand.")
                }
                let result = await withCheckedContinuation { (cont: CheckedContinuation<([WifiNetwork], String?), Never>) in
                    DispatchQueue.global(qos: .userInitiated).async {
                        let r = WifiScanner.scan()
                        cont.resume(returning: (r.networks, r.error))
                    }
                }
                self.wifiNetworks = result.0
                if let e = result.1 { self.wifiMessage = e }
                else if result.0.isEmpty { self.wifiMessage = L("Aucun Wi-Fi trouvé.", "No Wi-Fi found.") }
                if self.padSSID.isEmpty, let pick = result.0.first(where: { $0.current && $0.has24GHz }) ?? result.0.first(where: { $0.has24GHz }) {
                    self.padSSID = pick.ssid
                }
                self.wifiScanning = false
            }
        }
    }

    /// the password macOS keeps for this Wi-Fi (macOS asks the Mac's password first)
    func fillWifiPassword() {
        let ssid = padSSID.trimmingCharacters(in: .whitespaces)
        guard !ssid.isEmpty else { return }
        perform(L("Lecture du mot de passe enregistré de « \(ssid) »", "Reading the saved password of \"\(ssid)\"")) {
            let r = await runProcess("/usr/bin/security",
                                     ["find-generic-password", "-D", "AirPort network password", "-a", ssid, "-w"])
            let pw = r.output.trimmingCharacters(in: .newlines)
            if r.status == 0, !pw.isEmpty, !pw.contains("\n") {
                self.padPassword = pw
                self.say(L("Mot de passe de « \(ssid) » repris du trousseau du Mac", "Password of \"\(ssid)\" taken from the Mac's keychain"))
            } else {
                throw InstallError(L("Mot de passe introuvable dans le trousseau (ou accès refusé) : tape-le à la main.", "Password not found in the keychain (or access refused): type it by hand."))
            }
        }
    }

    /// looks for the adapter on the Wi-Fi like the Vita does; when found, sets
    /// the Vita to the Wi-Fi controller (and clears an old fixed address)
    func checkPadOnNetwork() {
        perform(L("Recherche de l'adaptateur sur le Wi-Fi", "Looking for the adapter on the Wi-Fi")) {
            self.padFound = nil
            let list = await withCheckedContinuation { (cont: CheckedContinuation<[(ip: String, name: String, state: String)], Never>) in
                DispatchQueue.global(qos: .userInitiated).async { cont.resume(returning: PadFlasher.findOnNetwork()) }
            }
            guard let pad = list.first else {
                throw InstallError(L("""
                Aucun adaptateur ne répond sur le Wi-Fi de ce Mac. Regarde le voyant de la carte : \
                rouge = pas connectée au Wi-Fi (mot de passe, réseau 5 GHz seulement, ou réseau « invité » : \
                refais « Changer seulement le Wi-Fi ») ; bleu ou violet = connectée, mais pas au même réseau que ce Mac.
                """, """
                No adapter answers on this Mac's Wi-Fi. Look at the board's LED: \
                red = not connected to the Wi-Fi (password, 5 GHz-only network, or "guest" network: \
                run "Change the Wi-Fi only" again); blue or purple = connected, but not to the same network as this Mac.
                """))
            }
            for p in list { self.say(L("Adaptateur « \(p.name) » à \(p.ip)\(p.state.isEmpty ? "" : " (\(p.state))")", "Adapter \"\(p.name)\" at \(p.ip)\(p.state.isEmpty ? "" : " (\(p.state))")")) }
            self.padFound = L("« \(pad.name) » à \(pad.ip)", "\"\(pad.name)\" at \(pad.ip)")
            if pad.state.hasPrefix("AVPAD- ") {
                self.say(L("Il est associé à une autre Vita : maintiens BOOT 3 s sur la carte pour l'oublier.", "It is paired with another Vita: hold BOOT 3 s on the board to forget it."))
            }

            // the Vita: the adapter's address
            guard !self.vitaIP.isEmpty, await self.ftp.check() == nil else {
                self.say(L("Pour la Vita : ouvre VitaShell (SELECT) et refais cette vérification, elle y enregistrera l'adresse \(pad.ip).", "For the Vita: open VitaShell (SELECT) and run this check again, it will save the address \(pad.ip) there."))
                return
            }
            let current = await self.ftp.download("ux0:/data/AirVita/config.txt").flatMap { String(data: $0, encoding: .utf8) } ?? ""
            /* no fixed address: the adapter has one on the box and another on
             * its own Wi-Fi; AirVita finds it by broadcast on either */
            let text = AirVitaConfig.update(current, with: ["pad": "wifi", "pad_ip": ""])
            await self.ftp.makeDirectory("/ux0:/data/AirVita")
            try await self.ftp.uploadData(Data(text.utf8), name: "config.txt", to: "ux0:/data/AirVita")
            self.say(L("✔︎ Vita réglée : manette Wi-Fi, adaptateur trouvé automatiquement (box ou Wi-Fi de la carte). Relance AirVita.", "✔︎ Vita set: Wi-Fi controller, adapter found automatically (router or board's Wi-Fi). Restart AirVita."))
        }
    }

    /// the board's log: over its USB network card (UDP 47822), else through
    /// the UART port of two-port boards
    func readPadLog() {
        perform(L("Lecture du journal de la carte", "Reading the board's log")) {
            self.padStatus = nil
            let net = await withCheckedContinuation { (cont: CheckedContinuation<([String], String?), Never>) in
                DispatchQueue.global(qos: .userInitiated).async {
                    let x = PadFlasher.readNetLog(seconds: 7)
                    cont.resume(returning: (x.lines, x.error))
                }
            }
            var lines = net.0
            var source = L("réseau USB", "USB network")
            if lines.isEmpty, !self.padPort.isEmpty, !self.padPort.contains("usbmodem") {
                let port = self.padPort
                let r = await withCheckedContinuation { (cont: CheckedContinuation<([String], String?), Never>) in
                    DispatchQueue.global(qos: .userInitiated).async {
                        let x = PadFlasher.readLog(port: port, seconds: 7)
                        cont.resume(returning: (x.lines, x.error))
                    }
                }
                lines = r.0
                source = port
            }
            guard !lines.isEmpty else {
                throw InstallError(L("""
                La carte n'a rien envoyé. Vérifie qu'elle est branchée au Mac par sa prise USB (pas en mode BOOT) et                 que le « Partage Internet » du Mac est désactivé pour elle. \(net.1 ?? "")
                """, """
                The board sent nothing. Check that it is plugged into the Mac by its USB port (not in BOOT mode) and                 that the Mac's "Internet Sharing" is off for it. \(net.1 ?? "")
                """))
            }
            self.say(L("Journal de la carte (\(source)) :", "Board log (\(source)):"))
            for line in lines.suffix(12) { self.say(L("  carte : ", "  board: ") + line) }
            if let status = lines.last(where: { $0.contains("AVPAD-STATUS") }).flatMap(PadFlasher.statusPart) {
                self.padStatus = PadFlasher.explainStatus(status)
                self.say(self.padStatus!)
            } else {
                self.say(L("Pas encore de ligne d'état : reprogramme la carte avec cette version de l'assistant.", "No status line yet: program the board again with this version of the installer."))
            }
        }
    }

    func refreshPadPorts() {
        padPorts = PadFlasher.ports()
        if padPort.isEmpty || !padPorts.contains(padPort) { padPort = padPorts.first ?? "" }
    }

    /// full: program + Wi-Fi; otherwise only the Wi-Fi sector (keeps the paired Vita)
    func flashPad(full: Bool) {
        perform(full ? L("Programmation de l'adaptateur AirVita Pad", "Programming the AirVita Pad adapter") : L("Nouveau Wi-Fi pour l'adaptateur", "New Wi-Fi for the adapter")) {
            let ssid = self.padSSID.trimmingCharacters(in: .whitespaces)
            let name = self.padName.trimmingCharacters(in: .whitespaces)
            let apSSID = self.padAPSSID.trimmingCharacters(in: .whitespaces)
            guard ssid.utf8.count <= 32 else { throw InstallError(L("Nom du Wi-Fi trop long (32 caractères au plus).", "Wi-Fi name too long (32 characters at most).")) }
            guard !apSSID.isEmpty, apSSID.utf8.count <= 32 else {
                throw InstallError(L("Nom du Wi-Fi de la carte : 1 à 32 caractères.", "Name of the board's Wi-Fi: 1 to 32 characters."))
            }
            guard (8...63).contains(self.padAPPassword.utf8.count) else {
                throw InstallError(L("Mot de passe du Wi-Fi de la carte : 8 à 63 caractères.", "Password of the board's Wi-Fi: 8 to 63 characters."))
            }
            if ssid.isEmpty {
                self.padPassword = ""   /* no router: the board's own Wi-Fi only */
            } else if self.padOpenNetwork {
                self.padPassword = ""
            } else {
                guard !self.padPassword.isEmpty else {
                    throw InstallError(L("Tape le mot de passe du Wi-Fi (ou « Mot de passe du Mac »). Réseau sans mot de passe : coche la case.", "Type the Wi-Fi password (or \"Mac's password\"). Network without a password: tick the box."))
                }
                guard (8...64).contains(self.padPassword.utf8.count) else {
                    throw InstallError(L("Mot de passe Wi-Fi : entre 8 et 64 caractères.", "Wi-Fi password: 8 to 64 characters."))
                }
            }
            guard !self.padPort.isEmpty else {
                throw InstallError(L("Aucune carte trouvée : branche-la (prise UART/COM), puis « Actualiser ».", "No board found: plug it in (UART/COM port), then \"Refresh\"."))
            }
            guard self.padFirmwareAvailable else {
                throw InstallError(L("Cette version de l'assistant ne contient pas le programme de l'adaptateur (make_release.sh n'a pas pu le compiler).", "This version of the installer does not contain the adapter firmware (make_release.sh could not build it)."))
            }
            UserDefaults.standard.set(ssid, forKey: "padSSID")
            UserDefaults.standard.set(name, forKey: "padName")
            UserDefaults.standard.set(apSSID, forKey: "padAPSSID")
            UserDefaults.standard.set(self.padAPPassword, forKey: "padAPPassword")

            let tmp = FileManager.default.temporaryDirectory.appendingPathComponent("airvita-pad-\(UUID().uuidString)")
            try FileManager.default.createDirectory(at: tmp, withIntermediateDirectories: true)
            defer { try? FileManager.default.removeItem(at: tmp) }
            let sector = tmp.appendingPathComponent("avcfg.bin")
            try PadFlasher.configSector(ssid: ssid, password: self.padPassword, name: name.isEmpty ? "AirVita Pad" : name,
                                        apSSID: apSSID, apPassword: self.padAPPassword)
                .write(to: sector)

            var args = ["--chip", "esp32s3", "--port", self.padPort, "--baud", "460800", "write_flash"]
            if full {
                let image = tmp.appendingPathComponent("airvita_pad.bin")
                try PadFlasher.trimmedFirmware(try Data(contentsOf: self.padFirmware)).write(to: image)
                args += ["0x0", image.path]
            }
            args += [PadFlasher.configOffset, sector.path]

            self.padProgress = 0
            self.busyText = L("Connexion à la carte...", "Connecting to the board...")
            self.say("esptool \(args.joined(separator: " "))")
            // unbuffered: messages and errors in the order they happen
            let result = await runProcessLines(self.esptool.path, args, environment: ["PYTHONUNBUFFERED": "1"]) { line in
                Task { @MainActor in
                    if let p = PadFlasher.progress(in: line) {
                        self.padProgress = p
                        self.busyText = L("Écriture dans la carte... \(Int(p * 100)) %", "Writing to the board... \(Int(p * 100)) %")
                    } else {
                        let l = line.trimmingCharacters(in: .whitespaces)
                        if !l.isEmpty { self.say("  " + l) }
                    }
                }
            }
            self.padProgress = nil
            if result.status != 0 {
                throw InstallError(PadFlasher.explain(result.output))
            }
            self.padDone = true
            let box = ssid.isEmpty ? L("sans box", "no router") : L("box « \(ssid) »", "router \"\(ssid)\"")
            self.say(full ? L("✔︎ Adaptateur programmé (\(box), Wi-Fi de la carte « \(apSSID) »)", "✔︎ Adapter programmed (\(box), board's Wi-Fi \"\(apSSID)\")")
                          : L("✔︎ Nouveaux réglages Wi-Fi enregistrés dans l'adaptateur (\(box), Wi-Fi de la carte « \(apSSID) »)", "✔︎ New Wi-Fi settings saved in the adapter (\(box), board's Wi-Fi \"\(apSSID)\")"))
            self.say(L("Sur la Vita, en déplacement : rejoins « \(apSSID) » (mot de passe \(self.padAPPassword)).", "On the Vita, when travelling: join \"\(apSSID)\" (password \(self.padAPPassword))."))

        }
    }

    // MARK: Remote play

    func findPublicIP() {
        perform(L("Recherche de l'adresse Internet de la box", "Looking for the router's Internet address")) {
            var request = URLRequest(url: URL(string: "https://api.ipify.org")!)
            request.timeoutInterval = 10
            let (data, _) = try await URLSession.shared.data(for: request)
            let ip = String(data: data, encoding: .utf8)?.trimmingCharacters(in: .whitespacesAndNewlines) ?? ""
            guard ip.split(separator: ".").count == 4 else { throw InstallError(L("Adresse Internet introuvable", "Internet address not found")) }
            self.publicIP = ip
            if self.remoteHost.isEmpty { self.remoteHost = ip }
            self.say(L("Adresse Internet de la box : \(ip)", "Router's Internet address: \(ip)"))
        }
    }

    func installRemoteOnVita() {
        perform(L("Installation du jeu à distance sur la PS Vita", "Installing remote play on the PS Vita")) {
            let ftp = self.ftp
            if let problem = await ftp.check() {
                throw InstallError(L("La PS Vita ne répond pas (\(problem)). Ouvre VitaShell, appuie sur SELECT, et vérifie l'adresse \(self.vitaIP).", "The PS Vita does not answer (\(problem)). Open VitaShell, press SELECT, and check the address \(self.vitaIP)."))
            }
            guard FileManager.default.fileExists(atPath: self.remotePlugin.path) else {
                throw InstallError(L("Fichier manquant dans l'application : \(RemotePlay.pluginName)", "File missing in the application: \(RemotePlay.pluginName)"))
            }
            let host = self.remoteHost.trimmingCharacters(in: .whitespacesAndNewlines)
            let port = Int(self.remotePort.trimmingCharacters(in: .whitespaces)) ?? RemotePlay.padPort
            guard port > 0 && port < 65536 else { throw InstallError(L("Port invalide : \(self.remotePort)", "Invalid port: \(self.remotePort)")) }
            guard !host.contains(" ") && !host.contains("/") else {
                throw InstallError(L("Adresse invalide : mettre seulement l'adresse IP ou le nom (sans http://)", "Invalid address: enter only the IP address or the name (without http://)"))
            }
            UserDefaults.standard.set(host, forKey: "remoteHost")
            UserDefaults.standard.set(String(port), forKey: "remotePort")

            let chosen = RemotePlay.packages.filter { self.selectedPackages.contains($0.titleID) }
            let tile = chosen.contains { $0.titleID == self.tilePackage } ? self.tilePackage
                     : (chosen.first?.titleID ?? RemotePlay.moonlightTitleID)

            // 1. the Moonlight builds
            for package in chosen {
                self.busyText = L("Téléchargement de \(package.name)...", "Downloading \(package.name)...")
                let tmp = FileManager.default.temporaryDirectory.appendingPathComponent(UUID().uuidString)
                try FileManager.default.createDirectory(at: tmp, withIntermediateDirectories: true)
                defer { try? FileManager.default.removeItem(at: tmp) }
                let vpk = tmp.appendingPathComponent(package.fileName)
                let dl = await runProcess("/usr/bin/curl", ["-s", "-S", "-L", "-f", "--max-time", "300",
                                                            "-o", vpk.path, package.vpk.absoluteString])
                guard dl.status == 0, FileManager.default.fileExists(atPath: vpk.path) else {
                    throw InstallError(L("Téléchargement de \(package.name) impossible (curl \(dl.status)) \(dl.output.trimmingCharacters(in: .whitespacesAndNewlines))", "Cannot download \(package.name) (curl \(dl.status)) \(dl.output.trimmingCharacters(in: .whitespacesAndNewlines))"))
                }
                let size = (try? FileManager.default.attributesOfItem(atPath: vpk.path)[.size] as? Int) ?? 0
                self.say(L("\(package.name) téléchargé (\(size / 1_000_000) Mo)", "\(package.name) downloaded (\(size / 1_000_000) MB)"))
                self.busyText = L("Envoi de \(package.name) à la Vita...", "Sending \(package.name) to the Vita...")
                try await ftp.upload(vpk, to: "ux0:/data")
                self.busyText = L("Installation de \(package.name) sur la Vita (jusqu'à une minute)...", "Installing \(package.name) on the Vita (up to a minute)...")
                let prom = await ftp.command("PROM ux0:/data/\(package.fileName)", timeout: 300)
                _ = await ftp.command("DELE /ux0:/data/\(package.fileName)")
                if !prom.ok {
                    throw InstallError(L("VitaShell n'a pas pu installer \(package.name) (\(prom.text)).", "VitaShell could not install \(package.name) (\(prom.text))."))
                }
                self.say(L("✔︎ \(package.name) installé (\(package.titleID))", "✔︎ \(package.name) installed (\(package.titleID))"))

                // its stream settings
                if let path = package.configPath {
                    let dir = (path as NSString).deletingLastPathComponent
                    let name = (path as NSString).lastPathComponent
                    let current = await ftp.download(path).flatMap { String(data: $0, encoding: .utf8) } ?? ""
                    var values = self.streamPreset.values
                    values["enable_remote_stream_optimization"] = "2"   // automatic: local or Internet
                    await ftp.makeDirectory("/" + dir)
                    try await ftp.uploadData(Data(IniConfig.update(current, with: values).utf8), name: name, to: dir)
                    self.say(L("Réglages de \(package.name) : \(self.streamPreset.title)", "\(package.name) settings: \(self.streamPreset.title)"))
                }
            }

            // 2. the controller plugin, loaded in each Moonlight build only
            self.busyText = L("Installation du plugin manette pour Moonlight...", "Installing the controller plugin for Moonlight...")
            try await ftp.upload(self.remotePlugin, to: "ur0:/tai")
            self.say(L("\(RemotePlay.pluginName) copié dans ur0:tai", "\(RemotePlay.pluginName) copied to ur0:tai"))
            for package in RemotePlay.packages where chosen.contains(package) || package.titleID == tile {
                let section = "*" + package.titleID
                try await self.editTaiConfig(ftp, already: { text in
                    let lines = text.components(separatedBy: .newlines).map { $0.trimmingCharacters(in: .whitespaces) }
                    var k = lines.firstIndex(where: { $0.uppercased() == section }) ?? lines.count
                    k += 1
                    while k < lines.count && !lines[k].hasPrefix("*") {
                        if lines[k] == RemotePlay.pluginLine { return true }
                        k += 1
                    }
                    return false
                }, change: { RemotePlay.insert(RemotePlay.pluginLine, in: section, text: $0) },
                   what: L("Plugin manette pour \(package.name)", "Controller plugin for \(package.name)"))
            }

            // 3. Sunshine on the Mac: let the box open its ports (UPnP)
            if self.sunshineUPnP {
                try self.configureSunshineUPnP()
            }

            // 4. settings read by the plugin and by AirVita
            let current = await ftp.download("ux0:/data/AirVita/config.txt").flatMap { String(data: $0, encoding: .utf8) } ?? ""
            let text = AirVitaConfig.update(current, with: [
                "remote_pad_host": host,
                "remote_pad_port": String(port),
                "remote_pad": "1",
                "moonlight_titleid": tile,
                // built-in Moonlight client of AirVita
                "stream_fps": self.streamPreset.values["fps"] ?? "60",
                "stream_bitrate_internet": self.streamPreset.values["bitrate"] ?? "3000",
                "stream_bitrate": self.streamPreset == .quality ? "10000" : "8000",
            ])
            await ftp.makeDirectory("/ux0:/data/AirVita")
            try await ftp.uploadData(Data(text.utf8), name: "config.txt", to: "ux0:/data/AirVita")
            self.say(L("Réglages du jeu à distance enregistrés", "Remote play settings saved"))
            self.remoteDone = true
            self.say(L("✔︎ Jeu à distance prêt sur la Vita (redémarre-la pour activer le plugin)", "✔︎ Remote play ready on the Vita (restart it to enable the plugin)"))
        }
    }

    /// upnp = enabled in ~/.config/sunshine/sunshine.conf: Sunshine asks the box
    /// to open its own ports (if the box allows UPnP)
    func configureSunshineUPnP() throws {
        let url = RemotePlay.sunshineConfig
        try FileManager.default.createDirectory(at: url.deletingLastPathComponent(), withIntermediateDirectories: true)
        let current = (try? String(contentsOf: url, encoding: .utf8)) ?? ""
        let updated = IniConfig.update(current, with: ["upnp": "enabled"])
        if updated != current {
            try updated.write(to: url, atomically: true, encoding: .utf8)
            say(L("Sunshine : ouverture automatique des ports activée (upnp = enabled). Redémarre Sunshine pour l'appliquer.", "Sunshine: automatic port opening enabled (upnp = enabled). Restart Sunshine to apply it."))
        } else {
            say(L("Sunshine : ouverture automatique des ports déjà activée", "Sunshine: automatic port opening already enabled"))
        }
    }

    /// "machine localhost login .. password ..", readable by this user only
    func saveSunshineLogin() {
        let user = sunshineUser.trimmingCharacters(in: .whitespaces)
        guard !user.isEmpty, !sunshinePassword.isEmpty,
              !user.contains(" "), !sunshinePassword.contains(" "), !sunshinePassword.contains("\n") else {
            say(L("Identifiant ou mot de passe Sunshine invalide (sans espaces)", "Invalid Sunshine login or password (no spaces)"))
            return
        }
        let url = RemotePlay.sunshineNetrc
        do {
            try FileManager.default.createDirectory(at: url.deletingLastPathComponent(), withIntermediateDirectories: true)
            let text = "machine localhost login \(user) password \(sunshinePassword)\n"
            FileManager.default.createFile(atPath: url.path, contents: Data(text.utf8),
                                           attributes: [.posixPermissions: 0o600])
            try FileManager.default.setAttributes([.posixPermissions: 0o600], ofItemAtPath: url.path)
            sunshinePassword = ""
            sunshineLoginSaved = true
            say(L("✔︎ Identifiant Sunshine enregistré : AirVita s'appairera tout seul à la maison", "✔︎ Sunshine login saved: AirVita will pair by itself at home"))
        } catch {
            say(L("Enregistrement impossible : \(error.localizedDescription)", "Cannot save: \(error.localizedDescription)"))
        }
    }

    func openSunshineDownload() { NSWorkspace.shared.open(RemotePlay.sunshinePage) }

    func openSunshine() {
        let app = ["/Applications/Sunshine.app", NSHomeDirectory() + "/Applications/Sunshine.app"]
            .first { FileManager.default.fileExists(atPath: $0) }
        if let app { NSWorkspace.shared.open(URL(fileURLWithPath: app)) }
        NSWorkspace.shared.open(RemotePlay.sunshineWebUI)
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
        perform(L("Installation de l'agent sur le Mac", "Installing the agent on the Mac")) {
            Lang.writeAgentLanguage(Lang.shared.en)
            let fm = FileManager.default
            guard fm.fileExists(atPath: self.agent.path) else {
                throw InstallError(L("Fichier manquant dans l'application : airvita-agent", "File missing in the application: airvita-agent"))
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
            // virtual controller (optional: AirVita Pad.app, with Apple's Virtual HID authorization)
            let vpadDest = self.agentDir.appendingPathComponent("AirVita Pad.app")
            try? fm.removeItem(at: vpadDest)
            try? fm.removeItem(at: self.agentDir.appendingPathComponent("airvita-vpad"))   // before 1.09
            if fm.fileExists(atPath: self.virtualPad.path) {
                try fm.copyItem(at: self.virtualPad, to: vpadDest)
                _ = await runProcess("/usr/bin/xattr", ["-dr", "com.apple.quarantine", vpadDest.path])
            }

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
                self.say(L("launchctl : \(boot.output.trimmingCharacters(in: .whitespacesAndNewlines))", "launchctl: \(boot.output.trimmingCharacters(in: .whitespacesAndNewlines))"))
            }
            try await Task.sleep(nanoseconds: 1_000_000_000)
            await self.refreshAgentState()
            if !self.agentRunning {
                throw InstallError(L("L'agent ne démarre pas. Journal : ~/Library/Logs/airvita-agent.log", "The agent does not start. Log: ~/Library/Logs/airvita-agent.log"))
            }
            self.macDone = true
            self.say(L("✔︎ Agent installé et démarré", "✔︎ Agent installed and started"))
        }
    }

    func uninstallFromMac() {
        perform(L("Désinstallation de l'agent", "Removing the agent")) {
            _ = await runProcess("/bin/launchctl", ["bootout", "\(self.guiDomain)/com.airvita.agent"])
            try? FileManager.default.removeItem(at: self.plistURL)
            try? FileManager.default.removeItem(at: self.agentDir.appendingPathComponent("airvita-agent"))
            try? FileManager.default.removeItem(at: self.agentDir.appendingPathComponent("airvita-vpad"))
            try? FileManager.default.removeItem(at: self.agentDir.appendingPathComponent("AirVita Pad.app"))
            await self.refreshAgentState()
            self.macDone = false
            self.say(L("Agent désinstallé (apps.txt et autorisations gardés)", "Agent removed (apps.txt and approvals kept)"))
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

    var appsFile: URL { agentDir.appendingPathComponent("apps.txt") }
    var tokensFile: URL { agentDir.appendingPathComponent("tokens.txt") }

    /// tokens.txt: "<key, 32 hex> <vita name> (<ip>)", one line per Vita allowed by the agent
    func loadApprovedVitas() {
        guard let text = try? String(contentsOf: tokensFile, encoding: .utf8) else {
            approvedVitas = []
            return
        }
        approvedVitas = text.components(separatedBy: .newlines).compactMap { ApprovedVita(line: $0) }
    }

    /// The agent and the Mac's virtual controller read tokens.txt each time: removal is immediate.
    func removeApprovedVita(_ vita: ApprovedVita) {
        guard let text = try? String(contentsOf: tokensFile, encoding: .utf8) else { return }
        let kept = text.components(separatedBy: .newlines).filter { line in
            !line.isEmpty && ApprovedVita(line: line)?.key.lowercased() != vita.key.lowercased()
        }
        do {
            try (kept.joined(separator: "\n") + (kept.isEmpty ? "" : "\n")).write(to: tokensFile, atomically: true, encoding: .utf8)
            try FileManager.default.setAttributes([.posixPermissions: 0o600], ofItemAtPath: tokensFile.path)
            say(L("« \(vita.name) » n'est plus autorisée sur ce Mac.", "\"\(vita.name)\" is no longer allowed on this Mac."))
        } catch {
            say(L("tokens.txt : \(error.localizedDescription)", "tokens.txt: \(error.localizedDescription)"))
        }
        loadApprovedVitas()
    }

    func icon(for path: String) -> NSImage {
        if let cached = iconCache[path] { return cached }
        let image = NSWorkspace.shared.icon(forFile: path)
        iconCache[path] = image
        return image
    }

    /// Reads apps.txt: "path|name", "/path/App.app" or "Name" lines.
    func loadFavorites() {
        guard let text = try? String(contentsOf: appsFile, encoding: .utf8) else {
            favorites = []
            return
        }
        var result: [MacApp] = []
        for raw in text.components(separatedBy: .newlines) {
            let line = raw.trimmingCharacters(in: .whitespaces)
            if line.isEmpty || line.hasPrefix("#") { continue }
            let parts = line.split(separator: "|", maxSplits: 1).map { $0.trimmingCharacters(in: .whitespaces) }
            var target = parts[0]
            if target.hasPrefix("/") {
                let name = parts.count > 1 && !parts[1].isEmpty ? parts[1]
                    : URL(fileURLWithPath: target).deletingPathExtension().lastPathComponent
                result.append(MacApp(path: target, name: name))
            } else {
                // old style: an application name, found among the installed ones
                if target.hasSuffix(".app") { target = String(target.dropLast(4)) }
                if let app = installedApps.first(where: {
                    URL(fileURLWithPath: $0.path).deletingPathExtension().lastPathComponent == target || $0.name == target
                }) {
                    result.append(app)
                }
            }
        }
        favorites = Array(result.prefix(InstallerModel.maxFavorites))
    }

    func openAppPicker() {
        showAppPicker = true
        if installedApps.isEmpty {
            Task {
                let found = await withCheckedContinuation { (cont: CheckedContinuation<[MacApp], Never>) in
                    DispatchQueue.global(qos: .userInitiated).async { cont.resume(returning: AppCatalog.find()) }
                }
                installedApps = found
                loadFavorites()
            }
        } else {
            loadFavorites()
        }
    }

    func saveFavorites(_ paths: Set<String>) {
        var byPath: [String: MacApp] = [:]
        for app in favorites + installedApps { byPath[app.path] = app }
        let chosen = paths.compactMap { byPath[$0] }
            .sorted { $0.name.localizedCaseInsensitiveCompare($1.name) == .orderedAscending }
        var text = L("# Applications que la PS Vita peut ouvrir et fermer (choisies avec l'assistant AirVita).\n", "# Applications the PS Vita can open and quit (chosen with the AirVita installer).\n")
        text += L("# Une par ligne : chemin|nom affiché sur la Vita. \(InstallerModel.maxFavorites) au maximum.\n", "# One per line: path|name shown on the Vita. \(InstallerModel.maxFavorites) at most.\n")
        for app in chosen.prefix(InstallerModel.maxFavorites) { text += "\(app.path)|\(app.name)\n" }
        do {
            try FileManager.default.createDirectory(at: agentDir, withIntermediateDirectories: true)
            try text.write(to: appsFile, atomically: true, encoding: .utf8)
            favorites = Array(chosen.prefix(InstallerModel.maxFavorites))
            say(L("\(favorites.count) application(s) favorite(s) enregistrée(s)", "\(favorites.count) favorite application(s) saved"))
        } catch {
            errorText = L("Impossible d'enregistrer la liste : \(error.localizedDescription)", "Cannot save the list: \(error.localizedDescription)")
        }
    }
}

// MARK: - Views

struct ContentView: View {
    @EnvironmentObject var model: InstallerModel
    @ObservedObject private var lang = Lang.shared
    @State private var showLog = false

    var body: some View {
        content.id(lang.code)   /* rebuild every text when the language changes */
    }

    var content: some View {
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
            Picker("", selection: $lang.en) {
                Text("Français").tag(false)
                Text("English").tag(true)
            }
            .pickerStyle(.segmented)
            .labelsHidden()
            .help(L("Langue de l'assistant, d'AirVita et de l'agent", "Language of the installer, AirVita and the agent"))
        }
        .padding(16)
        .frame(width: 190)
    }

    func done(_ s: Step) -> Bool {
        switch s {
        case .vita: return model.vitaDone
        case .mac: return model.macDone
        case .remote: return model.remoteDone
        case .pad: return model.padDone
        default: return false
        }
    }

    @ViewBuilder var page: some View {
        switch model.step {
        case .welcome: WelcomePage()
        case .vita: VitaPage()
        case .mac: MacPage()
        case .settings: SettingsPage()
        case .pad: PadPage()
        case .remote: RemotePage()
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
            DisclosureGroup(L("Détails", "Details"), isExpanded: $showLog) {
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
        Button(L("Continuer", "Continue")) { model.step = to }
            .keyboardShortcut(.defaultAction)
            .disabled(model.busy)
    }
}

struct WelcomePage: View {
    var body: some View {
        LT("Bienvenue !", "Welcome!").font(.largeTitle.bold())
        LT("Cet assistant installe AirVita : ta PS Vita devient un écran pour ton Mac (recopie d'écran AirPlay, avec le son) et une manette pour tes jeux.", "This installer sets up AirVita: your PS Vita becomes a screen for your Mac (AirPlay screen mirroring, with sound) and a controller for your games.")
            .fixedSize(horizontal: false, vertical: true)
        GroupBox(L("Il te faut", "You need")) {
            VStack(alignment: .leading, spacing: 6) {
                Label(L("Une PS Vita avec HENkaku ou Enso (firmware 3.60 à 3.74) et VitaShell", "A PS Vita with HENkaku or Enso (firmware 3.60 to 3.74) and VitaShell"), systemImage: "gamecontroller")
                Label(L("La Vita et le Mac sur le même réseau Wi-Fi", "The Vita and the Mac on the same Wi-Fi network"), systemImage: "wifi")
                Label(L("Environ 5 minutes", "About 5 minutes"), systemImage: "clock")
            }
            .frame(maxWidth: .infinity, alignment: .leading)
            .padding(4)
        }
        LT("Rien n'est effacé sur ta Vita : une copie de sauvegarde de sa configuration est gardée.", "Nothing is erased on your Vita: a backup of its configuration is kept.")
            .foregroundColor(.secondary)
        NextButton(to: .vita)
    }
}

struct VitaPage: View {
    @EnvironmentObject var model: InstallerModel

    var body: some View {
        LT("Installer sur la PS Vita", "Install on the PS Vita").font(.largeTitle.bold())
        GroupBox(L("1. Sur la Vita", "1. On the Vita")) {
            VStack(alignment: .leading, spacing: 6) {
                LT("• Ouvre **VitaShell**.", "• Open **VitaShell**.")
                LT("• Appuie sur **SELECT** : une fenêtre « FTP » s'affiche avec une adresse (par exemple 192.168.1.23:1337).", "• Press **SELECT**: an \"FTP\" window shows an address (for example 192.168.1.23:1337).")
                LT("• Laisse cette fenêtre ouverte pendant l'installation, et la Vita allumée.", "• Leave this window open during the installation, and the Vita on.")
            }
            .frame(maxWidth: .infinity, alignment: .leading)
            .padding(4)
        }
        GroupBox(L("2. Trouver la Vita", "2. Find the Vita")) {
            VStack(alignment: .leading, spacing: 10) {
                HStack {
                    Button(L("Rechercher automatiquement", "Search automatically")) { model.scan() }
                        .disabled(model.busy)
                    if let p = model.scanProgress {
                        ProgressView(value: p).frame(width: 140)
                    }
                }
                HStack {
                    LT("ou adresse affichée par VitaShell :", "or address shown by VitaShell:")
                    TextField("192.168.1.23", text: $model.vitaIP)
                        .textFieldStyle(.roundedBorder)
                        .frame(width: 150)
                        .onSubmit { Task { await model.checkVita() } }
                    Button(L("Tester", "Test")) { Task { await model.checkVita() } }
                        .disabled(model.busy || model.vitaIP.isEmpty)
                    if let ok = model.vitaReachable {
                        Image(systemName: ok ? "checkmark.circle.fill" : "xmark.circle.fill")
                            .foregroundColor(ok ? .green : .red)
                    }
                }
                if model.foundVitas.count > 1 {
                    Picker(L("Plusieurs Vita trouvées :", "Several Vitas found:"), selection: $model.vitaIP) {
                        ForEach(model.foundVitas, id: \.self) { Text($0).tag($0) }
                    }
                    .frame(width: 320)
                }
            }
            .frame(maxWidth: .infinity, alignment: .leading)
            .padding(4)
        }
        GroupBox(L("3. Installer", "3. Install")) {
            VStack(alignment: .leading, spacing: 10) {
                (model.virtualPadAvailable
                    ? LT("La manette passe par le Mac lui-même (manette virtuelle) ou par l'adaptateur Wi-Fi AirVita Pad (étape « Manette Wi-Fi »). Si l'ancien plugin manette Bluetooth est sur la Vita, il est retiré.", "The controller goes through the Mac itself (virtual controller) or the AirVita Pad Wi-Fi adapter (\"Wi-Fi controller\" step). If the old Bluetooth controller plugin is on the Vita, it is removed.")
                    : LT("La manette passe par l'adaptateur Wi-Fi AirVita Pad (étape « Manette Wi-Fi »). Si l'ancien plugin manette Bluetooth est sur la Vita, il est retiré.", "The controller goes through the AirVita Pad Wi-Fi adapter (\"Wi-Fi controller\" step). If the old Bluetooth controller plugin is on the Vita, it is removed."))
                    .font(.caption).foregroundColor(.secondary)
                    .fixedSize(horizontal: false, vertical: true)
                Button(model.vitaDone ? L("Réinstaller sur la Vita", "Reinstall on the Vita") : L("Installer sur la Vita", "Install on the Vita")) { model.installOnVita() }
                    .disabled(model.busy || model.vitaIP.isEmpty)
                    .controlSize(.large)
            }
            .frame(maxWidth: .infinity, alignment: .leading)
            .padding(4)
        }
        if model.vitaDone {
            Label(L("C'est installé. Ne redémarre pas encore la Vita, termine d'abord l'étape Mac.", "It is installed. Do not restart the Vita yet, finish the Mac step first."), systemImage: "checkmark.circle.fill")
                .foregroundColor(.green)
            NextButton(to: .mac)
        }
    }
}

/// A Vita allowed by the agent (a line of tokens.txt). The key stays on disk:
/// only its pairing code is shown, the one the Vita and the Mac showed when pairing.
struct ApprovedVita: Identifiable {
    let key: String
    let name: String
    let ip: String
    var id: String { key }

    init?(line: String) {
        let t = line.trimmingCharacters(in: .whitespaces)
        guard t.count >= 32, !t.hasPrefix("#") else { return nil }
        let k = String(t.prefix(32))
        guard k.allSatisfy({ $0.isHexDigit }) else { return nil }
        key = k
        var rest = t.dropFirst(32).trimmingCharacters(in: .whitespaces)
        var address = ""
        if rest.hasSuffix(")"), let open = rest.range(of: " (", options: .backwards) {
            address = String(rest[open.upperBound..<rest.index(before: rest.endIndex)])
            rest = String(rest[..<open.lowerBound])
        }
        name = rest.isEmpty ? "PS Vita" : rest
        ip = address
    }

    /// same as common/avsec.c: SHA-256("AirVita-code" | key)[0..4] mod 1000000
    var pairingCode: String {
        var bytes = [UInt8]()
        var i = key.startIndex
        while i < key.endIndex {
            let j = key.index(i, offsetBy: 2)
            bytes.append(UInt8(key[i..<j], radix: 16) ?? 0)
            i = j
        }
        let digest = Array(SHA256.hash(data: Array("AirVita-code".utf8) + bytes))
        let v = (UInt32(digest[0]) << 24 | UInt32(digest[1]) << 16 | UInt32(digest[2]) << 8 | UInt32(digest[3])) % 1_000_000
        return String(format: "%03u %03u", v / 1000, v % 1000)
    }
}

struct ApprovedVitasBox: View {
    @EnvironmentObject var model: InstallerModel
    @State private var toRemove: ApprovedVita?

    var body: some View {
        GroupBox(L("Vitas autorisées", "Allowed Vitas")) {
            VStack(alignment: .leading, spacing: 8) {
                LT("Les PS Vita qui peuvent piloter ce Mac et s'en servir de manette. Retire celles que tu ne reconnais pas : elles devront être autorisées de nouveau, avec le code affiché sur les deux écrans.", "The PS Vitas that can control this Mac and use it as a controller. Remove the ones you do not recognize: they will have to be allowed again, with the code shown on both screens.")
                    .font(.caption).foregroundColor(.secondary)
                    .fixedSize(horizontal: false, vertical: true)
                if model.approvedVitas.isEmpty {
                    LT("Aucune Vita autorisée pour l'instant.", "No Vita allowed yet.").font(.caption).foregroundColor(.secondary)
                }
                ForEach(model.approvedVitas) { vita in
                    HStack {
                        Image(systemName: "gamecontroller")
                        VStack(alignment: .leading, spacing: 1) {
                            Text(vita.name).bold()
                            Text(L("code \(vita.pairingCode)", "code \(vita.pairingCode)") + (vita.ip.isEmpty ? "" : " · \(vita.ip)"))
                                .font(.caption).foregroundColor(.secondary)
                        }
                        Spacer()
                        Button(L("Retirer", "Remove")) { toRemove = vita }
                    }
                }
                HStack {
                    Spacer()
                    Button(L("Actualiser", "Refresh")) { model.loadApprovedVitas() }
                }
                LT("L'adaptateur ESP32 garde sa propre Vita : pour qu'il l'oublie, maintiens le bouton BOOT 3 s.", "The ESP32 adapter keeps its own Vita: to make it forget it, hold the BOOT button 3 s.")
                    .font(.caption).foregroundColor(.secondary)
                    .fixedSize(horizontal: false, vertical: true)
            }
            .frame(maxWidth: .infinity, alignment: .leading)
            .padding(4)
        }
        .onAppear { model.loadApprovedVitas() }
        .confirmationDialog(L("Retirer « \(toRemove?.name ?? "") » ?", "Remove \"\(toRemove?.name ?? "")\"?"),
                            isPresented: Binding(get: { toRemove != nil }, set: { if !$0 { toRemove = nil } })) {
            Button(L("Retirer", "Remove"), role: .destructive) {
                if let v = toRemove { model.removeApprovedVita(v) }
                toRemove = nil
            }
            Button(L("Annuler", "Cancel"), role: .cancel) { toRemove = nil }
        } message: {
            LT("Cette Vita ne pourra plus piloter ce Mac ni s'en servir de manette, jusqu'à une nouvelle autorisation.", "This Vita will no longer control this Mac or use it as a controller, until it is allowed again.")
        }
    }
}

struct MacPage: View {
    @EnvironmentObject var model: InstallerModel

    var body: some View {
        LT("Installer sur le Mac", "Install on the Mac").font(.largeTitle.bold())
        LT("Un petit programme, l'agent AirVita, tourne discrètement sur le Mac. Il permet à la Vita de lancer la recopie d'écran, d'ouvrir et de fermer des applications, et de les mettre en plein écran.", "A small program, the AirVita agent, runs quietly on the Mac. It lets the Vita start screen mirroring, open and quit applications, and put them full screen.")
            .fixedSize(horizontal: false, vertical: true)
        GroupBox(L("1. Installer l'agent", "1. Install the agent")) {
            VStack(alignment: .leading, spacing: 10) {
                HStack {
                    Button(model.macDone ? L("Réinstaller l'agent", "Reinstall the agent") : L("Installer l'agent", "Install the agent")) { model.installOnMac() }
                        .disabled(model.busy)
                        .controlSize(.large)
                    Image(systemName: model.agentRunning ? "checkmark.circle.fill" : "circle.dashed")
                        .foregroundColor(model.agentRunning ? .green : .secondary)
                    Text(model.agentRunning ? L("L'agent tourne", "The agent is running") : L("Pas encore installé", "Not installed yet"))
                        .foregroundColor(.secondary)
                }
            }
            .frame(maxWidth: .infinity, alignment: .leading)
            .padding(4)
        }
        GroupBox(L("2. Autoriser l'agent", "2. Allow the agent")) {
            VStack(alignment: .leading, spacing: 8) {
                LT("macOS demande ton accord pour que l'agent puisse piloter les fenêtres et la recopie d'écran.", "macOS asks for your permission so the agent can control windows and screen mirroring.")
                    .fixedSize(horizontal: false, vertical: true)
                LT("• Clique sur le bouton ci-dessous, puis sur **+**, et choisis **airvita-agent** (bouton « Afficher dans le Finder » pour le trouver). Active l'interrupteur.", "• Click the button below, then **+**, and choose **airvita-agent** (\"Show in Finder\" button to find it). Turn the switch on.")
                    .fixedSize(horizontal: false, vertical: true)
                HStack {
                    Button(L("Ouvrir Confidentialité > Accessibilité", "Open Privacy > Accessibility")) { model.openAccessibilitySettings() }
                    Button(L("Afficher l'agent dans le Finder", "Show the agent in the Finder")) { model.revealAgentInFinder() }
                        .disabled(!model.macDone)
                }
                LT("La première fois que la Vita se connecte, le Mac affiche aussi une fenêtre « AirVita » avec un code : clique sur Autoriser seulement si la Vita affiche le même code.", "The first time the Vita connects, the Mac also shows an \"AirVita\" window with a code: click Allow only if the Vita shows the same code.")
                    .font(.caption).foregroundColor(.secondary)
                    .fixedSize(horizontal: false, vertical: true)
            }
            .frame(maxWidth: .infinity, alignment: .leading)
            .padding(4)
        }
        ApprovedVitasBox()
        GroupBox(L("Applications favorites", "Favorite applications")) {
            VStack(alignment: .leading, spacing: 10) {
                HStack {
                    LT("Les applications que la Vita peut ouvrir en un toucher.", "The applications the Vita can open with one touch.")
                    Spacer()
                    Button(L("Choisir les applications…", "Choose the applications…")) { model.openAppPicker() }
                }
                if model.favorites.isEmpty {
                    LT("Aucune application choisie pour l'instant.", "No application chosen yet.").font(.caption).foregroundColor(.secondary)
                } else {
                    ScrollView(.horizontal, showsIndicators: false) {
                        HStack(spacing: 10) {
                            ForEach(model.favorites) { app in
                                VStack(spacing: 2) {
                                    Image(nsImage: model.icon(for: app.path)).resizable().frame(width: 36, height: 36)
                                    Text(app.name).font(.caption2).lineLimit(1).frame(width: 64)
                                }
                            }
                        }
                    }
                }
            }
            .padding(4)
        }
        .onAppear { model.loadFavorites() }
        .sheet(isPresented: $model.showAppPicker) {
            AppPickerView().environmentObject(model)
        }
        HStack {
            if model.macDone { NextButton(to: .settings) }
            Spacer()
            Button(L("Désinstaller l'agent", "Remove the agent")) { model.uninstallFromMac() }
                .disabled(model.busy || !model.macDone)
        }
    }
}

struct AppTile: View {
    let app: MacApp
    let icon: NSImage
    let selected: Bool

    var body: some View {
        VStack(spacing: 6) {
            ZStack(alignment: .topTrailing) {
                Image(nsImage: icon).resizable().frame(width: 56, height: 56)
                if selected {
                    Image(systemName: "checkmark.circle.fill")
                        .font(.system(size: 20))
                        .foregroundColor(.accentColor)
                        .background(Circle().fill(Color.white))
                        .offset(x: 8, y: -6)
                }
            }
            Text(app.name)
                .font(.caption)
                .lineLimit(2)
                .multilineTextAlignment(.center)
                .frame(height: 30, alignment: .top)
        }
        .frame(width: 100, height: 104)
        .padding(4)
        .background(RoundedRectangle(cornerRadius: 10).fill(selected ? Color.accentColor.opacity(0.18) : Color.clear))
        .overlay(RoundedRectangle(cornerRadius: 10).stroke(selected ? Color.accentColor : Color.clear, lineWidth: 2))
        .contentShape(Rectangle())
    }
}

struct AppPickerView: View {
    @EnvironmentObject var model: InstallerModel
    @Environment(\.dismiss) private var dismiss
    @State private var search = ""
    @State private var selection: Set<String> = []
    @State private var loadedSelection = false

    private let columns = [GridItem(.adaptive(minimum: 104, maximum: 120), spacing: 10)]

    var filtered: [MacApp] {
        search.isEmpty ? model.installedApps
            : model.installedApps.filter { $0.name.localizedCaseInsensitiveContains(search) }
    }

    var body: some View {
        VStack(alignment: .leading, spacing: 12) {
            LT("Applications que la Vita peut ouvrir", "Applications the Vita can open").font(.title2.bold())
            LT("Clique sur les applications à afficher sur la Vita (\(InstallerModel.maxFavorites) au maximum). Clique à nouveau pour les retirer.", "Click the applications to show on the Vita (\(InstallerModel.maxFavorites) at most). Click again to remove them.")
                .foregroundColor(.secondary)
            HStack {
                TextField(L("Rechercher", "Search"), text: $search)
                    .textFieldStyle(.roundedBorder)
                    .frame(width: 240)
                Spacer()
                LT("\(selection.count) / \(InstallerModel.maxFavorites) choisies", "\(selection.count) / \(InstallerModel.maxFavorites) chosen")
                    .foregroundColor(selection.count >= InstallerModel.maxFavorites ? .orange : .secondary)
            }
            if model.installedApps.isEmpty {
                ProgressView(L("Recherche des applications installées…", "Looking for installed applications…"))
                    .frame(maxWidth: .infinity, maxHeight: .infinity)
            } else {
                ScrollView {
                    LazyVGrid(columns: columns, spacing: 12) {
                        ForEach(filtered) { app in
                            AppTile(app: app, icon: model.icon(for: app.path), selected: selection.contains(app.path))
                                .onTapGesture { toggle(app) }
                                .help(app.path)
                        }
                    }
                    .padding(4)
                }
            }
            HStack {
                Button(L("Tout retirer", "Remove all")) { selection.removeAll() }
                    .disabled(selection.isEmpty)
                Spacer()
                Button(L("Annuler", "Cancel")) { dismiss() }
                    .keyboardShortcut(.cancelAction)
                Button(L("Enregistrer", "Save")) {
                    model.saveFavorites(selection)
                    dismiss()
                }
                .keyboardShortcut(.defaultAction)
            }
        }
        .padding(20)
        .frame(width: 740, height: 580)
        .onAppear { syncSelection() }
        .onChange(of: model.favorites) { _ in syncSelection() }
    }

    /// start from the saved list (once it has been read)
    private func syncSelection() {
        if !loadedSelection && !model.installedApps.isEmpty {
            selection = Set(model.favorites.map { $0.path })
            loadedSelection = true
        }
    }

    private func toggle(_ app: MacApp) {
        if selection.contains(app.path) {
            selection.remove(app.path)
        } else if selection.count < InstallerModel.maxFavorites {
            selection.insert(app.path)
        } else {
            NSSound.beep()
        }
    }
}

struct SettingsPage: View {
    @EnvironmentObject var model: InstallerModel

    var body: some View {
        LT("Réglages", "Settings").font(.largeTitle.bold())
        Form {
            TextField(L("Nom de l'écran sur le Mac", "Screen name on the Mac"), text: $model.screenName)
            Toggle(L("Jouer le son du Mac sur la Vita", "Play the Mac's sound on the Vita"), isOn: $model.sound)
            Toggle(L("Lancer la recopie automatiquement à l'ouverture d'AirVita", "Start mirroring automatically when AirVita opens"), isOn: $model.autoMirror)
        }
        .frame(maxWidth: 520)
        LT("Ces réglages sont envoyés à la Vita pendant l'installation. Pour les changer plus tard, ouvre VitaShell, appuie sur SELECT, puis :", "These settings are sent to the Vita during the installation. To change them later, open VitaShell, press SELECT, then:")
            .foregroundColor(.secondary)
            .fixedSize(horizontal: false, vertical: true)
        HStack {
            Button(L("Envoyer les réglages à la Vita", "Send the settings to the Vita")) { model.saveSettingsOnly() }
                .disabled(model.busy || model.vitaIP.isEmpty)
            NextButton(to: .pad)
        }
    }
}

struct PadPage: View {
    @EnvironmentObject var model: InstallerModel
    @State private var showPassword = false

    var body: some View {
        LT("Adaptateur AirVita Pad", "AirVita Pad adapter").font(.largeTitle.bold())
        LT("Une petite carte **ESP32-S3** branchée au Mac par une seule prise USB. Pour le Mac, c'est à la fois une **manette PS4 filaire** et une **carte réseau**. La carte a son **propre Wi-Fi** : en déplacement, sans box, la Vita s'y connecte et la recopie comme la manette passent par la carte. À la maison, la carte rejoint aussi ta box. L'assistant écrit le programme et les réglages Wi-Fi dans la carte : rien d'autre à installer.", "A small **ESP32-S3** board plugged into the Mac by a single USB port. For the Mac it is both a **wired PS4 controller** and a **network card**. The board has its **own Wi-Fi**: when travelling, with no router, the Vita joins it and both mirroring and the controller go through the board. At home, the board also joins your router. The installer writes the firmware and the Wi-Fi settings into the board: nothing else to install.")
            .fixedSize(horizontal: false, vertical: true)
        Link(L("Carte testée : ESP32-S3 Mini (où l'acheter)", "Tested board: ESP32-S3 Mini (where to buy it)"),
             destination: URL(string: "https://amzn.eu/d/0eFrbOGb")!)
        if model.virtualPadAvailable {
            Label { LT("**Pas d'adaptateur ? Cette étape est facultative.** Le Mac sert lui-même de manette PS4 (manette virtuelle autorisée par Apple) dès que l'agent est installé : la Vita le trouve tout seul, sous le nom « <ton Mac> (Mac) ». L'adaptateur reste utile pour le mode sans box et, s'il est branché, c'est lui qui prend le relais.", "**No adapter? This step is optional.** The Mac itself acts as a PS4 controller (virtual controller authorized by Apple) once the agent is installed: the Vita finds it by itself, as \"<your Mac> (Mac)\". The adapter is still useful for the no-router mode and, when it is plugged in, it takes over.") } icon: { Image(systemName: "gamecontroller") }
                .foregroundColor(.green)
                .fixedSize(horizontal: false, vertical: true)
        }

        if !model.padFirmwareAvailable {
            Label(L("Cette version de l'assistant ne contient pas le programme de l'adaptateur. Recompile-la avec make_release.sh.", "This version of the installer does not contain the adapter firmware. Rebuild it with make_release.sh."),
                  systemImage: "exclamationmark.triangle")
                .foregroundColor(.orange)
                .fixedSize(horizontal: false, vertical: true)
        }

        GroupBox(L("1. Brancher la carte au Mac", "1. Plug the board into the Mac")) {
            VStack(alignment: .leading, spacing: 8) {
                LT("Pour la programmer : maintiens **BOOT** en branchant la carte, puis relâche (ESP32-S3-DevKitC à deux prises : prise **UART**/COM, sans BOOT). Après la programmation, débranche-la et rebranche-la par sa prise **USB**, sans toucher BOOT.", "To program it: hold **BOOT** while plugging the board in, then release (two-port ESP32-S3-DevKitC: **UART**/COM port, no BOOT). After programming, unplug it and plug it in again by its **USB** port, without touching BOOT.")
                    .fixedSize(horizontal: false, vertical: true)
                HStack {
                    Picker(L("Port :", "Port:"), selection: $model.padPort) {
                        if model.padPorts.isEmpty { LT("aucune carte trouvée", "no board found").tag("") }
                        ForEach(model.padPorts, id: \.self) { Text($0.replacingOccurrences(of: "/dev/cu.", with: "")).tag($0) }
                    }
                    .frame(maxWidth: 360)
                    Button(L("Actualiser", "Refresh")) { model.refreshPadPorts() }
                }
            }
            .frame(maxWidth: .infinity, alignment: .leading)
            .padding(4)
        }

        GroupBox(L("2. Wi-Fi de la box (2,4 GHz, le même que la Vita) — facultatif", "2. Router Wi-Fi (2.4 GHz, the same as the Vita) — optional")) {
            VStack(alignment: .leading, spacing: 8) {
                HStack {
                    LT("Réseaux autour du Mac", "Networks around the Mac").bold()
                    Spacer()
                    if model.wifiScanning { ProgressView().controlSize(.small) }
                    Button(L("Rechercher", "Search")) { model.scanWifi() }
                        .disabled(model.wifiScanning)
                }
                if !model.wifiNetworks.isEmpty {
                    ScrollView {
                        VStack(spacing: 2) {
                            ForEach(model.wifiNetworks.prefix(12)) { net in
                                WifiRow(net: net, selected: net.ssid == model.padSSID) {
                                    if model.padSSID != net.ssid { model.padPassword = "" }
                                    model.padSSID = net.ssid
                                }
                            }
                        }
                    }
                    .frame(maxHeight: 170)
                }
                if let msg = model.wifiMessage {
                    Text(msg).font(.caption).foregroundColor(.orange)
                        .fixedSize(horizontal: false, vertical: true)
                }
                HStack {
                    TextField(L("nom du Wi-Fi", "Wi-Fi name"), text: $model.padSSID)
                        .textFieldStyle(.roundedBorder).frame(width: 220)
                    HStack(spacing: 4) {
                        if showPassword {
                            TextField(L("mot de passe", "password"), text: $model.padPassword)
                                .textFieldStyle(.roundedBorder)
                        } else {
                            SecureField(L("mot de passe", "password"), text: $model.padPassword)
                                .textFieldStyle(.roundedBorder)
                        }
                        Button { showPassword.toggle() } label: {
                            Image(systemName: showPassword ? "eye.slash" : "eye")
                        }
                        .buttonStyle(.borderless)
                        .help(showPassword ? L("Masquer le mot de passe", "Hide the password") : L("Afficher le mot de passe en clair", "Show the password"))
                    }
                    .frame(width: 250)
                    Button(L("Mot de passe du Mac", "Mac's password")) { model.fillWifiPassword() }
                        .help(L("Reprend le mot de passe enregistré sur ce Mac pour ce Wi-Fi (macOS demande ton mot de passe de session)", "Takes the password saved on this Mac for this Wi-Fi (macOS asks for your login password)"))
                        .disabled(model.busy || model.padSSID.isEmpty)
                }
                if let net = model.wifiNetworks.first(where: { $0.ssid == model.padSSID }), !net.has24GHz {
                    Label(L("« \(net.ssid) » n'est visible qu'en 5 GHz : la carte (comme la Vita) ne s'y connectera pas. Choisis le réseau 2,4 GHz de la box.", "\"\(net.ssid)\" is only visible on 5 GHz: the board (like the Vita) will not connect to it. Choose the router's 2.4 GHz network."),
                          systemImage: "exclamationmark.triangle")
                        .font(.caption).foregroundColor(.orange)
                        .fixedSize(horizontal: false, vertical: true)
                }
                HStack {
                    LT("Nom affiché sur la Vita :", "Name shown on the Vita:")
                    TextField("AirVita Pad", text: $model.padName)
                        .textFieldStyle(.roundedBorder).frame(width: 200)
                }
                Toggle(L("Réseau sans mot de passe", "Network without a password"), isOn: $model.padOpenNetwork)
                    .font(.caption)
                LT("Le mot de passe de la box est écrit dans la carte ; l'assistant ne l'enregistre pas sur le Mac. Laisse le nom vide pour n'utiliser que le Wi-Fi de la carte.", "The router's password is written into the board; the installer does not save it on the Mac. Leave the name empty to use the board's own Wi-Fi only.")
                    .font(.caption).foregroundColor(.secondary)
                    .fixedSize(horizontal: false, vertical: true)
            }
            .frame(maxWidth: .infinity, alignment: .leading)
            .padding(4)
        }

        GroupBox(L("3. Wi-Fi de la carte (en déplacement, sans box)", "3. The board's own Wi-Fi (travelling, no router)")) {
            VStack(alignment: .leading, spacing: 8) {
                HStack {
                    TextField("AirVita-Pad", text: $model.padAPSSID)
                        .textFieldStyle(.roundedBorder).frame(width: 220)
                    TextField(L("mot de passe", "password"), text: $model.padAPPassword)
                        .textFieldStyle(.roundedBorder).frame(width: 220)
                    Button(L("Nouveau", "New")) { model.padAPPassword = PadFlasher.newAPPassword() }
                        .help(L("Tire un autre mot de passe", "Draws another password"))
                }
                LT("À taper une seule fois sur la Vita (Paramètres > Réseau > Paramètres Wi-Fi). Ensuite, dans AirVita, la barre Wi-Fi sous le titre fait passer la Vita de la box à ce Wi-Fi. La carte distribue elle-même les adresses : laisse le **Partage Internet** du Mac désactivé pour elle.", "Type it only once on the Vita (Settings > Network > Wi-Fi Settings). Then, in AirVita, the Wi-Fi bar under the title moves the Vita between the router and this Wi-Fi. The board hands out the addresses itself: leave the Mac's **Internet Sharing** off for it.")
                    .font(.caption).foregroundColor(.secondary)
                    .fixedSize(horizontal: false, vertical: true)
            }
            .frame(maxWidth: .infinity, alignment: .leading)
            .padding(4)
        }

        HStack(spacing: 12) {
            Button(L("Programmer l'adaptateur", "Program the adapter")) { model.flashPad(full: true) }
                .controlSize(.large)
                .disabled(model.busy || !model.padFirmwareAvailable)
            Button(L("Changer seulement les réglages Wi-Fi", "Change the Wi-Fi settings only")) { model.flashPad(full: false) }
                .disabled(model.busy || !model.padFirmwareAvailable)
            if let p = model.padProgress {
                ProgressView(value: p).frame(width: 160)
            }
        }

        GroupBox(L("4. Ensuite", "4. Then")) {
            VStack(alignment: .leading, spacing: 6) {
                LT("1. Débranche la carte et rebranche-la par sa prise **USB**, sans toucher BOOT. Le Mac voit une manette « Wireless Controller » et une carte réseau « AirVita network ».", "1. Unplug the board and plug it in again by its **USB** port, without touching BOOT. The Mac sees a \"Wireless Controller\" and an \"AirVita network\" network card.")
                LT("2. Sur la Vita, la manette passe en Wi-Fi (l'assistant le règle si la Vita est joignable) ; AirVita trouve la carte tout seul, sur la box comme sur le Wi-Fi de la carte.", "2. On the Vita, the controller switches to Wi-Fi (the installer sets it if the Vita can be reached); AirVita finds the board by itself, on the router as on the board's Wi-Fi.")
                LT("Voyant : vert = la Vita joue · bleu = prête · violet = pas reconnue par le Mac · rouge clignotant lent = box introuvable (nom, 5 GHz seulement) · rouge clignotant rapide = mot de passe de la box refusé (le rouge ne s'affiche pas quand un appareil est sur le Wi-Fi de la carte).", "LED: green = the Vita is playing · blue = ready · purple = not seen by the Mac · slow red blink = router not found (name, 5 GHz only) · fast red blink = router password refused (no red while a device is on the board's Wi-Fi).")
                    .font(.caption).foregroundColor(.secondary)
                    .fixedSize(horizontal: false, vertical: true)
                LT("Rouge clignotant rapide alors que le mot de passe est bon, avec une box Wi-Fi 7 (Freebox Ultra…) : désactive le Wi-Fi 7 (802.11be) dans les réglages de la box.", "Fast red blink although the password is right, with a Wi-Fi 7 router (Freebox Ultra…): turn Wi-Fi 7 (802.11be) off in the router's settings.")
                    .font(.caption).foregroundColor(.secondary)
                    .fixedSize(horizontal: false, vertical: true)
                LT("Changer de box ou de mot de passe plus tard : « Changer seulement les réglages Wi-Fi » (la Vita reste associée).", "New router or password later: \"Change the Wi-Fi settings only\" (the Vita stays paired).")
                    .font(.caption).foregroundColor(.secondary)
                HStack {
                    Button(L("Vérifier l'adaptateur sur le Wi-Fi", "Check the adapter on the Wi-Fi")) { model.checkPadOnNetwork() }
                        .disabled(model.busy)
                    if let found = model.padFound {
                        Label(found, systemImage: "checkmark.circle.fill").foregroundColor(.green)
                    }
                }
                LT("Cherche la carte sur la box comme le fait la Vita, puis règle la manette Wi-Fi sur la Vita (VitaShell ouvert, bouton SELECT).", "Looks for the board on the router the way the Vita does, then sets the Wi-Fi controller on the Vita (VitaShell open, SELECT button).")
                    .font(.caption).foregroundColor(.secondary)
                HStack {
                    Button(L("Journal de la carte", "Board log")) { model.readPadLog() }
                        .disabled(model.busy)
                    LT("reçu par la carte réseau USB (carte branchée normalement), sinon par la prise UART des cartes à deux prises.", "received through the USB network card (board plugged in normally), otherwise through the UART port of two-port boards.")
                        .font(.caption).foregroundColor(.secondary)
                        .fixedSize(horizontal: false, vertical: true)
                }
                if let status = model.padStatus {
                    Text(status).font(.callout)
                        .fixedSize(horizontal: false, vertical: true)
                }
            }
            .fixedSize(horizontal: false, vertical: true)
            .frame(maxWidth: .infinity, alignment: .leading)
            .padding(4)
        }

        HStack {
            NextButton(to: .remote)
            LT("Sans l'adaptateur, la Vita n'a pas de manette sur le Mac (la recopie marche quand même).", "Without the adapter, the Vita has no controller on the Mac (mirroring still works).").foregroundColor(.secondary)
        }
        .onAppear {
            model.refreshPadPorts()
            if model.wifiNetworks.isEmpty { model.scanWifi() }
        }
    }
}

struct WifiRow: View {
    let net: WifiNetwork
    let selected: Bool
    let pick: () -> Void

    var body: some View {
        Button(action: pick) {
            HStack(spacing: 8) {
                Image(systemName: selected ? "checkmark.circle.fill" : "circle")
                    .foregroundColor(selected ? .accentColor : .secondary)
                Image(systemName: "wifi", variableValue: Double(net.bars) / 3.0)
                    .foregroundColor(net.has24GHz ? .primary : .secondary)
                Text(net.ssid)
                    .foregroundColor(net.has24GHz ? .primary : .secondary)
                if net.current {
                    LT("ce Mac", "this Mac").font(.caption2).padding(.horizontal, 6).padding(.vertical, 1)
                        .background(Capsule().fill(Color.accentColor.opacity(0.2)))
                }
                Spacer()
                Text(net.has24GHz ? L("2,4 GHz", "2.4 GHz") : L("5 GHz seulement", "5 GHz only"))
                    .font(.caption).foregroundColor(net.has24GHz ? .secondary : .orange)
            }
            .padding(.horizontal, 8).padding(.vertical, 4)
            .background(RoundedRectangle(cornerRadius: 6).fill(selected ? Color.accentColor.opacity(0.12) : Color.clear))
            .contentShape(Rectangle())
        }
        .buttonStyle(.plain)
    }
}

struct RemotePage: View {
    @EnvironmentObject var model: InstallerModel
    @State private var sunshineInstalled = RemotePlay.sunshineInstalled

    var body: some View {
        HStack(alignment: .firstTextBaseline, spacing: 12) {
            LT("Jouer à distance (facultatif)", "Remote play (optional)").font(.largeTitle.bold())
            Text(L("EXPÉRIMENTAL", "EXPERIMENTAL"))
                .font(.caption.bold())
                .padding(.horizontal, 8).padding(.vertical, 3)
                .background(Capsule().fill(Color.orange.opacity(0.25)))
                .foregroundColor(.orange)
        }
        Label {
            LT("Le jeu à distance avec Sunshine est encore **expérimental** : appairage, image, son et touches peuvent ne pas marcher partout. Les retours sont les bienvenus (issues sur GitHub).",
               "Remote play with Sunshine is still **experimental**: pairing, picture, sound and buttons may not work everywhere. Feedback is welcome (GitHub issues).")
        } icon: {
            Image(systemName: "exclamationmark.triangle").foregroundColor(.orange)
        }
        .fixedSize(horizontal: false, vertical: true)
        LT("Pour jouer aux jeux du Mac, à la maison ou ailleurs (4G, autre Wi-Fi). L'image vient de **Sunshine** sur le Mac ; AirVita la reçoit lui-même (tuile « Jouer à distance »), l'application Moonlight reste disponible en secours. Les boutons passent par l'adaptateur **AirVita Pad** (ESP32-S3) branché au Mac.", "To play the Mac's games, at home or elsewhere (4G, another Wi-Fi). The picture comes from **Sunshine** on the Mac; AirVita receives it itself (\"Remote play\" tile), the Moonlight app stays available as a fallback. The buttons go through the **AirVita Pad** adapter (ESP32-S3) plugged into the Mac.")
            .fixedSize(horizontal: false, vertical: true)

        GroupBox(L("1. Sunshine sur le Mac", "1. Sunshine on the Mac")) {
            VStack(alignment: .leading, spacing: 8) {
                HStack {
                    Image(systemName: sunshineInstalled ? "checkmark.circle.fill" : "circle.dashed")
                        .foregroundColor(sunshineInstalled ? .green : .secondary)
                    Text(sunshineInstalled ? L("Sunshine est installé", "Sunshine is installed") : L("Sunshine n'est pas installé", "Sunshine is not installed"))
                    Spacer()
                    Button(L("Télécharger Sunshine", "Download Sunshine")) { model.openSunshineDownload() }
                    Button(L("Ouvrir Sunshine", "Open Sunshine")) { model.openSunshine() }
                        .disabled(!sunshineInstalled)
                }
                LT("Prends le fichier « macOS » qui correspond à ton Mac (arm64 = Apple Silicon, x86_64 = Intel), installe-le, puis ouvre-le : il demande d'autoriser l'enregistrement de l'écran et l'accessibilité. Dans sa page de réglages (navigateur), crée un identifiant et un mot de passe.", "Take the \"macOS\" file that matches your Mac (arm64 = Apple Silicon, x86_64 = Intel), install it, then open it: it asks to allow screen recording and accessibility. In its settings page (browser), create a login and a password.")
                    .font(.caption).foregroundColor(.secondary)
                    .fixedSize(horizontal: false, vertical: true)
                Button(L("Vérifier à nouveau", "Check again")) { sunshineInstalled = RemotePlay.sunshineInstalled }
                    .controlSize(.small)
                Divider()
                LT("Identifiant de la page de réglages de Sunshine : AirVita l'utilise pour taper tout seul le code d'appairage de la Vita (il reste sur ce Mac).", "Login of the Sunshine settings page: AirVita uses it to type the Vita's pairing code by itself (it stays on this Mac).")
                    .font(.caption).foregroundColor(.secondary)
                    .fixedSize(horizontal: false, vertical: true)
                HStack {
                    TextField(L("identifiant", "login"), text: $model.sunshineUser)
                        .textFieldStyle(.roundedBorder).frame(width: 160)
                    SecureField(L("mot de passe", "password"), text: $model.sunshinePassword)
                        .textFieldStyle(.roundedBorder).frame(width: 160)
                    Button(L("Enregistrer", "Save")) { model.saveSunshineLogin() }
                    if model.sunshineLoginSaved {
                        Image(systemName: "checkmark.circle.fill").foregroundColor(.green)
                    }
                }
            }
            .frame(maxWidth: .infinity, alignment: .leading)
            .padding(4)
        }

        GroupBox(L("2. Adresse de la maison vue depuis Internet", "2. Home address seen from the Internet")) {
            VStack(alignment: .leading, spacing: 8) {
                HStack {
                    TextField(L("adresse IP de la box ou nom (ex. maison.ddns.net)", "router IP address or name (e.g. home.ddns.net)"), text: $model.remoteHost)
                        .textFieldStyle(.roundedBorder)
                        .frame(width: 300)
                    Button(L("Trouver l'adresse de ma box", "Find my router's address")) { model.findPublicIP() }
                        .disabled(model.busy)
                }
                HStack {
                    LT("Port de l'adaptateur :", "Adapter port:")
                    TextField("47820", text: $model.remotePort)
                        .textFieldStyle(.roundedBorder)
                        .frame(width: 80)
                }
                LT("Si l'adresse de ta box change de temps en temps, utilise plutôt un nom « DNS dynamique » (souvent proposé dans les réglages de la box).", "If your router's address changes from time to time, use a \"dynamic DNS\" name instead (often offered in the router's settings).")
                    .font(.caption).foregroundColor(.secondary)
                    .fixedSize(horizontal: false, vertical: true)
            }
            .frame(maxWidth: .infinity, alignment: .leading)
            .padding(4)
        }

        GroupBox(L("3. Choisir et installer Moonlight sur la PS Vita", "3. Choose and install Moonlight on the PS Vita")) {
            VStack(alignment: .leading, spacing: 10) {
                ForEach(RemotePlay.packages) { package in
                    Toggle(isOn: Binding(
                        get: { model.selectedPackages.contains(package.titleID) },
                        set: { on in
                            if on { model.selectedPackages.insert(package.titleID) }
                            else { model.selectedPackages.remove(package.titleID) }
                        })) {
                        VStack(alignment: .leading, spacing: 2) {
                            Text(package.name).bold()
                            Text(package.detail).font(.caption).foregroundColor(.secondary)
                                .fixedSize(horizontal: false, vertical: true)
                        }
                    }
                }
                if model.selectedPackages.count > 1 {
                    Picker(L("La tuile « Jouer à distance » ouvre :", "The \"Remote play\" tile opens:"), selection: $model.tilePackage) {
                        ForEach(RemotePlay.packages.filter { model.selectedPackages.contains($0.titleID) }) {
                            Text($0.name).tag($0.titleID)
                        }
                    }
                    .frame(maxWidth: 460)
                }
                Picker(L("Qualité de l'image :", "Picture quality:"), selection: $model.streamPreset) {
                    ForEach(StreamPreset.allCases) { Text($0.title).tag($0) }
                }
                .frame(maxWidth: 520)
                Toggle(L("Laisser Sunshine ouvrir ses ports sur la box (UPnP, si la box l'autorise)", "Let Sunshine open its ports on the router (UPnP, if the router allows it)"), isOn: $model.sunshineUPnP)
                LT("Le bouton télécharge les versions cochées, les installe avec VitaShell (écran FTP ouvert, bouton SELECT), ajoute le plugin manette, et enregistre les réglages. Rien n'est coché : seuls le plugin et les réglages sont installés.", "The button downloads the ticked versions, installs them with VitaShell (FTP screen open, SELECT button), adds the controller plugin, and saves the settings. Nothing ticked: only the plugin and the settings are installed.")
                    .font(.caption).foregroundColor(.secondary)
                    .fixedSize(horizontal: false, vertical: true)
                Button(model.remoteDone ? L("Tout réinstaller", "Reinstall everything") : L("Tout installer et régler", "Install and set up everything")) { model.installRemoteOnVita() }
                    .disabled(model.busy || model.vitaIP.isEmpty)
                    .controlSize(.large)
                if model.vitaIP.isEmpty {
                    LT("Trouve d'abord la Vita à l'étape « PS Vita ».", "First find the Vita in the \"PS Vita\" step.").font(.caption).foregroundColor(.orange)
                }
            }
            .frame(maxWidth: .infinity, alignment: .leading)
            .padding(4)
        }

        GroupBox(L("4. Réglages de la box (redirection de ports)", "4. Router settings (port forwarding)")) {
            VStack(alignment: .leading, spacing: 6) {
                LT("Dans l'interface de ta box, section « Redirection de ports » / « NAT » :", "In your router's interface, \"Port forwarding\" / \"NAT\" section:")
                LT("• Vers le **Mac** (\(RemotePlay.macLocalIP())) : TCP **\(RemotePlay.sunshineTCP)** et UDP **\(RemotePlay.sunshineUDP)** (inutile si l'UPnP marche : le journal de Sunshine le dit)", "• To the **Mac** (\(RemotePlay.macLocalIP())): TCP **\(RemotePlay.sunshineTCP)** and UDP **\(RemotePlay.sunshineUDP)** (not needed if UPnP works: Sunshine's log says so)")
                LT("• Vers l'**adaptateur AirVita Pad** (son adresse est dans la liste des appareils de la box) : UDP **\(model.remotePort.isEmpty ? "47820" : model.remotePort)**", "• To the **AirVita Pad adapter** (its address is in the router's device list): UDP **\(model.remotePort.isEmpty ? "47820" : model.remotePort)**")
                LT("Réserve aussi une adresse fixe (« bail DHCP statique ») au Mac et à l'adaptateur, sinon les règles finissent par pointer ailleurs. N'ouvre pas les ports 47990 (réglages de Sunshine) ni 47800 (agent AirVita).", "Also reserve a fixed address (\"static DHCP lease\") for the Mac and the adapter, otherwise the rules end up pointing elsewhere. Do not open ports 47990 (Sunshine settings) or 47800 (AirVita agent).")
                    .font(.caption).foregroundColor(.secondary)
            }
            .fixedSize(horizontal: false, vertical: true)
            .frame(maxWidth: .infinity, alignment: .leading)
            .padding(4)
        }

        GroupBox(L("5. Première connexion (à la maison)", "5. First connection (at home)")) {
            VStack(alignment: .leading, spacing: 6) {
                LT("1. Redémarre la Vita (pour le plugin) et Sunshine (pour l'UPnP).", "1. Restart the Vita (for the plugin) and Sunshine (for UPnP).")
                LT("2. Dans AirVita, touche **Jouer à distance**, puis **Appairer** : le code s'affiche et l'agent le tape dans Sunshine (sinon : Sunshine > **PIN**).", "2. In AirVita, touch **Remote play**, then **Pair**: the code shows up and the agent types it into Sunshine (otherwise: Sunshine > **PIN**).")
                LT("3. Touche un jeu de la liste. SELECT + START (2 s) pour revenir à AirVita ; l'écran de la Vita sert de souris.", "3. Touch a game in the list. SELECT + START (2 s) to come back to AirVita; the Vita's screen is a mouse.")
                LT("4. Hors de chez toi, choisis **Internet** en haut de la page : AirVita passe par l'adresse de la box.", "4. Away from home, choose **Internet** at the top of the page: AirVita goes through the router's address.")
                LT("Journal du plugin manette sur la Vita : ux0:data/AirVita/remote_pad.log", "Controller plugin log on the Vita: ux0:data/AirVita/remote_pad.log")
                    .font(.caption).foregroundColor(.secondary)
            }
            .fixedSize(horizontal: false, vertical: true)
            .frame(maxWidth: .infinity, alignment: .leading)
            .padding(4)
        }

        HStack {
            NextButton(to: .done)
            LT("Tu peux passer cette étape et y revenir plus tard.", "You can skip this step and come back to it later.").foregroundColor(.secondary)
        }
    }
}

struct DonePage: View {
    @EnvironmentObject var model: InstallerModel

    var body: some View {
        LT("Presque fini !", "Almost done!").font(.largeTitle.bold())
        GroupBox(L("Dernière étape sur la Vita", "Last step on the Vita")) {
            VStack(alignment: .leading, spacing: 6) {
                LT("1. Ferme la fenêtre FTP de VitaShell (bouton ○ ou ✕).", "1. Close VitaShell's FTP window (○ or ✕ button).")
                if model.bluetoothPluginRemoved {
                    LT("2. **Redémarre la Vita** (maintiens le bouton d'alimentation > Éteindre, puis rallume-la) : l'ancien plugin manette Bluetooth a été retiré.", "2. **Restart the Vita** (hold the power button > Power Off, then turn it on again): the old Bluetooth controller plugin was removed.")
                }
                LT("\(model.bluetoothPluginRemoved ? 3 : 2). Lance **AirVita** depuis l'écran d'accueil.", "\(model.bluetoothPluginRemoved ? 3 : 2). Start **AirVita** from the home screen.")
            }
            .frame(maxWidth: .infinity, alignment: .leading)
            .padding(4)
        }
        GroupBox(L("Utilisation", "Use")) {
            VStack(alignment: .leading, spacing: 6) {
                LT("• Recopie : touche **LANCER LA RECOPIE** sur la Vita, ou sur le Mac : Centre de contrôle > Recopie de l'écran > « \(model.screenName) ».", "• Mirroring: touch **START MIRRORING** on the Vita, or on the Mac: Control Center > Screen Mirroring > \"\(model.screenName)\".")
                LT("• Son : choisis « \(model.screenName) » dans Réglages Système > Son > Sortie si besoin.", "• Sound: choose \"\(model.screenName)\" in System Settings > Sound > Output if needed.")
                LT("• Manette : branche l'adaptateur AirVita Pad au Mac ; AirVita le trouve tout seul (tuile « Adaptateur Wi-Fi » : touche-la pour relancer la recherche). Si tu avais jumelé la Vita en Bluetooth, tu peux oublier « Wireless Controller » dans Réglages Système > Bluetooth du Mac.", "• Controller: plug the AirVita Pad adapter into the Mac; AirVita finds it by itself (\"Wi-Fi adapter\" tile: touch it to search again). If you had paired the Vita over Bluetooth, you can forget \"Wireless Controller\" in the Mac's System Settings > Bluetooth.")
                LT("• Quitter AirVita : maintiens SELECT + START 2 secondes.", "• Quit AirVita: hold SELECT + START for 2 seconds.")
            }
            .fixedSize(horizontal: false, vertical: true)
            .frame(maxWidth: .infinity, alignment: .leading)
            .padding(4)
        }
        GroupBox(L("Soutenir le projet", "Support the project")) {
            VStack(alignment: .leading, spacing: 8) {
                LT("AirVita est gratuit. Si tu l'apprécies, tu peux soutenir son développement en offrant un café.",
                   "AirVita is free. If you like it, you can support its development with a coffee.")
                Link(L("☕ Offrir un café (buymeacoffee.com/hide1983)", "☕ Buy me a coffee (buymeacoffee.com/hide1983)"),
                     destination: URL(string: "https://buymeacoffee.com/hide1983")!)
            }
            .fixedSize(horizontal: false, vertical: true)
            .frame(maxWidth: .infinity, alignment: .leading)
            .padding(4)
        }
        Button(L("Quitter l'assistant", "Quit the installer")) { NSApp.terminate(nil) }
    }
}

@main
struct AirVitaInstallerApp: App {
    @StateObject private var model = InstallerModel()

    var body: some Scene {
        WindowGroup(L("Installer AirVita", "AirVita Installer")) {
            ContentView()
                .environmentObject(model)
                .frame(minWidth: 820, minHeight: 600)
        }
    }
}
