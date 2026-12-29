# Mac folders in Haiku

`sfshare` shows the folders you share with the machine (Settings > Sharing in Essplode, or `SHARE=` for the plain
emulator) as a disk in Haiku. It is a small file system for Haiku's `userlandfs`, with no other dependencies.

Tested in Haiku R1/beta6 (64-bit) and, for the client itself, on Linux and macOS.

It uses Haiku's own file system interface, which the `userland_fs` package offers to normal programs, and not that
package's FUSE layer: with an open Tracker window or a second program, FUSE hung or crashed the share in R1/beta6 and in
two nightlies of December 2026 (hrev60650 and hrev60677). `sfshare.cpp` still is a FUSE file system, but for Linux only,
to test the client with.

## Install

The machine needs its network on, and at least one shared folder. With the Guest Tools disc in the drive, in Terminal:

    mountvolume SUPERFAST
    sh /SUPERFAST*/haiku/install.sh

This also installs the clipboard and window size tools, and asks before it installs Haiku's `userland_fs` package, which a
plain Haiku does not have. For the shared folders alone: `pkgman install userland_fs`, then `sh ./build-sfshare.sh --install`
in a copy of this folder.

After installing a newer version, restart Haiku: its file system server keeps the old one loaded.

## Mount

    ~/config/non-packaged/bin/sfshare-mount

This waits up to about 30 seconds for the network, then mounts at `/Mac`. By hand:

    mkdir -p /Mac
    mount -t userlandfs -p sfshare /Mac
    unmount /Mac

`/` is rebuilt at every start of Haiku, so `/Mac` disappears when it shuts down; `sfshare-mount` makes it again.

The installer also puts a `Mac` link on the Desktop.

## Start at login

`--install` links `sfshare-mount` into `~/config/settings/boot/launch/`, which Haiku runs at login. To stop that:

    rm ~/config/settings/boot/launch/sfshare-mount

## Good to know

- **A file reaches the Mac when it is closed** (or when the program calls `fsync`), always as a whole. Until then the
  changes are in a temporary file in `~/config/cache/sfshare`, so a small change to a very large file copies all of it
  there and back. Shutting the machine down with a file still open loses its last changes.
- **If saving fails, the Mac keeps the old version whole** and a notification says so. What could not be saved is put in
  `~/config/cache/sfshare/unsaved`; delete these copies yourself. The program itself usually does not notice, because
  Haiku does not pass on errors from closing a file. One that calls `fsync` gets the error.
- If a file you are editing also changed on the Mac, saving fails with "Stale file handle" instead of overwriting it.
  The same goes for a program that writes the file anew, if the Mac's version is newer than when it opened the file.
- When the Mac stops answering, an operation fails after at most about 30 seconds without progress.
- Changes made on the Mac show up within about 2 seconds, also in open Tracker windows. Only the 16 folders opened last
  are followed, and none with more than 10000 names. In large folders new sizes and dates take longer to show.
- Programs cannot be started from the share (files are not marked executable), and mapping a file into memory (`mmap`)
  is refused. Copy the file to Haiku's own disk for either.
- There is no Trash on the share: Tracker asks, and then deletes the file on the Mac for good.
- Permissions, owners, dates and Haiku attributes are not stored. `chmod` and setting a date give an error; copies are
  complete but get the current date. Unpack archives with `tar xmf`.
- Saving replaces the file on the Mac, so its executable bit, Finder tags and other extended attributes are lost.
- A file reached through a link made on the Mac with `ln -s` can be read but not saved ("Stale file handle"); open the
  file itself. Renaming a link onto the file it points to is refused ("File exists").
- A folder whose path is longer than 700 bytes cannot be removed or replaced: the Mac might not list all that is in it.
- Links that lead out of the shared folder or nowhere are not shown. A folder that holds nothing else looks empty, and
  removing it removes those links (never what they point to).
- The folder for temporary files must be a real folder that only you can write to, or `sfshare` does not start.
- Free space always shows as 1 TiB, because the Mac does not tell. A disk that is really full gives an error on saving.
- Between two shared folders, `mv` copies and deletes.

## For developers

`sfshare_dav.h` is the client (HTTP, WebDAV, cache, staging), `sfshare_haiku.cpp` connects it to Haiku and `sfshare.cpp`
to FUSE 2 on Linux. `sh tests/sfshare/check.sh` tests all three on Linux against the real `src/dav.c`; for the Haiku part,
`tests/sfshare/check_haiku.cpp` stands in for Haiku's kernel.
