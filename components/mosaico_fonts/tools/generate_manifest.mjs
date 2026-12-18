#!/usr/bin/env node
/** Generate the deterministic Mosaico font manifest from tracked design inputs. */

import { createHash } from 'node:crypto';
import { mkdirSync, readdirSync, readFileSync, writeFileSync } from 'node:fs';
import { dirname, join, relative, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';

const toolsDir = dirname(fileURLToPath(import.meta.url));
const componentDir = resolve(toolsDir, '..');
const projectDir = resolve(componentDir, '..', '..');
const specPath = join(componentDir, 'source', 'mosaico-spec.json');
function jsonFiles(directory) {
  return readdirSync(directory, { withFileTypes: true })
    .flatMap(entry => {
      const path = join(directory, entry.name);
      return entry.isDirectory() ? jsonFiles(path) : [path];
    })
    .filter(path => path.endsWith('.json'))
    .sort();
}

/* The manifest follows the shipped GSP system scene and the product scaffold.
 * Old product handoff copies are intentionally not inputs: deleting a retired
 * page must also remove its glyphs from the generated charset. */
const copyPaths = [
  ...jsonFiles(join(projectDir, 'components', 'mosaico_core', 'ui')),
  join(projectDir, 'examples', 'product_template', 'product.json'),
  join(projectDir, 'examples', 'product_template', 'content', 'copy.json'),
];
const outputPath = join(componentDir, 'font_manifest.json');
const fontConverter = 'lv_font_conv@1.5.3';

const sha256 = path => createHash('sha256').update(readFileSync(path)).digest('hex');
const spec = JSON.parse(readFileSync(specPath, 'utf8'));
const characters = new Set();

function collect(value) {
  if (typeof value === 'string') {
    for (const character of value) characters.add(character);
  } else if (Array.isArray(value)) {
    value.forEach(collect);
  } else if (value && typeof value === 'object') {
    Object.values(value).forEach(collect);
  }
}

for (const path of copyPaths) collect(JSON.parse(readFileSync(path, 'utf8')));
for (const character of (spec.assets?.glyphChars || '').replace(/（.*?）|\(.*?\)/g, '')) {
  if (character.trim()) characters.add(character);
}
for (let code = 0x20; code <= 0x7e; ++code) {
  characters.add(String.fromCharCode(code));
}
for (const character of ['·', '×', '—', '…', '「', '」', '《', '》']) {
  characters.add(character);
}

/* lv_font_conv derives the emitted lv_font_t symbol from the output filename.
 * Keep the mosaico_ prefix aligned with every LV_FONT_DECLARE and use site. */
const symbolPrefix = () => 'mosaico';

const fullCharset = [...characters].sort().join('');
const numberBase = '0123456789';
const tiers = [];
const roles = spec.font.rolesPx;
for (const [name, role] of Object.entries(roles)) {
  if (typeof role !== 'object' || !role.size) continue;
  const subset = role.charset || (role.subset
    ? numberBase + role.subset.replace(/0-9|\s/g, '')
    : (role.size >= 21 && role.tabular
      ? numberBase + '.%+-:· '
      : fullCharset));
  const symbol = role.symbol || `${symbolPrefix(name)}_${name}_${role.size}`;
  if (!/^[a-zA-Z_][a-zA-Z0-9_]*$/.test(symbol)) throw new Error(`invalid font symbol: ${symbol}`);
  const output = `fonts/${symbol}.c`;
  tiers.push({
    name,
    sizePx: role.size,
    linePx: role.line,
    use: role.use || '',
    charsetChars: subset.length,
    charset: subset === fullCharset ? '@full' : subset,
    output,
    command: `npx --yes ${fontConverter} --font fonts/SourceHanSansSC-Normal.otf ` +
      `--size ${role.size} --bpp 4 --format lvgl --no-compress ` +
      `-o fonts/out/${symbol}.c --symbols <manifest charset>`,
  });
}

const manifest = {
  meta: {
    generatedBy: 'components/mosaico_fonts/tools/generate_manifest.mjs',
    specVersion: spec.meta.version,
    converter: fontConverter,
    sourceSha256: Object.fromEntries(
      [specPath, ...copyPaths].map(path => [relative(projectDir, path), sha256(path)])
    ),
    fontFile: 'SourceHanSansSC-Normal.otf',
    fontSha256: '7e5b7e586262f5e187c3397935b3a0dfbe28e08a916be0f60ec7fee2b50abd6d',
  },
  fullCharsetChars: fullCharset.length,
  fullCharset,
  tiers,
};

mkdirSync(dirname(outputPath), { recursive: true });
writeFileSync(outputPath, JSON.stringify(manifest, null, 2) + '\n');
console.log(`wrote ${relative(projectDir, outputPath)}: ${fullCharset.length} chars, ${tiers.length} tiers`);
