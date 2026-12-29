# Unattended Fedora Workstation install

`ks.cfg` is an Anaconda kickstart template for Fedora Workstation Live (tested on Fedora 45 Workstation Live).
Essplode substitutes these placeholders when creating a new Fedora machine's `oemdrv.iso`:

- `@USER@`: lowercase valid Linux user name (`[a-z_][a-z0-9_-]*`, max 32, fallback `user`)
- `@REALNAME@`: Mac user's full name (or chosen user name), kickstart double-quoted
- `@HOST@`: hostname derived from the machine name (`[a-z0-9-]`, max 63, fallback `essplode`)
- `@TZ@`: Mac's IANA time zone identifier (sanitized to `[A-Za-z0-9/_+-]`, fallback `UTC`)
- `@PASSWORD_HASH@`: glibc SHA-512 crypt hash (`$6$...`) of the chosen password, or of random unknowable bytes if none was entered

Put the personalised `ks.cfg` on a disc labelled `OEMDRV` (with the guest tools in a `tools/` folder next to it)
and attach it as a second CD (`cd2`, after the Fedora installer ISO on `cd`).

## Why `OEMDRV` alone is not enough on the Live ISO

Fedora Workstation Live uses a `dmsquash-live` dracut initrd rather than the Anaconda netinstall initrd, so it does
not auto-discover `OEMDRV` or honour `inst.ks=` at boot. In addition, the Live desktop's `/usr/sbin/liveinst` wrapper
explicitly refuses kickstart files (`Kickstart is not supported on Live ISO installs`).

Calling Anaconda directly without `--liveinst` still honours kickstart and installs the Live image via `liveimg`:

1. At GRUB, select **Start Fedora-Workstation-Live** (entry 0; entry 1 is the media check default) and append
   `console=ttyS0 systemd.unit=multi-user.target` to the `linux` line.
2. Log in as `liveuser` (no password).
3. Run:
   ```sh
   sudo sh -c 'mkdir -p /mnt/oem && mount -o ro /dev/disk/by-label/OEMDRV /mnt/oem && setenforce 0 && anaconda --kickstart /mnt/oem/ks.cfg --cmdline --noninteractive'
   ```

Essplode automates all three steps using COM1 (`serial.txt`) and the control FIFO. When Anaconda finishes, `%post`
sets `graphical.target`, installs `gcc`, `glibc-devel`, `kernel-headers`, `xclip` and `davfs2` (best-effort), runs
`tools/install.sh` for the desktop user (agent, resize, shared folder, IBus masked via systemd), enables GDM automatic
login, skips `gnome-initial-setup`, grants passwordless sudo, and powers off.

To build `oemdrv.iso` by hand, replace the placeholders first, then copy the guest tools alongside `ks.cfg`:

    mkdir -p oem/tools
    cp ks.cfg oem/
    cp ../install.sh ../sfagent.c ../sfagent.service ../sfresize ../sfresize-gnome ../README.md oem/tools/
    # Edit oem/ks.cfg to replace @USER@, @REALNAME@, @HOST@, @TZ@, @PASSWORD_HASH@.
    hdiutil makehybrid -iso -joliet -default-volume-name OEMDRV -o oemdrv.iso oem
