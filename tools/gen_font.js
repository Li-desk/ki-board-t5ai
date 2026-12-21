/**
 * Regenerate font_puhui_20_4 with LVGL's built-in bitmap compression.
 * Reads the GB2312 charset from symbols_han.txt (UTF-8) and spawns
 * lv_font_conv with it as an argument array, avoiding Windows command-line
 * length/encoding issues with 6763 Chinese characters.
 *
 * The generated file keeps the same exported symbol (font_puhui_20_4) and
 * the same line metrics as the original (line_height 24, base_line 5).
 */
const { spawnSync } = require('child_process');
const fs = require('fs');
const path = require('path');

const dir = __dirname;
const hanzi = fs.readFileSync(path.join(dir, 'symbols_han.txt'), 'utf-8').trim();
const syms = fs.readFileSync(path.join(dir, 'symbols_sym.txt'), 'utf-8').trim();

const args = [
  '-y', 'lv_font_conv',
  '--size', '20', '--bpp', '4', '--format', 'lvgl',
  '--lv-font-name', 'puhui_20_4',
  '--no-kerning',
  '--font', path.join(dir, 'NotoSansSC-Regular.otf'),
  /* non-CJK ranges: ASCII, Latin-1/ext (°±™...), CJK punct, kana,
   * fullwidth forms — kept identical in spirit to the original font */
  '--range', '0x20-0x7E,0xA0-0x24F,0x3000-0x303F,0x3040-0x30FF,0xFF01-0xFF65',
  '--symbols', syms + hanzi,
  '-o', path.join(dir, 'font_puhui_20_4_gen.c'),
];

const r = spawnSync(process.execPath, [path.join(path.dirname(process.execPath), 'node_modules', 'npm', 'bin', 'npx-cli.js'), ...args], {
  stdio: 'inherit',
  cwd: dir,
});
process.exit(r.status);
