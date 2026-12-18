#!/usr/bin/env node
/**
 * Generate a product font manifest from the product's own delivery content.
 *
 * The output uses the same schema as components/mosaico_fonts/font_manifest.json,
 * so components/mosaico_fonts/tools/generate_fonts.mjs consumes it directly:
 *
 *   node tools/generate_product_font_manifest.mjs \
 *     --product /path/to/product/product.json \
 *     --copy /path/to/product/content/copy.json \
 *     --extra /path/to/quotes.txt \
 *     --tiers /path/to/product/fonts/tiers.json \
 *     --font-source cjk=/path/to/CjkFont.otf \
 *     --font-source body=/path/to/BodyFont.otf \
 *     --font-source title=/path/to/TitleFont.otf \
 *     --out /path/to/product/fonts/font_manifest.json
 *   node components/mosaico_fonts/tools/generate_fonts.mjs \
 *     --manifest /path/to/product/fonts/font_manifest.json \
 *     --font-source cjk=/path/to/CjkFont.otf \
 *     --font-source body=/path/to/BodyFont.otf \
 *     --font-source title=/path/to/TitleFont.otf
 *
 * The tiers file declares the product's typography roles:
 *   [{ "name": "clock", "sizePx": 56, "linePx": 60,
 *      "fontRole": "body", "use": "watchface clock", "tabular": true }, ...]
 * A legacy single-font product can continue to pass --font and omit fontRole.
 * A `tabular` tier of 16 px or larger subsets to numerals plus ".%+-:· ";
 * an explicit `subset` string keeps its whitespace and code-point order while
 * adding any missing decimal digits. Everything else receives the full
 * collected charset. Generated sources are product-owned: declare them in
 * product.json build.common_sources and keep them under review like any
 * other tracked source.
 */

import { createHash } from 'node:crypto';
import { basename, dirname, relative, resolve } from 'node:path';
import { mkdirSync, readFileSync, writeFileSync } from 'node:fs';

const args = process.argv.slice(2);
if (Number(process.versions.node.split('.')[0]) < 20) {
  console.error(`Node.js 20 or newer is required (found ${process.versions.node})`);
  process.exit(2);
}

function collectFlag(flag) {
  const values = [];
  for (let index = 0; index < args.length; ++index) {
    if (args[index] === flag && index + 1 < args.length) values.push(args[index + 1]);
  }
  return values;
}
function singleFlag(flag) {
  const values = collectFlag(flag);
  if (values.length > 1) {
    console.error(`${flag} may only appear once`);
    process.exit(2);
  }
  return values[0];
}

const productPath = singleFlag('--product');
const copyPaths = collectFlag('--copy');
const extraPaths = collectFlag('--extra');
const tiersPath = singleFlag('--tiers');
const fontPath = singleFlag('--font');
const outPath = singleFlag('--out');
// lv_font_conv names a font after its output file, and the glyph store file
// (fonts/glyphs/<prefix>_<name>_<size>.mgf) keeps that name, so a new prefix
// is a font regeneration. It is opt-in per product via
// "fonts": { "symbolPrefix": "mosaico" }, flipped in the same commit that
// regenerates the fonts.
// The "mosaico" default keeps unmigrated products generating byte-identical
// manifests, and is removed in 3.0.0.
const FONT_SYMBOL_PREFIX_DEFAULT = 'mosaico';
const fontSourcePaths = {};
const stagedFontPaths = {};
for (const declaration of collectFlag('--font-source')) {
  const separator = declaration.indexOf('=');
  const role = separator > 0 ? declaration.slice(0, separator) : '';
  const path = separator > 0 ? declaration.slice(separator + 1) : '';
  if (!/^[a-z][a-z0-9_]*$/.test(role) || !path || fontSourcePaths[role]) {
    console.error(`invalid or duplicate --font-source: ${declaration}`);
    process.exit(2);
  }
  const resolvedPath = resolve(path);
  const stagedName = basename(resolvedPath);
  if (stagedFontPaths[stagedName] &&
      stagedFontPaths[stagedName] !== resolvedPath) {
    console.error(`font sources use the same staged filename: ${stagedName}`);
    process.exit(2);
  }
  stagedFontPaths[stagedName] = resolvedPath;
  fontSourcePaths[role] = resolvedPath;
}
const mixedSources = Object.keys(fontSourcePaths).length > 0;
if (!productPath || !tiersPath || (!fontPath && !mixedSources) || !outPath) {
  console.error('required: --product product.json --tiers tiers.json ' +
    '(--font font.otf or repeatable --font-source role=font.otf) ' +
    '--out font_manifest.json (repeatable: --copy, --extra)');
  process.exit(2);
}
if (fontPath && mixedSources) {
  console.error('--font and --font-source cannot be combined');
  process.exit(2);
}
if (mixedSources && !fontSourcePaths.cjk) {
  console.error('mixed typography requires --font-source cjk=font.otf');
  process.exit(2);
}

const sha256 = path => createHash('sha256').update(readFileSync(path)).digest('hex');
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

const product = JSON.parse(readFileSync(resolve(productPath), 'utf8'));
const fontSymbolPrefix =
  (typeof product.fonts?.symbolPrefix === 'string' && product.fonts.symbolPrefix)
    ? product.fonts.symbolPrefix
    : FONT_SYMBOL_PREFIX_DEFAULT;
collect(product.product?.name);
for (const mode of product.modes || []) {
  collect(mode.label);
  for (const style of mode.styles || []) collect(style.label);
}
for (const path of copyPaths) {
  collect(JSON.parse(readFileSync(resolve(path), 'utf8')));
}
for (const path of extraPaths) {
  const text = readFileSync(resolve(path), 'utf8');
  const trimmed = text.trimStart();
  if (trimmed.startsWith('{') || trimmed.startsWith('[') || trimmed.startsWith('"')) {
    try {
      collect(JSON.parse(text));
      continue;
    } catch {
      /* Fall through and treat the file as plain text. */
    }
  }
  for (const character of text) {
    if (character !== '\n' && character !== '\r') characters.add(character);
  }
}
for (let code = 0x20; code <= 0x7e; ++code) {
  characters.add(String.fromCharCode(code));
}
for (const character of ['·', '×', '—', '…', '「', '」', '《', '》']) {
  characters.add(character);
}

const fullCharset = [...characters].sort().join('');
const numberBase = '0123456789';
const uniqueCodepoints = value => [...new Set(value)].join('');
const declaredTiers = JSON.parse(readFileSync(resolve(tiersPath), 'utf8'));
if (!Array.isArray(declaredTiers) || declaredTiers.length === 0) {
  console.error('tiers file must be a non-empty JSON array');
  process.exit(2);
}
const tiers = [];
const seenNames = new Set();
for (const declared of declaredTiers) {
  const { name, sizePx } = declared || {};
  if (typeof name !== 'string' || !/^[a-z][a-z0-9_]*$/.test(name) ||
      !Number.isInteger(sizePx) || sizePx < 7 || sizePx > 200) {
    console.error(`invalid tier declaration: ${JSON.stringify(declared)}`);
    process.exit(2);
  }
  if (seenNames.has(`${name}_${sizePx}`)) {
    console.error(`duplicate tier: ${name} ${sizePx}px`);
    process.exit(2);
  }
  seenNames.add(`${name}_${sizePx}`);
  const fontRole = declared.fontRole;
  if (mixedSources &&
      (typeof fontRole !== 'string' || !fontSourcePaths[fontRole])) {
    console.error(`tier ${name} must name a declared fontRole`);
    process.exit(2);
  }
  const hasExplicitSubset = Object.prototype.hasOwnProperty.call(declared, 'subset');
  if (hasExplicitSubset && typeof declared.subset !== 'string') {
    console.error(`tier subset must be a string: ${JSON.stringify(declared)}`);
    process.exit(2);
  }
  const subset = hasExplicitSubset
    ? uniqueCodepoints(numberBase + declared.subset)
    : (sizePx >= 16 && declared.tabular
      ? numberBase + '.%+-:· '
      : fullCharset);
  tiers.push({
    name,
    sizePx,
    linePx: Number.isInteger(declared.linePx) ? declared.linePx : sizePx + 4,
    use: declared.use || '',
    charsetChars: [...subset].length,
    charset: subset === fullCharset ? '@full' : subset,
    output: `${fontSymbolPrefix}_${name}_${sizePx}.c`,
    // `tabular` drives the numeric subset above in BOTH single-font and mixed
    // modes, so it must be recorded in both. Gating it on mixedSources made a
    // single-font product's manifest disagree with verify_product_font_manifest,
    // whose _expected_tiers adds it unconditionally - the release gate then
    // rejected a manifest this generator had just produced.
    ...(declared.tabular ? { tabular: true } : {}),
    ...(mixedSources ? { fontRole } : {}),
  });
}

const output = resolve(outPath);
const outputDir = dirname(output);
const inputs = [resolve(productPath), ...copyPaths.map(p => resolve(p)),
  ...extraPaths.map(p => resolve(p)), resolve(tiersPath)];
const fontMeta = mixedSources
  ? {
      fontSources: Object.fromEntries(
        Object.entries(fontSourcePaths)
          .sort(([left], [right]) => left.localeCompare(right))
          .map(([role, path]) => [role, {
            file: basename(path),
            sha256: sha256(path),
          }])
      ),
    }
  : {
      fontFile: basename(resolve(fontPath)),
      fontSha256: sha256(resolve(fontPath)),
    };
const manifest = {
  meta: {
    generatedBy: 'tools/generate_product_font_manifest.mjs',
    productId: product.product?.id || '',
    converter: 'lv_font_conv@1.5.3',
    sourceSha256: Object.fromEntries(
      inputs.map(path => [relative(outputDir, path), sha256(path)])
    ),
    ...fontMeta,
    // Recorded only when a product has opted in, so an unmigrated product's
    // checked-in manifest stays byte-identical to what this generator emits.
    ...(fontSymbolPrefix === FONT_SYMBOL_PREFIX_DEFAULT
      ? {}
      : { symbolPrefix: fontSymbolPrefix }),
  },
  fullCharsetChars: [...fullCharset].length,
  fullCharset,
  tiers,
};

mkdirSync(outputDir, { recursive: true });
writeFileSync(output, JSON.stringify(manifest, null, 2) + '\n');
console.log(`wrote ${output}: ${fullCharset.length} chars, ${tiers.length} tiers`);
