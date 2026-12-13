// Independent of the generators and of the oaiof import/export code.
const assert = require('node:assert/strict');
const { spawnSync } = require('node:child_process');
const fs = require('node:fs');
const path = require('node:path');
const { parseArgs } = require('node:util');
const { DOMParser } = require('@xmldom/xmldom');
const CFB = require('cfb');
const { unzipSync } = require('fflate');

const dir = path.resolve(__dirname, '../../dist/media-examples');
const source = name => fs.readFileSync(path.join(dir, name));
function compare(bytes, name) {
  assert.ok(Buffer.from(bytes).equals(source(name)), name + ' content changed');
}

function run(tool, args, encoding = 'utf8') {
  const result = spawnSync(tool, args, { encoding, windowsHide: true });
  if (result.error) throw result.error;
  assert.equal(result.status, 0, result.stderr);
  return result.stdout;
}

function checkMedia() {
  const ffmpeg = process.env.FFMPEG || 'ffmpeg';
  for (const name of ['cover.png', 'poster.png']) {
    const image = source(name);
    assert.equal(image.toString('hex', 0, 8), '89504e470d0a1a0a');
    assert.equal(image.readUInt32BE(16), 640);
    assert.equal(image.readUInt32BE(20), 360);
    run(ffmpeg, ['-v', 'error', '-xerror', '-i', path.join(dir, name), '-f', 'null', '-']);
  }
  assert.ok(!source('cover.png').equals(source('poster.png')), 'Expected different preview and cover');
  const clip = path.join(dir, 'clip.mp4');
  const probe = run(process.env.FFPROBE || 'ffprobe', ['-v', 'error', '-select_streams', 'v:0',
    '-show_entries', 'stream=codec_name,width,height,r_frame_rate,duration', '-of', 'json', clip]);
  const video = JSON.parse(probe).streams[0];
  assert.equal(video.codec_name, 'h264');
  assert.equal(video.width, 640);
  assert.equal(video.height, 360);
  assert.equal(video.r_frame_rate, '24/1');
  assert.equal(Number(video.duration), 3);
  const frames = run(ffmpeg, ['-v', 'error', '-xerror', '-i', clip, '-map', '0:v:0', '-f', 'framemd5', '-'])
    .trim().split(/\r?\n/).filter(line => !line.startsWith('#')).map(line => line.split(',').at(-1).trim());
  assert.equal(frames.length, 72);
  assert.equal(new Set(frames).size, 72, 'Expected 72 distinct decoded frames');
  console.log('PNG × 2 and H.264 MP4, 640×360, 3 s, 72 decoded frames OK');
}

function checkPackage(bytes) {
  const cfb = CFB.read(Buffer.from(bytes), { type: 'buffer' });
  assert.equal(cfb.FileIndex[0].clsid.toLowerCase(), '0c00030000000000c000000000000046');
  assert.ok(CFB.find(cfb, '/\x01Ole'));
  const body = Buffer.from(CFB.find(cfb, '/\x01Ole10Native').content);
  assert.equal(body.readUInt32LE(0), body.length - 4);
  assert.equal(body.readUInt16LE(4), 2);
  let offset = 6;
  const filename = () => {
    const end = body.indexOf(0, offset);
    assert.ok(end >= offset, 'Missing Package filename terminator');
    assert.equal(body.toString('ascii', offset, end), 'clip.mp4');
    offset = end + 1;
  };
  filename(); // label
  filename(); // source
  offset += 4; // Packager flags
  const commandLength = body.readUInt32LE(offset);
  offset += 4;
  const start = offset;
  filename(); // command
  assert.equal(commandLength, offset - start);
  const length = body.readUInt32LE(offset);
  offset += 4;
  assert.equal(length, body.length - offset - 2);
  compare(body.subarray(offset, offset + length), 'clip.mp4');
}

const all = (parent, name) => Array.from(parent.getElementsByTagNameNS('*', name));
function first(parent, name) {
  const node = all(parent, name)[0];
  assert.ok(node, 'Missing ' + name);
  return node;
}

function checkOffice(bytes, ext, expected) {
  const files = unzipSync(bytes);
  const xml = name => {
    assert.ok(files[name], 'Missing ' + name);
    const parser = new DOMParser({ onError(level, msg) { throw Error(name + ' ' + level + ': ' + msg); } });
    return parser.parseFromString(Buffer.from(files[name]).toString('utf8'), 'application/xml');
  };
  // Follow actual OOXML relationships. An unreferenced file in media/ is not sufficient.
  const p = path.posix;
  const resolve = (file, node, kind, attr = 'r:id') => {
    const id = node.getAttribute(attr);
    assert.ok(id, 'Missing ' + attr + ' on ' + node.nodeName);
    const rels = xml(p.join(p.dirname(file), '_rels', p.basename(file) + '.rels'));
    const rel = all(rels, 'Relationship').find(r => r.getAttribute('Id') === id);
    assert.ok(rel, 'Missing ' + id + ' on ' + file);
    assert.ok(rel.getAttribute('Type').endsWith('/' + kind), 'Expected ' + kind);
    assert.notEqual(rel.getAttribute('TargetMode'), 'External');
    const target = rel.getAttribute('Target');
    const part = target.startsWith('/') ? target.slice(1) : p.join(p.dirname(file), target);
    assert.ok(files[part], 'Missing ' + part);
    return part;
  };
  const image = (file, node, name, attr = 'r:embed') =>
    compare(files[resolve(file, node, 'image', attr)], name);

  const main = { docx: 'word/document.xml', xlsx: 'xl/worksheets/sheet1.xml', pptx: 'ppt/slides/slide1.xml' }[ext];
  assert.ok(main, 'Unsupported extension ' + ext);
  const doc = xml(main);
  assert.ok(doc.documentElement.textContent.includes(expected), 'Missing ' + expected);
  if (ext === 'pptx') {
    const pics = all(doc, 'pic');
    const player = pics.find(pic => all(pic, 'videoFile').length);
    const still = pics.find(pic => !all(pic, 'videoFile').length);
    assert.ok(player && still, 'Expected a video and a separate still');
    assert.equal(first(player, 'hlinkClick').getAttribute('action'), 'ppaction://media');
    const video = resolve(main, first(player, 'videoFile'), 'video', 'r:link');
    assert.equal(resolve(main, first(player, 'media'), 'media', 'r:embed'), video);
    compare(files[video], 'clip.mp4');
    image(main, first(player, 'blip'), 'poster.png');
    image(main, first(still, 'blip'), 'cover.png');
    return;
  }
  const ole = first(doc, ext === 'docx' ? 'OLEObject' : 'oleObject');
  assert.equal(ole.getAttribute(ext === 'docx' ? 'ProgID' : 'progId'), 'Package');
  checkPackage(files[resolve(main, ole, 'oleObject')]);
  if (ext === 'docx') {
    assert.equal(ole.getAttribute('Type'), 'Embed');
    assert.equal(ole.getAttribute('ShapeID'), first(doc, 'shape').getAttribute('id'));
    image(main, first(doc, 'blip'), 'cover.png');
    image(main, first(doc, 'imagedata'), 'poster.png', 'r:id');
  } else {
    const drawing = resolve(main, first(doc, 'drawing'), 'drawing');
    const vml = resolve(main, first(doc, 'legacyDrawing'), 'vmlDrawing');
    const preview = xml(vml);
    assert.equal(first(preview, 'shape').getAttribute('id'), '_x0000_s' + ole.getAttribute('shapeId'));
    image(drawing, first(xml(drawing), 'blip'), 'cover.png');
    image(vml, first(preview, 'imagedata'), 'poster.png', 'o:relid');
  }
}

async function checkPDF(bytes, expected) {
  const { getDocument, OPS, ImageKind } = await import('pdfjs-dist/legacy/build/pdf.mjs');
  const task = getDocument({ data: Uint8Array.from(bytes), disableFontFace: true, useSystemFonts: false });
  try {
    const pdf = await task.promise;
    const attachments = await pdf.getAttachments();
    const file = [...(attachments ?? [])].find(([, item]) => /\.mp4$/i.test(item.filename));
    assert.ok(file, 'Missing MP4 attachment');
    compare(await pdf.getAttachmentContent(file[0]), 'clip.mp4');
    let text = '', image = false;
    for (let n = 1; n <= pdf.numPages; ++n) {
      const page = await pdf.getPage(n);
      text += (await page.getTextContent()).items.map(item => item.str).join('');
      const ops = await page.getOperatorList();
      for (const [i, op] of ops.fnArray.entries()) {
        if (op !== OPS.paintImageXObject || image) continue;
        const [key, width, height] = ops.argsArray[i];
        if (width !== 640 || height !== 360) continue;
        const decoded = await new Promise(resolve => page.objs.get(key, resolve));
        if (!decoded?.data) continue;
        // PDF can store opaque PNGs as RGB or with a separate alpha mask.
        const format = decoded.kind === ImageKind.RGBA_32BPP ? 'rgba' : 'rgb24';
        const pixels = run(process.env.FFMPEG || 'ffmpeg', ['-v', 'error', '-i', path.join(dir, 'cover.png'),
          '-pix_fmt', format, '-f', 'rawvideo', '-'], null);
        image = pixels.equals(Buffer.from(decoded.data));
      }
    }
    assert.ok(text.includes(expected), 'Missing ' + expected);
    assert.ok(image, 'Missing original 640×360 image pixels on PDF pages');
  } finally {
    await task.destroy();
  }
}

async function main() {
  const { values, positionals } = parseArgs({ allowPositionals: true,
    options: { contains: { type: 'string', default: '湖畔日出' } } });
  checkMedia();
  const paths = positionals.length ? positionals :
    ['docx', 'xlsx', 'pptx', 'pdf'].map(ext => path.join(dir, 'media.' + ext));
  for (const file of paths) {
    const ext = path.extname(file).slice(1).toLowerCase();
    const bytes = fs.readFileSync(file);
    if (ext === 'pdf') await checkPDF(bytes, values.contains);
    else checkOffice(bytes, ext, values.contains);
    console.log(path.basename(file), 'text, image and embedded video bytes OK');
  }
}
main().catch(error => { console.error(error); process.exitCode = 1; });
