# OpenGL for Windows guests

Windows' own `opengl32.dll` only draws OpenGL 1.1, and slowly. A graphics driver adds the rest with a library that `opengl32.dll`
loads. Ours is [Mesa](https://www.mesa3d.org) 26.3.3 with one new part: `src/gallium/winsys/svga/d3d11` runs the commands of Mesa's
`svga` driver, which speaks a Direct3D-like language, with Direct3D 11. From there our driver takes them to Metal as for any
Direct3D program. Programs get OpenGL 3.3, 64-bit and 32-bit, on Windows 7 SP1, 10 and 11.

- `mesa.patch`: everything we changed in Mesa, under Mesa's MIT license
- `build.sh`: builds `sfgl.dll`, `sfgl32.dll` and their license file on Linux with podman or docker
- [../cd/opengl.cmd](../cd/opengl.cmd): puts them into a Windows; the guest tools' setup calls it
- [../../tests/win/glsuite.c](../../tests/win/glsuite.c): 55 drawing tests, checked by reading the pixels back

For finding problems: `SFGL_LOG=file` in a program's environment writes messages to that file, and `SFGL_STAT=1` adds counts of the
commands every 5 seconds. Mesa's own `MESA_LOG_FILE` works too.
