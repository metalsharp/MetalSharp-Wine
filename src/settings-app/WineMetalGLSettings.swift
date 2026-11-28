// WineMetalGL Settings: where WineMetalGL is installed (Installations.swift),
// its updates (Updater.swift), the game fixes it applies (GamePatches.swift),
// and UpscaleGL's preset, the frame rate limit, x87 acceleration and logging, for programs
// launched without a way to set their environment. They go to the settings
// file the core reads when it loads (src/core/util/settings.h); the
// environment still wins, and a change applies to games started afterwards.

import AppKit
import SwiftUI

// MARK: - Where the app looks

/// The home directory and defaults the app works with. WINEMETALGL_SETTINGS_HOME
/// gives it another home (and its own defaults), to try updates and game fixes
/// on made-up prefixes without touching the real ones.
enum AppEnvironment {
    static let testHome: URL? = ProcessInfo.processInfo.environment["WINEMETALGL_SETTINGS_HOME"]
        .flatMap { $0.isEmpty ? nil : URL(fileURLWithPath: $0, isDirectory: true) }
    static let home = testHome ?? FileManager.default.homeDirectoryForCurrentUser
    static let defaults = testHome == nil ? UserDefaults.standard
        : UserDefaults(suiteName: "com.metalsharp.winemetalgl.settings.test") ?? .standard
    /// For the scripts the app runs.
    static var processEnvironment: [String: String] {
        var environment = ProcessInfo.processInfo.environment
        if let testHome { environment["HOME"] = testHome.path }
        return environment
    }
}

// MARK: - The settings file

enum Upscale: String, CaseIterable, Identifiable {
    case off, quality, balanced, performance

    var id: String { rawValue }

    var title: String {
        switch self {
        case .off: "Off"
        case .quality: "Quality"
        case .balanced: "Balanced"
        case .performance: "Performance"
        }
    }

    var detail: String {
        switch self {
        case .off: "Games render at your screen's resolution."
        case .quality: "Fullscreen games render at 67% of your screen and MetalFX scales them up to it."
        case .balanced: "Fullscreen games render at 58% of your screen and MetalFX scales them up to it."
        case .performance: "Fullscreen games render at half your screen and MetalFX scales them up to it."
        }
    }
}

/// The frame rate limits the app offers (WINEMETALGL_MAX_FRAME_RATE); 0 is off.
/// Others (Alien: Isolation's physics past 105 fps) go in the Custom field.
let frameRateLimits = [0, 30, 35, 40, 45, 50, 55, 60, 100, 120]

/// Any frame rate limit (59.94, 105...): applied on Return or when focus leaves.
struct CustomFrameRateField: View {
    @ObservedObject var store: SettingsStore
    @State private var text = ""

    var body: some View {
        HStack {
            Text("Custom")
            TextField("fps", text: $text)
                .textFieldStyle(.roundedBorder)
                .frame(width: 90)
                .onSubmit(apply)
                .accessibilityLabel("Custom frame rate limit, frames per second")
            Spacer()
        }
        .onAppear { text = frameRateLimits.contains(Int(store.maxFrameRate) ?? -1) ? "" : store.maxFrameRate }
        .onChange(of: store.maxFrameRate) { _, rate in
            if frameRateLimits.contains(Int(rate) ?? -1) || rate.isEmpty { text = "" }
        }
    }

    private func apply() {
        let trimmed = text.trimmingCharacters(in: .whitespaces)
        guard let fps = Double(trimmed), fps > 0, fps <= 1000 else {
            text = ""
            return
        }
        store.maxFrameRate = fps == fps.rounded() ? String(Int(fps)) : trimmed
    }
}

/// ~/Library/Application Support/WineMetalGL/settings.conf: NAME=value lines.
/// Only the settings this app shows are rewritten; other lines stay.
@MainActor
final class SettingsStore: ObservableObject {
    @Published var upscale: Upscale = .off { didSet { if upscale != oldValue { save() } } }
    /// WINEMETALGL_MAX_FRAME_RATE as the file has it ("" when off): one of
    /// frameRateLimits, or a value set in the file by hand, which stays.
    @Published var maxFrameRate = "" { didSet { if maxFrameRate != oldValue { save() } } }
    @Published var logging = false {
        didSet {
            guard logging != oldValue else { return }
            if !loading { loggingChosen = true }
            save()
        }
    }
    /// Logging is in the file (chosen here or there); until then WineMetalGL
    /// keeps its default, warnings only, and the file says nothing of it.
    @Published private(set) var loggingChosen = false
    @Published var x87 = false {
        didSet {
            guard x87 != oldValue else { return }
            if !loading { x87Chosen = true }
            save()
        }
    }
    /// x87 acceleration is in the file (chosen here or there); until then
    /// the games known to need it (Quake 4, Doom 3, Doom 3: BFG Edition)
    /// get it, and others do not.
    @Published private(set) var x87Chosen = false

    let fileURL: URL
    let logsURL: URL
    private var lines: [String] = []
    private var loading = false

    init() {
        let home = AppEnvironment.home
        fileURL = home.appendingPathComponent("Library/Application Support/WineMetalGL/settings.conf")
        logsURL = home.appendingPathComponent("Library/Logs/WineMetalGL", isDirectory: true)
        load()
    }

    private static let managed: Set<String> = ["WINEMETALGL_UPSCALE", "WINEMETALGL_MAX_FRAME_RATE", "WINEMETALGL_LOG",
                                               "WINEMETALGL_LOG_FILE", "WINEMETALGL_X87"]

    private static func entry(_ line: String) -> (name: String, value: String)? {
        let text = line.trimmingCharacters(in: .whitespaces)
        guard !text.hasPrefix("#"), let equals = text.firstIndex(of: "=") else { return nil }
        return (text[..<equals].trimmingCharacters(in: .whitespaces),
                text[text.index(after: equals)...].trimmingCharacters(in: .whitespaces))
    }

    func load() {
        loading = true
        defer { loading = false }
        let text = (try? String(contentsOf: fileURL, encoding: .utf8)) ?? ""
        lines = text.split(separator: "\n", omittingEmptySubsequences: false).map(String.init)
        if lines.last == "" { lines.removeLast() }
        var values: [String: String] = [:]
        for line in lines { if let e = Self.entry(line) { values[e.name] = e.value } }
        upscale = Upscale(rawValue: (values["WINEMETALGL_UPSCALE"] ?? "off").lowercased()) ?? .off
        let rate = values["WINEMETALGL_MAX_FRAME_RATE"] ?? ""
        maxFrameRate = (Double(rate) ?? 0) > 0 ? rate : ""
        let level = (values["WINEMETALGL_LOG"] ?? "").lowercased()
        loggingChosen = !level.isEmpty
        logging = !level.isEmpty && !["off", "none", "-1", "0", "1", "err", "error", "warn", "warning"].contains(level)
        x87Chosen = values["WINEMETALGL_X87"] != nil
        x87 = values["WINEMETALGL_X87"] == "1"
    }

    private func save() {
        guard !loading else { return }
        var kept = lines.filter { line in
            guard let e = Self.entry(line) else { return true }
            return !Self.managed.contains(e.name)
        }
        if kept.isEmpty { kept = ["# WineMetalGL settings, written by WineMetalGL Settings.", "# The environment wins over these."] }
        if upscale != .off { kept.append("WINEMETALGL_UPSCALE=\(upscale.rawValue)") }
        if !maxFrameRate.isEmpty { kept.append("WINEMETALGL_MAX_FRAME_RATE=\(maxFrameRate)") }
        if logging {
            kept.append("WINEMETALGL_LOG=2")
        } else if loggingChosen {
            kept.append("WINEMETALGL_LOG=off")
            kept.append("WINEMETALGL_LOG_FILE=0")
        }
        if x87Chosen { kept.append("WINEMETALGL_X87=\(x87 ? 1 : 0)") }
        lines = kept
        do {
            try FileManager.default.createDirectory(at: fileURL.deletingLastPathComponent(), withIntermediateDirectories: true)
            try (kept.joined(separator: "\n") + "\n").write(to: fileURL, atomically: true, encoding: .utf8)
        } catch {
            NSAlert(error: error).runModal()
        }
    }

    func openLogs() {
        try? FileManager.default.createDirectory(at: logsURL, withIntermediateDirectories: true)
        NSWorkspace.shared.open(logsURL)
    }
}

// MARK: - The app's colour

extension Color {
    /// WineMetalGL Settings' accent, a baby purple, in place of the system's
    /// blue: selected buttons, prominent buttons and switches.
    static let wineMetalGL = Color(red: 0.69, green: 0.58, blue: 0.97)
}

// MARK: - Liquid Glass, simulated before macOS 26

/// macOS 26's Liquid Glass, or before it a simulation of it: a translucent
/// material with a sheen across its top, a bright rim and a soft shadow.
/// WINEMETALGL_SIMULATED_GLASS=1 shows the simulation on macOS 26 too.
enum Glass {
    static let simulated: Bool = {
        if ProcessInfo.processInfo.environment["WINEMETALGL_SIMULATED_GLASS"] == "1" { return true }
        if #available(macOS 26.0, *) { return false }
        return true
    }()
}

/// The simulated glass behind a view, in a shape.
struct SimulatedGlass<S: InsettableShape>: ViewModifier {
    let shape: S
    var tint: Color? = nil
    var pressed = false

    func body(content: Content) -> some View {
        content
            .background {
                ZStack {
                    shape.fill(.ultraThinMaterial)
                    if let tint { shape.fill(tint.opacity(pressed ? 0.95 : 0.8)) }
                    // Light falling on the top of the glass.
                    shape.fill(LinearGradient(colors: [.white.opacity(0.22), .white.opacity(0.04), .clear],
                                              startPoint: .top, endPoint: .center))
                    // The rim: bright where the light catches it, faint below.
                    shape.strokeBorder(LinearGradient(colors: [.white.opacity(0.55), .white.opacity(0.08), .white.opacity(0.22)],
                                                      startPoint: .top, endPoint: .bottom), lineWidth: 1)
                    if pressed { shape.fill(.black.opacity(0.12)) }
                }
                .shadow(color: .black.opacity(0.18), radius: 10, y: 4)
            }
    }
}

/// Buttons in the simulated glass: a capsule, tinted when prominent.
struct SimulatedGlassButtonStyle: ButtonStyle {
    let prominent: Bool
    @Environment(\.isEnabled) private var enabled
    @Environment(\.controlSize) private var size

    func makeBody(configuration: Configuration) -> some View {
        configuration.label
            .foregroundStyle(prominent ? AnyShapeStyle(.white) : AnyShapeStyle(.primary))
            .padding(.horizontal, size == .large ? 14 : 10)
            .padding(.vertical, size == .large ? 7 : 4)
            .modifier(SimulatedGlass(shape: Capsule(), tint: prominent ? .wineMetalGL : nil, pressed: configuration.isPressed))
            .contentShape(Capsule())
            .scaleEffect(configuration.isPressed ? 0.97 : 1)
            .opacity(enabled ? 1 : 0.5)
            .animation(.easeOut(duration: 0.12), value: configuration.isPressed)
    }
}

extension View {
    @ViewBuilder func glassCard() -> some View {
        if #available(macOS 26.0, *), !Glass.simulated {
            self.padding(16).glassEffect(.regular, in: .rect(cornerRadius: 22))
        } else {
            self.padding(16).modifier(SimulatedGlass(shape: RoundedRectangle(cornerRadius: 22, style: .continuous)))
        }
    }

    @ViewBuilder func glassButton(prominent: Bool) -> some View {
        if #available(macOS 26.0, *), !Glass.simulated {
            // Plain buttons stay neutral glass: the window's purple tint is
            // for selected and prominent ones (and switches).
            if prominent { self.buttonStyle(.glassProminent) } else { self.buttonStyle(.glass).tint(nil) }
        } else {
            self.buttonStyle(SimulatedGlassButtonStyle(prominent: prominent))
        }
    }
}

// MARK: - A card that opens

/// A card whose title row opens and closes the rest of it; every card starts
/// closed. The row keeps the card's switch (`accessory`) and, closed, a
/// short summary.
/// Cards laid out side by side (the window's grid) are always open: each
/// shows its contents and fills its row's height.
private struct CardsAlwaysOpenKey: EnvironmentKey { static let defaultValue = false }
extension EnvironmentValues {
    var cardsAlwaysOpen: Bool {
        get { self[CardsAlwaysOpenKey.self] }
        set { self[CardsAlwaysOpenKey.self] = newValue }
    }
}

struct CollapsibleCard<Accessory: View, Content: View>: View {
    @Environment(\.cardsAlwaysOpen) private var alwaysOpen
    let title: String
    let systemImage: String
    let summary: String
    @ViewBuilder let accessory: Accessory
    @ViewBuilder let content: Content
    // A state object, not @State: the Command Line Tools' SDK has no plugin for its macro.
    @StateObject private var state = Openness()

    final class Openness: ObservableObject { @Published var open = false }
    private var open: Bool { alwaysOpen || state.open }

    init(_ title: String, systemImage: String, summary: String = "",
         @ViewBuilder accessory: () -> Accessory, @ViewBuilder content: () -> Content) {
        self.title = title
        self.systemImage = systemImage
        self.summary = summary
        self.accessory = accessory()
        self.content = content()
    }

    var body: some View {
        if alwaysOpen {
            VStack(alignment: .leading, spacing: 10) {
                HStack(spacing: 8) {
                    Label(title, systemImage: systemImage).font(.headline)
                    Spacer(minLength: 0)
                    accessory
                }
                content
                Spacer(minLength: 0)
            }
            .frame(maxWidth: .infinity, maxHeight: .infinity, alignment: .topLeading)
            .glassCard()
        } else {
            collapsible
        }
    }

    private var collapsible: some View {
        VStack(alignment: .leading, spacing: 10) {
            HStack(spacing: 8) {
                Button {
                    withAnimation(.snappy(duration: 0.2)) { state.open.toggle() }
                } label: {
                    HStack(spacing: 8) {
                        Image(systemName: "chevron.right")
                            .font(.caption.weight(.semibold))
                            .foregroundStyle(.secondary)
                            .rotationEffect(.degrees(open ? 90 : 0))
                            .frame(width: 10)
                        Label(title, systemImage: systemImage).font(.headline)
                        if !open && !summary.isEmpty {
                            Text(summary)
                                .font(.callout)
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
                .accessibilityValue(open ? "Expanded" : "Collapsed")
                accessory
            }
            if open { content }
        }
        .frame(maxWidth: .infinity, alignment: .leading)
        .glassCard()
    }
}

// MARK: - The window

struct SettingsView: View {
    @StateObject private var store = SettingsStore()
    @StateObject private var installations = Installations()
    @StateObject private var fixes = GamePatches()
    @StateObject private var native = NativeFixes()
    @StateObject private var updater = Updater()
    @StateObject private var perGameLimits = PerGameFrameLimits()

    private var version: String {
        Bundle.main.object(forInfoDictionaryKey: "CFBundleShortVersionString") as? String ?? ""
    }

    /// The window's height at most: the screen's, less room for the menu bar
    /// and Dock; the cards scroll past it.
    private var maxHeight: CGFloat {
        max(620, (NSScreen.main?.visibleFrame.height ?? 900) - 40)
    }

    var body: some View {
        // The content fills the window: wider, the cards share the width in
        // thirds; taller, their rows share the height. Smaller than the
        // content, it scrolls.
        GeometryReader { window in
            ScrollView(.vertical) {
                content(width: window.size.width).frame(minHeight: window.size.height, alignment: .top)
            }
        }
        .scrollIndicators(.automatic)
        // Never narrower than three cards fit (the WineMetalGL card's row of
        // buttons the widest).
        .frame(minWidth: 1100, idealWidth: 1120, maxWidth: .infinity)
        // 1100 x 620: the smallest size that shows every card (and the
        // footer) without scrolling.
        .frame(minHeight: 620, idealHeight: min(860, maxHeight), maxHeight: maxHeight)
        .tint(.wineMetalGL)
        .task { await launched() }
        .alert(item: $updater.report) { report in
            Alert(title: Text(report.title), message: Text(report.text))
        }
    }

    private static let padding: CGFloat = 20, spacing: CGFloat = 14

    /// The window's content at its width: three cards a row, each a third of
    /// it (text wraps inside them), and the two rows sharing any height the
    /// window has beyond them.
    private func content(width: CGFloat) -> some View {
        let card = max(300, (width - 2 * Self.padding - 2 * Self.spacing) / 3)
        return VStack(spacing: Self.spacing) {
            // One line, the logo beside the name: the cards get the height.
            HStack(spacing: 12) {
                if let logo = Bundle.main.image(forResource: "WineMetalGLLogo") {
                    Image(nsImage: logo)
                        .resizable()
                        .interpolation(.high)
                        .frame(width: 48, height: 48)
                        .shadow(color: .black.opacity(0.25), radius: 6, y: 2)
                }
                VStack(alignment: .leading, spacing: 2) {
                    Text("WineMetalGL").font(.title2.weight(.semibold))
                    Text(version.isEmpty ? "OpenGL on Metal" : "OpenGL on Metal · \(version)")
                        .font(.callout)
                        .foregroundStyle(.secondary)
                }
            }
            .padding(.top, 8)

            if let status = updater.status {
                HStack(spacing: 8) {
                    ProgressView().controlSize(.small)
                    Text(status).font(.callout).foregroundStyle(.secondary)
                }
            }

            Group {
                HStack(alignment: .top, spacing: Self.spacing) {
                    InstallationsCard(installations: installations).frame(width: card).frame(maxHeight: .infinity)
                    GameFixesCard(fixes: fixes, native: native, installations: installations)
                        .frame(width: card).frame(maxHeight: .infinity)
                    upscaleCard.frame(width: card).frame(maxHeight: .infinity)
                }
                .frame(maxHeight: .infinity)
                HStack(alignment: .top, spacing: Self.spacing) {
                    frameRateCard.frame(width: card).frame(maxHeight: .infinity)
                    x87Card.frame(width: card).frame(maxHeight: .infinity)
                    loggingCard.frame(width: card).frame(maxHeight: .infinity)
                }
                .frame(maxHeight: .infinity)
            }
            .environment(\.cardsAlwaysOpen, true)

            Text("Changes apply to games started after them.")
                .font(.footnote)
                .foregroundStyle(.tertiary)
        }
        .padding(Self.padding)
    }

    private var upscaleCard: some View {
            CollapsibleCard("UpscaleGL", systemImage: "arrow.up.left.and.arrow.down.right", summary: store.upscale.title) {
                EmptyView()
            } content: {
                LazyVGrid(columns: Array(repeating: GridItem(.flexible(), spacing: 6), count: 2), spacing: 6) {
                    ForEach(Upscale.allCases) { preset in
                        let selected = store.upscale == preset
                        Button {
                            store.upscale = preset
                        } label: {
                            // Each fills its cell, so the two columns line up.
                            Group {
                                if selected {
                                    Label(preset.title, systemImage: "checkmark").fontWeight(.semibold)
                                } else {
                                    Text(preset.title)
                                }
                            }
                            .frame(maxWidth: .infinity)
                        }
                        .glassButton(prominent: selected)
                        .tint(selected ? Color.wineMetalGL : nil)
                        .controlSize(.large)
                        .frame(maxWidth: .infinity)
                        .accessibilityAddTraits(selected ? .isSelected : [])
                    }
                }
                Text(store.upscale.detail)
                    .font(.callout)
                    .foregroundStyle(.secondary)
                    .fixedSize(horizontal: false, vertical: true)
            }
    }

    private var frameRateCard: some View {
            CollapsibleCard("Frame Rate Limit", systemImage: "speedometer",
                            summary: store.maxFrameRate.isEmpty ? "Off" : "\(store.maxFrameRate) fps") {
                EmptyView()
            } content: {
                // Two rows of five: Off, 30 to 60 fps in steps of 5 (40 suits
                // 120 Hz displays), 100 and 120 for high refresh rates; any other in Custom.
                LazyVGrid(columns: Array(repeating: GridItem(.flexible(), spacing: 6), count: 5), spacing: 6) {
                    ForEach(frameRateLimits, id: \.self) { fps in
                        let value = fps == 0 ? "" : String(fps)
                        let selected = store.maxFrameRate == value
                        Button {
                            store.maxFrameRate = value
                        } label: {
                            let title = fps == 0 ? "Off" : "\(fps)"
                            if selected {
                                Label(title, systemImage: "checkmark").fontWeight(.semibold)
                            } else {
                                Text(title)
                            }
                        }
                        .glassButton(prominent: selected)
                        .tint(selected ? Color.wineMetalGL : nil)
                        .controlSize(.large)
                        .frame(maxWidth: .infinity)
                        .accessibilityLabel(fps == 0 ? "Off" : "\(fps) frames per second")
                        .accessibilityAddTraits(selected ? .isSelected : [])
                    }
                }
                CustomFrameRateField(store: store)
                Text(store.maxFrameRate.isEmpty
                     ? "Games run as fast as they draw, or at your display's refresh rate with vsync."
                     : "Games show at most \(store.maxFrameRate) frames a second, with or without vsync. For older games whose speed follows the frame rate, or to save battery.")
                    .font(.callout)
                    .foregroundStyle(.secondary)
                    .fixedSize(horizontal: false, vertical: true)
                PerGameFrameLimitsSection(limits: perGameLimits, globalRate: store.maxFrameRate)
            }
    }

    private var x87Card: some View {
            CollapsibleCard("x87 Acceleration", systemImage: "bolt") {
                Toggle("x87 Acceleration", isOn: $store.x87)
                    .toggleStyle(.switch)
                    .labelsHidden()
            } content: {
                Text(store.x87 ? "32-bit games get Rosetta's fast x87 math (x87sidecar), unless their Wine already gives it to them."
                     : store.x87Chosen ? "32-bit games run their x87 math the way Rosetta does it alone, which is much slower."
                     : "Quake 4, Doom 3 and Doom 3: BFG Edition get Rosetta's fast x87 math (x87sidecar); other 32-bit games run it the way Rosetta does alone, which is much slower.")
                    .font(.callout)
                    .foregroundStyle(.secondary)
                    .fixedSize(horizontal: false, vertical: true)
            }
    }

    private var loggingCard: some View {
            CollapsibleCard("Logging", systemImage: "text.alignleft") {
                Toggle("Logging", isOn: $store.logging)
                    .toggleStyle(.switch)
                    .labelsHidden()
            } content: {
                Text(store.logging ? "WineMetalGL logs everything it does, one file per game run."
                     : store.loggingChosen ? "WineMetalGL writes no log files."
                     : "WineMetalGL logs only warnings, one file per game run.")
                    .font(.callout)
                    .foregroundStyle(.secondary)
                Button {
                    store.openLogs()
                } label: {
                    Label("Open Log Folder", systemImage: "folder")
                }
                .glassButton(prominent: false)
            }
    }

    /// After an update, the new release goes into every Wine WineMetalGL is
    /// in; then a newer release is looked for, and the game fixes applied.
    private func launched() async {
        if let version = updater.takePendingModuleUpdate() {
            await installations.updateEverywhere(to: version)
        }
        if await updater.offerUpdate() { return }
        await fixes.apply(to: installations.targets)
        await native.apply()
    }
}

final class AppDelegate: NSObject, NSApplicationDelegate {
    func applicationShouldTerminateAfterLastWindowClosed(_ sender: NSApplication) -> Bool { true }
}

@main
struct WineMetalGLSettingsApp: App {
    @NSApplicationDelegateAdaptor(AppDelegate.self) private var delegate

    var body: some Scene {
        Window("WineMetalGL", id: "settings") {
            if #available(macOS 15.0, *) {
                SettingsView().containerBackground(.thinMaterial, for: .window)
            } else {
                SettingsView()
            }
        }
        .windowStyle(.hiddenTitleBar)
        // Opens tall enough for both rows of cards without scrolling; a
        // smaller screen gets the window it fits, and the cards scroll.
        .defaultSize(width: 1120, height: 800)
        .windowResizability(.contentMinSize)
    }
}
