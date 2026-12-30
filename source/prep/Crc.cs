// SPDX-License-Identifier: GPL-3.0-only - Copyright (c) 2026 @tbgports; see LICENSE_SCOPE.md
/// CRC-32, shared by the window and the small port programs
static class Crc {
    static readonly uint[] T = Make(); static uint[] Make() { uint[] t = new uint[256]; for (uint i = 0; i < 256; i++) { uint c = i; for (int k = 0; k < 8; k++) c = (c & 1) != 0 ? 0xEDB88320u ^ (c >> 1) : c >> 1; t[i] = c; } return t; }
    public static uint Add(uint c, byte[] b, int n) { c = ~c; for (int i = 0; i < n; i++) c = T[(c ^ b[i]) & 255] ^ (c >> 8); return ~c; }
}
