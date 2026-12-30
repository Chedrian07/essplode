# Third-party code

Essplode's own code is under the GNU General Public License, version 3 ([LICENSE](LICENSE)). The parts below belong to
others and keep their own licenses.

| Part | Where | License | Its text |
|---|---|---|---|
| EDK II (OVMF), the UEFI firmware, with the changes in `tools/fw` | `edk2-x86_64-code.fd` in the app; `tools/fw/ovmf.patch` here | BSD-2-Clause-Patent | [tools/fw/edk2-License.txt](tools/fw/edk2-License.txt); `edk2-License.txt` in the app |
| Mesa 26.3.3, OpenGL for Windows guests, with the changes in `drv/gl` | `sfgl.dll` and `sfgl32.dll` on the guest tools disc in the app; `drv/gl/mesa.patch` here | MIT, and the licenses of the parts it includes | `Mesa-License.txt` on the disc |
| SeaBIOS and its VGA BIOS, unmodified, for Windows XP x64 only | `seabios` in the app; not in this repository | LGPL-3.0 | `COPYING` and `COPYING.LESSER` beside it in the app, with its source in `seabios-source.tar.gz` |
| Sparkle, which installs updates of the app | `Sparkle.framework` in the app; not in this repository | MIT, and the licenses of the parts it includes | `Sparkle-License.txt` in the app |

SeaBIOS runs inside the guest as a program of its own; it is not linked with Essplode.

Windows, Ubuntu, Fedora, Haiku and other product names belong to their owners. The picture in
the README is loaded from our website and is not part of this source: what it shows of Windows, websites and a music
video belongs to others, and the license does not cover it. Essplode is not affiliated with any of them, and does not come
with an operating system.
