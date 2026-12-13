// Load real media through the native editor API, edit in the shared WebView UI,
// save using its actual message, then reopen. Run after generate.cjs.
const assert = require('node:assert/strict');
const { spawnSync } = require('node:child_process');
const { createHash } = require('node:crypto');
const fs = require('node:fs');
const path = require('node:path');
const os = require('node:os');
const { unzipSync } = require('fflate');
const { JSDOM } = require('jsdom');

const input = path.resolve(__dirname, '../../dist/media-examples');
const app = fs.readFileSync(path.resolve(__dirname, '../../ui_web/index.html'), 'utf8');
const extensions = ['docx', 'xlsx', 'pptx', 'pdf'];
const sha = data => createHash('sha256').update(data).digest('hex');

function tools(exe, requests) {
  const lines = requests.map(([name, args], id) => JSON.stringify({
    jsonrpc: '2.0', id: id+1, method: 'tools/call', params: { name, arguments: args }
  }));
  const process = spawnSync(exe, [], {
    input: lines.join('\n') + '\n', encoding: 'utf8', windowsHide: true, timeout: 60000,
    maxBuffer: 64 * 1024 * 1024
  });
  if (process.error) throw process.error;
  assert.equal(process.status, 0, process.stderr);
  const results = process.stdout.trim().split(/\r?\n/).map(line => {
    const { result, error } = JSON.parse(line);
    if (error || result.isError) throw new Error(JSON.stringify(error || result.content));
    return JSON.parse(result.content[0].text);
  });
  assert.equal(results.length, requests.length);
  return results;
}

function load(exe, paths) {
  const results = tools(exe, paths.flatMap(file => [
    ['doc_inspect', { path: file }],
    ['doc_read', { path: file, format: 'editable_html' }]
  ]));
  return paths.map((file, i) => {
    const info = results[2*i];
    assert.equal(info.image_count, 1, file + ' main image, excluding poster');
    assert.equal(info.video_count, 1, file + ' video');
    assert.equal(info.media[0].preview_bytes, fs.statSync(path.join(input, 'clip.mp4')).size);
    return results[2*i+1].content;
  });
}

// Also injected into the browser test. Check the whole workspace for duplicates,
// then verify that positioned media belongs to the sheet or slide itself.
function locateMedia(doc, ext) {
  const placed = ext === 'pptx' || ext === 'xlsx';
  const kind = ext === 'pptx' ? 'slide' : 'sheet';
  const section = placed && doc.querySelector('#editor > section[data-oaiof-' + kind + ']');
  function one(tag) {
    const nodes = doc.querySelectorAll('#editor ' + tag + ', #mediaItems ' + tag);
    if (nodes.length !== 1) throw Error(ext + ' expected one ' + tag + ', found ' + nodes.length);
    const node = nodes[0];
    if (placed && (!section?.contains(node) || !node.closest('[data-oaiof-rect]'))) {
      throw Error(ext + ' expected ' + tag + ' positioned inside the ' + kind);
    }
    return node;
  }
  const video = one('video');
  if (!video.controls) throw Error(ext + ' missing video controls');
  return { image: one('img'), video, section };
}

function openEditor(file, html, ext, editTitle) {
  const messages = [];
  const dom = new JSDOM(app, { runScripts: 'dangerously', beforeParse(w) {
    w.chrome = { webview: { postMessage: raw => messages.push(JSON.parse(raw)) } };
  } });
  try {
    const w = dom.window, doc = w.document;
    w.oaiofHost.openDocument(file, path.basename(file), html);
    const editor = doc.getElementById('editor');
    locateMedia(doc, ext);
    if (!editTitle) {
      assert.ok(editor.textContent.includes('清晨湖畔'), ext + ' reopened title');
      return;
    }
    const text = doc.createTreeWalker(editor, w.NodeFilter.SHOW_TEXT);
    while (text.nextNode() && !text.currentNode.data.includes('湖畔日出')) {}
    assert.equal(text.currentNode.nodeType, 3, ext + ' title');
    const target = text.currentNode.parentElement;
    text.currentNode.data = text.currentNode.data.replace('湖畔日出', '清晨湖畔');
    target.dispatchEvent(new w.InputEvent('input', { bubbles: true }));
    doc.getElementById(ext === 'pdf' ? 'btnPdf' : 'btnSave').click();
    const req = messages.at(-1);
    assert.equal(req.action, ext === 'pdf' ? 'exportPdf' : 'saveFile');
    assert.equal(req.path, file);
    assert.equal(req.html.includes('data:video/'), ext === 'pdf', ext + ' reuse original parts');
    return req.html;
  } finally { dom.window.close(); }
}

function checkMedia(ext, html) {
  const clip = fs.readFileSync(path.join(input, 'clip.mp4'));
  const match = [...html.matchAll(/src="data:video\/mp4;base64,([^"]+)"/g)];
  assert.equal(match.length, 1, ext + ' embedded MP4');
  const bytes = Buffer.from(match[0][1], 'base64');
  assert.equal(sha(bytes), sha(clip), ext + ' MP4 SHA-256');
  const images = [...html.matchAll(/src="data:image\/png;base64,([^"]+)"/g)];
  assert.ok(images.length, ext + ' inline PNG');
  if (ext !== 'pdf') {
    const cover = sha(fs.readFileSync(path.join(input, 'cover.png')));
    assert.ok(images.some(m => sha(Buffer.from(m[1], 'base64')) === cover), ext + ' main image');
    const poster = html.match(/poster="data:image\/png;base64,([^"]+)"/);
    assert.ok(poster, ext + ' video poster');
    assert.equal(sha(Buffer.from(poster[1], 'base64')), sha(fs.readFileSync(path.join(input, 'poster.png'))));
  }
}

function verifyParts(original, edited) {
  const read = file => unzipSync(fs.readFileSync(file));
  const a = read(original), b = read(edited);
  const parts = Object.keys(a).filter(n => /\/(media|embeddings|drawings)\/|\.rels$|^xl\/styles\.xml$/.test(n) && !n.endsWith('/'));
  assert.ok(parts.length);
  for (const part of parts) {
    assert.ok(b[part], 'lost ' + part);
    assert.equal(sha(b[part]), sha(a[part]), part + ' changed');
  }
  const sheet = 'xl/worksheets/sheet1.xml';
  if (a[sheet]) {
    const cells = file => Array.from(Buffer.from(file[sheet]).toString().matchAll(/<c\b[^>]*?\br="([^"]+)"/g), m => m[1]);
    assert.deepEqual(cells(b), cells(a), 'title edit changed the sparse grid');
  }
  return parts.length;
}

function roundtrip(exe) {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'oaiof-media-'));
  const sources = extensions.map(ext => path.join(input, 'media.' + ext));
  const saved = extensions.map(ext => path.join(dir, 'edited.' + ext));
  const before = load(exe, sources);
  const edits = before.map((html, i) => {
    checkMedia(extensions[i], html);
    return ['doc_create', { content_format: 'html', source_path: sources[i], path: saved[i],
      content: openEditor(sources[i], html, extensions[i], true) }];
  });
  tools(exe, edits);
  const after = load(exe, saved);
  after.forEach((html, i) => {
    const ext = extensions[i];
    assert.ok(html.includes('清晨湖畔'), ext + ' edited title');
    checkMedia(ext, html);
    openEditor(saved[i], html, ext, false);
    const n = ext === 'pdf' ? 0 : verifyParts(sources[i], saved[i]);
    console.log(ext, 'OK: image, MP4 hash, edited title, reopened;', n, 'unchanged Office parts');
  });
  console.log('Saved test copies:', dir);
  return { before, after, dir };
}
if (require.main === module) {
  assert.ok(process.argv[2], 'Usage: node tests/media/roundtrip.cjs <oaiof-mcp>');
  roundtrip(path.resolve(process.argv[2]));
}
module.exports = { app, extensions, roundtrip, load, input, locateMedia };
