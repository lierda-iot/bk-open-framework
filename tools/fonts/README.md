# tools/fonts — OFL font regeneration

The generated font sources used by `examples/key_mate`, `examples/xiaozhi_robot`,
and `examples/face_recognition` are rendered from these OFL-1.1 fonts:

| Input file | Source | SHA-256 |
|---|---|---|
| `tools/fonts/fonts/NotoSansSC-Regular.otf` | Noto Sans SC Regular, `notofonts/noto-cjk` (`Sans/SubsetOTF/SC/NotoSansSC-Regular.otf`) | `faa6c9df652116dde789d351359f3d7e5d2285a2b2a1f04a2d7244df706d5ea9` |
| `tools/fonts/fonts/NotoSans-Bold.ttf` | Noto Sans Bold, Google Noto Fonts (`https://fonts.google.com/noto/specimen/Noto+Sans`) | `3a08a47daa00cade516425c15c57615aef2fd418ec9811a7b9f465088f92cc05` |

The font binaries are **not committed** to the repository; place them under
`tools/fonts/fonts/` (git-ignored) before regenerating. Both files are
licensed under the SIL Open Font License 1.1 (see `tools/fonts/OFL-1.1.txt`).

## Regenerate

Requires Node.js 18+.

```bash
cd tools/fonts
npm install --no-save lv_font_conv@1.5.3
node regenerate_fonts.js
```

Or point to an existing `lv_font_conv` install:
`LV_FONT_CONV_MODULE=/path/to/node_modules/lv_font_conv node regenerate_fonts.js`.

The script verifies the two input SHA-256 values above, then regenerates:

- `examples/key_mate/app/key_mate_font_zh.c` (`key_mate_font_24/16/13`, 4 bpp)
- `examples/key_mate/app/key_mate_font_keycap.c` (`key_mate_font_48/28`, 4 bpp ASCII)
- `examples/key_mate/app/key_mate_evb_fonts.c` (`km_evb_font_keycap_120/72`, `km_evb_font_zh_36/26`, 4 bpp)
- `examples/face_recognition/face_ui_font_zh.h` (18x18 1bpp glyph table)
- `examples/xiaozhi_robot/app/lv_font_gb2312_16.c` (`lv_font_gb2312_16`, 2 bpp)

Glyph sets and per-font layout metrics are pinned in `font_sets.json` and
`regenerate_fonts.js`. The `U+21B5` return arrow in the KeyMate subset is
rendered from Noto Sans SC's `U+23CE` symbol (the same font lacks `U+21B5`).
Use `--output-root <dir>` to write outputs to another directory for diffing
before replacing the checked-in files.
