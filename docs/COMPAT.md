# Compatibility: Windows programs and games tried on Cumpute

Every Windows program and game reported tried on Cumpute, gathered from
test reports. Status is the latest recorded status; a note keeps an
earlier failure and what fixed it. The date is when the source records the test or crash, not necessarily when the
program first ran. "Not recorded" means the sources for that entry do not say; it is not guessed. Web pages and
services (for example YouTube) are noted under the browser used, and internal test scenes and benchmarks are not
listed. Every game report updates this file. Linux distributions booted through the firmware (Q35)
path are listed under Linux, with the release in place of the Windows version.

Status key: **Works** = runs as reported, **Works with issues** = runs but with a recorded problem or workaround,
**Crashes** = recorded crash with no later successful run in the sources,
**Not tested** = did not get as far as running, for a reason outside the emulator as far as known.

## Games

| Program | Status | Windows | Date | Note |
|---|---|---|---|---|
| Celeste | Crashes | Windows 10 | 2026-12-18 | Crashes at launch in d3d9.dll (flip handler gets a bad surface; our UMD offered multisample flips it cannot allocate); D3D9 fix is in progress, merged in driver 2.0.0.4 but not yet tried with the game. |
| Flick demo 1.1 (Unity, Direct3D 11) | Works with issues | Windows 11 | 2026-12-26 | Starts; the menu draws correctly at about 100 frames per second in a window on a 120 Hz screen, the same picture as with Windows' software renderer. The first room runs at about 80 and is nearly black except for a lamp; not confirmed whether the game looks like that. With the software renderer (`-force-driver-type-warp`) it used 14.6 GB of virtual memory, more than an 8 GB machine could commit. Started from a disc, without Steam. |
| Geometry Dash | Crashes | Windows 10 | 2026-12-18 | Access violation in libcocos2d.dll, consistent with a null OpenGL 2.0 function pointer under GDI Generic 1.1; there is no OpenGL driver yet. |
| Lake (Unity) | Not tested | Windows 11 | 2026-12-25 | Opened its window after 37 s and ended by itself with exit code 0. The test copy has no Steam, which is the likely reason; not confirmed. |
| Leaf it Alone 1.1.12 (Unity 6, 64-bit, Direct3D 11) | Works | Windows 11 | 2026-12-25 | Full screen (its default) draws correctly since the copy between colour orders; the picture was black before. In a window (`-screen-fullscreen 0`, 1100x620) the menus, the intro and the garden draw correctly and walking works; 60 frames per second in the menus and the garden on a 60 Hz screen (the limit), 119 and 118 at 120 Hz since the helpers of pixel shaders in use are inlined (69 and 78 without; 2026-12-26). Only the menu and the start of the intro were seen in full screen. Started from a disc, without Steam. Also reported working on 1.0-beta8. |
| Lil Gator Game | Broken | Windows 11 | 2026-12-25 | Reported still broken on 1.0-beta8, without details; not looked into further for now. Before: Owner reports it "still completely broken" on his Windows 11 with the current build; parked by his choice while basics come first. A test copy reaches the title screen in about 25 s (checklist with GFX=1), so the breakage is past the title. Earlier (2026-12-18, Windows 10): access violation in d3d11.dll Map and device removal after the 2 s GPU timeout without TdrDelay=60. |
| The Cabin Factory (Unreal Engine 5.4) | Not tested | Windows 11 | 2026-12-26 | With the Microsoft Visual C++ Runtime installed it starts, asks for Steam, which the test copy does not have, and ends. On 2026-12-25 it stopped at the missing runtime. |
| Unigine Heaven 4.0 (32-bit, Direct3D 11) | Works with issues | Windows 11 | 2026-12-26 | Installs, loads in about a minute and draws the scene with the right colours, tessellation included: about 38 frames per second over the whole benchmark at 1280x720 since x87 code runs as ARM64 doubles (26.7 on 2026-12-25 with patch counts added up by many GPU threads, 19.7 earlier on 2026-12-25, 16.2 before that day's faster tessellation, 11.1 on 2026-12-23, 4.1 before x87 ran inside the VM and tessellation stopped waiting for the GPU). The installer needed the FINCSTP fix, the scene driver 2.0.0.8. Direct3D 9 and OpenGL not tried. |
| osu! (lazer 2026.1223.1, .NET 10, Direct3D 11) | Works with issues | Windows 11 | 2026-12-24 | Installs and starts (window after 29 s); menus and a test song with autoplay draw correctly at 120 frames per second (its default limit, twice the refresh rate), the same with and without AVX2 (`SF_AVX=2`), with the same difficulty rating and 100% accuracy in both. Sound and song ran at about 57% speed until the sound device learned small buffers the same day, and skipped while it loaded until disk flushes got their own thread. Played without network or an account. With its frame limit off (2026-12-25) the renderer took about 1,350 submissions a second while a song played, 240 with the limit. |
| Smushi Come Home | Works with issues | Not recorded | Not recorded | Runs, but with wrong colours. |
| Snood (Unity) | Not tested | Windows 11 | 2026-12-26 | Its settings window opens; Play asks for Steam, which the test copy does not have, and the game ends. |
| Solitaire | Works | Windows 11 | 2026-12-18 | Draws in the pre-merge checks on a test copy; driver 2.0.0.6 write-watch fixed sfum.dll's whole-buffer compare burning about a core all the time. |
| Winter Burrow 1.2.1 (Unity, Direct3D 11) | Works | Windows 11 | 2026-12-26 | The title, the story pictures and the in-game settings page draw correctly at about 100 to 120 frames per second in a window on a 120 Hz screen; started from a disc, without Steam. The open game world was not seen in this test. Reported by the owner on 2026-12-18: plays fine. |
| You've Got a Package Demo (Unreal Engine 5.4, started with `-d3d11`) | Works with issues | Windows 11 | 2026-12-27 | The first Unreal game seen drawing here. The menu and the first rooms look right (lights, shadows, a moving fan), and walking and looking around work. The first minute stutters while Metal compiles shaders. With driver 2.0.0.8 and older its memory grew by about 4 MB a second and after 6 to 8 minutes the 3D background turned black, because released objects were never destroyed; with the fixed driver the menu ran 14 minutes (6.9 million draws) with steady memory and an unchanged picture. It no longer gets slower with time: the old renderer drew 38% less a second after 7 minutes. The frame rate was not measured, nor how it starts without `-d3d11`. |

## Programs

| Program | Status | Windows | Date | Note |
|---|---|---|---|---|
| Control Panel | Works with issues | Windows 10 | 2026-12-18 | Included in the test-copy launch timings, but that timing method does not work for it yet and no launch result is recorded. |
| Firefox | Works with issues | Windows 10 | 2026-12-18 | Tab crashes were EXCEPTION_ILLEGAL_INSTRUCTION from MASKMOVDQU in xul.dll, fixed by interpreting that instruction; after the JavaScript-engine instructions were translated it dropped 0 of 1500 frames in a 1080p60 VP9 test, but its welcome terms are not yet accepted on the test copy, which blocks pages there. |
| Microsoft Edge | Works | Windows 10 | 2026-12-18 | Launches on the test copy in about 2.0 s cold (1.2 s warm) and plays YouTube; a 1080p60 VP9 test dropped 17 of 1500 frames. |
| Microsoft Edge with AVX2 (`SF_AVX=2`) | Works | Windows 10 and 11 | 2026-12-24 | `avxapps.sh`: JavaScript, WebAssembly, pictures, sound, and VP9, AV1 (8 and 10 bit) and H.264 video at 720p give the same answers with and without AVX, frame by frame. The tests take 13.1 s with it and 12.5 s without on Windows 11, 16.6 and 13.6 s on Windows 10. |
| Notepad | Works | Windows 10 | 2026-12-18 | Reaches its window in 0.16 s on the test copy. |
| OneDrive | Crashes | Windows 10 | 2026-12-18 | More than 20 recorded crashes (32-bit, in ntdll RtlInitUnicodeStringEx on a bad string pointer); a possible WOW64 emulation bug, still to reproduce on a test copy. |
| Paint | Works | Windows 10 | 2026-12-18 | Reaches its window in 0.54 s on the test copy. |
| PowerShell | Works | Windows 10 and 11 | 2026-12-18 | Launches in 2.3 s in the Windows comparison on the test copy and was used on the Windows 11 test copy to list process modules. |
| Steam | Works | Windows 10 | 2026-12-18 | Runs in the owner's session (with Lil Gator); test copies have no logged-in Steam, so SteamAPI games there exit at once instead of reaching the reported crashes. |
| Task Manager | Works | Windows 10 | 2026-12-18 | Reaches its window in 0.18 s on the test copy. |
| TextInputHost | Crashes | Windows 10 | 2026-12-18 | One recorded crash in the owner's crash store, reported with the OneDrive crashes as a possible WOW64 emulation bug. |
| VLC | Works with issues | Windows 10 | 2026-12-18 | Plays, but its sound chopped in the owner's session like the browsers' did; the cause is still open. |
| Windows Vista Ultimate SP2 64-bit | Installs and boots to the desktop on 2 cores; keyboard, mouse, startup sound, network, suspend, and (with the guest tools) copy and paste (text, files, pictures), dragging files in and out, and the shared folder work. Aero glass and Flip 3D work with our display driver | Windows Vista | 2026-12-21 | Only 64-bit Vista with Service Pack 1 or 2 is supported (SP1 not tried); without a service pack it does not start. Needs our firmware (`make ovmf`) with the 800x600 VBE mode. The disc must have a UEFI boot entry and a UDF file system. New Machine sets it up; elsewhere start it with `NIC=82573` for network (Vista has no driver for the default 82574L). |
| Windows 7 Ultimate SP1 64-bit | Installs unattended and boots to the desktop on 1, 2 and 4 cores | Windows 7 | 2026-12-21 | Needs our firmware (`make ovmf`: edk2-stable202505 with the VBE shim, page 0 reserved, MtrrLib scratch off the stack) and the legacy VGA registers. |
| Windows 7 Ultimate SP1 64-bit (3D driver) | Aero glass, taskbar previews, Direct3D 9/10/11 test triangle; Explorer, cmd, Notepad and the Start menu draw correctly | Windows 7 | 2026-12-21 | Our driver built for WDDM 1.1 (`drv/cd7.sh`), installed silently from the one driver disc (`setup.cmd` hands over to `win7\setup7.cmd`); guest tools, Z:, resize and Suspend work. |
| Solitaire (Windows 7) | Works: draws with Aero, live taskbar preview, also after Suspend | Windows 7 | 2026-12-21 | Direct3D 9. It used to scramble and freeze the desktop: all 3D programs shared one context number. |
| Windows Explorer | Works | Windows 10 | 2026-12-18 | Reaches its window in 1.0 s on the test copy. |

## Linux

| Distribution | Status | Release | Date | Note |
|---|---|---|---|---|
| Ubuntu Desktop (live ISO, amd64) | Works with issues | 26.04.1 | 2026-12-19 | UEFI, `-n -p 4 -m 8192`: firmware, DVD, GOP, PS/2 keyboard and mouse and e1000e internet work; desktop 140 s after GRUB (4 JIT cache wipes); installer paused at about two thirds, install not completed; `point` does nothing (no guest tools) and relative mouse moves look about half as far as asked. |
| Firefox and command line programs with AVX2 (`SF_AVX=2`) | Works | Ubuntu | 2026-12-24 | `avxapps.sh`: Firefox (video, sound, pictures, JavaScript, WebAssembly), OpenSSL, compression, text tools and the C library: no wrong answers. 29.4 s with AVX, 27.1 s without. |
| Firefox and command line programs with AVX2 (`SF_AVX=2`) | Works | Fedora | 2026-12-24 | The same tests, no wrong answers. 41.2 s with AVX, 39.6 s without. Firefox there has no H.264 decoder, with or without AVX. |
