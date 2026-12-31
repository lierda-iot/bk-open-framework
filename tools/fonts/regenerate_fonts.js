#!/usr/bin/env node
/*
 * Regenerate the OFL-based LVGL font bitmaps and the 18x18 face UI glyph table.
 * SPDX-License-Identifier: Apache-2.0
 *
 * Usage:
 *   cd tools/fonts
 *   npm install --no-save lv_font_conv@1.5.3
 *   node regenerate_fonts.js [--output-root <dir>]
 *
 * Input fonts (not committed; see tools/fonts/README.md):
 *   tools/fonts/fonts/NotoSansSC-Regular.otf
 *   tools/fonts/fonts/NotoSans-Bold.ttf
 */
'use strict';

const fs = require('fs');
const os = require('os');
const path = require('path');
const crypto = require('crypto');
const { spawnSync } = require('child_process');

const HERE = __dirname;
const REPO = path.resolve(HERE, '..', '..');
const LV_VERSION = '1.5.3';

const SC_FONT = path.join(HERE, 'fonts', 'NotoSansSC-Regular.otf');
const LATIN_FONT = path.join(HERE, 'fonts', 'NotoSans-Bold.ttf');
const EXPECTED_SHA256 = {
  [SC_FONT]: 'faa6c9df652116dde789d351359f3d7e5d2285a2b2a1f04a2d7244df706d5ea9',
  [LATIN_FONT]: '3a08a47daa00cade516425c15c57615aef2fd418ec9811a7b9f465088f92cc05',
};

const SETS = JSON.parse(fs.readFileSync(path.join(HERE, 'font_sets.json'), 'utf8'));

const METRICS = {
  key_mate_font_24: [35, 9, -2, 1],
  key_mate_font_16: [23, 6, -2, 1],
  key_mate_font_13: [19, 5, -2, 1],
  key_mate_font_48: [58, 11, -3, 2],
  key_mate_font_28: [34, 6, -3, 2],
  km_evb_font_keycap_120: [143, 26, -3, 2],
  km_evb_font_keycap_72: [86, 16, -3, 2],
  km_evb_font_zh_36: [52, 13, -3, 2],
  km_evb_font_zh_26: [37, 9, -3, 2],
  lv_font_gb2312_16: [23, 6, -2, 1],
};

const JOBS = [
  { name: 'key_mate_font_24', set: 'key_mate_font_24', font: SC_FONT, size: 24, bpp: 4, remap215: true },
  { name: 'key_mate_font_16', set: 'key_mate_font_16', font: SC_FONT, size: 16, bpp: 4, remap215: true },
  { name: 'key_mate_font_13', set: 'key_mate_font_13', font: SC_FONT, size: 13, bpp: 4, remap215: true },
  { name: 'key_mate_font_48', set: 'key_mate_font_48', font: LATIN_FONT, size: 48, bpp: 4 },
  { name: 'key_mate_font_28', set: 'key_mate_font_28', font: LATIN_FONT, size: 28, bpp: 4 },
  { name: 'km_evb_font_keycap_120', set: 'km_evb_font_keycap_120', font: LATIN_FONT, size: 120, bpp: 4 },
  { name: 'km_evb_font_keycap_72', set: 'km_evb_font_keycap_72', font: LATIN_FONT, size: 72, bpp: 4 },
  { name: 'km_evb_font_zh_36', set: 'km_evb_font_zh_36', font: SC_FONT, size: 36, bpp: 4 },
  { name: 'km_evb_font_zh_26', set: 'km_evb_font_zh_26', font: SC_FONT, size: 26, bpp: 4 },
  { name: 'lv_font_gb2312_16', set: 'lv_font_gb2312_16', font: SC_FONT, size: 16, bpp: 2 },
];

function fail(msg) {
  console.error('ERROR: ' + msg);
  process.exit(1);
}

function sha256(file) {
  const h = crypto.createHash('sha256');
  h.update(fs.readFileSync(file));
  return h.digest('hex');
}

function resolveLvModule() {
  const candidates = [];
  if (process.env.LV_FONT_CONV_MODULE) candidates.push(process.env.LV_FONT_CONV_MODULE);
  try {
    candidates.push(path.dirname(require.resolve('lv_font_conv/package.json')));
  } catch (_) {
    /* no local install yet */
  }
  candidates.push(path.join(HERE, 'node_modules', 'lv_font_conv'));
  for (const dir of candidates) {
    if (dir && fs.existsSync(path.join(dir, 'lib', 'convert.js'))) return dir;
  }
  fail(`lv_font_conv@${LV_VERSION} not found. Run "cd tools/fonts && npm install --no-save lv_font_conv@${LV_VERSION}" ` +
    'or set LV_FONT_CONV_MODULE to an existing node_modules/lv_font_conv directory.');
  return null;
}

function checkInputs() {
  for (const file of [SC_FONT, LATIN_FONT]) {
    if (!fs.existsSync(file)) {
      fail(`Missing input font: ${file}. See tools/fonts/README.md for the download source and SHA-256.`);
    }
    const actual = sha256(file);
    if (actual !== EXPECTED_SHA256[file]) {
      fail(`SHA-256 mismatch for ${file}: expected ${EXPECTED_SHA256[file]}, got ${actual}`);
    }
  }
}

function argValue(flag) {
  const idx = process.argv.indexOf(flag);
  return idx >= 0 && idx + 1 < process.argv.length ? process.argv[idx + 1] : null;
}

async function runSingle(jobName) {
  const job = JOBS.find(j => j.name === jobName);
  if (!job) fail(`Unknown job: ${jobName}`);
  const lvDir = resolveLvModule();
  const convert = require(path.join(lvDir, 'lib', 'convert'));
  const freetype = require(path.join(lvDir, 'lib', 'freetype'));
  const rawDir = process.env.FONTGEN_RAW;
  if (!rawDir) fail('FONTGEN_RAW is not set');

  const cps = SETS[job.set];
  const buf = fs.readFileSync(job.font);
  await freetype.init();
  const face = freetype.fontface_create(buf, job.size);
  let missing = cps.filter(cp => !freetype.glyph_exists(face, cp));
  let remap = null;
  if (job.remap215 && missing.includes(0x21B5) && freetype.glyph_exists(face, 0x23CE)) {
    remap = { src: 0x23CE, dst: 0x21B5 };
    missing = missing.filter(cp => cp !== 0x21B5);
  }
  freetype.fontface_destroy(face);
  if (missing.length) {
    fail(`${job.name}: source font lacks U+${missing.map(c => c.toString(16).toUpperCase()).join(', U+')}`);
  }

  const mainCps = remap ? cps.filter(cp => cp !== remap.dst) : cps;
  const ranges = [{ symbols: String.fromCodePoint(...mainCps) }];
  if (remap) ranges.push({ range: [remap.src, remap.src, remap.dst] });
  const outPath = path.join(rawDir, job.name + '.c');
  const files = await convert({
    size: job.size,
    bpp: job.bpp,
    format: 'lvgl',
    lcd: false,
    lcd_v: false,
    use_color_info: false,
    font: [{
      source_path: job.font,
      source_bin: buf,
      ranges,
      autohint_off: false,
      autohint_strong: false,
    }],
    no_compress: true,
    no_prefilter: false,
    no_kerning: true,
    force_fast_kern_format: false,
    lv_include: 'lvgl.h',
    lv_font_name: job.name,
    output: outPath,
    full_info: false,
    lv_fallback: null,
  });
  const key = Object.keys(files)[0];
  fs.writeFileSync(outPath, files[key]);
  console.log(`  generated ${job.name} (${cps.length} glyphs, ${path.basename(job.font)})`);
}

function extractBody(rawDir, name, prefix) {
  const text = fs.readFileSync(path.join(rawDir, name + '.c'), 'utf8');
  const start = text.indexOf('/*-----------------\n *    BITMAPS');
  const endMarker = `#endif /*#if ${name.toUpperCase()}*/`;
  const end = text.indexOf(endMarker);
  if (start < 0 || end < 0) fail(`Unexpected lv_font_conv output structure for ${name}`);
  let body = text.slice(start, end);
  if (prefix) {
    body = body.replace(/(?<!\.)\bglyph_bitmap\b/g, `${name}_bitmap`);
    body = body.replace(/(?<!\.)\bglyph_dsc\b/g, `${name}_dsc`);
    body = body.replace(/(?<!\.)\bcmaps\b/g, `${name}_cmaps`);
    body = body.replace(/(?<!\.)\bfont_dsc\b/g, `${name}_font_dsc`);
    body = body.replace(/(?<!\.)\bcache\b/g, `${name}_cache`);
    body = body.replace(/\bunicode_list_(\d+)\b/g, `${name}_unicode_list_$1`);
  }
  const [lh, bl, up, ut] = METRICS[name];
  body = body.replace(/\.line_height = \d+,/, `.line_height = ${lh},`);
  body = body.replace(/\.base_line = \d+,/, `.base_line = ${bl},`);
  body = body.replace(/\.underline_position = -?\d+,/, `.underline_position = ${up},`);
  body = body.replace(/\.underline_thickness = \d+,/, `.underline_thickness = ${ut},`);
  return body.replace(/\s+$/, '') + '\n';
}

function writeCrlf(file, text) {
  fs.mkdirSync(path.dirname(file), { recursive: true });
  fs.writeFileSync(file, text.replace(/\r\n/g, '\n').replace(/\n/g, '\r\n'));
}

function writeMerged(rawDir, outRoot) {
  const mk = (name, desc) => `/* ---- ${name} (${desc}) ---- */\n` + extractBody(rawDir, name, true);

  let parts = [
    mk('key_mate_font_24', 'Noto Sans SC Regular 24px 4bpp'),
    mk('key_mate_font_16', 'Noto Sans SC Regular 16px 4bpp'),
    mk('key_mate_font_13', 'Noto Sans SC Regular 13px 4bpp'),
  ];
  writeCrlf(path.join(outRoot, 'examples/key_mate/app/key_mate_font_zh.c'),
    '/* SPDX-License-Identifier: OFL-1.1 */\n' +
    '/* Auto-generated LVGL v9 4bpp subset fonts for KeyMate UI.\n' +
    ' * Glyph bitmaps generated from Noto Sans SC Regular (SIL OFL 1.1);\n' +
    ' * U+21B5 return arrow rendered from the U+23CE symbol of the same font. See NOTICE. */\n' +
    '#include "key_mate_font_zh.h"\n\n#if CONFIG_LVGL\n\n' +
    parts.join('\n') + '\n#endif /* CONFIG_LVGL */\n');

  parts = [
    mk('key_mate_font_48', 'Noto Sans Bold 48px 4bpp ASCII'),
    mk('key_mate_font_28', 'Noto Sans Bold 28px 4bpp ASCII'),
  ];
  writeCrlf(path.join(outRoot, 'examples/key_mate/app/key_mate_font_keycap.c'),
    '/* SPDX-License-Identifier: OFL-1.1 */\n' +
    '/* Auto-generated Noto Sans Bold (SIL OFL 1.1) 4bpp ASCII keycap fonts for KeyMate\n' +
    ' * 3D Keycap Stage. See NOTICE. */\n' +
    '#include "key_mate_font_zh.h"\n\n#if CONFIG_LVGL\n\n' +
    parts.join('\n') + '\n#endif /* CONFIG_LVGL */\n');

  parts = [
    mk('km_evb_font_keycap_120', 'Noto Sans Bold 120px 4bpp ASCII'),
    mk('km_evb_font_keycap_72', 'Noto Sans Bold 72px 4bpp ASCII'),
    mk('km_evb_font_zh_36', 'Noto Sans SC Regular 36px 4bpp'),
    mk('km_evb_font_zh_26', 'Noto Sans SC Regular 26px 4bpp'),
  ];
  writeCrlf(path.join(outRoot, 'examples/key_mate/app/key_mate_evb_fonts.c'),
    '/* SPDX-License-Identifier: OFL-1.1 */\n' +
    '/* Auto-generated LVGL v9 4bpp fonts for KeyMate EVB 1080x1920 Chinese Instrument UI.\n' +
    ' * Glyph bitmaps generated from Noto Sans Bold and Noto Sans SC Regular (SIL OFL 1.1).\n' +
    ' * See NOTICE. */\n' +
    '#include "key_mate_evb_fonts.h"\n\n#if CONFIG_LVGL\n\n' +
    parts.join('\n') + '\n#endif /* CONFIG_LVGL */\n');

  writeCrlf(path.join(outRoot, 'examples/xiaozhi_robot/app/lv_font_gb2312_16.c'),
    '/* SPDX-License-Identifier: OFL-1.1 */\n' +
    '/* Auto-generated GB2312 Level-1 + ASCII 16px bpp=2 LVGL v9 font.\n' +
    ' * Glyph bitmaps generated from Noto Sans SC Regular (SIL OFL 1.1). See NOTICE. */\n' +
    '#include "lvgl.h"\n\n' +
    extractBody(rawDir, 'lv_font_gb2312_16', false));
}

async function writeFaceUi(outRoot) {
  const lvDir = resolveLvModule();
  const freetype = require(path.join(lvDir, 'lib', 'freetype'));
  const buf = fs.readFileSync(SC_FONT);
  await freetype.init();
  const face = freetype.fontface_create(buf, 18);
  const CELL = 18;
  const BASE = 16;
  const lines = [
    '/* SPDX-License-Identifier: OFL-1.1 */',
    '/* Auto-generated 18x18 Chinese UI glyph table for examples/face_recognition.',
    ' * Glyph bitmaps generated from Noto Sans SC Regular (SIL OFL 1.1). See NOTICE. */',
    '#pragma once',
    '#include <stdint.h>',
    '#include <stddef.h>',
    '',
    '#define BK_ZH_FONT_SIZE 18',
    '#define BK_ZH_FONT_BPR  3',
    '',
    'typedef struct {',
    '    uint32_t codepoint;',
    '    uint8_t rows[BK_ZH_FONT_SIZE][BK_ZH_FONT_BPR];',
    '} bk_zh_glyph_t;',
    '',
    'static const bk_zh_glyph_t k_zh_font[] = {',
  ];
  for (const cp of SETS.face_ui_font_zh) {
    const g = freetype.glyph_render(face, cp, { mono: true, autohint_off: false, autohint_strong: false });
    const rows = Array.from({ length: CELL }, () => [0, 0, 0]);
    for (let y = 0; y < g.height; y++) {
      for (let x = 0; x < g.width; x++) {
        if (!g.pixels[y][x]) continue;
        const cx = g.x + x;
        const cy = BASE - g.y + y;
        if (cx < 0 || cx >= CELL || cy < 0 || cy >= CELL) {
          fail(`face glyph U+${cp.toString(16).toUpperCase()} out of 18x18 cell`);
        }
        rows[cy][cx >> 3] |= (0x80 >> (cx & 7));
      }
    }
    lines.push(`    { 0x${cp.toString(16).toUpperCase().padStart(4, '0')}U, { /* ${String.fromCodePoint(cp)} */`);
    for (const row of rows) {
      lines.push(`        { 0x${row[0].toString(16).toUpperCase().padStart(2, '0')}U, ` +
        `0x${row[1].toString(16).toUpperCase().padStart(2, '0')}U, ` +
        `0x${row[2].toString(16).toUpperCase().padStart(2, '0')}U },`);
    }
    lines.push('    } },');
  }
  lines.push('};');
  freetype.fontface_destroy(face);
  writeCrlf(path.join(outRoot, 'examples/face_recognition/face_ui_font_zh.h'), lines.join('\n') + '\n');
}

async function main() {
  if (process.argv[2] === '--single') {
    await runSingle(process.argv[3]);
    return;
  }
  checkInputs();
  const outRoot = path.resolve(argValue('--output-root') || REPO);
  const rawDir = fs.mkdtempSync(path.join(os.tmpdir(), 'bk-fontgen-'));
  try {
    console.log(`Using lv_font_conv@${LV_VERSION} (set LV_FONT_CONV_MODULE or npm install in tools/fonts)`);
    for (const job of JOBS) {
      const res = spawnSync(process.execPath, [__filename, '--single', job.name], {
        stdio: 'inherit',
        env: Object.assign({}, process.env, { FONTGEN_RAW: rawDir, LV_FONT_CONV_MODULE: resolveLvModule() }),
      });
      if (res.status !== 0) fail(`Job failed: ${job.name}`);
    }
    writeMerged(rawDir, outRoot);
    await writeFaceUi(outRoot);
    console.log('Font regeneration complete. Output root: ' + outRoot);
  } finally {
    fs.rmSync(rawDir, { recursive: true, force: true });
  }
}

main().catch(err => {
  console.error(err);
  process.exit(1);
});
