#!/usr/bin/env node
/** Generate or verify the glyph store's fonts with a pinned rasteriser.
 *
 * lv_font_conv (pinned in the manifest) rasterises each tier into a temporary
 * directory; font_import.py then writes the tier's glyph store file
 * (glyphs/<symbol>.mgf next to the manifest) or, with --verify, compares it
 * with the committed one. The build reads only the store (FONT-SOURCE.md);
 * the converter's output stays in the temporary directory, and `tier.output`
 * only names it (and, through the converter, the font's symbol). */

import { createHash } from 'node:crypto';
import {
  copyFileSync, mkdirSync, mkdtempSync, readFileSync, rmSync,
  symlinkSync, writeFileSync,
} from 'node:fs';
import { basename, delimiter, dirname, join, relative, resolve } from 'node:path';
import { tmpdir } from 'node:os';
import { spawnSync } from 'node:child_process';
import { fileURLToPath } from 'node:url';

const args = process.argv.slice(2);
if (Number(process.versions.node.split('.')[0]) < 20) {
  console.error(`Node.js 20 or newer is required (found ${process.versions.node})`);
  process.exit(2);
}
const verify = args.includes('--verify');
const dryRun = args.includes('--dry-run');
const keepStage = args.includes('--keep-stage');
const fontIndex = args.indexOf('--font');
const explicitFont = fontIndex >= 0 ? args[fontIndex + 1] : undefined;
const configuredSources = {};
for (let index = 0; index < args.length; ++index) {
  if (args[index] !== '--font-source' || index + 1 >= args.length) continue;
  const declaration = args[++index];
  const separator = declaration.indexOf('=');
  const role = separator > 0 ? declaration.slice(0, separator) : '';
  const path = separator > 0 ? declaration.slice(separator + 1) : '';
  if (!/^[a-z][a-z0-9_]*$/.test(role) || !path || configuredSources[role]) {
    console.error(`invalid or duplicate --font-source: ${declaration}`);
    process.exit(2);
  }
  configuredSources[role] = resolve(path);
}
const configuredFont = fontIndex >= 0
  ? explicitFont
  : (Object.keys(configuredSources).length
      ? undefined
      : process.env.MOSAICO_FONT_SOURCE);

const toolsDir = dirname(fileURLToPath(import.meta.url));
const componentDir = resolve(toolsDir, '..');
/* A product repository passes its own manifest (same schema, produced by
 * tools/generate_product_font_manifest.mjs); its store files then land in the
 * glyphs/ directory next to that manifest, in the product tree. */
const manifestIndex = args.indexOf('--manifest');
const manifestPath = manifestIndex >= 0
  ? resolve(args[manifestIndex + 1])
  : join(componentDir, 'font_manifest.json');
const manifestDir = dirname(manifestPath);
const manifest = JSON.parse(readFileSync(manifestPath, 'utf8'));
const manifestSources = manifest.meta.fontSources;
const mixedManifest = manifestSources && typeof manifestSources === 'object' &&
  !Array.isArray(manifestSources) && Object.keys(manifestSources).length > 0;
if (mixedManifest && fontIndex >= 0) {
  console.error('--font cannot be used with a mixed-font manifest; pass --font-source role=path');
  process.exit(2);
}
if (!mixedManifest && Object.keys(configuredSources).length) {
  console.error('--font-source requires a manifest with meta.fontSources');
  process.exit(2);
}

const sourcePaths = {};
const stagedSources = {};
if (mixedManifest) {
  for (const [role, source] of Object.entries(manifestSources)) {
    if (!/^[a-z][a-z0-9_]*$/.test(role) || !source ||
        typeof source.file !== 'string' || !source.file ||
        basename(source.file) !== source.file ||
        typeof source.sha256 !== 'string') {
      console.error(`invalid font source metadata for role: ${role}`);
      process.exit(2);
    }
    if (stagedSources[source.file] &&
        stagedSources[source.file] !== source.sha256) {
      console.error(`font source filename has conflicting hashes: ${source.file}`);
      process.exit(2);
    }
    stagedSources[source.file] = source.sha256;
    const fontPath = configuredSources[role];
    if (!fontPath) {
      console.error(`missing --font-source ${role}=/path/to/${source.file}`);
      process.exit(2);
    }
    const fontHash = createHash('sha256').update(readFileSync(fontPath)).digest('hex');
    if (fontHash !== source.sha256) {
      console.error(`${role} font SHA-256 mismatch: ${fontHash}`);
      process.exit(2);
    }
    sourcePaths[role] = fontPath;
  }
  for (const role of Object.keys(configuredSources)) {
    if (!manifestSources[role]) {
      console.error(`font role is not declared by the manifest: ${role}`);
      process.exit(2);
    }
  }
  if (!sourcePaths.cjk) {
    console.error('mixed-font manifest must declare a cjk source');
    process.exit(2);
  }
} else {
  if (!configuredFont) {
    console.error('pass --font /path/to/SourceHanSansSC-Normal.otf or set MOSAICO_FONT_SOURCE');
    process.exit(2);
  }
  const fontPath = resolve(configuredFont);
  const fontHash = createHash('sha256').update(readFileSync(fontPath)).digest('hex');
  if (fontHash !== manifest.meta.fontSha256) {
    console.error(`font SHA-256 mismatch: ${fontHash}`);
    process.exit(2);
  }
  sourcePaths.default = fontPath;
}

const stage = mkdtempSync(join(tmpdir(), 'mosaico-fonts-'));
const stageFonts = join(stage, 'fonts');
const stageOut = join(stageFonts, 'out');
mkdirSync(stageOut, { recursive: true });
if (mixedManifest) {
  const linkedFiles = new Set();
  for (const [role, source] of Object.entries(manifestSources)) {
    if (linkedFiles.has(source.file)) continue;
    symlinkSync(sourcePaths[role], join(stageFonts, source.file));
    linkedFiles.add(source.file);
  }
} else {
  const stagedFontName = manifest.meta.fontFile || 'SourceHanSansSC-Normal.otf';
  symlinkSync(sourcePaths.default, join(stageFonts, stagedFontName));
}
let failures = 0;

function normalizeGeneratedSource(path) {
  const normalized = readFileSync(path, 'utf8')
    .replace(/[ \t]+$/gm, '')
    .replace(/};\n{3,}#endif/g, '};\n\n#endif')
    .replace(/\n+$/, '\n');
  writeFileSync(path, normalized);
}

function normalizeTabularDigits(path, symbols) {
  const ordered = [...new Set([...symbols])]
    .sort((left, right) => left.codePointAt(0) - right.codePointAt(0));
  const digitIndexes = [...'0123456789'].map(digit => ordered.indexOf(digit) + 1);
  if (digitIndexes.some(index => index <= 0)) {
    throw new Error(`tabular tier is missing decimal digits: ${path}`);
  }

  let source = readFileSync(path, 'utf8');
  const begin = source.indexOf('static const lv_font_fmt_txt_glyph_dsc_t glyph_dsc[] = {');
  const end = source.indexOf('\n};', begin);
  if (begin < 0 || end < 0) throw new Error(`glyph descriptors not found: ${path}`);
  const block = source.slice(begin, end);
  const lines = block.split('\n');
  const descriptorLines = [];
  for (let index = 0; index < lines.length; ++index) {
    if (/^\s*\{\.bitmap_index = \d+, \.adv_w = \d+/.test(lines[index])) {
      descriptorLines.push(index);
    }
  }
  if (descriptorLines.length !== ordered.length + 1) {
    throw new Error(`unexpected glyph descriptor count: ${path}`);
  }

  const metrics = digitIndexes.map(index => {
    const line = lines[descriptorLines[index]];
    const advance = Number(line.match(/\.adv_w = (\d+)/)?.[1]);
    const offset = Number(line.match(/\.ofs_x = (-?\d+)/)?.[1]);
    if (!Number.isFinite(advance) || !Number.isFinite(offset)) {
      throw new Error(`digit metrics not found: ${path}`);
    }
    return { advance, offset };
  });
  const tabularAdvance = Math.max(...metrics.map(metric => metric.advance));
  digitIndexes.forEach((descriptorIndex, digitIndex) => {
    const lineIndex = descriptorLines[descriptorIndex];
    const metric = metrics[digitIndex];
    const centeredOffset = metric.offset +
      Math.round((tabularAdvance - metric.advance) / 32);
    lines[lineIndex] = lines[lineIndex]
      .replace(/\.adv_w = \d+/, `.adv_w = ${tabularAdvance}`)
      .replace(/\.ofs_x = -?\d+/, `.ofs_x = ${centeredOffset}`);
  });
  source = source.slice(0, begin) + lines.join('\n') + source.slice(end);
  writeFileSync(path, source);
}

try {
  for (const tier of manifest.tiers) {
    const symbols = tier.charset === '@full' ? manifest.fullCharset : tier.charset;
    // lv_font_conv names the font after the file it writes, and the store file
    // keeps that name, so the staged name must carry the tier's own prefix.
    // Deriving it from tier.output is what makes fonts.symbolPrefix reach the
    // font's name and not merely the filename.
    const fileName = tier.output;
    const stagedPath = join(stageOut, fileName);
    const symbol = basename(tier.output).replace(/\.c$/, '');
    const stagedStore = join(stageOut, `${symbol}.mgf`);
    const targetPath = join(manifestDir, 'glyphs', `${symbol}.mgf`);
    let command;
    if (mixedManifest) {
      const role = tier.fontRole;
      if (!role || !manifestSources[role]) {
        console.error(`[${tier.name}] missing declared fontRole`);
        ++failures;
        continue;
      }
      command = ['--yes', manifest.meta.converter];
      const primary = [];
      const cjk = [];
      for (const character of symbols) {
        (role === 'cjk' || character.codePointAt(0) > 0x7e ? cjk : primary)
          .push(character);
      }
      if (primary.length) {
        command.push('--font', `fonts/${manifestSources[role].file}`,
          '--symbols', primary.join(''));
      }
      if (cjk.length) {
        command.push('--font', `fonts/${manifestSources.cjk.file}`,
          '--symbols', cjk.join(''));
      }
      command.push(
        '--size', String(tier.sizePx), '--bpp', '4',
        '--format', 'lvgl', '--no-compress',
        '-o', `fonts/out/${fileName}`,
      );
      if (tier.tabular) command.push('--no-kerning');
    } else {
      const stagedFontName = manifest.meta.fontFile || 'SourceHanSansSC-Normal.otf';
      command = [
        '--yes', manifest.meta.converter,
        '--font', `fonts/${stagedFontName}`,
        '--size', String(tier.sizePx), '--bpp', '4',
        '--format', 'lvgl', '--no-compress',
        '-o', `fonts/out/${fileName}`, '--symbols', symbols,
      ];
    }
    console.log(`[${tier.name}] ${tier.sizePx}px -> ${relative(manifestDir, targetPath)}`);
    if (dryRun) continue;
    const result = spawnSync('npx', command, {
      cwd: stage,
      stdio: 'inherit',
      env: {
        ...process.env,
        PATH: `${dirname(process.execPath)}${delimiter}${process.env.PATH || ''}`,
      },
    });
    if (result.status !== 0) {
      ++failures;
      continue;
    }
    if (mixedManifest && tier.tabular) {
      normalizeTabularDigits(stagedPath, symbols);
    }
    normalizeGeneratedSource(stagedPath);
    // The store records how its glyphs were made; the same tier always gives
    // the same text, so a regenerated store file compares byte for byte.
    const generator = `${manifest.meta.converter} --size ${tier.sizePx} --bpp 4 --format lvgl ` +
      `--no-compress${mixedManifest && tier.tabular ? ' --no-kerning' : ''}`;
    const imported = spawnSync(process.env.PYTHON || 'python3', [
      join(toolsDir, 'font_import.py'), stagedPath, '-o', stagedStore, '--generator', generator,
    ], { stdio: 'inherit' });
    if (imported.status !== 0) {
      ++failures;
      continue;
    }
    if (verify) {
      const generated = readFileSync(stagedStore);
      let expected = null;
      try { expected = readFileSync(targetPath); } catch { expected = null; }
      if (!expected || !expected.equals(generated)) {
        console.error(`generated output differs: ${relative(manifestDir, targetPath)}`);
        ++failures;
      }
    } else {
      mkdirSync(dirname(targetPath), { recursive: true });
      copyFileSync(stagedStore, targetPath);
    }
  }
} finally {
  if (keepStage) {
    console.log(`kept generated files: ${stage}`);
  } else {
    rmSync(stage, { recursive: true, force: true });
  }
}

if (failures) {
  console.error(`${failures} font tier(s) failed`);
  process.exit(1);
}
console.log(dryRun ? 'font generation plan is valid' : (verify ? 'glyph store verified' : 'glyph store updated'));
