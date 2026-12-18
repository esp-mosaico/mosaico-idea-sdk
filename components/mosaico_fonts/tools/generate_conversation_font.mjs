#!/usr/bin/env node
/** Reproduce the conversation font's glyph store file
 * (conversation_font_manifest.json `store`), which the build reads
 * (FONT-SOURCE.md): the pinned converter writes its CBIN into a temporary
 * directory, and font_import.py imports it. */
import {createHash} from 'node:crypto';
import {readFileSync, writeFileSync, mkdtempSync, rmSync} from 'node:fs';
import {dirname, join, resolve} from 'node:path';
import {fileURLToPath, pathToFileURL} from 'node:url';
import {createRequire} from 'node:module';
import {tmpdir} from 'node:os';
import {spawnSync} from 'node:child_process';
const root = resolve(dirname(fileURLToPath(import.meta.url)), '..');
const manifestPath = join(root, 'conversation_font_manifest.json');
const manifest = JSON.parse(readFileSync(manifestPath));
const args = process.argv.slice(2);
const option = key => args[args.indexOf(key) + 1];
if (!args.includes('--font') || !args.includes('--converter')) {
  throw new Error('Pass --font /path/to/noto-qwen.ttf --converter /path/to/pinned/lv_font_conv [--verify]');
}
const source = resolve(option('--font'));
const converter = resolve(option('--converter'));
const verify = args.includes('--verify');
const sha = data => createHash('sha256').update(data).digest('hex');
if (sha(readFileSync(source)) !== manifest.source.sha256) throw new Error('Source font SHA-256 mismatch');
const revision = spawnSync('git', ['-C', converter, 'rev-parse', 'HEAD'], {encoding:'utf8'});
if (revision.status !== 0 || revision.stdout.trim() !== manifest.converter.revision) throw new Error('Converter revision mismatch');
const points = JSON.parse(readFileSync(join(root, manifest.coverage.source)));
if (points.length !== manifest.coverage.count || new Set(points).size !== points.length) throw new Error('Invalid authored coverage');
const require = createRequire(pathToFileURL(join(converter, 'package.json')));
const font = require('opentype.js').loadSync(source);
const missing = points.filter(point => font.charToGlyphIndex(String.fromCodePoint(point)) === 0);
if (missing.length) throw new Error(`Source is missing ${missing.length} required glyphs`);
const ranges = [];
for (let i=0; i<points.length;) {
  const start=points[i]; let end=start;
  while (++i<points.length && points[i]===end+1) end=points[i];
  ranges.push(start===end ? String(start) : `${start}-${end}`);
}
function codepoints(data) {
  const u16 = offset => data.readUInt16LE(offset), u32 = offset => data.readUInt32LE(offset);
  const dsc=u32(24), cmap=dsc+u32(dsc+8), count=u16(dsc+18)&511, result=[];
  for (let i=0;i<count;i++) {
    const offset=cmap+i*20, start=u32(offset), length=u16(offset+4);
    const unicode=u32(offset+8), glyphs=u32(offset+12), list=u16(offset+16), type=data[offset+18];
    if (type===0 || type===2) {
      for (let j=0;j<length;j++) {
        const glyph=type===2 ? j : data[cmap+glyphs+j];
        if (type===2 || j===0 || glyph!==0) result.push(start+j);
      }
    } else if (type===1 || type===3) {
      for (let j=0;j<list;j++) result.push(start+u16(cmap+unicode+j*2));
    } else throw new Error(`Unknown CBIN cmap type ${type}`);
  }
  return [...new Set(result)].sort((a,b)=>a-b);
}
function crc32(data) {
  let crc=0xffffffff;
  for (const byte of data) {
    crc^=byte;
    for (let bit=0;bit<8;bit++) crc=(crc>>>1)^((crc&1)?0xedb88320:0);
  }
  return (crc^0xffffffff)>>>0;
}
const stage = mkdtempSync(join(tmpdir(), 'mosaico-conversation-'));
try {
  const target=join(stage, 'font.bin');
  const stagedStore=join(stage, 'font.mgf');
  const result=spawnSync(process.execPath, [join(converter, 'lv_font_conv.js'),
    '--font', source, '--size', String(manifest.sizePx), '--bpp', String(manifest.bpp),
    '--force-fast-kern-format', '--no-compress', '--no-prefilter', '--format', 'cbin',
    '-r', ranges.join(','), '-o', target], {stdio:'inherit'});
  if (result.status!==0) throw new Error(`Converter exited ${result.status}`);
  const data=readFileSync(target);
  if (JSON.stringify(codepoints(data))!==JSON.stringify(points)) throw new Error('Generated coverage differs from the 6651-codepoint source');
  const crc=crc32(data).toString(16).padStart(8,'0');
  const output=manifest.rasteriserOutput;
  const described={file:output.file, note:output.note, bytes:data.length, crc32:crc,
    sha256:sha(data), lineHeight:data.readUInt32LE(12)};
  // The store file, named after the CBIN (its origin), from the CBIN just made.
  const named=join(stage, output.file);
  writeFileSync(named, data);
  const generator=`${manifest.converter.repository.replace(/^https:\/\/github.com\//,'').replace(/\.git$/,'')}@${manifest.converter.revision.slice(0,12)} ` +
    `--size ${manifest.sizePx} --bpp ${manifest.bpp} --format cbin --no-compress --no-prefilter --force-fast-kern-format`;
  const imported=spawnSync(process.env.PYTHON || 'python3', [join(root, 'tools', 'font_import.py'), named,
    '-o', stagedStore, '--generator', generator], {stdio:'inherit'});
  if (imported.status!==0) throw new Error(`font_import.py exited ${imported.status}`);
  const store=readFileSync(stagedStore);
  if (verify) {
    if (!readFileSync(join(root, manifest.store)).equals(store) ||
        JSON.stringify(output)!==JSON.stringify(described)) throw new Error('Tracked conversation font differs from regenerated output');
  } else {
    writeFileSync(join(root, manifest.store), store);
    manifest.rasteriserOutput=described;
    writeFileSync(manifestPath, JSON.stringify(manifest,null,2)+'\n');
  }
  console.log(`${verify?'verified':'generated'} ${manifest.store} from ${output.file}: ${data.length} bytes, ${points.length} glyphs, CRC32 ${crc}`);
} finally { rmSync(stage, {recursive:true,force:true}); }
