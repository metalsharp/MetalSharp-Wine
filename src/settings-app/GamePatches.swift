// Game fixes: Game Specific Patched Files, which the app carries
// (Contents/Resources/GamePatches, scripts/build-settings-app.sh), applied
// where their games are installed in the bottles and prefixes it knows
// (Installations.swift), each the way its README says:
//
//   Quake 4: legacy-display-modes.reg into the prefix or bottle
//     (apply-display-modes.sh, which stops its wineserver: it waits while the
//     prefix's programs run), and autoexec.cfg into the game's q4base.
//   SpaceEngine: winemac.so, Wolfenstein: The New Order: xaudio2_7.dll, into
//     MetalSharp's Wine 11.17, the Wine they were built from; elsewhere they
//     are not applied.
//   City of Heroes (Homecoming): -useARBassembly 1 in the Homecoming
//     launcher's extra launch parameters of its live profile, which unlocks
//     bloom, depth of field, desaturation and shader quality on a GL vendor
//     the client does not know (issue #94); waits while the launcher runs.
//
// A fix that is in place already is left alone, so applying is done each time
// the app opens; a file it replaces is first copied to
// ~/Library/Application Support/WineMetalGL/Backups, under its own path (the
// first time only, so the backup is the file from before any fix). The Wine
// Fixes switch turns all of it off. Games that run natively on the arm64
// core have fixes of their own (Arm64Fixes.swift), in the card's Arm64
// Fixes section.

import CryptoKit
import Foundation
import SwiftUI

struct GameFix: Identifiable, Sendable {
    enum State: Sendable { case applied, inPlace, waiting, notApplicable, failed }
    let game: String
    let place: String
    let state: State
    let detail: String
    var id: String { game + "\u{0}" + place }
}

@MainActor
final class GamePatches: ObservableObject {
    @Published var enabled: Bool {
        didSet { AppEnvironment.defaults.set(enabled, forKey: Self.enabledKey) }
    }
    @Published private(set) var results: [GameFix] = []
    @Published private(set) var busy = false
    private static let enabledKey = "applyGameFixes"

    init() {
        enabled = AppEnvironment.defaults.object(forKey: Self.enabledKey) as? Bool ?? true
    }

    var carried: URL? {
        guard let dir = Bundle.main.resourceURL?.appendingPathComponent("GamePatches"),
              FileManager.default.fileExists(atPath: dir.path) else { return nil }
        return dir
    }

    func apply(to targets: [WineTarget]) async {
        guard enabled, !busy, let carried else { return }
        busy = true
        defer { busy = false }
        let patcher = GamePatcher(fixes: carried, home: AppEnvironment.home)
        results = await Task.detached { patcher.apply(to: targets) }.value
    }
}

/// The work, off the main thread.
struct GamePatcher: Sendable {
    let fixes: URL
    let home: URL
    var backups: URL { home.appendingPathComponent("Library/Application Support/WineMetalGL/Backups", isDirectory: true) }

    enum Game: CaseIterable {
        case quake4, spaceEngine, wolfenstein, cityOfHeroes

        var title: String {
            switch self {
            case .quake4: "Quake 4"
            case .spaceEngine: "SpaceEngine"
            case .wolfenstein: "Wolfenstein: The New Order"
            case .cityOfHeroes: "City of Heroes (Homecoming)"
            }
        }

        var folder: String {
            switch self {
            case .quake4: "Quake 4"
            case .spaceEngine: "SpaceEngine"
            case .wolfenstein: "Wolfenstein The New Order"
            case .cityOfHeroes: "City of Heroes (Homecoming)"
            }
        }

        /// The program that says the game is there (in its folder, or up to `depth` below).
        var executable: String {
            switch self {
            case .quake4: "quake4.exe"
            case .spaceEngine: "spaceengine.exe"
            case .wolfenstein: "wolfneworder_x64.exe"
            case .cityOfHeroes: "cityofheroes.exe"
            }
        }

        /// How far below a game folder the program may be: Homecoming keeps
        /// its client in bin\win64\live (and bin\win32\live).
        var depth: Int { self == .cityOfHeroes ? 3 : 2 }

        /// For a fix to a Wine: the file it replaces, under lib/wine.
        var wineFile: String? {
            switch self {
            case .quake4, .cityOfHeroes: nil
            case .spaceEngine: "x86_64-unix/winemac.so"
            case .wolfenstein: "x86_64-windows/xaudio2_7.dll"
            }
        }
    }

    func apply(to targets: [WineTarget]) -> [GameFix] {
        var results: [GameFix] = []
        var seen = Set<String>()
        for target in targets {
            let found = GameFinder(home: home).games(in: target)
            for game in Game.allCases {
                for folder in found[game] ?? [] {
                    // A fix to a Wine is made (and shown) once, for the first prefix it was found in.
                    // Homecoming's 32- and 64-bit clients are one install.
                    let place = game == .cityOfHeroes ? Self.homecomingRoot(folder) : folder
                    let key = game.wineFile != nil ? "\(game.folder)\u{0}\(target.wine?.standardizedFileURL.path ?? target.id)"
                                                   : "\(game.folder)\u{0}\(place.standardizedFileURL.path)"
                    guard seen.insert(key).inserted else { continue }
                    switch game {
                    case .quake4: results.append(quake4(target, folder))
                    case .spaceEngine, .wolfenstein: results.append(wineFix(game, target))
                    case .cityOfHeroes: results.append(cityOfHeroes(target, folder))
                    }
                }
            }
        }
        return results
    }

    // MARK: Quake 4

    private func quake4(_ target: WineTarget, _ folder: URL) -> GameFix {
        var done: [String] = []
        var inPlace: [String] = []
        var problems: [String] = []
        var waiting = false
        let source = fixes.appendingPathComponent("Quake 4")

        // autoexec.cfg: r_useSMP 1. One that the player has is kept and the
        // line added to it, unless it sets r_useSMP itself.
        if let base = Self.child(folder, named: "q4base") {
            let autoexec = base.appendingPathComponent("autoexec.cfg")
            let ours = (try? String(contentsOf: source.appendingPathComponent("autoexec.cfg"), encoding: .utf8)) ?? ""
            do {
                if let theirs = try? String(contentsOf: autoexec, encoding: .utf8) {
                    if theirs.lowercased().contains("r_usesmp") {
                        inPlace.append("autoexec.cfg")
                    } else {
                        try backUp(autoexec)
                        try (theirs + (theirs.hasSuffix("\n") || theirs.isEmpty ? "" : "\n") + ours)
                            .write(to: autoexec, atomically: true, encoding: .utf8)
                        done.append("autoexec.cfg")
                    }
                } else {
                    try ours.write(to: autoexec, atomically: true, encoding: .utf8)
                    done.append("autoexec.cfg")
                }
            } catch {
                problems.append("autoexec.cfg: \(error.localizedDescription)")
            }
        }

        // The display modes, prefix-wide.
        if Self.emulatesModeset(target.prefix) {
            inPlace.append("display modes")
        } else if Self.wineRunning(target.prefix) {
            waiting = true
        } else {
            var arguments = [source.appendingPathComponent("apply-display-modes.sh").path, target.prefix.path]
            if target.kind == .prefix, let wine = target.wine { arguments.append(wine.appendingPathComponent("bin/wine").path) }
            do {
                try backUp(target.prefix.appendingPathComponent("user.reg"))
                let (status, output) = Installations.executeNow(URL(fileURLWithPath: "/bin/sh"), arguments, ["WINEDEBUG": "-all"])
                if status == 0 {
                    done.append("display modes")
                } else {
                    problems.append("display modes: " + output.trimmingCharacters(in: .whitespacesAndNewlines).suffix(400))
                }
            } catch {
                problems.append("display modes: \(error.localizedDescription)")
            }
        }

        let state: GameFix.State = !problems.isEmpty ? .failed : !done.isEmpty ? .applied : waiting ? .waiting : .inPlace
        var detail: [String] = []
        if !done.isEmpty { detail.append("Applied " + ListFormatter.localizedString(byJoining: done) + ".") }
        if !inPlace.isEmpty && done.isEmpty && !waiting { detail.append("In place.") }
        if waiting { detail.append("The display modes apply once the programs running in \(target.name) quit.") }
        detail += problems
        return GameFix(game: Game.quake4.title, place: target.name, state: state, detail: detail.joined(separator: " "))
    }

    // MARK: City of Heroes (Homecoming)

    /// The client grants bloom, tonemapping, depth of field and desaturation
    /// (and the shader quality levels built on them) only to GL vendors it
    /// knows, NVIDIA and ATI, or with useARBassembly set: the Homecoming
    /// launcher passes it with its live profile's "Extra launch parameters"
    /// (settings.json, profiles.live.launchargs). Parameters the player has
    /// are kept. The launcher writes settings.json as it quits, so the fix
    /// waits while one runs.
    static let cityOfHeroesSwitch = "-useARBassembly 1"

    /// A Homecoming launcher (...\\bin\\win64\\launcher.exe or win32) runs.
    static func homecomingLauncherRunning() -> Bool {
        Installations.executeNow(URL(fileURLWithPath: "/usr/bin/pgrep"), ["-if", #"\\bin\\win(64|32)\\launcher\.exe"#]).0 == 0
    }

    /// The Homecoming folder of a client found in bin/win64/live.
    static func homecomingRoot(_ client: URL) -> URL {
        client.deletingLastPathComponent().deletingLastPathComponent().deletingLastPathComponent()
    }

    private func cityOfHeroes(_ target: WineTarget, _ client: URL) -> GameFix {
        func result(_ state: GameFix.State, _ detail: String) -> GameFix {
            GameFix(game: Game.cityOfHeroes.title, place: target.name, state: state, detail: detail)
        }
        let root = Self.homecomingRoot(client)
        let launcher = root.appendingPathComponent("settings/launcher")
        let settings = launcher.appendingPathComponent("settings.json")
        guard let data = try? Data(contentsOf: settings),
              var json = try? JSONSerialization.jsonObject(with: data) as? [String: Any] else {
            return result(.notApplicable, "No Homecoming launcher settings in \(root.lastPathComponent): run the launcher once.")
        }
        var profiles = json["profiles"] as? [String: Any] ?? [:]
        var live = profiles["live"] as? [String: Any] ?? [:]
        let arguments = (live["launchargs"] as? String ?? "").trimmingCharacters(in: .whitespaces)
        if arguments.lowercased().contains("usearbassembly") { return result(.inPlace, "In place.") }
        if Self.homecomingLauncherRunning() {
            return result(.waiting, "Applies once the Homecoming launcher quits.")
        }
        live["launchargs"] = arguments.isEmpty ? Self.cityOfHeroesSwitch : arguments + " " + Self.cityOfHeroesSwitch
        profiles["live"] = live
        json["profiles"] = profiles
        do {
            try backUp(settings)
            let out = try JSONSerialization.data(withJSONObject: json, options: [.prettyPrinted, .sortedKeys])
            try out.write(to: settings, options: .atomic)
            return result(.applied, "Added \(Self.cityOfHeroesSwitch) to the launcher's extra launch parameters.")
        } catch {
            return result(.failed, error.localizedDescription)
        }
    }

    /// user.reg has [Software\\Wine\\X11 Driver] "EmulateModeset"="Y".
    static func emulatesModeset(_ prefix: URL) -> Bool {
        guard let text = try? String(contentsOf: prefix.appendingPathComponent("user.reg"), encoding: .utf8) else { return false }
        var inDriver = false
        for line in text.split(separator: "\n") {
            let lower = line.lowercased()
            if line.hasPrefix("[") {
                inDriver = lower.hasPrefix("[software\\\\wine\\\\x11 driver]")
            } else if inDriver, lower.hasPrefix("\"emulatemodeset\"=") {
                return ["\"y", "\"1", "\"t"].contains { lower.dropFirst("\"emulatemodeset\"=".count).hasPrefix($0) }
            }
        }
        return false
    }

    /// apply-display-modes.sh stops the prefix's wineserver, and with it what
    /// runs there, so it waits while the prefix's programs run: while its
    /// wineserver's socket is there, /tmp/.wine-<uid>/server-<device>-<inode>
    /// (of the prefix directory), and a wineserver runs.
    static func wineRunning(_ prefix: URL) -> Bool {
        var info = stat()
        guard stat(prefix.path, &info) == 0 else { return false }
        let socket = "/tmp/.wine-\(getuid())/server-\(String(UInt64(info.st_dev), radix: 16))-\(String(UInt64(info.st_ino), radix: 16))/socket"
        guard FileManager.default.fileExists(atPath: socket) else { return false }
        return Installations.executeNow(URL(fileURLWithPath: "/usr/bin/pgrep"), ["-x", "wineserver"]).0 == 0
    }

    // MARK: SpaceEngine, Wolfenstein: The New Order

    private func wineFix(_ game: Game, _ target: WineTarget) -> GameFix {
        func result(_ state: GameFix.State, _ detail: String) -> GameFix {
            GameFix(game: game.title, place: target.name, state: state, detail: detail)
        }
        let metalsharp = home.appendingPathComponent(".metalsharp/runtime/wine").standardizedFileURL.path
        guard target.kind == .prefix, let wine = target.wine, wine.standardizedFileURL.path == metalsharp else {
            return result(.notApplicable, "Its fix is built for MetalSharp's Wine 11.17; \(target.name) runs another Wine.")
        }
        let (status, version) = Installations.executeNow(wine.appendingPathComponent("bin/wine"), ["--version"], ["WINEDEBUG": "-all"])
        guard status == 0, version.hasPrefix("wine-11.17") else {
            return result(.notApplicable, "Its fix is built for MetalSharp's Wine 11.17, not \(version.trimmingCharacters(in: .whitespacesAndNewlines)).")
        }
        guard let file = game.wineFile else { return result(.failed, "No file.") }
        let source = fixes.appendingPathComponent(game.folder).appendingPathComponent((file as NSString).lastPathComponent)
        let destination = wine.appendingPathComponent("lib/wine").appendingPathComponent(file)
        guard FileManager.default.fileExists(atPath: destination.path) else {
            return result(.failed, "\(destination.path) is missing.")
        }
        let installed = Self.sha256(destination)
        let fixed = [Self.sha256(source), sourceHashes()["\(game.folder)/\(source.lastPathComponent)"]]
        if let installed, fixed.contains(installed) {
            return result(.inPlace, "In place in MetalSharp's Wine.")
        }
        do {
            try backUp(destination)
            try Self.replace(destination, with: source)
            // A copy keeps its signature (the release's Developer ID one); a
            // build without one gets an ad hoc one, as the install scripts do.
            if destination.pathExtension == "so",
               Installations.executeNow(URL(fileURLWithPath: "/usr/bin/codesign"), ["--verify", destination.path]).0 != 0 {
                _ = Installations.executeNow(URL(fileURLWithPath: "/usr/bin/codesign"), ["-f", "-s", "-", destination.path])
            }
            return result(.applied, "Installed \((file as NSString).lastPathComponent) into MetalSharp's Wine.")
        } catch {
            return result(.failed, error.localizedDescription)
        }
    }

    /// SOURCE-SHA256: the fixed files before they were signed for the app,
    /// as their folders' READMEs give them (installed by hand, they are in place).
    private func sourceHashes() -> [String: String] {
        let text = (try? String(contentsOf: fixes.appendingPathComponent("SOURCE-SHA256"), encoding: .utf8)) ?? ""
        var hashes: [String: String] = [:]
        for line in text.split(separator: "\n") {
            let parts = line.split(separator: " ", maxSplits: 1)
            guard parts.count == 2 else { continue }
            hashes[parts[1].trimmingCharacters(in: CharacterSet(charactersIn: " *"))] = String(parts[0])
        }
        return hashes
    }

    // MARK: Files

    /// The file as it was before any fix: copied the first time only.
    private func backUp(_ file: URL) throws {
        let fm = FileManager.default
        guard fm.fileExists(atPath: file.path) else { return }
        let backup = backups.appendingPathComponent(String(file.resolvingSymlinksInPath().path.dropFirst()))
        guard !fm.fileExists(atPath: backup.path) else { return }
        try fm.createDirectory(at: backup.deletingLastPathComponent(), withIntermediateDirectories: true)
        try fm.copyItem(at: file, to: backup)
    }

    /// In one step (rename), so a program that has the old one open keeps it.
    static func replace(_ destination: URL, with source: URL) throws {
        let fm = FileManager.default
        let staged = destination.deletingLastPathComponent().appendingPathComponent(".\(destination.lastPathComponent).winemetalgl")
        try? fm.removeItem(at: staged)
        try fm.copyItem(at: source, to: staged)
        if let mode = try fm.attributesOfItem(atPath: destination.path)[.posixPermissions] {
            try fm.setAttributes([.posixPermissions: mode], ofItemAtPath: staged.path)
        }
        guard rename(staged.path, destination.path) == 0 else {
            let error = NSError(domain: NSPOSIXErrorDomain, code: Int(errno))
            try? fm.removeItem(at: staged)
            throw error
        }
    }

    static func sha256(_ file: URL) -> String? {
        guard let handle = try? FileHandle(forReadingFrom: file) else { return nil }
        defer { try? handle.close() }
        var hash = SHA256()
        while let chunk = try? handle.read(upToCount: 1 << 20), !chunk.isEmpty { hash.update(data: chunk) }
        return hash.finalize().map { String(format: "%02x", $0) }.joined()
    }

    /// A directory's entry by name, whatever its case.
    static func child(_ dir: URL, named name: String) -> URL? {
        let entries = (try? FileManager.default.contentsOfDirectory(atPath: dir.path)) ?? []
        return entries.first { $0.lowercased() == name.lowercased() }.map { dir.appendingPathComponent($0) }
    }
}

/// Where a bottle or prefix has its games: Steam's libraries (from
/// libraryfolders.vdf, wherever they are), GOG's folders, Program Files, and
/// the game folders MetalSharp records for it.
struct GameFinder {
    let home: URL

    func games(in target: WineTarget) -> [GamePatcher.Game: [URL]] {
        var found: [GamePatcher.Game: [URL]] = [:]
        var seen = Set<String>()
        for folder in gameFolders(target.prefix) {
            for (game, at) in Self.look(in: folder, depth: 3)
            where at.pathComponents.count - folder.pathComponents.count <= game.depth && seen.insert(game.folder + at.path).inserted {
                found[game, default: []].append(at)
            }
        }
        return found
    }

    /// Folders that may each be a game's.
    private func gameFolders(_ prefix: URL) -> [URL] {
        let fm = FileManager.default
        let driveC = prefix.appendingPathComponent("drive_c")
        var containers: [URL] = []
        var folders: [URL] = []
        for steam in ["Program Files (x86)/Steam", "Program Files/Steam"].map({ driveC.appendingPathComponent($0) })
        where fm.fileExists(atPath: steam.path) {
            var libraries = [steam]
            for vdf in ["steamapps/libraryfolders.vdf", "config/libraryfolders.vdf"] {
                let text = (try? String(contentsOf: steam.appendingPathComponent(vdf), encoding: .utf8)) ?? ""
                libraries += Self.vdfPaths(text).compactMap { unixPath($0, prefix: prefix) }
            }
            containers += libraries.map { $0.appendingPathComponent("steamapps/common") }
        }
        containers += ["GOG Games", "Program Files (x86)/GOG Galaxy/Games", "Program Files/GOG Galaxy/Games",
                       "Program Files (x86)", "Program Files", "Games"].map { driveC.appendingPathComponent($0) }
        folders += metalsharpFolders(prefix)

        for container in containers {
            for entry in (try? fm.contentsOfDirectory(at: container, includingPropertiesForKeys: [.isDirectoryKey])) ?? [] {
                if (try? entry.resourceValues(forKeys: [.isDirectoryKey]).isDirectory) == true { folders.append(entry) }
            }
        }
        var seen = Set<String>()
        return folders.filter { seen.insert($0.resolvingSymlinksInPath().path).inserted }
    }

    /// MetalSharp's records: bottles/*/bottle.json (game_install_path, for
    /// its prefix_path) and, for the GOG prefix, gog/library.json.
    private func metalsharpFolders(_ prefix: URL) -> [URL] {
        let metalsharp = home.appendingPathComponent(".metalsharp")
        var folders: [URL] = []
        let bottles = metalsharp.appendingPathComponent("bottles")
        for bottle in (try? FileManager.default.contentsOfDirectory(at: bottles, includingPropertiesForKeys: nil)) ?? [] {
            guard let data = try? Data(contentsOf: bottle.appendingPathComponent("bottle.json")),
                  let json = try? JSONSerialization.jsonObject(with: data) as? [String: Any],
                  let prefixPath = json["prefix_path"] as? String,
                  URL(fileURLWithPath: prefixPath).standardizedFileURL.path == prefix.standardizedFileURL.path,
                  let path = json["game_install_path"] as? String, !path.isEmpty else { continue }
            folders.append(URL(fileURLWithPath: path))
        }
        if prefix.standardizedFileURL.path == bottles.appendingPathComponent("gog-prefix/prefix").standardizedFileURL.path,
           let data = try? Data(contentsOf: metalsharp.appendingPathComponent("gog/library.json")),
           let json = try? JSONSerialization.jsonObject(with: data) as? [String: Any],
           let games = json["games"] as? [[String: Any]] {
            for game in games where game["installed"] as? Bool == true {
                if let path = game["gameFolder"] as? String, !path.isEmpty { folders.append(URL(fileURLWithPath: path)) }
            }
        }
        return folders
    }

    /// "path" values in a libraryfolders.vdf (C:\\Program Files (x86)\\Steam, Z:\\Volumes\\…).
    static func vdfPaths(_ text: String) -> [String] {
        text.split(separator: "\n").compactMap { line in
            let fields = line.split(separator: "\"").map(String.init).filter { !$0.trimmingCharacters(in: .whitespaces).isEmpty }
            guard fields.count == 2, fields[0].lowercased() == "path" else { return nil }
            return fields[1].replacingOccurrences(of: "\\\\", with: "\\")
        }
    }

    /// A Windows path in the prefix (C:\…, Z:\…), through its dosdevices.
    func unixPath(_ windows: String, prefix: URL) -> URL? {
        let chars = Array(windows)
        guard chars.count >= 2, chars[1] == ":", chars[0].isLetter else { return nil }
        let drive = prefix.appendingPathComponent("dosdevices/\(chars[0].lowercased()):")
        let rest = String(chars.dropFirst(2)).split(whereSeparator: { $0 == "\\" || $0 == "/" }).joined(separator: "/")
        return rest.isEmpty ? drive : drive.appendingPathComponent(rest)
    }

    /// The games whose program is in the folder, or in one up to `depth` below it.
    static func look(in folder: URL, depth: Int) -> [(GamePatcher.Game, URL)] {
        let fm = FileManager.default
        guard let entries = try? fm.contentsOfDirectory(at: folder, includingPropertiesForKeys: [.isDirectoryKey]) else { return [] }
        var found: [(GamePatcher.Game, URL)] = []
        let names = Set(entries.map { $0.lastPathComponent.lowercased() })
        for game in GamePatcher.Game.allCases where names.contains(game.executable) { found.append((game, folder)) }
        guard found.isEmpty, depth > 0 else { return found }
        for entry in entries where (try? entry.resourceValues(forKeys: [.isDirectoryKey]).isDirectory) == true {
            let name = entry.lastPathComponent.lowercased()
            if name.hasPrefix("_") || name.hasPrefix(".") || name == "windows" { continue }
            found += look(in: entry, depth: depth - 1)
        }
        return found
    }
}

// MARK: - The card

/// Game Fixes: the Wine fixes (this file) and the arm64 fixes
/// (Arm64Fixes.swift), each a section with switches of its own.
struct GameFixesCard: View {
    @ObservedObject var fixes: GamePatches
    @ObservedObject var native: NativeFixes
    @ObservedObject var installations: Installations

    private var wineSummary: String {
        if fixes.carried == nil || !fixes.enabled { return "Off" }
        if fixes.busy { return "Applying…" }
        let fixed = fixes.results.filter { $0.state == .applied || $0.state == .inPlace }.count
        if fixes.results.contains(where: { $0.state == .failed }) { return "A fix failed" }
        return fixed == 0 ? "No games to fix" : fixed == 1 ? "1 game fixed" : "\(fixed) fixed"
    }

    private var nativeSummary: String {
        if native.carried == nil { return "Not in this build" }
        let on = [native.minecraft ? "Minecraft" : nil, native.openmw ? "OpenMW" : nil].compactMap { $0 }
        if on.isEmpty { return "Off" }
        if native.busy { return "Applying…" }
        if native.results.contains(where: { $0.state == .failed }) { return "A fix failed" }
        return ListFormatter.localizedString(byJoining: on)
    }

    var body: some View {
        CollapsibleCard("Game Fixes", systemImage: "wrench.and.screwdriver", summary: "Wine: \(wineSummary) · Arm64: \(nativeSummary)") {
            EmptyView()
        } content: {
            ChildSection("Wine Fixes", systemImage: "wineglass", summary: wineSummary) {
                Toggle("Apply Wine Fixes", isOn: $fixes.enabled)
                    .toggleStyle(.switch)
                    .controlSize(.small)
                    .labelsHidden()
                    .disabled(fixes.carried == nil)
                    .onChange(of: fixes.enabled) { _, on in
                        if on { Task { await fixes.apply(to: installations.targets) } }
                    }
            } content: {
                Text(fixes.carried == nil ? "This build of WineMetalGL Settings carries no game fixes."
                     : !fixes.enabled ? "Wine fixes are not applied."
                     : fixes.results.isEmpty ? "Fixes Quake 4, SpaceEngine and Wolfenstein: The New Order where they are installed. None of them is installed here."
                     : "Fixes Quake 4, SpaceEngine and Wolfenstein: The New Order where they are installed, keeping a copy of each file it replaces.")
                    .font(.callout)
                    .foregroundStyle(.secondary)
                    .fixedSize(horizontal: false, vertical: true)
                if fixes.enabled { FixResults(results: fixes.results) }
            }
            ChildSection("Arm64 Fixes", systemImage: "cpu", summary: nativeSummary) {
                EmptyView()
            } content: {
                Text(native.carried == nil ? "This build of WineMetalGL Settings carries no arm64 core."
                     : "Native games on the arm64 core, outside Wine. Each fix has its own switch; turning one off puts back what it changed.")
                    .font(.callout)
                    .foregroundStyle(.secondary)
                    .fixedSize(horizontal: false, vertical: true)
                NativeFixRow(title: "Minecraft", isOn: $native.minecraft, available: native.carried != nil,
                             detail: "Prism Launcher instances, Minecraft Launcher installations and Modrinth App instances get the JVM arguments that load WineMetalGL (OpenGL 4.6), for Minecraft 1.21 and 26.",
                             results: native.results.filter { $0.game == NativePatcher.minecraftTitle }) {
                    Task { await native.apply() }
                }
                NativeFixRow(title: "OpenMW", isOn: $native.openmw, available: native.carried != nil,
                             detail: "OpenMW.app in Applications runs Morrowind on WineMetalGL (OpenGL 4.6) instead of Apple's OpenGL 2.1.",
                             results: native.results.filter { $0.game == NativePatcher.openmwTitle }) {
                    Task { await native.apply() }
                }
            }
        }
    }
}

/// A game's arm64 fix: its switch, what it does, and what it did.
struct NativeFixRow: View {
    let title: String
    @Binding var isOn: Bool
    let available: Bool
    let detail: String
    let results: [GameFix]
    let changed: () -> Void

    var body: some View {
        VStack(alignment: .leading, spacing: 4) {
            HStack {
                Text(title).fontWeight(.medium)
                Spacer(minLength: 8)
                Toggle(title, isOn: $isOn)
                    .toggleStyle(.switch)
                    .controlSize(.small)
                    .labelsHidden()
                    .disabled(!available)
                    .onChange(of: isOn) { _, _ in changed() }
            }
            Text(detail)
                .font(.caption)
                .foregroundStyle(.secondary)
                .fixedSize(horizontal: false, vertical: true)
            FixResults(results: results)
        }
        .padding(.top, 2)
    }
}

/// Each fix's place and what happened there.
struct FixResults: View {
    let results: [GameFix]

    var body: some View {
        ForEach(results) { fix in
            HStack(alignment: .firstTextBaseline, spacing: 8) {
                Image(systemName: symbol(fix.state)).foregroundStyle(color(fix.state)).frame(width: 18)
                VStack(alignment: .leading, spacing: 1) {
                    Text("\(fix.game) · \(fix.place)").lineLimit(1)
                    Text(fix.detail)
                        .font(.caption)
                        .foregroundStyle(.secondary)
                        .fixedSize(horizontal: false, vertical: true)
                }
            }
        }
    }

    private func symbol(_ state: GameFix.State) -> String {
        switch state {
        case .applied, .inPlace: "checkmark.circle"
        case .waiting: "clock"
        case .notApplicable: "minus.circle"
        case .failed: "exclamationmark.triangle"
        }
    }

    private func color(_ state: GameFix.State) -> Color {
        switch state {
        case .applied, .inPlace: .green
        case .waiting, .notApplicable: .secondary
        case .failed: .orange
        }
    }
}

/// A dropdown inside a card: CollapsibleCard's header, on a lighter
/// background instead of a card of its own.
struct ChildSection<Accessory: View, Content: View>: View {
    let title: String
    let systemImage: String
    let summary: String
    @ViewBuilder let accessory: Accessory
    @ViewBuilder let content: Content
    @StateObject private var state = CollapsibleCard<EmptyView, EmptyView>.Openness()

    init(_ title: String, systemImage: String, summary: String = "",
         @ViewBuilder accessory: () -> Accessory, @ViewBuilder content: () -> Content) {
        self.title = title
        self.systemImage = systemImage
        self.summary = summary
        self.accessory = accessory()
        self.content = content()
    }

    var body: some View {
        VStack(alignment: .leading, spacing: 8) {
            HStack(spacing: 8) {
                Button {
                    withAnimation(.snappy(duration: 0.2)) { state.open.toggle() }
                } label: {
                    HStack(spacing: 8) {
                        Image(systemName: "chevron.right")
                            .font(.caption2.weight(.semibold))
                            .foregroundStyle(.secondary)
                            .rotationEffect(.degrees(state.open ? 90 : 0))
                            .frame(width: 10)
                        Label(title, systemImage: systemImage).font(.subheadline.weight(.semibold))
                        if !state.open && !summary.isEmpty {
                            Text(summary)
                                .font(.caption)
                                .foregroundStyle(.secondary)
                                .lineLimit(1)
                                .truncationMode(.tail)
                        }
                        Spacer(minLength: 0)
                    }
                    .contentShape(Rectangle())
                }
                .buttonStyle(.plain)
                .accessibilityLabel(title)
                .accessibilityValue(state.open ? "Expanded" : "Collapsed")
                accessory
            }
            if state.open { content }
        }
        .padding(10)
        .frame(maxWidth: .infinity, alignment: .leading)
        .background(.quaternary.opacity(0.35), in: RoundedRectangle(cornerRadius: 10, style: .continuous))
    }
}
