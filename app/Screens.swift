// SPDX-License-Identifier: GPL-3.0-only
import AppKit
import Combine
import SwiftUI

/// The window without any machines. Splinters of glass lie round it (Shards.scattered), and an installer can be dropped anywhere.
struct WelcomeView: View {
    let engine: LeakEngine
    let size: CGSize
    let onNew: () -> Void
    let onDropped: (URL) -> Void
    @Environment(\.darkLook) private var look
    @State private var over = false

    var body: some View {
        let picture = min(236, size.height * 0.33)
        VStack(spacing: 0) {
            StarMark(engine: engine, image: CumputeAccent.mark, lands: true).frame(height: picture).accessibilityHidden(true)
            Text("Nothing in here yet").font(.system(size: 56, weight: .bold)).tracking(-2.4).lineLimit(1).minimumScaleFactor(0.5)
                .foregroundStyle(LeakColor.text)
                .accessibilityAddTraits(.isHeader)
            Text("Drop a Windows, Ubuntu, Fedora or Haiku installer anywhere in this window.")
                .font(.system(size: 17)).foregroundStyle(LeakColor.text).padding(.top, 6)
            Text("Get the 64-bit PC version (x64 or amd64), not ARM.")
                .font(.system(size: 14)).foregroundStyle(LeakColor.dim).padding(.top, 5)
            Button("New machine", action: onNew).buttonStyle(LeakButtonStyle()).keyboardShortcut(.defaultAction).padding(.top, 22)
        }
        .multilineTextAlignment(.center)
        .padding(.horizontal, 30)
        .padding(.top, look == .clean ? 20 : LeakGeometry.top)
        .frame(width: size.width, height: size.height)
        .overlay { if over, look == .clean { RoundedRectangle(cornerRadius: 12).strokeBorder(LeakColor.selected, lineWidth: 4) } }
        .contentShape(Rectangle())
        .onDrop(of: [.fileURL], isTargeted: Binding(get: { over }, set: { over = $0; engine.reaching = $0 })) { providers in
            guard let provider = providers.first else { return false }
            _ = provider.loadObject(ofClass: URL.self) { url, _ in
                guard let url, url.isFileURL else { return }
                DispatchQueue.main.async { onDropped(url) }
            }
            return true
        }
        .onDisappear { engine.reaching = false }
    }
}

struct MoreItem {
    let title: String
    var enabled = true, risky = false
    var help = ""
    let run: () -> Void
}

/// Where the More button is, for its menu.
struct MoreAnchor: PreferenceKey {
    static let defaultValue: Anchor<CGRect>? = nil
    static func reduce(value: inout Anchor<CGRect>?, nextValue: () -> Anchor<CGRect>?) { value = value ?? nextValue() }
}

/// The menu of the More button, in the window's own colours. Like any menu it takes the arrow keys, Return and Escape.
struct MoreMenu: View {
    let groups: [[MoreItem]]
    @Environment(\.colorScheme) private var scheme
    let look: DarkLook
    let close: () -> Void
    @State private var at: Int?
    @FocusState private var focused: Bool
    static let width: CGFloat = 226, row: CGFloat = 27

    private var all: [MoreItem] { groups.flatMap { $0 } }
    static func height(_ groups: [[MoreItem]]) -> CGFloat { CGFloat(groups.flatMap { $0 }.count) * row + CGFloat(groups.count - 1) * 9 + 18 }

    var body: some View {
        let ink = PanelInk.on(scheme)
        VStack(alignment: .leading, spacing: 0) {
            ForEach(groups.indices, id: \.self) { g in
                if g > 0 { Rectangle().fill(ink.line).frame(height: 1).padding(.horizontal, 12).padding(.vertical, 4) }
                ForEach(groups[g].indices, id: \.self) { i in line(groups[g][i], groups[..<g].reduce(0) { $0 + $1.count } + i, ink) }
            }
        }
        .padding(9)
        .frame(width: Self.width)
        .background(RoundedRectangle(cornerRadius: 18).fill(scheme == .dark ? Color(nsColor: LeakColor.hex(0x1F1A2D)) : ink.surface)
            .shadow(color: .black.opacity(0.28), radius: 14, y: 6))
        .overlay { RoundedRectangle(cornerRadius: 18).strokeBorder(Color.white.opacity(scheme == .dark ? 0.18 : 0.9)) }
        .focusable()
        .focused($focused)
        .focusEffectDisabled()
        .onAppear { DispatchQueue.main.async { focused = true } }
        .onKeyPress(.downArrow) { move(1); return .handled }
        .onKeyPress(.upArrow) { move(-1); return .handled }
        .onKeyPress(.return) { choose(); return .handled }
        .onKeyPress(.space) { choose(); return .handled }
        .onExitCommand(perform: close)
        .accessibilityElement(children: .contain)
        .accessibilityLabel("More")
        .accessibilityAction(.escape, close)
    }

    private func line(_ item: MoreItem, _ n: Int, _ ink: PanelInk) -> some View {
        let lit = at == n && item.enabled
        return Button { close(); item.run() } label: {
            Text(item.title).font(.system(size: 14, weight: .medium)).lineLimit(1)
                .foregroundStyle(lit ? LeakColor.ink : item.risky ? ink.bad : ink.text)
                .padding(.horizontal, 12)
                .frame(maxWidth: .infinity, minHeight: Self.row, maxHeight: Self.row, alignment: .leading)
                .background(RoundedRectangle(cornerRadius: 9).fill(lit ? LeakColor.selected : .clear))
                .contentShape(Rectangle())
                .opacity(item.enabled ? 1 : 0.4)
        }
        .buttonStyle(.plain)
        .focusable(false)
        .disabled(!item.enabled)
        .help(item.help)
        .onHover { inside in if inside { at = n } else if at == n { at = nil } }
    }

    private func move(_ d: Int) {
        let all = all
        var i = at ?? (d > 0 ? -1 : all.count)
        repeat { i += d } while all.indices.contains(i) && !all[i].enabled
        if all.indices.contains(i) { at = i }
    }

    private func choose() {
        guard let at, all.indices.contains(at), all[at].enabled else { return }
        let item = all[at]
        close()
        item.run()
    }
}

/// What the machine is made of and what it is doing.
struct DetailsPanel: View {
    let machine: Machine
    @ObservedObject var manager: MachineManager
    let close: () -> Void
    @StateObject private var usage = MachineUsageMonitor()
    @State private var disks: [DiskUsage] = []
    @State private var clock = Timer.publish(every: 30, on: .main, in: .common).autoconnect() // kept, or every new body would start it again
    @Environment(\.panelInk) private var ink

    private var running: Bool { manager.isRunning(machine) }
    private func onOff(_ on: Bool) -> String { on ? "On" : "Off" }

    var body: some View {
        let s = machine.settings
        PanelLayout {
            PanelTitle(machine.name)
            state.font(.system(size: 14)).foregroundStyle(ink.dim).padding(.bottom, 6)
            PanelScroll {
                fact("System", machine.os)
                fact("Processor", (s.cores == 1 ? "1 core" : "\(s.cores) cores") + (running ? usage.cpuPercent.map { ", " + cpuUsageText($0) } ?? "" : ""))
                fact("Memory", gbText(s.memory) + (running ? usage.memoryBytes.map { ", \(memoryUsageText($0)) in use" } ?? "" : ""))
                ForEach(disks) { fact($0.label, $0.text) }
                fact("Display", "\(s.display), \(s.hz) Hz" + (s.retina ? ", Retina" : "") + (s.integerScale ? ", integer scaling" : ""))
                fact("CD", s.cd.map { URL(fileURLWithPath: $0).lastPathComponent } ?? "None")
                fact("Network", s.network ? s.networkMode.label : "Off")
                if !s.portForwards.isEmpty { fact("Port forwarding", s.portForwards.map(\.label).joined(separator: ", ")) }
                fact("Sound", onOff(s.sound))
                fact("Microphone", onOff(s.sound && s.microphone && !MachineStore.isXP(s.os ?? "")))
                fact("USB", onOff(s.usb))
                fact("Clipboard", onOff(s.shareClipboard))
                fact("Drag and drop", onOff(s.shareDrop))
                fact("Shared folders", s.shares.isEmpty ? "None" : s.shares.map { URL(fileURLWithPath: $0).lastPathComponent }.joined(separator: ", "))
                fact("Keyboard", s.keys == "pc" ? "PC keys" : "Mac shortcuts")
                fact("Release pointer", releaseLabel(s.release))
                fact("Folder", machine.folder.path)
            }
        } actions: {
            Button("Done", action: close).buttonStyle(LeakButtonStyle()).keyboardShortcut(.defaultAction)
            Button("Show Log") { LogWindows.show(machine: machine) }
            Button("Show in Finder") { NSWorkspace.shared.activateFileViewerSelecting([machine.folder]) }
            Button("", action: close).keyboardShortcut(.cancelAction).frame(width: 0).opacity(0).accessibilityHidden(true)
        }
        .onAppear { usage.configure(manager: manager, machine: machine); if running { usage.start() }; reload() }
        .onDisappear { usage.stop() }
        .onChange(of: running) { _, now in if now { usage.start() } else { usage.stop() } }
        .onChange(of: machine.settings) { reload() }
        .onReceive(clock) { _ in reload() }
    }

    @ViewBuilder private var state: some View {
        if let part = manager.installs[machine.id] {
            Text(InstallGauge.text(part))
        } else if running, !manager.isRestarting(machine), let since = manager.startedAt(machine) {
            HStack(spacing: 0) { Text("Running, "); UptimeLabel(startedAt: since) }
        } else {
            Text(manager.isRestarting(machine) ? "Restarting" : machineStateText(running: running, suspended: machine.settings.suspended == true))
        }
    }

    private func fact(_ title: String, _ value: String) -> some View {
        HStack(spacing: 18) {
            Text(title).fixedSize()
            Spacer(minLength: 8)
            Text(value).fontWeight(.medium).monospacedDigit().lineLimit(1).truncationMode(.middle).textSelection(.enabled).help(value)
        }
        .frame(minHeight: 36)
        .overlay(alignment: .bottom) { Rectangle().fill(ink.line).frame(height: 1) }
        .accessibilityElement(children: .combine)
    }

    private func reload() {
        let folder = machine.folder, store = manager.store
        DispatchQueue.global(qos: .utility).async {
            let found = store.diskUsages(folder: folder)
            DispatchQueue.main.async { disks = found }
        }
    }
}

/// Grow the main disk, or make a blank one, right under its row in Settings > Storage.
struct DiskEditor: View {
    let title: String, note: String, action: String, prompt: String
    var warning: String? = nil
    let valid: (UInt64) -> Bool
    let hint: String
    @Binding var working: Bool
    let go: (_ size: String, _ failed: @escaping (String) -> Void) -> Void
    let cancel: () -> Void
    @State var size: String
    @State private var problem: String?
    @FocusState private var focused: Bool
    @Environment(\.panelInk) private var ink

    private var ready: Bool { !working && (parseDiskSize(size).map(valid) ?? false) }

    var body: some View {
        VStack(alignment: .leading, spacing: 8) {
            HStack(spacing: 10) {
                Text(title).fontWeight(.semibold)
                Spacer(minLength: 8)
                if working { ProgressView().controlSize(.small) }
                PanelField(title, text: $size, prompt: prompt, width: 110, focus: $focused).disabled(working)
                Button(action, action: run).keyboardShortcut(.defaultAction).disabled(!ready)
                Button("Cancel", action: cancel).keyboardShortcut(.cancelAction).disabled(working)
            }
            if let warning { Text(warning).font(.system(size: 13, weight: .semibold)) }
            Text(note).font(.system(size: 13)).foregroundStyle(ink.dim)
            if let text = problem ?? (size.trimmingCharacters(in: .whitespaces).isEmpty || ready || working ? nil : hint) {
                Text(text).font(.system(size: 13)).foregroundStyle(ink.bad)
            }
        }
        .fixedSize(horizontal: false, vertical: true)
        .padding(14)
        .background(RoundedRectangle(cornerRadius: 12).strokeBorder(ink.text.opacity(0.28), lineWidth: 1.5))
        .padding(.vertical, 8)
        .onAppear { DispatchQueue.main.async { focused = true } }
    }

    private func run() {
        guard ready else { return }
        problem = nil
        go(size) { problem = $0 }
    }
}
