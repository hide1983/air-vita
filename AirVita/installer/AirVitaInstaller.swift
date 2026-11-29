// AirVita Installer - installe AirVita sur la PS Vita et l'agent sur le Mac,
// sans aucune connaissance technique.
//
// Tout ce qu'il faut est dans l'application (Contents/Resources) :
//   AirVita.vpk                  l'application Vita
//   vita_ns_controller.skprx     le plugin manette Bluetooth
//   airvita-agent                l'agent du Mac
//   airvita_remote_pad.suprx     le plugin manette pour Moonlight (jeu à distance)
//   airvita_pad.bin, esptool/    le programme de l'adaptateur ESP32-S3 et l'outil qui l'écrit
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
import CoreWLAN
import CoreLocation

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
        if fd < 0 { throw InstallError("socket : \(String(cString: strerror(errno)))") }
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
            throw InstallError("Adresse invalide : \(ip)")
        }
        let r = withUnsafePointer(to: &addr) {
            $0.withMemoryRebound(to: sockaddr.self, capacity: 1) {
                connect(fd, $0, socklen_t(MemoryLayout<sockaddr_in>.size))
            }
        }
        if r != 0 && errno != EINPROGRESS {
            let e = String(cString: strerror(errno))
            closeSocket()
            throw InstallError("Connexion à \(ip):\(port) impossible : \(e)")
        }
        var pfd = pollfd(fd: fd, events: Int16(POLLOUT), revents: 0)
        var err: Int32 = 0
        var len = socklen_t(MemoryLayout<Int32>.size)
        if poll(&pfd, 1, timeout) <= 0 || getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &len) != 0 || err != 0 {
            closeSocket()
            throw InstallError("Pas de réponse de \(ip):\(port)" + (err != 0 ? " (\(String(cString: strerror(err))))" : ""))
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
            if left <= 0 { throw InstallError("La Vita ne répond plus (délai dépassé)") }
            var pfd = pollfd(fd: fd, events: Int16(POLLIN), revents: 0)
            let n = poll(&pfd, 1, Int32(min(left, 2) * 1000))
            if n < 0 { throw InstallError("Erreur réseau : \(String(cString: strerror(errno)))") }
            if n == 0 { continue }
            var chunk = [UInt8](repeating: 0, count: 1024)
            let r = recv(fd, &chunk, chunk.count, 0)
            if r <= 0 { throw InstallError("La Vita a fermé la connexion FTP") }
            buffer += chunk[0..<r]
        }
    }

    func send(_ command: String, timeout: TimeInterval = 15) throws -> (code: Int, text: String) {
        let bytes = Array((command + "\r\n").utf8)
        let sent = bytes.withUnsafeBytes { Darwin.send(fd, $0.baseAddress, bytes.count, 0) }
        if sent != bytes.count { throw InstallError("Envoi de « \(command) » impossible") }
        return try readReply(timeout: timeout)
    }

    /// Greeting + anonymous login (ftpvita accepts any user).
    func login() throws {
        let hello = try readReply(timeout: 5)
        guard hello.code == 220 else { throw InstallError("Réponse inattendue du serveur FTP : \(hello.text)") }
        let user = try send("USER anonymous")
        if user.code == 331 || user.code == 332 {
            let pass = try send("PASS airvita")
            guard pass.code / 100 == 2 else { throw InstallError("Connexion FTP refusée : \(pass.text)") }
        } else if user.code / 100 != 2 {
            throw InstallError("Connexion FTP refusée : \(user.text)")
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
            throw InstallError("Envoi de \(local.lastPathComponent) vers \(remoteDir) impossible (curl \(r.status)) \(r.output.trimmingCharacters(in: .whitespacesAndNewlines))")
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
        hasLine(text, name: pluginName)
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
        case .mobile: return "4G / connexion lente : 960×544, 30 i/s, 3 Mb/s"
        case .balanced: return "Équilibré : 960×544, 60 i/s, 5 Mb/s"
        case .quality: return "Qualité (bon Wi-Fi) : 1280×720, 60 i/s, 10 Mb/s"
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
    static let packages: [MoonlightPackage] = [
        MoonlightPackage(
            titleID: "XYZZ00002", name: "Vita Moonlight 1.0 (officiel)",
            detail: "La version de référence, mise à jour en novembre 2026 : nouvelle interface (l'ancienne reste disponible), latence réduite. Recommandé.",
            vpk: URL(string: "https://github.com/xyzz/vita-moonlight/releases/latest/download/moonlight.vpk")!,
            fileName: "moonlight.vpk", configPath: "ux0:/data/moonlight/moonlight.conf"),
        MoonlightPackage(
            titleID: "VMOON0001", name: "VitaMoon 1.0 « Nouvelle Lune »",
            detail: "Variante pensée pour Sunshine, avec reconnexion automatique. S'installe à côté de Moonlight sans le remplacer. Réglages à faire dans l'application.",
            vpk: URL(string: "https://github.com/LouisF37/VitaMoon/releases/download/v1.0.0/vitamoon-v1.0.0.vpk")!,
            fileName: "vitamoon-v1.0.0.vpk", configPath: nil),
    ]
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
            throw InstallError("Programme de l'adaptateur vide")
        }
        let used = data.distance(from: data.startIndex, to: last) + 1
        let size = (used + 0xFFF) & ~0xFFF
        guard size <= limit else {
            throw InstallError("Programme de l'adaptateur trop gros (il déborde sur le secteur Wi-Fi à 0x290000)")
        }
        return data.prefix(min(size, data.count))
    }

    /// what the board prints on its UART port (115200 bauds) for a few seconds;
    /// opening the port usually restarts the board, so its start-up shows too
    static func readLog(port: String, seconds: Double) -> (lines: [String], error: String?) {
        let fd = open(port, O_RDWR | O_NOCTTY | O_NONBLOCK)
        guard fd >= 0 else { return ([], "port \(port) impossible à ouvrir (\(String(cString: strerror(errno))))") }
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
        var text = "Wi-Fi « \(ssid) » : \(wifi)"
        if ip != "-" && !ip.isEmpty { text += ", adresse \(ip), signal \(value("rssi")) dBm" }
        text += value("usb") == "1" ? " · reconnue par le Mac" : " · pas reconnue par le Mac (prise USB native ?)"
        text += value("vita") == "1" ? " · la Vita envoie ses touches" : " · rien reçu de la Vita"
        if line.contains("(config.h)") { text += " · Wi-Fi de config.h (pas celui de l'assistant)" }
        return text
    }

    /// adapters answering "AVPAD? 1" on the Wi-Fi (as the Vita looks for them)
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
        let probe = Array("AVPAD? 1\n".utf8)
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
            if text.hasPrefix("AVPAD! 1 ") {
                // "AVPAD! 1 <port> <name>"
                let parts = text.split(separator: " ", maxSplits: 3).map(String.init)
                found[ip] = (parts.count > 3 ? parts[3] : "AirVita Pad", found[ip]?.state ?? "")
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

    /// 4 KB sector read by the firmware at boot:
    /// "AVCFG01\0", SSID[33], password[65], name[32], CRC-32 of the 138 first bytes
    static func configSector(ssid: String, password: String, name: String) -> Data {
        var b = [UInt8](repeating: 0, count: 142)
        func put(_ text: String, at offset: Int, max: Int) {
            let bytes = Array(text.utf8.prefix(max))
            for (i, c) in bytes.enumerated() { b[offset + i] = c }
        }
        put("AVCFG01", at: 0, max: 7)
        put(ssid, at: 8, max: 32)
        put(password, at: 41, max: 64)
        put(name, at: 106, max: 31)
        let crc = crc32(Array(b[0..<138]))
        b[138] = UInt8(crc & 0xFF)
        b[139] = UInt8((crc >> 8) & 0xFF)
        b[140] = UInt8((crc >> 16) & 0xFF)
        b[141] = UInt8((crc >> 24) & 0xFF)
        return Data(b + [UInt8](repeating: 0xFF, count: 4096 - b.count))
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
            return "La carte ne répond pas. Maintiens le bouton BOOT, appuie sur RESET (ou débranche/rebranche la carte en gardant BOOT appuyé), relâche BOOT, puis recommence."
        }
        if o.contains("resource busy") || o.contains("could not open port") || o.contains("permission denied") {
            return "Le port est occupé : ferme Arduino IDE ou tout moniteur série, puis recommence."
        }
        if o.contains("this chip is esp32") && !o.contains("esp32-s3") || o.contains("wrong chip") || o.contains("unexpected chip") {
            return "Ce n'est pas un ESP32-S3 : il faut une carte ESP32-S3 (USB natif)."
        }
        if o.contains("does not exist") || o.contains("no such file or directory") {
            return "La carte n'est plus sur ce port : rebranche-la, puis « Actualiser »."
        }
        // the real reason, not the banner ("esptool v5.x") that may come last
        let lines = output.split(whereSeparator: { $0 == "\n" || $0 == "\r" })
            .map { $0.trimmingCharacters(in: .whitespaces) }
            .filter { !$0.isEmpty && !$0.lowercased().hasPrefix("esptool v") && !$0.lowercased().hasPrefix("esptool.py v") }
        let reason = lines.last(where: { l in
            let x = l.lowercased()
            return x.contains("error") || x.contains("fatal") || x.contains("failed") || x.contains("errno")
                || x.contains("invalid") || x.contains("unrecognized") || x.contains("usage:")
        }) ?? lines.last ?? "esptool s'est arrêté sans message"
        return "Programmation impossible : \(reason)"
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
        guard let iface = CWWiFiClient.shared().interface() else { return ([], "pas d'interface Wi-Fi sur ce Mac") }
        guard iface.powerOn() else { return ([], "le Wi-Fi du Mac est éteint") }
        let current = iface.ssid()
        let found: Set<CWNetwork>
        do {
            found = try iface.scanForNetworks(withName: nil)
        } catch {
            return ([], "recherche impossible : \(error.localizedDescription)")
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
            return ([], "macOS cache les noms des Wi-Fi : autorise « Installer AirVita » dans Réglages Système > Confidentialité et sécurité > Service de localisation")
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
        case .welcome: return "Bienvenue"
        case .vita: return "PS Vita"
        case .mac: return "Mac"
        case .settings: return "Réglages"
        case .pad: return "Manette Wi-Fi"
        case .remote: return "À distance"
        case .done: return "Terminé"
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

    // options
    @Published var installBluetoothPlugin = true
    @Published var screenName = "PS Vita"
    @Published var sound = true
    @Published var wifiPad = false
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
    var plugin: URL { resources.appendingPathComponent("vita_ns_controller.skprx") }
    var agent: URL { resources.appendingPathComponent("airvita-agent") }
    var remotePlugin: URL { resources.appendingPathComponent(RemotePlay.pluginName) }
    var padFirmware: URL { resources.appendingPathComponent("airvita_pad.bin") }
    var esptool: URL { resources.appendingPathComponent("esptool/esptool") }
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
        let problem = await ftp.check()
        vitaReachable = problem == nil
        say(problem == nil ? "Connexion FTP à \(vitaIP) : OK" : "Connexion FTP à \(vitaIP) impossible : \(problem!)")
    }

    func installOnVita() {
        perform("Installation sur la PS Vita") {
            let ftp = self.ftp
            if let problem = await ftp.check() {
                throw InstallError("La PS Vita ne répond pas (\(problem)). Ouvre VitaShell, appuie sur SELECT, et vérifie l'adresse \(self.vitaIP).")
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
            if !prom.ok {
                throw InstallError("VitaShell n'a pas pu installer AirVita (\(prom.text)). Vérifie que VitaShell est à jour et toujours sur son écran FTP, puis réessaie.")
            }
            self.say("AirVita installé (\(prom.text))")
            _ = await ftp.command("DELE /ux0:/data/AirVita.vpk")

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
        try await editTaiConfig(ftp, already: { TaiConfig.hasPlugin($0) && $0.contains(TaiConfig.pluginLine) },
                                change: TaiConfig.addPlugin(to:), what: "Plugin manette")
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
            throw InstallError("Configuration de taiHEN introuvable (ur0:tai/config.txt). HENkaku/Enso est-il bien installé ?")
        }
        if already(text) {
            say("\(what) : déjà dans \(dir)/config.txt")
            return
        }
        // keep the original once
        if await ftp.download("\(dir)/config_avant_airvita.txt") == nil {
            try await ftp.uploadData(data, name: "config_avant_airvita.txt", to: dir)
            say("Sauvegarde : \(dir)/config_avant_airvita.txt")
        }
        try await ftp.uploadData(Data(change(text).utf8), name: "config.txt", to: dir)
        say("\(what) : ajouté à \(dir)/config.txt")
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
        await ftp.makeDirectory("/ux0:/data/AirVita")
        try await ftp.uploadData(Data(text.utf8), name: "config.txt", to: "ux0:/data/AirVita")
        say("Réglages d'AirVita enregistrés")
    }

    func saveSettingsOnly() {
        perform("Enregistrement des réglages sur la Vita") {
            if let problem = await self.ftp.check() {
                throw InstallError("La PS Vita ne répond pas (\(problem)) : ouvre VitaShell et appuie sur SELECT.")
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
                    self.wifiMessage = "Pour voir les noms des Wi-Fi, macOS demande l'accès à la localisation : Réglages Système > Confidentialité et sécurité > Service de localisation > Installer AirVita. Sinon, tape le nom à la main."
                }
                let result = await withCheckedContinuation { (cont: CheckedContinuation<([WifiNetwork], String?), Never>) in
                    DispatchQueue.global(qos: .userInitiated).async {
                        let r = WifiScanner.scan()
                        cont.resume(returning: (r.networks, r.error))
                    }
                }
                self.wifiNetworks = result.0
                if let e = result.1 { self.wifiMessage = e }
                else if result.0.isEmpty { self.wifiMessage = "Aucun Wi-Fi trouvé." }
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
        perform("Lecture du mot de passe enregistré de « \(ssid) »") {
            let r = await runProcess("/usr/bin/security",
                                     ["find-generic-password", "-D", "AirPort network password", "-a", ssid, "-w"])
            let pw = r.output.trimmingCharacters(in: .newlines)
            if r.status == 0, !pw.isEmpty, !pw.contains("\n") {
                self.padPassword = pw
                self.say("Mot de passe de « \(ssid) » repris du trousseau du Mac")
            } else {
                throw InstallError("Mot de passe introuvable dans le trousseau (ou accès refusé) : tape-le à la main.")
            }
        }
    }

    /// looks for the adapter on the Wi-Fi like the Vita does; when found,
    /// gives its address to the Vita (pad_ip), which then needs no broadcast
    func checkPadOnNetwork() {
        perform("Recherche de l'adaptateur sur le Wi-Fi") {
            self.padFound = nil
            let list = await withCheckedContinuation { (cont: CheckedContinuation<[(ip: String, name: String, state: String)], Never>) in
                DispatchQueue.global(qos: .userInitiated).async { cont.resume(returning: PadFlasher.findOnNetwork()) }
            }
            guard let pad = list.first else {
                throw InstallError("""
                Aucun adaptateur ne répond sur le Wi-Fi de ce Mac. Regarde le voyant de la carte : \
                rouge = pas connectée au Wi-Fi (mot de passe, réseau 5 GHz seulement, ou réseau « invité » : \
                refais « Changer seulement le Wi-Fi ») ; bleu ou violet = connectée, mais pas au même réseau que ce Mac.
                """)
            }
            for p in list { self.say("Adaptateur « \(p.name) » à \(p.ip)\(p.state.isEmpty ? "" : " (\(p.state))")") }
            self.padFound = "« \(pad.name) » à \(pad.ip)"
            if pad.state.hasPrefix("AVPAD- ") {
                self.say("Il est associé à une autre Vita : maintiens BOOT 3 s sur la carte pour l'oublier.")
            }

            // the Vita: adapter mode, with its address
            self.wifiPad = true
            guard !self.vitaIP.isEmpty, await self.ftp.check() == nil else {
                self.say("Pour la Vita : ouvre VitaShell (SELECT) et refais cette vérification, elle y enregistrera l'adresse \(pad.ip).")
                return
            }
            let current = await self.ftp.download("ux0:/data/AirVita/config.txt").flatMap { String(data: $0, encoding: .utf8) } ?? ""
            let text = AirVitaConfig.update(current, with: ["pad": "wifi", "pad_ip": pad.ip])
            await self.ftp.makeDirectory("/ux0:/data/AirVita")
            try await self.ftp.uploadData(Data(text.utf8), name: "config.txt", to: "ux0:/data/AirVita")
            self.say("✔︎ Vita réglée : manette Wi-Fi, adaptateur à \(pad.ip). Relance AirVita.")
        }
    }

    /// the board's log through its UART port (the USB port can stay plugged in)
    func readPadLog() {
        perform("Lecture du journal de la carte") {
            guard !self.padPort.isEmpty else {
                throw InstallError("Branche aussi la prise UART de la carte au Mac, puis « Actualiser ».")
            }
            self.padStatus = nil
            let port = self.padPort
            let r = await withCheckedContinuation { (cont: CheckedContinuation<([String], String?), Never>) in
                DispatchQueue.global(qos: .userInitiated).async {
                    let x = PadFlasher.readLog(port: port, seconds: 7)
                    cont.resume(returning: (x.lines, x.error))
                }
            }
            if let e = r.1 { throw InstallError(e) }
            guard !r.0.isEmpty else {
                throw InstallError("La carte n'a rien écrit sur \(port) : est-ce bien sa prise UART ? (programme ancien : reprogramme-la)")
            }
            for line in r.0.suffix(12) { self.say("  carte : " + line) }
            if let status = r.0.last(where: { $0.hasPrefix("AVPAD-STATUS") }) {
                self.padStatus = PadFlasher.explainStatus(status)
                self.say(self.padStatus!)
            } else {
                self.say("Pas encore de ligne d'état : reprogramme la carte avec cette version de l'assistant.")
            }
        }
    }

    func refreshPadPorts() {
        padPorts = PadFlasher.ports()
        if padPort.isEmpty || !padPorts.contains(padPort) { padPort = padPorts.first ?? "" }
    }

    /// full: program + Wi-Fi; otherwise only the Wi-Fi sector (keeps the paired Vita)
    func flashPad(full: Bool) {
        perform(full ? "Programmation de l'adaptateur AirVita Pad" : "Nouveau Wi-Fi pour l'adaptateur") {
            let ssid = self.padSSID.trimmingCharacters(in: .whitespaces)
            let name = self.padName.trimmingCharacters(in: .whitespaces)
            guard !ssid.isEmpty else { throw InstallError("Indique le nom du Wi-Fi (le même que celui de la Vita).") }
            guard ssid.utf8.count <= 32 else { throw InstallError("Nom du Wi-Fi trop long (32 caractères au plus).") }
            if self.padOpenNetwork {
                self.padPassword = ""
            } else {
                guard !self.padPassword.isEmpty else {
                    throw InstallError("Tape le mot de passe du Wi-Fi (ou « Mot de passe du Mac »). Réseau sans mot de passe : coche la case.")
                }
                guard (8...64).contains(self.padPassword.utf8.count) else {
                    throw InstallError("Mot de passe Wi-Fi : entre 8 et 64 caractères.")
                }
            }
            guard !self.padPort.isEmpty else {
                throw InstallError("Aucune carte trouvée : branche-la (prise UART/COM), puis « Actualiser ».")
            }
            guard self.padFirmwareAvailable else {
                throw InstallError("Cette version de l'assistant ne contient pas le programme de l'adaptateur (make_release.sh n'a pas pu le compiler).")
            }
            UserDefaults.standard.set(ssid, forKey: "padSSID")
            UserDefaults.standard.set(name, forKey: "padName")

            let tmp = FileManager.default.temporaryDirectory.appendingPathComponent("airvita-pad-\(UUID().uuidString)")
            try FileManager.default.createDirectory(at: tmp, withIntermediateDirectories: true)
            defer { try? FileManager.default.removeItem(at: tmp) }
            let sector = tmp.appendingPathComponent("avcfg.bin")
            try PadFlasher.configSector(ssid: ssid, password: self.padPassword, name: name.isEmpty ? "AirVita Pad" : name)
                .write(to: sector)

            var args = ["--chip", "esp32s3", "--port", self.padPort, "--baud", "460800", "write_flash"]
            if full {
                let image = tmp.appendingPathComponent("airvita_pad.bin")
                try PadFlasher.trimmedFirmware(try Data(contentsOf: self.padFirmware)).write(to: image)
                args += ["0x0", image.path]
            }
            args += [PadFlasher.configOffset, sector.path]

            self.padProgress = 0
            self.busyText = "Connexion à la carte..."
            self.say("esptool \(args.joined(separator: " "))")
            // unbuffered: messages and errors in the order they happen
            let result = await runProcessLines(self.esptool.path, args, environment: ["PYTHONUNBUFFERED": "1"]) { line in
                Task { @MainActor in
                    if let p = PadFlasher.progress(in: line) {
                        self.padProgress = p
                        self.busyText = "Écriture dans la carte... \(Int(p * 100)) %"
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
            self.say(full ? "✔︎ Adaptateur programmé (Wi-Fi « \(ssid) »)" : "✔︎ Nouveau Wi-Fi enregistré dans l'adaptateur (« \(ssid) »)")

            // the Vita uses the adapter from now on
            if !self.wifiPad {
                self.wifiPad = true
                if !self.vitaIP.isEmpty, await self.ftp.check() == nil {
                    do {
                        try await self.writeSettings(self.ftp)
                        self.say("La Vita passe à la manette Wi-Fi (pad=wifi)")
                    } catch {
                        self.say("Réglage de la Vita à faire plus tard (étape « Réglages ») : \(error.localizedDescription)")
                    }
                } else {
                    self.say("Pense à envoyer les réglages à la Vita (étape « Réglages », manette : Wi-Fi)")
                }
            }
        }
    }

    // MARK: Remote play

    func findPublicIP() {
        perform("Recherche de l'adresse Internet de la box") {
            var request = URLRequest(url: URL(string: "https://api.ipify.org")!)
            request.timeoutInterval = 10
            let (data, _) = try await URLSession.shared.data(for: request)
            let ip = String(data: data, encoding: .utf8)?.trimmingCharacters(in: .whitespacesAndNewlines) ?? ""
            guard ip.split(separator: ".").count == 4 else { throw InstallError("Adresse Internet introuvable") }
            self.publicIP = ip
            if self.remoteHost.isEmpty { self.remoteHost = ip }
            self.say("Adresse Internet de la box : \(ip)")
        }
    }

    func installRemoteOnVita() {
        perform("Installation du jeu à distance sur la PS Vita") {
            let ftp = self.ftp
            if let problem = await ftp.check() {
                throw InstallError("La PS Vita ne répond pas (\(problem)). Ouvre VitaShell, appuie sur SELECT, et vérifie l'adresse \(self.vitaIP).")
            }
            guard FileManager.default.fileExists(atPath: self.remotePlugin.path) else {
                throw InstallError("Fichier manquant dans l'application : \(RemotePlay.pluginName)")
            }
            let host = self.remoteHost.trimmingCharacters(in: .whitespacesAndNewlines)
            let port = Int(self.remotePort.trimmingCharacters(in: .whitespaces)) ?? RemotePlay.padPort
            guard port > 0 && port < 65536 else { throw InstallError("Port invalide : \(self.remotePort)") }
            guard !host.contains(" ") && !host.contains("/") else {
                throw InstallError("Adresse invalide : mettre seulement l'adresse IP ou le nom (sans http://)")
            }
            UserDefaults.standard.set(host, forKey: "remoteHost")
            UserDefaults.standard.set(String(port), forKey: "remotePort")

            let chosen = RemotePlay.packages.filter { self.selectedPackages.contains($0.titleID) }
            let tile = chosen.contains { $0.titleID == self.tilePackage } ? self.tilePackage
                     : (chosen.first?.titleID ?? RemotePlay.moonlightTitleID)

            // 1. the Moonlight builds
            for package in chosen {
                self.busyText = "Téléchargement de \(package.name)..."
                let tmp = FileManager.default.temporaryDirectory.appendingPathComponent(UUID().uuidString)
                try FileManager.default.createDirectory(at: tmp, withIntermediateDirectories: true)
                defer { try? FileManager.default.removeItem(at: tmp) }
                let vpk = tmp.appendingPathComponent(package.fileName)
                let dl = await runProcess("/usr/bin/curl", ["-s", "-S", "-L", "-f", "--max-time", "300",
                                                            "-o", vpk.path, package.vpk.absoluteString])
                guard dl.status == 0, FileManager.default.fileExists(atPath: vpk.path) else {
                    throw InstallError("Téléchargement de \(package.name) impossible (curl \(dl.status)) \(dl.output.trimmingCharacters(in: .whitespacesAndNewlines))")
                }
                let size = (try? FileManager.default.attributesOfItem(atPath: vpk.path)[.size] as? Int) ?? 0
                self.say("\(package.name) téléchargé (\(size / 1_000_000) Mo)")
                self.busyText = "Envoi de \(package.name) à la Vita..."
                try await ftp.upload(vpk, to: "ux0:/data")
                self.busyText = "Installation de \(package.name) sur la Vita (jusqu'à une minute)..."
                let prom = await ftp.command("PROM ux0:/data/\(package.fileName)", timeout: 300)
                _ = await ftp.command("DELE /ux0:/data/\(package.fileName)")
                if !prom.ok {
                    throw InstallError("VitaShell n'a pas pu installer \(package.name) (\(prom.text)).")
                }
                self.say("✔︎ \(package.name) installé (\(package.titleID))")

                // its stream settings
                if let path = package.configPath {
                    let dir = (path as NSString).deletingLastPathComponent
                    let name = (path as NSString).lastPathComponent
                    let current = await ftp.download(path).flatMap { String(data: $0, encoding: .utf8) } ?? ""
                    var values = self.streamPreset.values
                    values["enable_remote_stream_optimization"] = "2"   // automatic: local or Internet
                    await ftp.makeDirectory("/" + dir)
                    try await ftp.uploadData(Data(IniConfig.update(current, with: values).utf8), name: name, to: dir)
                    self.say("Réglages de \(package.name) : \(self.streamPreset.title)")
                }
            }

            // 2. the controller plugin, loaded in each Moonlight build only
            self.busyText = "Installation du plugin manette pour Moonlight..."
            try await ftp.upload(self.remotePlugin, to: "ur0:/tai")
            self.say("\(RemotePlay.pluginName) copié dans ur0:tai")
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
                   what: "Plugin manette pour \(package.name)")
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
            self.say("Réglages du jeu à distance enregistrés")
            self.remoteDone = true
            self.say("✔︎ Jeu à distance prêt sur la Vita (redémarre-la pour activer le plugin)")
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
            say("Sunshine : ouverture automatique des ports activée (upnp = enabled). Redémarre Sunshine pour l'appliquer.")
        } else {
            say("Sunshine : ouverture automatique des ports déjà activée")
        }
    }

    /// "machine localhost login .. password ..", readable by this user only
    func saveSunshineLogin() {
        let user = sunshineUser.trimmingCharacters(in: .whitespaces)
        guard !user.isEmpty, !sunshinePassword.isEmpty,
              !user.contains(" "), !sunshinePassword.contains(" "), !sunshinePassword.contains("\n") else {
            say("Identifiant ou mot de passe Sunshine invalide (sans espaces)")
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
            say("✔︎ Identifiant Sunshine enregistré : AirVita s'appairera tout seul à la maison")
        } catch {
            say("Enregistrement impossible : \(error.localizedDescription)")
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

    var appsFile: URL { agentDir.appendingPathComponent("apps.txt") }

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
        var text = "# Applications que la PS Vita peut ouvrir et fermer (choisies avec l'assistant AirVita).\n"
        text += "# Une par ligne : chemin|nom affiché sur la Vita. \(InstallerModel.maxFavorites) au maximum.\n"
        for app in chosen.prefix(InstallerModel.maxFavorites) { text += "\(app.path)|\(app.name)\n" }
        do {
            try FileManager.default.createDirectory(at: agentDir, withIntermediateDirectories: true)
            try text.write(to: appsFile, atomically: true, encoding: .utf8)
            favorites = Array(chosen.prefix(InstallerModel.maxFavorites))
            say("\(favorites.count) application(s) favorite(s) enregistrée(s)")
        } catch {
            errorText = "Impossible d'enregistrer la liste : \(error.localizedDescription)"
        }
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
            VStack(alignment: .leading, spacing: 10) {
                HStack {
                    Text("Les applications que la Vita peut ouvrir en un toucher.")
                    Spacer()
                    Button("Choisir les applications…") { model.openAppPicker() }
                }
                if model.favorites.isEmpty {
                    Text("Aucune application choisie pour l'instant.").font(.caption).foregroundColor(.secondary)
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
            Button("Désinstaller l'agent") { model.uninstallFromMac() }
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
            Text("Applications que la Vita peut ouvrir").font(.title2.bold())
            Text("Clique sur les applications à afficher sur la Vita (\(InstallerModel.maxFavorites) au maximum). Clique à nouveau pour les retirer.")
                .foregroundColor(.secondary)
            HStack {
                TextField("Rechercher", text: $search)
                    .textFieldStyle(.roundedBorder)
                    .frame(width: 240)
                Spacer()
                Text("\(selection.count) / \(InstallerModel.maxFavorites) choisies")
                    .foregroundColor(selection.count >= InstallerModel.maxFavorites ? .orange : .secondary)
            }
            if model.installedApps.isEmpty {
                ProgressView("Recherche des applications installées…")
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
                Button("Tout retirer") { selection.removeAll() }
                    .disabled(selection.isEmpty)
                Spacer()
                Button("Annuler") { dismiss() }
                    .keyboardShortcut(.cancelAction)
                Button("Enregistrer") {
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
            NextButton(to: .pad)
        }
    }
}

struct PadPage: View {
    @EnvironmentObject var model: InstallerModel
    @State private var showPassword = false

    var body: some View {
        Text("Adaptateur manette Wi-Fi (facultatif)").font(.largeTitle.bold())
        Text("Une petite carte **ESP32-S3** branchée au Mac, que le Mac prend pour une manette PS4 filaire ; la Vita lui envoie ses touches par le Wi-Fi. L'assistant écrit le programme et ton Wi-Fi dans la carte : rien d'autre à installer.")
            .fixedSize(horizontal: false, vertical: true)

        if !model.padFirmwareAvailable {
            Label("Cette version de l'assistant ne contient pas le programme de l'adaptateur. Recompile-la avec make_release.sh (elle télécharge arduino-cli au besoin).",
                  systemImage: "exclamationmark.triangle")
                .foregroundColor(.orange)
                .fixedSize(horizontal: false, vertical: true)
        }

        GroupBox("1. Brancher la carte au Mac") {
            VStack(alignment: .leading, spacing: 8) {
                Text("ESP32-S3-DevKitC (deux prises) : prise **UART** (ou COM). Carte à une seule prise (ESP32-S3-Zero, XIAO…) : maintiens **BOOT** en la branchant, puis relâche ; après la programmation, débranche-la et rebranche-la.")
                    .fixedSize(horizontal: false, vertical: true)
                HStack {
                    Picker("Port :", selection: $model.padPort) {
                        if model.padPorts.isEmpty { Text("aucune carte trouvée").tag("") }
                        ForEach(model.padPorts, id: \.self) { Text($0.replacingOccurrences(of: "/dev/cu.", with: "")).tag($0) }
                    }
                    .frame(maxWidth: 360)
                    Button("Actualiser") { model.refreshPadPorts() }
                }
            }
            .frame(maxWidth: .infinity, alignment: .leading)
            .padding(4)
        }

        GroupBox("2. Wi-Fi de l'adaptateur (2,4 GHz, le même que la Vita)") {
            VStack(alignment: .leading, spacing: 8) {
                HStack {
                    Text("Réseaux autour du Mac").bold()
                    Spacer()
                    if model.wifiScanning { ProgressView().controlSize(.small) }
                    Button("Rechercher") { model.scanWifi() }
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
                    TextField("nom du Wi-Fi", text: $model.padSSID)
                        .textFieldStyle(.roundedBorder).frame(width: 220)
                    HStack(spacing: 4) {
                        if showPassword {
                            TextField("mot de passe", text: $model.padPassword)
                                .textFieldStyle(.roundedBorder)
                        } else {
                            SecureField("mot de passe", text: $model.padPassword)
                                .textFieldStyle(.roundedBorder)
                        }
                        Button { showPassword.toggle() } label: {
                            Image(systemName: showPassword ? "eye.slash" : "eye")
                        }
                        .buttonStyle(.borderless)
                        .help(showPassword ? "Masquer le mot de passe" : "Afficher le mot de passe en clair")
                    }
                    .frame(width: 250)
                    Button("Mot de passe du Mac") { model.fillWifiPassword() }
                        .help("Reprend le mot de passe enregistré sur ce Mac pour ce Wi-Fi (macOS demande ton mot de passe de session)")
                        .disabled(model.busy || model.padSSID.isEmpty)
                }
                if let net = model.wifiNetworks.first(where: { $0.ssid == model.padSSID }), !net.has24GHz {
                    Label("« \(net.ssid) » n'est visible qu'en 5 GHz : la carte (comme la Vita) ne s'y connectera pas. Choisis le réseau 2,4 GHz de la box.",
                          systemImage: "exclamationmark.triangle")
                        .font(.caption).foregroundColor(.orange)
                        .fixedSize(horizontal: false, vertical: true)
                }
                HStack {
                    Text("Nom affiché sur la Vita :")
                    TextField("AirVita Pad", text: $model.padName)
                        .textFieldStyle(.roundedBorder).frame(width: 200)
                }
                Toggle("Réseau sans mot de passe", isOn: $model.padOpenNetwork)
                    .font(.caption)
                Text("Le mot de passe est écrit dans la carte ; l'assistant ne l'enregistre pas sur le Mac.")
                    .font(.caption).foregroundColor(.secondary)
            }
            .frame(maxWidth: .infinity, alignment: .leading)
            .padding(4)
        }

        HStack(spacing: 12) {
            Button("Programmer l'adaptateur") { model.flashPad(full: true) }
                .controlSize(.large)
                .disabled(model.busy || !model.padFirmwareAvailable)
            Button("Changer seulement le Wi-Fi") { model.flashPad(full: false) }
                .disabled(model.busy || !model.padFirmwareAvailable)
            if let p = model.padProgress {
                ProgressView(value: p).frame(width: 160)
            }
        }

        GroupBox("3. Ensuite") {
            VStack(alignment: .leading, spacing: 6) {
                Text("1. Débranche la prise UART et branche la prise **USB** de la carte au Mac (carte à une seule prise : appuie sur RESET). Le Mac voit une « Wireless Controller ».")
                Text("2. Sur la Vita, la manette passe en Wi-Fi (l'assistant le règle si la Vita est joignable). Le voyant de la carte devient vert quand la Vita envoie ses touches.")
                Text("Voyant : rouge clignotant lent = Wi-Fi introuvable (nom, 5 GHz seulement) · rouge clignotant rapide = mot de passe refusé · rouge fixe = connexion en cours · bleu = prête · violet = pas reconnue par le Mac · vert = la Vita joue.")
                    .font(.caption).foregroundColor(.secondary)
                Text("Rouge clignotant rapide alors que le mot de passe est bon, avec une box Wi-Fi 7 (Freebox Ultra…) : désactive le Wi-Fi 7 (802.11be) dans les réglages de la box.")
                    .font(.caption).foregroundColor(.secondary)
                    .fixedSize(horizontal: false, vertical: true)
                Text("Changer de box plus tard : « Changer seulement le Wi-Fi » (la Vita reste associée).")
                    .font(.caption).foregroundColor(.secondary)
                HStack {
                    Button("Vérifier l'adaptateur sur le Wi-Fi") { model.checkPadOnNetwork() }
                        .disabled(model.busy)
                    if let found = model.padFound {
                        Label(found, systemImage: "checkmark.circle.fill").foregroundColor(.green)
                    }
                }
                Text("Cherche la carte comme le fait la Vita, puis donne son adresse à la Vita (VitaShell ouvert, bouton SELECT).")
                    .font(.caption).foregroundColor(.secondary)
                HStack {
                    Button("Journal de la carte") { model.readPadLog() }
                        .disabled(model.busy || model.padPort.isEmpty)
                    Text("par la prise UART (la prise USB peut rester branchée). Carte à une seule prise (ESP32-S3-Zero, XIAO…) : pas de journal, utilise « Vérifier l'adaptateur sur le Wi-Fi ».")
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
            Text("Tu peux passer cette étape si tu utilises la manette Bluetooth.").foregroundColor(.secondary)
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
                    Text("ce Mac").font(.caption2).padding(.horizontal, 6).padding(.vertical, 1)
                        .background(Capsule().fill(Color.accentColor.opacity(0.2)))
                }
                Spacer()
                Text(net.has24GHz ? "2,4 GHz" : "5 GHz seulement")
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
        Text("Jouer à distance (facultatif)").font(.largeTitle.bold())
        Text("Pour jouer aux jeux du Mac, à la maison ou ailleurs (4G, autre Wi-Fi). L'image vient de **Sunshine** sur le Mac ; AirVita la reçoit lui-même (tuile « Jouer à distance »), l'application Moonlight reste disponible en secours. Les boutons passent par la manette Bluetooth à la maison, ou par l'adaptateur **AirVita Pad** (ESP32-S3) branché au Mac.")
            .fixedSize(horizontal: false, vertical: true)

        GroupBox("1. Sunshine sur le Mac") {
            VStack(alignment: .leading, spacing: 8) {
                HStack {
                    Image(systemName: sunshineInstalled ? "checkmark.circle.fill" : "circle.dashed")
                        .foregroundColor(sunshineInstalled ? .green : .secondary)
                    Text(sunshineInstalled ? "Sunshine est installé" : "Sunshine n'est pas installé")
                    Spacer()
                    Button("Télécharger Sunshine") { model.openSunshineDownload() }
                    Button("Ouvrir Sunshine") { model.openSunshine() }
                        .disabled(!sunshineInstalled)
                }
                Text("Prends le fichier « macOS » qui correspond à ton Mac (arm64 = Apple Silicon, x86_64 = Intel), installe-le, puis ouvre-le : il demande d'autoriser l'enregistrement de l'écran et l'accessibilité. Dans sa page de réglages (navigateur), crée un identifiant et un mot de passe.")
                    .font(.caption).foregroundColor(.secondary)
                    .fixedSize(horizontal: false, vertical: true)
                Button("Vérifier à nouveau") { sunshineInstalled = RemotePlay.sunshineInstalled }
                    .controlSize(.small)
                Divider()
                Text("Identifiant de la page de réglages de Sunshine : AirVita l'utilise pour taper tout seul le code d'appairage de la Vita (il reste sur ce Mac).")
                    .font(.caption).foregroundColor(.secondary)
                    .fixedSize(horizontal: false, vertical: true)
                HStack {
                    TextField("identifiant", text: $model.sunshineUser)
                        .textFieldStyle(.roundedBorder).frame(width: 160)
                    SecureField("mot de passe", text: $model.sunshinePassword)
                        .textFieldStyle(.roundedBorder).frame(width: 160)
                    Button("Enregistrer") { model.saveSunshineLogin() }
                    if model.sunshineLoginSaved {
                        Image(systemName: "checkmark.circle.fill").foregroundColor(.green)
                    }
                }
            }
            .frame(maxWidth: .infinity, alignment: .leading)
            .padding(4)
        }

        GroupBox("2. Adresse de la maison vue depuis Internet") {
            VStack(alignment: .leading, spacing: 8) {
                HStack {
                    TextField("adresse IP de la box ou nom (ex. maison.ddns.net)", text: $model.remoteHost)
                        .textFieldStyle(.roundedBorder)
                        .frame(width: 300)
                    Button("Trouver l'adresse de ma box") { model.findPublicIP() }
                        .disabled(model.busy)
                }
                HStack {
                    Text("Port de l'adaptateur :")
                    TextField("47820", text: $model.remotePort)
                        .textFieldStyle(.roundedBorder)
                        .frame(width: 80)
                }
                Text("Si l'adresse de ta box change de temps en temps, utilise plutôt un nom « DNS dynamique » (souvent proposé dans les réglages de la box).")
                    .font(.caption).foregroundColor(.secondary)
                    .fixedSize(horizontal: false, vertical: true)
            }
            .frame(maxWidth: .infinity, alignment: .leading)
            .padding(4)
        }

        GroupBox("3. Choisir et installer Moonlight sur la PS Vita") {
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
                    Picker("La tuile « Jouer à distance » ouvre :", selection: $model.tilePackage) {
                        ForEach(RemotePlay.packages.filter { model.selectedPackages.contains($0.titleID) }) {
                            Text($0.name).tag($0.titleID)
                        }
                    }
                    .frame(maxWidth: 460)
                }
                Picker("Qualité de l'image :", selection: $model.streamPreset) {
                    ForEach(StreamPreset.allCases) { Text($0.title).tag($0) }
                }
                .frame(maxWidth: 520)
                Toggle("Laisser Sunshine ouvrir ses ports sur la box (UPnP, si la box l'autorise)", isOn: $model.sunshineUPnP)
                Text("Le bouton télécharge les versions cochées, les installe avec VitaShell (écran FTP ouvert, bouton SELECT), ajoute le plugin manette, et enregistre les réglages. Rien n'est coché : seuls le plugin et les réglages sont installés.")
                    .font(.caption).foregroundColor(.secondary)
                    .fixedSize(horizontal: false, vertical: true)
                Button(model.remoteDone ? "Tout réinstaller" : "Tout installer et régler") { model.installRemoteOnVita() }
                    .disabled(model.busy || model.vitaIP.isEmpty)
                    .controlSize(.large)
                if model.vitaIP.isEmpty {
                    Text("Trouve d'abord la Vita à l'étape « PS Vita ».").font(.caption).foregroundColor(.orange)
                }
            }
            .frame(maxWidth: .infinity, alignment: .leading)
            .padding(4)
        }

        GroupBox("4. Réglages de la box (redirection de ports)") {
            VStack(alignment: .leading, spacing: 6) {
                Text("Dans l'interface de ta box, section « Redirection de ports » / « NAT » :")
                Text("• Vers le **Mac** (\(RemotePlay.macLocalIP())) : TCP **\(RemotePlay.sunshineTCP)** et UDP **\(RemotePlay.sunshineUDP)** (inutile si l'UPnP marche : le journal de Sunshine le dit)")
                Text("• Vers l'**adaptateur AirVita Pad** (son adresse est dans la liste des appareils de la box) : UDP **\(model.remotePort.isEmpty ? "47820" : model.remotePort)**")
                Text("Réserve aussi une adresse fixe (« bail DHCP statique ») au Mac et à l'adaptateur, sinon les règles finissent par pointer ailleurs. N'ouvre pas les ports 47990 (réglages de Sunshine) ni 47800 (agent AirVita).")
                    .font(.caption).foregroundColor(.secondary)
            }
            .fixedSize(horizontal: false, vertical: true)
            .frame(maxWidth: .infinity, alignment: .leading)
            .padding(4)
        }

        GroupBox("5. Première connexion (à la maison)") {
            VStack(alignment: .leading, spacing: 6) {
                Text("1. Redémarre la Vita (pour le plugin) et Sunshine (pour l'UPnP).")
                Text("2. Dans AirVita, touche **Jouer à distance**, puis **Appairer** : le code s'affiche et l'agent le tape dans Sunshine (sinon : Sunshine > **PIN**).")
                Text("3. Touche un jeu de la liste. SELECT + START (2 s) pour revenir à AirVita ; l'écran de la Vita sert de souris.")
                Text("4. Hors de chez toi, choisis **Internet** en haut de la page : AirVita passe par l'adresse de la box.")
                Text("Journal du plugin manette sur la Vita : ux0:data/AirVita/remote_pad.log")
                    .font(.caption).foregroundColor(.secondary)
            }
            .fixedSize(horizontal: false, vertical: true)
            .frame(maxWidth: .infinity, alignment: .leading)
            .padding(4)
        }

        HStack {
            NextButton(to: .done)
            Text("Tu peux passer cette étape et y revenir plus tard.").foregroundColor(.secondary)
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
