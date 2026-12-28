# Changelog

What changed in Cumpute, newest first. For versions before 1.0-beta14 see their notes in [docs/releases](docs/releases).

## 1.0 Public Beta (2026-12-28)

- Cumpute is open source, under the GNU General Public License, version 3. The license comes with the app.
- Machines run exactly as they do in 1.0-beta14.

## 1.0-beta14 (2026-12-28)

- Cumpute runs on Macs with an M1 or M2. This is new: the emulator passes its own tests on both, but whole systems have not
  been tried there yet, and nothing has been tried on an M3. Programs that calculate a lot can run slower on these Macs.
- Fixed a rare mistake in copying memory: when a program moved data by just a few bytes and was interrupted at the wrong
  moment, some of the bytes could come out wrong. All earlier versions have it, so please update.
- Copying memory is a little faster on the M4 and should be many times faster on the M1.
- Cumpute asks for macOS 27.2 or later. Earlier versions offered themselves to older systems, where machines could not start.
- Help > Report a Problem writes an email to us with the versions of Cumpute and macOS and the Mac's model filled in. Nothing
  is sent until you send it.
