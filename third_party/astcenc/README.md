# astcenc

The `astcenc_*` files and `astcenc.h` are the library of the Arm ASTC Encoder 5.3.0 (commit
30aabb3f42406df45a910d8496f9bee17eeba9bb), copyright 2011-2025 Arm Limited, from
https://github.com/ARM-software/astc-encoder, under the Apache License 2.0 (`LICENSE.txt`). Only the library's sources
are here, unchanged: not its command-line program, tests or third-party image loaders.

It encodes the models' textures in ASTC when `[video] texture_compression` is on and the GPU reads ASTC (phones,
tablets, Apple), and decodes them for the tests (`src/render/block_compress.cpp`). `cmake/Dependencies.cmake` builds it
as `gt3r_astcenc` with `ASTCENC_BLOCK_MAX_TEXELS=36` (blocks up to 6 x 6) and the compiler target's SIMD.
