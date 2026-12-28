@echo off & setlocal
rem Reads the first game controller through XInput and writes each change to COM1, for a minute. For Windows Vista and later.
rem pad.cmd is a batch file and a C# program in one; the compiler comes with Windows' .NET Framework 2.0 or 3.5, or 4.
set "x=%TEMP%\sfpad"
for %%v in (v2.0.50727 v3.5 v4.0.30319) do if exist "%WINDIR%\Microsoft.NET\Framework64\%%v\csc.exe" set "c=%WINDIR%\Microsoft.NET\Framework64\%%v\csc.exe"
more +10 "%~f0" > "%x%.cs"
"%c%" /nologo /out:"%x%.exe" "%x%.cs" > "%x%.txt" 2>&1 || (type "%x%.txt" > COM1 & exit /b 1)
"%x%.exe" > COM1
exit /b

using System; using System.Runtime.InteropServices; using System.Threading;
class P {
  [StructLayout(LayoutKind.Sequential)] struct S { public uint n; public ushort b; public byte lt, rt; public short lx, ly, rx, ry; }
  [DllImport("xinput9_1_0.dll")] static extern uint XInputGetState(uint i, out S s);
  static void Main() {
    string was = ""; Console.WriteLine("pad: reading");
    for (int i = 0; i < 3000; i++, Thread.Sleep(20)) {
      S s; uint r = XInputGetState(0, out s);
      string now = r != 0 ? "none " + r : String.Format("{0:x4} lt {1} rt {2} left {3} {4} right {5} {6}", s.b, s.lt, s.rt, s.lx, s.ly, s.rx, s.ry);
      if (now != was) Console.WriteLine("pad: " + (was = now));
    }
    Console.WriteLine("pad: end");
  }
}
