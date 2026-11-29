// Per-game frame rate limits: WINEMETALGL_MAX_FRAME_RATE in winemetalgl.conf
// beside a game's .exe, which WineMetalGL reads when the game starts (over
// the settings file's limit, under the environment's; issue #76). The file
// is the setting: the app remembers which games it wrote to and reads each
// one's limit back from its file, so a limit changed or removed by hand shows
// as it is. Other lines of the file stay.

import AppKit
import SwiftUI
import UniformTypeIdentifiers

struct PerGameFrameLimit: Identifiable, Equatable {
    let program: URL   // the game's .exe
    var rate: String   // "" when its file sets none
    var id: String { program.path }
    var conf: URL { program.deletingLastPathComponent().appendingPathComponent("winemetalgl.conf") }
}

@MainActor
final class PerGameFrameLimits: ObservableObject {
    @Published private(set) var games: [PerGameFrameLimit] = []
    @Published var error: String?
    private static let key = "perGameFrameLimits"
    private static let setting = "WINEMETALGL_MAX_FRAME_RATE"

    init() { reload() }

    /// The games the app wrote a limit for, with their files' limits now.
    func reload() {
        let paths = AppEnvironment.defaults.stringArray(forKey: Self.key) ?? []
        games = paths.map { path in
            var game = PerGameFrameLimit(program: URL(fileURLWithPath: path), rate: "")
            game.rate = Self.rate(in: game.conf)
            return game
        }
    }

    /// Chooses a game's .exe and gives it `rate`.
    func add(rate: String) {
        let panel = NSOpenPanel()
        panel.title = "Choose the Game's Program"
        panel.message = "Choose the .exe that draws the game, not its launcher (eu4.exe, hl.exe)."
        panel.prompt = "Limit"
        panel.canChooseDirectories = false
        panel.allowsMultipleSelection = false
        panel.treatsFilePackagesAsDirectories = true
        if let exe = UTType(filenameExtension: "exe") { panel.allowedContentTypes = [exe] }
        let crossover = AppEnvironment.home.appendingPathComponent("Library/Application Support/CrossOver/Bottles")
        if FileManager.default.fileExists(atPath: crossover.path) { panel.directoryURL = crossover }
        guard panel.runModal() == .OK, let program = panel.url else { return }
        set(program, rate: rate)
    }

    /// Writes `rate` into the game's file ("" removes the limit and, with it,
    /// the game from the list).
    func set(_ program: URL, rate: String) {
        let game = PerGameFrameLimit(program: program, rate: rate)
        do {
            try Self.write(rate, to: game.conf)
        } catch {
            self.error = "\(game.conf.path): \(error.localizedDescription)"
            return
        }
        var paths = AppEnvironment.defaults.stringArray(forKey: Self.key) ?? []
        paths.removeAll { $0 == program.path }
        if !rate.isEmpty { paths.append(program.path) }
        AppEnvironment.defaults.set(paths, forKey: Self.key)
        reload()
    }

    // MARK: The file

    static func rate(in conf: URL) -> String {
        let text = (try? String(contentsOf: conf, encoding: .utf8)) ?? ""
        var rate = ""
        for line in text.split(whereSeparator: \.isNewline) {
            let parts = line.split(separator: "=", maxSplits: 1).map { $0.trimmingCharacters(in: .whitespaces) }
            if parts.count == 2, parts[0] == setting, (Double(parts[1]) ?? 0) > 0 { rate = parts[1] }
        }
        return rate
    }

    /// The file with its limit line replaced (or removed); a file left with
    /// nothing but this app's comment goes.
    static func write(_ rate: String, to conf: URL) throws {
        let comment = "# WineMetalGL settings for this game, written by WineMetalGL Settings."
        let text = (try? String(contentsOf: conf, encoding: .utf8)) ?? ""
        var lines = text.split(whereSeparator: \.isNewline).map(String.init).filter { line in
            let name = line.split(separator: "=", maxSplits: 1).first?.trimmingCharacters(in: .whitespaces)
            return name != setting
        }
        if !rate.isEmpty {
            if lines.isEmpty { lines.append(comment) }
            lines.append("\(setting)=\(rate)")
        }
        if lines.allSatisfy({ $0 == comment || $0.trimmingCharacters(in: .whitespaces).isEmpty }) {
            if FileManager.default.fileExists(atPath: conf.path) { try FileManager.default.removeItem(at: conf) }
            return
        }
        try (lines.joined(separator: "\n") + "\n").write(to: conf, atomically: true, encoding: .utf8)
    }
}

/// The Frame Rate Limit card's per-game section.
struct PerGameFrameLimitsSection: View {
    @ObservedObject var limits: PerGameFrameLimits
    /// The global limit: a new game starts from it (or 60).
    let globalRate: String

    private var summary: String {
        switch limits.games.count {
        case 0: "None"
        case 1: "1 game"
        default: "\(limits.games.count) games"
        }
    }

    var body: some View {
        ChildSection("Per-Game Limits", systemImage: "gamecontroller", summary: summary) {
            Button {
                limits.add(rate: globalRate.isEmpty ? "60" : globalRate)
            } label: {
                Label("Add Game…", systemImage: "plus")
            }
            .glassButton(prominent: false)
            .controlSize(.small)
        } content: {
            if limits.games.isEmpty {
                Text("A game can have a limit of its own, over the one above.")
                    .font(.callout)
                    .foregroundStyle(.secondary)
            } else {
                // Many games scroll here rather than lengthen the window.
                ScrollView(.vertical) {
                    VStack(alignment: .leading, spacing: 8) {
                        ForEach(limits.games) { game in row(game) }
                    }
                }
                .frame(maxHeight: 200)
                .fixedSize(horizontal: false, vertical: limits.games.count <= 4)
            }
            if let error = limits.error {
                Text(error).font(.callout).foregroundStyle(.red).fixedSize(horizontal: false, vertical: true)
            }
            Text("Written to winemetalgl.conf beside the game's program, which WineMetalGL reads when the game starts. Choose the program that draws the game, not its launcher.")
                .font(.footnote)
                .foregroundStyle(.secondary)
                .fixedSize(horizontal: false, vertical: true)
        }
        .onAppear { limits.reload() }
    }

    private func row(_ game: PerGameFrameLimit) -> some View {
        HStack(spacing: 8) {
            VStack(alignment: .leading, spacing: 1) {
                Text(game.program.lastPathComponent).fontWeight(.semibold)
                Text(game.program.deletingLastPathComponent().path)
                    .font(.caption)
                    .foregroundStyle(.secondary)
                    .lineLimit(1)
                    .truncationMode(.middle)
            }
            Spacer(minLength: 8)
            Picker("Limit", selection: Binding(get: { game.rate }, set: { limits.set(game.program, rate: $0) })) {
                if !frameRateLimits.contains(Int(game.rate) ?? -1) {
                    Text(game.rate.isEmpty ? "None" : "\(game.rate) fps").tag(game.rate)
                }
                ForEach(frameRateLimits.filter { $0 > 0 }, id: \.self) { fps in
                    Text("\(fps) fps").tag(String(fps))
                }
            }
            .labelsHidden()
            .frame(width: 100)
            Button {
                limits.set(game.program, rate: "")
            } label: {
                Image(systemName: "minus.circle")
            }
            .buttonStyle(.borderless)
            .help("Remove this game's limit")
            .accessibilityLabel("Remove the limit of \(game.program.lastPathComponent)")
        }
    }
}
