// SPDX-License-Identifier: GPL-3.0-only
#if canImport(Sparkle)
import AppKit
import Combine
import Sparkle

/// Automatic updates with Sparkle. Info.plist names the feed (SUFeedURL) and the public half of the key that signs the feed and
/// the downloads (SUPublicEDKey); a build without both has no updater. Essplode asks before it installs anything, and an update
/// waits until no machine is running, because a machine runs from the emulator inside the app that would be replaced.
final class Updater: NSObject, SPUUpdaterDelegate {
    private let manager: MachineManager
    private var controller: SPUStandardUpdaterController?
    private var updater: SPUUpdater?
    private var waiting: AnyCancellable?
    private var afterAlert: (() -> Void)?

    init?(manager: MachineManager) {
        func has(_ key: String) -> Bool { (Bundle.main.object(forInfoDictionaryKey: key) as? String)?.isEmpty == false }
        guard has("SUFeedURL"), has("SUPublicEDKey") else { return nil }
        self.manager = manager
        super.init()
#if UPDATE_TEST
        let u = SPUUpdater(hostBundle: .main, applicationBundle: .main, userDriver: TestDriver(), delegate: self)
        updater = u
        do { try u.start(); u.checkForUpdates() } catch { updateTestLog("start failed: \(error)") }
#else
        controller = SPUStandardUpdaterController(startingUpdater: true, updaterDelegate: self, userDriverDelegate: nil)
        updater = controller?.updater
        updater?.checkForUpdatesInBackground() // each time the app opens; by itself Sparkle looks once a day
#endif
    }

    func menuItem() -> NSMenuItem? {
        guard let controller else { return nil }
        let item = NSMenuItem(title: "Check for Updates…", action: #selector(SPUStandardUpdaterController.checkForUpdates(_:)), keyEquivalent: "")
        item.target = controller // it also enables and disables the item
        return item
    }

    func updater(_ updater: SPUUpdater, shouldPostponeRelaunchForUpdate item: SUAppcastItem, untilInvokingBlock installHandler: @escaping () -> Void) -> Bool {
        manager.refreshStates()
        guard !manager.runningIDs.isEmpty else { return false }
#if !UPDATE_TEST
        let names = manager.machines.filter { manager.runningIDs.contains($0.id) }.map(\.name)
        let alert = NSAlert()
        alert.messageText = "Essplode updates when your machines are off"
        alert.informativeText = "Shut down or suspend \(ListFormatter.localizedString(byJoining: names)) when it suits you. Essplode then updates and opens again by itself."
#endif
        waiting = manager.$runningIDs.filter(\.isEmpty).first().receive(on: DispatchQueue.main).sink { [weak self] _ in
            self?.waiting = nil
#if !UPDATE_TEST
            if NSApp.modalWindow === alert.window { // the app cannot quit under it
                self?.afterAlert = installHandler
                NSApp.abortModal()
                return
            }
#endif
            installHandler()
        }
#if UPDATE_TEST
        updateTestLog("waiting for \(manager.runningIDs.count) machine")
#else
        DispatchQueue.main.async { [weak self] in
            guard let self, waiting != nil else { return }
            alert.runModal()
            afterAlert?()
            afterAlert = nil
        }
#endif
        return true
    }
}

#if UPDATE_TEST
/// For tests/check_update.sh only: says yes to every question and writes down what happened.
func updateTestLog(_ text: String) {
    guard let path = ProcessInfo.processInfo.environment["UPDATE_TEST_LOG"], let f = fopen(path, "a") else { return }
    fputs(text + "\n", f)
    fclose(f)
}

private final class TestDriver: NSObject, SPUUserDriver {
    func show(_ request: SPUUpdatePermissionRequest, reply: @escaping (SUUpdatePermissionResponse) -> Void) {
        reply(SUUpdatePermissionResponse(automaticUpdateChecks: false, sendSystemProfile: false))
    }
    func showUserInitiatedUpdateCheck(cancellation: @escaping () -> Void) {}
    func showUpdateFound(with item: SUAppcastItem, state: SPUUserUpdateState, reply: @escaping (SPUUserUpdateChoice) -> Void) {
        updateTestLog("found \(item.displayVersionString): \(item.itemDescription ?? "no notes")")
        reply(.install)
    }
    func showUpdateReleaseNotes(with downloadData: SPUDownloadData) {}
    func showUpdateReleaseNotesFailedToDownloadWithError(_ error: Error) {}
    func showUpdateNotFoundWithError(_ error: Error, acknowledgement: @escaping () -> Void) { updateTestLog("no update"); acknowledgement() }
    func showUpdaterError(_ error: Error, acknowledgement: @escaping () -> Void) {
        updateTestLog("refused: \((error as NSError).code) \(error.localizedDescription)")
        acknowledgement()
    }
    func showDownloadInitiated(cancellation: @escaping () -> Void) {}
    func showDownloadDidReceiveExpectedContentLength(_ expectedContentLength: UInt64) {}
    func showDownloadDidReceiveData(ofLength length: UInt64) {}
    func showDownloadDidStartExtractingUpdate() {}
    func showExtractionReceivedProgress(_ progress: Double) {}
    func showReady(toInstallAndRelaunch reply: @escaping (SPUUserUpdateChoice) -> Void) { updateTestLog("ready"); reply(.install) }
    func showInstallingUpdate(withApplicationTerminated applicationTerminated: Bool, retryTerminatingApplication: @escaping () -> Void) {}
    func showUpdateInstalledAndRelaunched(_ relaunched: Bool, acknowledgement: @escaping () -> Void) { acknowledgement() }
    func dismissUpdateInstallation() {}
}
#endif
#endif
