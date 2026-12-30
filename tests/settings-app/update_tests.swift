// An update of WineMetalGL (Installations.updateEverywhere) goes into the
// prefixes where it is on and leaves those where it is off as they are, for
// each kind of prefix the app lists (issue #182). Run by run.sh.

import Foundation

@main
@MainActor
struct UpdateTests {
    static let fm = FileManager.default
    static let home = AppEnvironment.home
    static var failures = 0

    static func check(_ condition: Bool, _ message: String) {
        print("\(condition ? "ok  " : "FAIL") \(message)")
        if !condition { failures += 1 }
    }

    static func write(_ text: String, _ file: URL) throws {
        try fm.createDirectory(at: file.deletingLastPathComponent(), withIntermediateDirectories: true)
        try text.write(to: file, atomically: true, encoding: .utf8)
    }

    static func fakeWine(_ file: URL) throws {
        try fm.createDirectory(at: file.deletingLastPathComponent(), withIntermediateDirectories: true)
        try fm.copyItem(at: URL(fileURLWithPath: ProcessInfo.processInfo.environment["FAKE_WINE"]!), to: file)
    }

    /// A prefix with an older WineMetalGL, and its opengl32 override (nil: none).
    static func makePrefix(_ prefix: URL, override: String?) throws -> URL {
        try write("old\n", dll(prefix))
        try write("WINE REGISTRY Version 2\n\n[Software\\\\Wine\\\\DllOverrides] 1\n"
                  + (override.map { "\"opengl32\"=\"\($0)\"\n" } ?? "") + "\n[Software\\\\Wine\\\\Drivers] 1\n",
                  prefix.appendingPathComponent("user.reg"))
        return prefix
    }

    static func dll(_ prefix: URL) -> URL { prefix.appendingPathComponent("drive_c/windows/system32/winemetalgl.dll") }

    static func release(_ prefix: URL) -> String {
        ((try? String(contentsOf: dll(prefix), encoding: .utf8)) ?? "none").trimmingCharacters(in: .newlines)
    }

    static func registry(_ prefix: URL) -> String {
        (try? String(contentsOf: prefix.appendingPathComponent("user.reg"), encoding: .utf8)) ?? ""
    }

    static func turnOn(_ prefix: URL, _ installations: Installations) async throws {
        guard let target = installations.targets.first(where: { $0.prefix.path == prefix.path }) else {
            return check(false, "\(prefix.lastPathComponent) is listed")
        }
        installations.setEnabled(target, true)
        for _ in 0..<200 where !Installations.overrideIsNative(prefix: prefix) || installations.busy != nil {
            try await Task.sleep(nanoseconds: 50_000_000)
        }
    }

    static func main() async throws {
        guard let testHome = AppEnvironment.testHome, testHome.path == home.path else { fatalError("run it with run.sh") }
        let defaults = AppEnvironment.defaults

        let crossover = home.appendingPathComponent("Fake CrossOver")
        try fakeWine(crossover.appendingPathComponent("bin/wine"))
        defaults.set(crossover.path, forKey: "crossover")
        let bottles = home.appendingPathComponent("Library/Application Support/CrossOver/Bottles")
        func bottle(_ name: String, _ override: String?) throws -> URL {
            try write("[Bottle]\n", bottles.appendingPathComponent(name).appendingPathComponent("cxbottle.conf"))
            return try makePrefix(bottles.appendingPathComponent(name), override: override)
        }
        let bottleOn = try bottle("Bottle on", "native")
        let bottleOff = try bottle("Bottle off", "builtin")
        // The DLL is there, but nobody switched WineMetalGL on or off.
        let bottleUnset = try bottle("Bottle unset", nil)

        let wine = home.appendingPathComponent("Fake Wine")
        try fakeWine(wine.appendingPathComponent("bin/wine"))
        let prefixOn = try makePrefix(home.appendingPathComponent("Prefix on"), override: "native,builtin")
        let prefixOff = try makePrefix(home.appendingPathComponent("Prefix off"), override: "builtin")
        defaults.set([[prefixOn.path, wine.path], [prefixOff.path, wine.path]], forKey: "installedPrefixes")

        let support = home.appendingPathComponent("Library/Application Support")
        func game(_ appID: String, _ override: String) throws -> URL {
            let runner = support.appendingPathComponent("notproton/runners/crossover-\(appID)/CrossOver")
            try fakeWine(runner.appendingPathComponent("lib/wine/x86_64-unix/wine"))
            try fakeWine(runner.appendingPathComponent("bin/wineserver"))
            let compatdata = support.appendingPathComponent("Steam/steamapps/compatdata/\(appID)")
            try write("\(appID)\nTest\n", compatdata.appendingPathComponent("notproton-build"))
            return try makePrefix(compatdata.appendingPathComponent("pfx"), override: override)
        }
        let gameOn = try game("101", "native")
        let gameOff = try game("102", "builtin")

        // MetalSharp's Wine has WineMetalGL as its own OpenGL, with no override in its prefixes.
        let metalsharp = home.appendingPathComponent(".metalsharp")
        let metalsharpRelease = metalsharp.appendingPathComponent("runtime/wine/lib/winemetalgl/release")
        try fakeWine(metalsharp.appendingPathComponent("runtime/wine/bin/wine"))
        try write("old\n", metalsharpRelease)
        let metalsharpPrefix = try makePrefix(metalsharp.appendingPathComponent("prefix-steam"), override: nil)

        let off = [bottleOff, bottleUnset, prefixOff, gameOff, metalsharpPrefix]
        let before = off.map(registry)
        let installations = Installations()
        await installations.updateEverywhere(to: "9.9.9")

        for prefix in [bottleOn, prefixOn, gameOn] {
            check(release(prefix) == "new" && Installations.overrideIsNative(prefix: prefix),
                  "\(prefix.path.dropFirst(home.path.count + 1)): on, updated and still on")
        }
        for (prefix, was) in zip(off, before) {
            check(release(prefix) == "old" && registry(prefix) == was,
                  "\(prefix.path.dropFirst(home.path.count + 1)): not on, left alone")
        }
        check((try? String(contentsOf: metalsharpRelease, encoding: .utf8)) == "new\n", "MetalSharp's Wine: updated")
        let text = installations.report?.text ?? ""
        check(text.contains("Bottle on") && text.contains("It is switched off in") && text.contains("Bottle off"),
              "the report names both kinds: \(text)")

        // Switched on again, one that was left alone gets the release it missed...
        for prefix in [bottleOff, prefixOff, gameOff] {
            try await turnOn(prefix, installations)
            check(release(prefix) == "new" && Installations.overrideIsNative(prefix: prefix),
                  "\(prefix.path.dropFirst(home.path.count + 1)): switched on, gets the new release")
        }
        // ...once: after that, and where no update was missed, the switch only sets the override.
        try write("old\n", dll(bottleOff))
        try write("", bottleOff.appendingPathComponent("user.reg"))
        try await turnOn(bottleOff, installations)
        check(release(bottleOff) == "old" && Installations.overrideIsNative(prefix: bottleOff),
              "Bottle off: switched on later, only the override is set")

        print(failures == 0 ? "All passed" : "\(failures) failed")
        exit(failures == 0 ? 0 : 1)
    }
}
