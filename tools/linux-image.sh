# SPDX-License-Identifier: GPL-3.0-only
cd linux; (cd x && bsdtar --uid 0 --gid 0 -cf ../x.tar *); bsdtar --format newc -cf root.cpio @alpine-minirootfs-3.25.1-x86_64.tar.gz @x.tar
