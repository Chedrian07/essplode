// SPDX-License-Identifier: GPL-3.0-only
// Runs the emulator's own tests on a Mac whose chip nobody has tried yet, and shows a report to send back. See build.sh.
import AppKit
import SwiftUI

func sysctl(_ name: String) -> String {
    var n = 0
    guard sysctlbyname(name, nil, &n, nil, 0) == 0, n > 0 else { return "none" }
    var b = [UInt8](repeating: 0, count: n)
    guard sysctlbyname(name, &b, &n, nil, 0) == 0 else { return "none" }
    if name.hasPrefix("hw.optional") || name.hasPrefix("hw.perf") || name == "hw.memsize" || name == "kern.hv_support" {
        return String(b.prefix(n).enumerated().reduce(UInt64(0)) { $0 | UInt64($1.element) << (8 * UInt64($1.offset)) })
    }
    return String(decoding: b.prefix(while: { $0 != 0 }), as: UTF8.self)
}

struct Test {
    let name: String, tool: String, args: [String], env: [String: String]
    var bench = false
}

@MainActor final class Runner: ObservableObject {
    @Published var step = 0
    @Published var now = ""
    @Published var report = ""
    @Published var running = false
    @Published var problems = 0
    let hasAFP = sysctl("hw.optional.arm.FEAT_AFP") == "1"
    let dir = Bundle.main.resourceURL!.appendingPathComponent("tests")

    var tests: [Test] {
        let old = ["SF_NOAFP": "1"], old16 = ["SF_NOAFP": "1", "GRANULE16": "1"]
        var t = [
            Test(name: "instructions", tool: "check_jit", args: ["20000"], env: old),
            Test(name: "instructions, other numbers", tool: "check_jit", args: ["20000", "7"], env: old),
            Test(name: "instructions, 32-bit", tool: "check_jit", args: ["20000"], env: ["SF_NOAFP": "1", "M32": "1"]),
            Test(name: "instructions, 16 KB pages", tool: "check_jit", args: ["20000"], env: old16),
            Test(name: "system", tool: "superfast", args: ["sys.x86"], env: old),
            Test(name: "system, 16 KB pages", tool: "superfast", args: ["sys.x86"], env: old16),
            Test(name: "four processors", tool: "superfast", args: ["-p", "4", "smp.x86"], env: old),
            Test(name: "speed", tool: "superfast", args: ["bench.x86"], env: old, bench: true),
            Test(name: "speed again", tool: "superfast", args: ["bench.x86"], env: old, bench: true),
        ]
        if hasAFP {
            t.append(Test(name: "instructions, usual way", tool: "check_jit", args: ["20000"], env: [:]))
            t.append(Test(name: "speed, usual way", tool: "superfast", args: ["bench.x86"], env: [:], bench: true))
        }
        return t
    }

    func start() {
        running = true; step = 0; problems = 0
        let v = ProcessInfo.processInfo.operatingSystemVersion
        report = """
        Essplode chip test \(Bundle.main.infoDictionary?["CFBundleShortVersionString"] as? String ?? "?")
        chip: \(sysctl("machdep.cpu.brand_string")), \(sysctl("hw.perflevel0.physicalcpu")) fast and \(sysctl("hw.perflevel1.physicalcpu")) efficient cores, \((UInt64(sysctl("hw.memsize")) ?? 0) >> 30) GB
        model: \(sysctl("hw.model")), macOS \(v.majorVersion).\(v.minorVersion).\(v.patchVersion)
        features: AFP \(sysctl("hw.optional.arm.FEAT_AFP")), LSE2 \(sysctl("hw.optional.arm.FEAT_LSE2")), LRCPC2 \(sysctl("hw.optional.arm.FEAT_LRCPC2")), FlagM2 \(sysctl("hw.optional.arm.FEAT_FlagM2")), SHA256 \(sysctl("hw.optional.arm.FEAT_SHA256")), hypervisor \(sysctl("kern.hv_support"))

        """
        let list = tests, dir = dir
        Task {
            for (k, t) in list.enumerated() {
                step = k; now = t.name
                let r = await Task.detached { Self.run(t, dir) }.value
                report += r.text
                problems += r.ok ? 0 : 1
            }
            step = list.count; now = ""; running = false
            report += "\nparts with a problem: \(problems) of \(list.count)\n"
        }
    }

    nonisolated static func run(_ t: Test, _ dir: URL) -> (text: String, ok: Bool) {
        let p = Process(), pipe = Pipe(), begin = Date()
        p.executableURL = dir.appendingPathComponent(t.tool)
        p.arguments = t.args
        p.currentDirectoryURL = dir
        p.environment = ["PATH": "/usr/bin:/bin"].merging(t.env) { $1 }
        p.standardInput = FileHandle.nullDevice
        p.standardOutput = pipe; p.standardError = pipe
        do { try p.run() } catch { return ("\n== \(t.name)\ncould not start: \(error.localizedDescription)\n", false) }
        let limit = DispatchWorkItem { p.terminate(); DispatchQueue.global().asyncAfter(deadline: .now() + 5) { if p.isRunning { kill(p.processIdentifier, SIGKILL) } } }
        DispatchQueue.global().asyncAfter(deadline: .now() + 300, execute: limit)
        let out = String(decoding: pipe.fileHandleForReading.readDataToEndOfFile(), as: UTF8.self)
        p.waitUntilExit(); limit.cancel()
        let lines = out.split(separator: "\n").map { String($0.prefix(300)) }
        let good = p.terminationReason == .exit && p.terminationStatus == 0 && !lines.isEmpty
        let end = p.terminationReason == .exit ? "exit \(p.terminationStatus)" : "signal \(p.terminationStatus)"
        var show = lines
        if good && !t.bench { show = lines.filter { $0.hasPrefix("floating point modes") }.suffix(1) + lines.suffix(1) }
        if show.count > 60 { show = show.prefix(40) + ["..."] + show.suffix(19) }
        return ("\n== \(t.name): \(end), \(String(format: "%.1f", Date().timeIntervalSince(begin))) s\n" + show.joined(separator: "\n") + "\n", good)
    }
}

struct Main: View {
    @StateObject var r = Runner()
    @State var copied = false
    var done: Bool { !r.running && !r.report.isEmpty }
    var body: some View {
        VStack(alignment: .leading, spacing: 14) {
            Text("Essplode chip test").font(.title2.bold())
            Text("Checks if Essplode can work on this Mac's chip. It takes a few minutes, changes nothing on your Mac and sends nothing. At the end, copy the report and send it back.")
                .fixedSize(horizontal: false, vertical: true)
            if r.running {
                ProgressView(value: Double(r.step), total: Double(r.tests.count)) { Text("Part \(r.step + 1) of \(r.tests.count): \(r.now)") }
            } else if done {
                Text(r.problems == 0 ? "Done. Everything passed." : "Done. \(r.problems) parts found a problem, which is just what this test is for.").bold()
            }
            ScrollView { Text(r.report).font(.system(size: 11, design: .monospaced)).textSelection(.enabled).frame(maxWidth: .infinity, alignment: .leading).padding(8) }
                .background(Color(nsColor: .textBackgroundColor)).clipShape(RoundedRectangle(cornerRadius: 6))
            HStack {
                Text("The report holds the chip, the Mac's model, its memory and macOS version, and the results.").font(.caption).foregroundStyle(.secondary)
                Spacer()
                if done {
                    Button(copied ? "Copied" : "Copy Report") {
                        NSPasteboard.general.clearContents()
                        NSPasteboard.general.setString(r.report, forType: .string)
                        copied = true
                    }.keyboardShortcut(.defaultAction)
                } else {
                    Button("Start") { r.start() }.keyboardShortcut(.defaultAction).disabled(r.running)
                }
            }
        }
        .padding(20).frame(minWidth: 620, minHeight: 460)
    }
}

final class Delegate: NSObject, NSApplicationDelegate {
    func applicationShouldTerminateAfterLastWindowClosed(_ a: NSApplication) -> Bool { true }
}

@main struct ChipTest: App {
    @NSApplicationDelegateAdaptor(Delegate.self) var delegate
    init() {
        if CommandLine.arguments.contains("--print") { // the same without a window
            let r = Runner()
            r.start()
            while r.running { RunLoop.main.run(until: Date().addingTimeInterval(0.1)) }
            print(r.report)
            exit(r.problems == 0 ? 0 : 1)
        }
    }
    var body: some Scene { Window("Essplode chip test", id: "main") { Main() } }
}
