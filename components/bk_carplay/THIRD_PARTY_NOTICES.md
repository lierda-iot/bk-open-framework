# Third-Party Notices for `bk_carplay`

`components/bk_carplay` is licensed under the **GNU General Public License v3.0 or later** (`GPL-3.0-or-later`). See [`COPYING`](COPYING) for the full license text.

## Upstream Projects & Contributors

1. **CarPlay-Tab5**
   - Source: https://github.com/songjw0820/CarPlay-Tab5
   - License: GPL-3.0-or-later
   - Scope: Wired CarPlay session orchestration, USB NCM/NTB16 framing, bounded H.264 video queue, and display/touch geometry logic.

2. **Carplay-S3**
   - Source: https://github.com/xmz28/Carplay-S3
   - License: GPL-3.0-or-later
   - Scope: Wired CarPlay protocol adaptation and AirPlay/iAP2 reference logic.

3. **DiPlay & ESP32 CarPlay Web Relay Contributors**
   - Copyright (C) 2026 ESP32 CarPlay Web Relay contributors
   - License: GPL-3.0-or-later
   - Scope: `airplay/` RTSP, TLV8, bplist, screen stream, and cryptographic helper wrappers.

4. **orlp/ed25519**
   - Source: https://github.com/orlp/ed25519
   - Copyright (c) 2015 Orson Peters
   - License: zlib License
   - Scope: `airplay/src/{add_scalar,fe,ge,key_exchange,keypair,sc,seed,sign,verify}.c` and corresponding Curve25519/Ed25519 headers under `airplay/include/`.

5. **LibTomCrypt (SHA-512)**
   - Source: https://github.com/libtom/libtomcrypt
   - Author: Tom St Denis
   - License: Public Domain / Unlicense
   - Scope: `airplay/src/sha512.c` and `airplay/include/sha512.h`.

## License Texts

### zlib License (orlp/ed25519)

Copyright (c) 2015 Orson Peters <orsonpeters@gmail.com>

This software is provided 'as-is', without any express or implied warranty. In no event will the
authors be held liable for any damages arising from the use of this software.

Permission is granted to anyone to use this software for any purpose, including commercial
applications, and to alter it and redistribute it freely, subject to the following restrictions:

1. The origin of this software must not be misrepresented; you must not claim that you wrote the
   original software. If you use this software in a product, an acknowledgment in the product
   documentation would be appreciated but is not required.

2. Altered source versions must be plainly marked as such, and must not be misrepresented as
   being the original software.

3. This notice may not be removed or altered from any source distribution.

## MFi Authentication Boundary

Production or commercial deployments must provide a hardware MFi coprocessor or integrator-owned authentication backend via `bk_cp_auth_provider_t`. This repository ships no MFi test or production credentials.
