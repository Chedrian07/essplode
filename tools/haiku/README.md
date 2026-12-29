# Essplode Guest Agent for Haiku

`sfagent` connects Haiku (64-bit) to Essplode's guest-tools channel on
COM2 (`/dev/ports/pc_serial1`) using the same framing protocol as Windows and
Linux (`src/guest.h`).

## What works

- **Text clipboard (both ways):** UTF-8 plain text up to 1 MiB using Haiku's
  `BClipboard` (`text/plain`). Watches `B_CLIPBOARD_CHANGED` with echo
  suppression and sends `GUEST_TYPE_CLIPCHG` (18) when cleared or non-text so
  repeated copies from the Mac still transfer.
- **Pictures (both ways):** as the `image/bitmap` that ShowImage and Screenshot use.
  A picture from the Mac may have up to 8 million pixels (32 MiB unpacked). Needs the
  machine's network adapter.
- **Copied files (both ways):** Copy and Paste between Tracker and the Finder. Files are
  copied over at once, so a big copy takes a moment before it can be pasted; a message
  says when, and a newer copy stops it. Those from the Mac wait in
  `~/config/cache/superfast-paste`, which is emptied at login. Cut files are copied, never
  removed, on the other side. A copy that holds a link, or a name the Mac cannot hold,
  stays in Haiku.
- **Dropped files (both ways):** files and folders dropped on the window go to the Tracker
  folder window under the pointer, else (or if that folder is read-only) to the
  Desktop. A name that is taken gets a number. Drag files out of the window to copy
  them to the Mac. Links and names the Mac cannot hold are refused with a message,
  and Haiku's file attributes are not kept. Needs the machine's network adapter; no
  shared folder is needed.
- **Start at login:** Installing links `sfagent` into
  `~/config/settings/boot/launch/sfagent`, which `UserBootscript` starts at
  desktop login via `/bin/open`. `sfagent.rdef` sets `B_BACKGROUND_APP` (`0x4`)
  and `B_SINGLE_LAUNCH` (`0x0`) so it stays out of Deskbar and runs once.
- **Pointer placement:** Handled natively without `sfagent` when launched with
  `XHCI=1` (Haiku's inbox USB HID tablet driver gives exact placement with no
  capture).

- **Display resize:** With Haiku's own `virtio_gpu` driver (`VGPU=1`, which the app
  sets), the desktop takes the window's size, up to the driver's 3240x2160. The mode
  is not saved as the default. With the UEFI framebuffer driver (`VGPU=0`) there is
  only the boot mode, and the agent does not ask for sizes.
- **Microphone:** Starts the sound card input's media node at login and again when the
  media services restart. Without this, Haiku's `BMediaRecorder` connects to the
  microphone but never receives audio buffers. After updating from an older version,
  run `install.sh` from the Guest Tools disc again.

## Install everything

With the Guest Tools disc in the drive, in Haiku's Terminal:

```sh
mountvolume SUPERFAST
sh /SUPERFAST*/haiku/install.sh
```

This installs `sfagent` and the shared folders, both started at every login. For the
shared folders it asks before installing Haiku's `userland_fs` package; without that
package you get the rest. After an update, restart Haiku.

## Shared folders

A separate program, `sfshare`, mounts the Mac's shared folders at `/Mac`. See `SHARE.md`.

## Build and install only `sfagent`

Haiku does not mount the Guest Tools disc by itself. Mount it and copy the folder off
it (right-click the desktop, Mount, SUPERFAST; or in Terminal):

```sh
mountvolume SUPERFAST
cp -r /SUPERFAST*/haiku ~/sftools && cd ~/sftools
```

Haiku R1~beta6 ships with `g++`, `haiku_devel`, `rc`, and `xres` already
installed. No downloads are required.

```sh
sh ./build.sh --install
```

To build only (without installing or enabling login startup):

```sh
sh ./build.sh
```

Run manually with logging (never logs clipboard text):

```sh
~/config/non-packaged/bin/sfagent --verbose
```

## Give disk space back to the Mac

Deleting files in Haiku does not shrink the machine's disk image. `fstrim /boot` in Terminal does. Haiku asks first,
because it calls its trim support experimental and warns of data loss: have a backup. In a test on a copy (nine trims,
some while files were being copied and deleted, with restarts), all 23,394 files stayed identical, `checkfs` found
nothing wrong, and the image went from 2594 to 1292 MB.

## Uninstall

```sh
rm -f ~/config/settings/boot/launch/sfagent ~/config/non-packaged/bin/sfagent
```

## Start from CD with Haiku installed

Haiku's boot loader starts the first Haiku it finds, which is the installed one, even
when the CD's loader is the one running. The app's Start from CD therefore opens the
loader's boot menu: choose the disc (the smaller Haiku) under "Select boot
volume/state", then "Continue booting". By hand, tap Space from the moment the machine
starts.
