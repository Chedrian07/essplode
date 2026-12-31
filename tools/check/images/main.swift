// SPDX-License-Identifier: GPL-3.0-only
// Installs a test machine with Essplode's own code, without its window: install NAME SYSTEM ISO [DISK]
// See ../images.sh, which builds and runs this. It ends when the machine has been shut down: 0 when that finished the install.
import Foundation

setvbuf(stdout, nil, _IOLBF, 0)
let a = CommandLine.arguments
guard a.count == 4 || a.count == 5 else { print("usage: install NAME SYSTEM ISO [DISK]"); exit(2) }
let manager = MachineManager(), began = ProcessInfo.processInfo.systemUptime

DispatchQueue.main.async {
    do {
        let machine = try MachineStore().createMachine(name: a[1], os: a[2], isoPath: a[3], diskSize: a.count == 5 ? a[4] : "64g",
                                                       edition: ProcessInfo.processInfo.environment["EDITION"]) // Core is Home, Professional is Pro
        manager.reload() // it follows only the machines it has listed
        try manager.start(machine: machine)
        print("\(a[1]): started")
        var shown = ""
        Timer.scheduledTimer(withTimeInterval: 1, repeats: true) { timer in
            if manager.isRunning(machine) { // as Essplode shows it
                let now = manager.installs[machine.id].map(InstallGauge.short) ?? "Running"
                if now != shown { shown = now; print("\(a[1]): \(Int(ProcessInfo.processInfo.systemUptime - began)) s \(now)") }
                return
            }
            timer.invalidate()
            // the manager clears "installing" when the machine shut down by itself
            let done = (try? JSONSerialization.jsonObject(with: Data(contentsOf: machine.folder.appendingPathComponent("machine.json"))) as? [String: Any])
                .map { $0["installing"] as? Bool != true } ?? false
            print(done ? "\(a[1]): shut down" : "\(a[1]): ended before the install was finished, see \(machine.folder.path)/log.txt")
            exit(done ? 0 : 1)
        }
    } catch { print("\(a[1]): \(error.localizedDescription)"); exit(1) }
}
RunLoop.main.run()
