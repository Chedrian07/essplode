# Unattended Ubuntu install

`user-data` and `meta-data` are a cloud-init autoinstall template for Ubuntu Server/Desktop 26.04 installers.
Essplode substitutes these placeholders when creating a new Ubuntu machine's `cidata.iso`:

- `@USER@`: lowercase valid Linux user name (`[a-z_][a-z0-9_-]*`, max 32, fallback `user`)
- `@REALNAME@`: Mac user's full name, YAML double-quoted
- `@HOST@`: hostname derived from the machine name (`[a-z0-9-]`, max 63, fallback `essplode`)
- `@TZ@`: Mac's IANA time zone identifier (e.g. `UTC`, `America/Phoenix`)
- `@PASSWORD_HASH@`: glibc SHA-512 crypt hash (`$6$...`) of the chosen password, or of random unknowable bytes if none was entered

Put the personalised files on a disc labelled `CIDATA` (with the guest tools in a `tools/` folder next to them)
and attach it as a second CD (`cd2`, after the Ubuntu installer ISO on `cd`); the installer finds it, installs
without questions, runs `tools/install.sh` for the desktop user (agent, resize, shared folder; IBus off, see
`docs/LINUX.md`), turns on automatic login and powers off.

To build one by hand, replace the placeholders first, then copy the guest tools alongside them:

    mkdir -p cid/tools
    cp user-data meta-data cid/
    cp ../install.sh ../sfagent.c ../sfagent.service ../sfresize ../sfresize-gnome ../README.md cid/tools/
    # Edit cid/user-data and cid/meta-data to replace @USER@, @REALNAME@, @HOST@, @TZ@, @PASSWORD_HASH@.
    hdiutil makehybrid -iso -joliet -default-volume-name CIDATA -o cidata.iso cid

The test machine made this way (2026-12-20, `$TMPDIR/sf/ubuntu`) has user `sf` with the test password `sfsf`, set
after the install with chpasswd, and passwordless sudo. It is a test value for that test VM only.
