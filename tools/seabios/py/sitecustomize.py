# SPDX-License-Identifier: GPL-3.0-only
import socket; socket.gethostname = lambda: 'superfast'  # SeaBIOS puts the build machine's name in its version
