// SPDX-License-Identifier: GPL-3.0-only
import AppKit
import ServiceManagement

/// An update goes where the old copy was, so a copy from before the app was renamed is still a file called Cumpute.app. Such a copy
/// takes the new name the first time it opens with no machine running, and opens again from there.
enum OldName {
    /// The name to take, or nil when the file has another name already. A name that someone chose is left alone.
    static func successor(of app: URL) -> URL? {
        let folder = app.deletingLastPathComponent()
        let home = FileManager.default.homeDirectoryForCurrentUser.path
        guard app.lastPathComponent == "Cumpute.app", // in these folders macOS would ask for permission first
              !["Desktop", "Documents", "Downloads"].contains(where: { (folder.path + "/").hasPrefix("\(home)/\($0)/") }) else { return nil }
        return folder.appendingPathComponent("Essplode.app", isDirectory: true)
    }

    /// True when the app has moved and is about to quit. Anything in the way (a second copy with the new name, a folder that
    /// this account cannot change, a disk image) leaves it as it is, to work as before.
    static func leave(machinesRunning: Bool) -> Bool {
        let old = Bundle.main.bundleURL
        guard !machinesRunning, let new = successor(of: old), access(old.deletingLastPathComponent().path, W_OK) == 0,
              (try? FileManager.default.attributesOfItem(atPath: new.path)) == nil else { return false }
        // Login Items holds the old place. The next start registers the new one, when a machine still starts at login.
        let login = Bundle.main.bundleIdentifier == "com.cumpute.Cumpute" && SMAppService.mainApp.status == .enabled
        if login { try? SMAppService.mainApp.unregister() }
        guard renamex_np(old.path, new.path, UInt32(RENAME_EXCL)) == 0 else { return false } // syncLoginItem registers it again
        guard Reopen.afterQuitting(new.path) else {
            _ = renamex_np(new.path, old.path, UInt32(RENAME_EXCL))
            return false
        }
        return true
    }
}

/// Opens an app once this one has quit.
enum Reopen {
    static func afterQuitting(_ path: String) -> Bool {
        let wait = "i=0; while kill -0 $0 2>/dev/null; do [ $i -lt 100 ] || exit; i=$((i+1)); sleep 0.1; done; exec /usr/bin/open \"$1\""
        let opener = Process()
        opener.executableURL = URL(fileURLWithPath: "/bin/sh")
        opener.arguments = ["-c", wait, String(ProcessInfo.processInfo.processIdentifier), path]
        return (try? opener.run()) != nil
    }
}
