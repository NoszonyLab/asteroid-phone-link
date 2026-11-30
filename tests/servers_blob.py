# SPDX-License-Identifier: GPL-2.0-or-later
import struct

BLOB = b"".join(struct.pack(">I", i * 2654435761 % 2**32) for i in range(1 << 18))
