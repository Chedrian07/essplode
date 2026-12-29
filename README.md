<p align="center"><img src="https://essplode.app/img/star.webp" width="260" alt="The Essplode logo, a chrome star"></p>

# Essplode

Essplode runs Windows, Linux and Haiku on a Mac with Apple silicon, each in its own window. It is a complete x86-64 PC in
software, so it runs the ordinary PC versions of these systems and their programs, not special ARM ones.

**[Download the beta](https://essplode.app/)** · [GitHub releases](https://github.com/essplodeapp/essplode/releases) ·
[User guide](docs/USER-GUIDE.md) ·
[What runs](docs/COMPAT.md) · [Changelog](CHANGELOG.md)

<p align="center"><img src="https://essplode.app/img/app-main.webp" width="820" alt="The Essplode window: a list of machines, and Windows 11 behind a pane of ribbed glass"></p>

## What it does

- **Eight systems:** Windows 11, 10, 7 and Vista, Windows XP x64 (experimental), Ubuntu, Fedora and Haiku. All 64-bit.
- **Setup that runs by itself** for Windows 11, 10 and 7, Ubuntu and Fedora: choose the installer disc, and Essplode does the
  rest. Vista asks only for a product key; Windows XP x64 and Haiku need you a little more.
- **3D in Windows** Vista and later: its own display driver turns Direct3D 9, 10 and 11 into Metal, so the Mac's GPU does the work.
- **Part of your Mac:** shared folders, copy and paste, drag and drop, a microphone, and windows that fit the size you
  give them. What works differs from system to system; the [user guide](docs/USER-GUIDE.md) says where.
- **Suspend and snapshots:** close a machine and carry on later where you were, or go back to an earlier state
  (Windows XP x64 cannot be suspended).

## What you need

- A Mac with Apple silicon and macOS 27.2 or later. Not every model has been tried:
  [which Macs have been tested](docs/USER-GUIDE.md#which-macs-have-been-tested).
- An installer disc image (ISO) of the system you want. None is included, and Windows needs a license of your own.

Essplode is a beta. If something goes wrong, **Help → Report a Problem…** in the app starts an email to us.

## Build it yourself

    make app          # build/Essplode.app

[docs/DEVELOPMENT.md](docs/DEVELOPMENT.md) covers the firmware, the Windows drivers and which tests to run.
The app is written in Swift and the emulator in C and ARM64 assembly. The emulator's program is called `superfast`, the
project's first name, which you will still meet in the source. Until December 2026 the app was called Cumpute.

- [docs/EMULATOR.md](docs/EMULATOR.md): how the emulator works, its command line and its measurements
- [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md): the source, part by part
- [docs/3d.md](docs/3d.md): the Windows 3D driver
- [docs/TESTING.md](docs/TESTING.md): every test

## License

Copyright © 2026 Cumlimited LLC. Essplode is free software under the GNU General Public License, version 3: you may use,
change and share it, and a changed version that you share must come with its source under the same license. It comes with
no warranty. [LICENSE](LICENSE) has the full text, [THIRD-PARTY.md](THIRD-PARTY.md) lists the parts by others, and
[TRADEMARKS.md](TRADEMARKS.md) covers the name and logo.
