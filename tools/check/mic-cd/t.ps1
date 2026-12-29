# Record 4 seconds of 48 kHz 16-bit stereo audio via winmm waveIn* and report
# channel peaks, frequency from rising zero crossings, and >=5 ms silence runs
# over the last 2 seconds to COM1. Compatible with PowerShell 2.0 (Vista/Win7)
# through Windows 10 and 11.
$port = New-Object IO.Ports.SerialPort 'COM1', 115200
for ($i = 0; $i -lt 60 -and !$port.IsOpen; $i++) {
  try { $port.Open() } catch { Start-Sleep -Milliseconds 500 }
}
function Out-Com($s) {
  $clean = ([string]$s -replace '[\r\n]+', ' ').Trim()
  if ($port.IsOpen) {
    $port.WriteLine('@@' + $clean)
  } else {
    cmd /c ('echo @@' + ($clean -replace '[&|<>^]', ' ') + '>\\.\COM1')
  }
}

$code = @'
using System;
using System.Diagnostics;
using System.Globalization;
using System.IO;
using System.Runtime.InteropServices;
using System.Threading;

public class SfMic {
    private const uint WAVE_MAPPER = 0xFFFFFFFFu;
    private const uint CALLBACK_EVENT = 0x00050000u;
    private const uint WHDR_DONE = 0x00000001u;
    private const ushort WAVE_FORMAT_PCM = 1;

    [StructLayout(LayoutKind.Sequential, Pack = 1)]
    private struct WAVEFORMATEX {
        public ushort wFormatTag;
        public ushort nChannels;
        public uint nSamplesPerSec;
        public uint nAvgBytesPerSec;
        public ushort nBlockAlign;
        public ushort wBitsPerSample;
        public ushort cbSize;
    }

    [StructLayout(LayoutKind.Sequential)]
    private struct WAVEHDR {
        public IntPtr lpData;
        public uint dwBufferLength;
        public uint dwBytesRecorded;
        public IntPtr dwUser;
        public uint dwFlags;
        public uint dwLoops;
        public IntPtr lpNext;
        public IntPtr reserved;
    }

    [DllImport("winmm.dll")]
    public static extern uint waveInGetNumDevs();

    [DllImport("winmm.dll")]
    private static extern uint waveInOpen(
        out IntPtr phwi,
        uint uDeviceID,
        ref WAVEFORMATEX pwfx,
        IntPtr dwCallback,
        IntPtr dwInstance,
        uint fdwOpen);

    [DllImport("winmm.dll")]
    private static extern uint waveInPrepareHeader(IntPtr hwi, IntPtr pwh, uint cbwh);

    [DllImport("winmm.dll")]
    private static extern uint waveInAddBuffer(IntPtr hwi, IntPtr pwh, uint cbwh);

    [DllImport("winmm.dll")]
    private static extern uint waveInStart(IntPtr hwi);

    [DllImport("winmm.dll")]
    private static extern uint waveInStop(IntPtr hwi);

    [DllImport("winmm.dll")]
    private static extern uint waveInReset(IntPtr hwi);

    [DllImport("winmm.dll")]
    private static extern uint waveInUnprepareHeader(IntPtr hwi, IntPtr pwh, uint cbwh);

    [DllImport("winmm.dll")]
    private static extern uint waveInClose(IntPtr hwi);

    public static string RecordAndAnalyze() {
        const int rate = 48000;
        const int channels = 2;
        const int frameBytes = channels * 2;
        const int totalSeconds = 4;
        const int analyzeSeconds = 2;
        const int holeFrames = 240; // 5 ms at 48 kHz
        const int nbufs = 8;
        const int bufBytes = (rate / 10) * frameBytes; // 100 ms per buffer
        const int wantBytes = totalSeconds * rate * frameBytes;

        WAVEFORMATEX wfx = new WAVEFORMATEX();
        wfx.wFormatTag = WAVE_FORMAT_PCM;
        wfx.nChannels = (ushort)channels;
        wfx.nSamplesPerSec = (uint)rate;
        wfx.wBitsPerSample = 16;
        wfx.nBlockAlign = (ushort)frameBytes;
        wfx.nAvgBytesPerSec = (uint)(rate * frameBytes);
        wfx.cbSize = 0;

        IntPtr hwi = IntPtr.Zero;
        AutoResetEvent ev = new AutoResetEvent(false);
        IntPtr[] dataPtrs = new IntPtr[nbufs];
        IntPtr[] hdrPtrs = new IntPtr[nbufs];
        bool[] prepared = new bool[nbufs];
        int hdrSize = Marshal.SizeOf(typeof(WAVEHDR));

        try {
            IntPtr evHandle = ev.SafeWaitHandle.DangerousGetHandle();
            uint rc = waveInOpen(out hwi, WAVE_MAPPER, ref wfx, evHandle, IntPtr.Zero, CALLBACK_EVENT);
            if (rc != 0) {
                return "error waveInOpen=" + rc;
            }

            for (int i = 0; i < nbufs; i++) {
                dataPtrs[i] = Marshal.AllocHGlobal(bufBytes);
                hdrPtrs[i] = Marshal.AllocHGlobal(hdrSize);
                WAVEHDR h = new WAVEHDR();
                h.lpData = dataPtrs[i];
                h.dwBufferLength = (uint)bufBytes;
                Marshal.StructureToPtr(h, hdrPtrs[i], false);
                rc = waveInPrepareHeader(hwi, hdrPtrs[i], (uint)hdrSize);
                if (rc != 0) {
                    return "error waveInPrepareHeader=" + rc;
                }
                prepared[i] = true;
                rc = waveInAddBuffer(hwi, hdrPtrs[i], (uint)hdrSize);
                if (rc != 0) {
                    return "error waveInAddBuffer=" + rc;
                }
            }

            rc = waveInStart(hwi);
            if (rc != 0) {
                return "error waveInStart=" + rc;
            }

            MemoryStream ms = new MemoryStream(wantBytes + bufBytes);
            byte[] tmp = new byte[bufBytes];
            Stopwatch sw = Stopwatch.StartNew();
            int next = 0;

            while (ms.Length < wantBytes && sw.ElapsedMilliseconds < 12000) {
                ev.WaitOne(200, false);
                for (int k = 0; k < nbufs; k++) {
                    WAVEHDR h = (WAVEHDR)Marshal.PtrToStructure(hdrPtrs[next], typeof(WAVEHDR));
                    if ((h.dwFlags & WHDR_DONE) == 0) {
                        break;
                    }
                    int got = (int)h.dwBytesRecorded;
                    if (got > bufBytes) {
                        got = bufBytes;
                    }
                    if (got > 0) {
                        Marshal.Copy(dataPtrs[next], tmp, 0, got);
                        ms.Write(tmp, 0, got);
                    }
                    if (ms.Length < wantBytes) {
                        h.dwBytesRecorded = 0;
                        h.dwFlags &= ~WHDR_DONE;
                        Marshal.StructureToPtr(h, hdrPtrs[next], false);
                        rc = waveInAddBuffer(hwi, hdrPtrs[next], (uint)hdrSize);
                        if (rc != 0) {
                            return "error waveInAddBuffer=" + rc;
                        }
                    }
                    next = (next + 1) % nbufs;
                }
            }

            waveInStop(hwi);
            waveInReset(hwi);

            byte[] pcm = ms.ToArray();
            int totalFrames = pcm.Length / frameBytes;
            int wantFrames = analyzeSeconds * rate;
            if (totalFrames < wantFrames) {
                return "error short recording " + totalFrames + " frames";
            }

            int startFrame = totalFrames - wantFrames;
            int peakL = 0;
            int peakR = 0;
            int zrun = 0;
            int holes = 0;
            int crossings = 0;
            int firstCross = -1;
            int lastCross = -1;
            short prevL = 0;

            for (int i = 0; i < wantFrames; i++) {
                int off = (startFrame + i) * frameBytes;
                short l = (short)(pcm[off] | (pcm[off + 1] << 8));
                short r = (short)(pcm[off + 2] | (pcm[off + 3] << 8));
                int al = l < 0 ? -((int)l) : (int)l;
                int ar = r < 0 ? -((int)r) : (int)r;
                if (al > peakL) peakL = al;
                if (ar > peakR) peakR = ar;
                if (i > 0 && prevL <= 0 && l > 0) {
                    if (firstCross < 0) firstCross = i;
                    lastCross = i;
                    crossings++;
                }
                prevL = l;
                if (l == 0 && r == 0) {
                    zrun++;
                } else {
                    if (zrun >= holeFrames) holes++;
                    zrun = 0;
                }
            }
            if (zrun >= holeFrames) holes++;

            double freq = 0.0;
            if (crossings >= 2 && lastCross > firstCross) {
                freq = (double)(crossings - 1) * (double)rate / (double)(lastCross - firstCross);
            }
            return string.Format(
                CultureInfo.InvariantCulture,
                "peak {0} {1} freq {2:F1} holes {3}",
                peakL, peakR, freq, holes);
        } finally {
            if (hwi != IntPtr.Zero) {
                waveInStop(hwi);
                waveInReset(hwi);
                for (int i = 0; i < nbufs; i++) {
                    if (prepared[i] && hdrPtrs[i] != IntPtr.Zero) {
                        waveInUnprepareHeader(hwi, hdrPtrs[i], (uint)hdrSize);
                    }
                }
                waveInClose(hwi);
            }
            for (int i = 0; i < nbufs; i++) {
                if (hdrPtrs[i] != IntPtr.Zero) Marshal.FreeHGlobal(hdrPtrs[i]);
                if (dataPtrs[i] != IntPtr.Zero) Marshal.FreeHGlobal(dataPtrs[i]);
            }
            ev.Close();
        }
    }
}
'@

try {
  Add-Type -TypeDefinition $code -ErrorAction Stop
  $devs = [SfMic]::waveInGetNumDevs()
  Out-Com ("mic devices " + $devs)
  if ($devs -lt 1) {
    Out-Com "mic error no recording devices"
  } else {
    $res = [SfMic]::RecordAndAnalyze()
    Out-Com ("mic " + $res)
  }
} catch {
  Out-Com ("mic error " + $_.Exception.Message)
} finally {
  Out-Com 'end'
  if ($port.IsOpen) { $port.Close() }
}
