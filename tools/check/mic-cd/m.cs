// Says on COM1 what t.ps1 says, where there is no PowerShell (Windows Vista). Built with t.cs, the C# of t.ps1.
using System;
using System.IO.Ports;
static class Mic {
    static void Main() {
        using (SerialPort p = new SerialPort("COM1", 115200)) {
            p.Open();
            uint n = SfMic.waveInGetNumDevs();
            p.WriteLine("@@mic devices " + n);
            try {
                p.WriteLine("@@mic " + (n < 1 ? "error no recording devices" : SfMic.RecordAndAnalyze()));
            } catch (Exception e) {
                p.WriteLine("@@mic error " + e.Message);
            }
            p.WriteLine("@@end");
        }
    }
}
