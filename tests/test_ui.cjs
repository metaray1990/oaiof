// Run with node --test tests/test_ui.cjs after installing the jsdom dev dependency.
const test = require('node:test');
const assert = require('node:assert/strict');
const { readFileSync } = require('node:fs');
const { join } = require('node:path');
const { JSDOM } = require('jsdom');

const html = readFileSync(join(__dirname, '../ui_web/index.html'), 'utf8');

function fixture(t, options = {}) {
  const messages = [];
  const dom = new JSDOM(html, {
    runScripts: 'dangerously',
    ...(options.storage ? { url: 'https://oaiof.test/', storageQuota: options.quota || 5000000 } : {}),
    beforeParse(win) {
      win.chrome = { webview: { postMessage: raw => messages.push(JSON.parse(raw)) } };
      for (const [k, v] of Object.entries(options.storage || {})) win.localStorage.setItem(k, v);
    }
  });
  const { window } = dom;
  t.after(() => window.close());
  const $ = id => window.document.getElementById(id);
  const click = id => $(id).click();
  const tabs = () => [...window.document.querySelectorAll('#tabBar .tab')];
  const labels = () => tabs().map(el => el.firstChild.textContent);
  const host = window.oaiofHost;
  const open = (name, body) => host.openDocument('/tmp/' + name, name, body);
  const input = node => node.dispatchEvent(new window.InputEvent('input', { bubbles: true }));
  const edit = body => { $('editor').innerHTML = body; input($('editor')); };
  const last = () => messages.at(-1);
  const saved = (request, name) => host.onFileSaved(request.reqId, '/tmp/' + name, name, true, '');
  const choose = ext => {
    $('convTargetExt').value = ext;
    $('convTargetExt').dispatchEvent(new window.Event('change'));
  };
  assert.equal(last().action, 'ready');
  return { $, click, tabs, labels, host, open, input, edit, last, messages, saved, choose, window };
}

test('local drafts are opt-in, restored by choice only, and never reuse a source path', t => {
  const first = fixture(t, { storage: {} });
  first.open('original.docx', '<p>original</p>');
  first.edit('<p>draft</p>');
  assert.equal(first.window.localStorage.length, 0);
  first.click('draftToggle');
  first.click('draftAccept');
  const storage = { ...first.window.localStorage };
  assert.doesNotMatch(JSON.stringify(storage), /\/tmp\//);
  const restored = fixture(t, { storage });
  assert.ok(restored.$('draftModal').classList.contains('open'));
  assert.equal(restored.$('editor').textContent, '');
  restored.click('draftAccept');
  assert.equal(restored.$('editor').textContent, 'draft');
  assert.match(restored.labels().at(-1), /\*$/);
  restored.click('btnSave');
  assert.equal(restored.last().path, '');
  assert.equal(restored.last().isSaveAs, true);
  restored.saved(restored.last(), 'copy.docx');
  assert.equal(restored.window.localStorage.length, 1);
  restored.edit('<p>new edit</p>');
  restored.click('draftToggle');
  assert.equal(restored.window.localStorage.length, 0);
  assert.equal(restored.$('editor').textContent, 'new edit');
  const declined = fixture(t, { storage });
  declined.click('draftDecline');
  assert.equal(declined.window.localStorage.length, 1);
  assert.equal(declined.$('editor').textContent, '');
});

test('unavailable storage hides the control and quota errors preserve live edits and previous drafts', t => {
  assert.ok(fixture(t).$('draftToggle').hidden);
  const app = fixture(t, { storage: {}, quota: 256 });
  app.click('draftToggle');
  app.click('draftAccept');
  app.edit('<p>before</p>');
  const snapshot = { ...app.window.localStorage };
  app.edit('<p>' + 'A'.repeat(1024) + '</p>');
  assert.deepEqual({ ...app.window.localStorage }, snapshot);
  assert.equal(app.$('editor').textContent.length, 1024);
  assert.match(app.$('draftToggle').textContent, /未更新/);
  app.click('btnSave');
  assert.match(app.last().html, /A{1024}/);
});

test('late save replies update only the original tab and preserve later edits', t => {
  const { open, edit, click, last, saved, labels } = fixture(t);
  open('A.docx', '<p>A</p>');
  edit('<p>A2</p>');
  click('btnSave');
  const a = last();
  open('B.docx', '<p>B</p>');
  edit('<p>B2</p>');
  saved(a, 'A.docx');
  assert.deepEqual(labels(), ['A.docx', 'B.docx *']);
  click('btnSave');
  const b = last();
  assert.equal(b.path, '/tmp/B.docx');
  assert.equal(b.html, '<p>B2</p>');
  edit('<p>B3</p>');
  saved(b, 'B.docx');
  assert.deepEqual(labels(), ['A.docx', 'B.docx *']);
  click('btnUndo');
  assert.deepEqual(labels(), ['A.docx', 'B.docx']);
  saved(a, 'ignored.docx');
  assert.deepEqual(labels(), ['A.docx', 'B.docx']);
});

test('undo and redo are local to each tab, including keyboard shortcuts', t => {
  const { $, open, edit, tabs, labels, click, window } = fixture(t);
  open('A.txt', '<p>A</p>');
  edit('<p>A edited</p>');
  open('B.txt', '<p>B</p>');
  edit('<p>B edited</p>');
  tabs()[0].click();
  window.document.dispatchEvent(new window.KeyboardEvent('keydown', { key: 'z', ctrlKey: true }));
  assert.equal($('editor').textContent, 'A');
  assert.deepEqual(labels(), ['A.txt', 'B.txt *']);
  tabs()[1].click();
  assert.equal($('editor').textContent, 'B edited');
  click('btnUndo');
  tabs()[0].click();
  click('btnRedo');
  assert.equal($('editor').textContent, 'A edited');
  assert.deepEqual(labels(), ['A.txt *', 'B.txt']);
});

test('a successful DOCX save renumbers surviving source blocks, including undo snapshots', t => {
  const { open, edit, host, saved, last, click } = fixture(t);
  open('sections.docx', '<p data-oaiof-block="1">A</p><p data-oaiof-block="2">B</p>');
  edit('<p data-oaiof-block="2">B</p><p>new</p>');
  click('btnSave');
  assert.match(last().html, /data-oaiof-block="2">B/);
  saved(last(), 'sections.docx');
  assert.equal(host.getCurrentHtml(), '<p data-oaiof-block="1">B</p><p data-oaiof-block="2">new</p>');
  click('btnUndo');
  assert.equal(host.getCurrentHtml(), '<p>A</p><p data-oaiof-block="1">B</p>');
});

test('iOS retains its private input until a successful save and releases closed copies', t => {
  const { host, open, edit, click, last, messages, tabs } = fixture(t);
  host.setPlatformLabel('iOS WKWebView');
  open('original.docx', '<p>A</p>');
  edit('<p>changed</p>');
  click('btnSave');
  host.onSaveCancelled(last().reqId);
  assert.ok(!messages.some(msg => msg.action === 'releaseDocument'));
  click('btnSave');
  host.onFileSaved(last().reqId, '/tmp/new.docx', 'external.docx', true, '');
  assert.deepEqual(last(), { action: 'releaseDocument', path: '/tmp/original.docx' });
  tabs()[0].querySelector('.tab-close').click();
  assert.deepEqual(last(), { action: 'releaseDocument', path: '/tmp/new.docx' });
});

test('cancel, failed save and stale save leave a dirty tab open', t => {
  const { $, edit, click, tabs, host, last, saved, labels } = fixture(t);
  edit('<p>first</p>');
  const close = () => tabs()[0].querySelector('.tab-close').click();
  close();
  assert.ok($('closeModal').classList.contains('open'));
  click('cancelClose');
  close();
  click('saveBeforeClose');
  host.onSaveCancelled(last().reqId);
  close();
  click('saveBeforeClose');
  host.onFileSaved(last().reqId, '', '', false, 'disk full');
  assert.equal($('editor').textContent, 'first');
  close();
  click('saveBeforeClose');
  edit('<p>second</p>');
  saved(last(), 'saved.docx');
  assert.deepEqual(labels(), ['saved.docx *']);
  close();
  click('saveBeforeClose');
  saved(last(), 'saved.docx');
  assert.equal($('editor').textContent, '');
});

test('native window close waits for every modified document', t => {
  const { open, edit, click, host, last, saved, messages } = fixture(t);
  open('A.docx', '<p>A</p>');
  edit('<p>A2</p>');
  open('B.docx', '<p>B</p>');
  edit('<p>B2</p>');
  host.requestClose();
  click('saveBeforeClose');
  assert.equal(last().path, '/tmp/A.docx');
  saved(last(), 'A.docx');
  assert.ok(!messages.some(msg => msg.action === 'closeWindow'));
  click('discardBeforeClose');
  assert.equal(last().action, 'closeWindow');
});

test('conversion and PDF export keep source state, save as switches to the new file', t => {
  const { $, open, edit, click, choose, saved, last, labels, host } = fixture(t);
  open('input.docx', '<p>before</p>');
  edit('<p>after</p>');
  click('btnConvert');
  choose('.csv');
  assert.match($('conversionNotice').textContent, /丢失/);
  click('doConvertCurrent');
  assert.equal(last().exportCopy, true);
  assert.equal(last().forcedExt, '.csv');
  saved(last(), 'copy.csv');
  click('btnPdf');
  assert.equal(last().action, 'exportPdf');
  saved(last(), 'copy.pdf');
  host.onExportDone(last().reqId, true, '/tmp/copy.pdf');
  assert.deepEqual(labels(), ['input.docx *']);
  click('btnSaveAs');
  choose('.docx');
  click('doConvertCurrent');
  assert.equal(last().isSaveAs, true);
  assert.equal(last().exportCopy, false);
  assert.equal(last().path, '/tmp/input.docx');
  saved(last(), 'new.docx');
  assert.deepEqual(labels(), ['new.docx']);
});

test('workbook edits preserve unrelated formulas, metadata and all sheets', t => {
  const { $, open, click, input, last, host } = fixture(t);
  open('data.xlsx', '<section data-oaiof-sheet="Sales"><table><tr>' +
    '<td data-oaiof-formula="SUM(B1:B2)" data-oaiof-type="n">3</td><td>1</td>' +
    '</tr></table></section>');
  assert.equal($('cellValue').value, '=SUM(B1:B2)');
  click('btnBold');
  assert.match(host.getCurrentHtml(), /font-weight:bold/);
  const cells = $('editor').querySelectorAll('td');
  cells[1].textContent = '22';
  input(cells[1]);
  assert.equal($('cellAddress').textContent, 'B1');
  click('addColumn');
  click('addRow');
  click('addSection');
  assert.equal($('sectionPicker').selectedIndex, 1);
  $('cellValue').value = '=1+2';
  input($('cellValue'));
  click('prevSection');
  assert.equal($('sectionPicker').selectedIndex, 0);
  click('btnSave');
  const { html, forcedExt } = last();
  assert.equal(forcedExt, '.xlsx');
  assert.match(html, /data-oaiof-formula="SUM\(B1:B2\)" data-oaiof-type="n"/);
  assert.match(html, /<td>22<\/td>/);
  assert.match(html, /data-oaiof-sheet="Sheet2".*<td>=1\+2<\/td>/);
  assert.doesNotMatch(html, /contenteditable|display:none/);
  assert.equal(html, host.getCurrentHtml());
  $('cellValue').value = '10';
  input($('cellValue'));
  assert.doesNotMatch(host.getCurrentHtml(), /data-oaiof-formula/);
  click('btnUndo');
  assert.match(host.getCurrentHtml(), /data-oaiof-formula/);
});

test('adding a sheet to CSV offers XLSX, exporting CSV includes only the active sheet', t => {
  const { $, open, click, input, choose, last, saved, labels } = fixture(t);
  open('rows.csv', '<section data-oaiof-sheet="Sheet1"><table><tr><td>1</td></tr></table></section>');
  click('addSection');
  $('cellValue').value = 'other sheet';
  input($('cellValue'));
  click('btnSave');
  assert.equal($('convTargetExt').value, '.xlsx');
  choose('.csv');
  click('doConvertCurrent');
  const request = last();
  assert.equal(request.exportCopy, true);
  assert.doesNotMatch(request.html, /Sheet1/);
  assert.match(request.html, /other sheet/);
  saved(request, 'copy.csv');
  assert.deepEqual(labels(), ['rows.csv *']);
});

test('media belongs to its page, outside undo and drafts, and survives exports', t => {
  const { $, open, click, input, last, host, window } = fixture(t, { storage: {} });
  const preview = '<figure data-oaiof-media="video" contenteditable="false">' +
    '<video controls src="data:video/mp4;base64,AAAA"></video>' +
    '<figcaption data-oaiof-caption="1">clip.mp4</figcaption></figure>';
  open('media.pptx', '<section data-oaiof-slide="1"><h2>One</h2>' + preview + '</section>' +
    '<section data-oaiof-slide="2"><p>Two</p></section>');
  assert.equal($('mediaPanel').hidden, false);
  assert.ok($('mediaItems').querySelector('video').controls);
  assert.equal($('editor').querySelector('video'), null);
  click('nextSection');
  assert.equal($('mediaPanel').hidden, true);
  click('prevSection');
  click('draftToggle');
  click('draftAccept');
  const title = $('editor').querySelector('h2');
  title.textContent = 'Updated';
  input(title);
  assert.doesNotMatch(JSON.stringify({ ...window.localStorage }), /data:video/);
  click('btnUndo');
  click('btnRedo');
  assert.equal($('mediaItems').querySelectorAll('video').length, 1);
  click('btnSave');
  assert.doesNotMatch(last().html, /data:video/);
  assert.match(last().html, /Updated/);
  click('btnPdf');
  assert.ok(last().hasMedia);
  assert.match(last().html, /Updated.*data:video.*<\/section>.*Two/);
  open('a.txt', '<p>Text</p>');
  assert.equal($('mediaPanel').hidden, true);
  open('other.pdf', '<section data-oaiof-page="1"><p>Page</p></section>' + preview);
  assert.ok($('mediaItems').querySelector('video'));
  assert.match(host.getCurrentHtml(), /<\/section><figure/);
  $('mediaItems').querySelector('video').dispatchEvent(new window.Event('error'));
  assert.match($('mediaItems').textContent, /无法播放/);
});

test('positioned media stays in its section, survives history and is serialized only on export', t => {
  const { $, open, click, input, last, window, host, tabs, labels } = fixture(t, { storage: {} });
  const media = '<figure data-oaiof-media="video" data-oaiof-rect="54 36 320 180" data-oaiof-z="2" contenteditable="false">' +
    '<video controls src="data:video/mp4;base64,AAAA"></video><figcaption>clip.mp4</figcaption></figure>';
  open('positioned.pptx', '<section data-oaiof-slide="1" data-oaiof-slide-size="960 540">' +
    '<h2 data-oaiof-shape="0" data-oaiof-rect="12 16 180 24" data-oaiof-z="3">Title</h2>' + media +
    '</section><section data-oaiof-slide="2"><p>Notes</p></section>');
  const video = $('editor').querySelector('section > figure > video');
  const heading = $('editor').querySelector('h2');
  assert.ok(video.controls && $('mediaPanel').hidden);
  assert.equal(video.parentElement.style.left, '54px');
  assert.equal(heading.style.height, '24px');
  assert.equal(heading.style.zIndex, '3');
  assert.equal(video.parentElement.style.zIndex, '2');
  click('draftToggle');
  click('draftAccept');
  heading.textContent = 'Modified';
  input(heading);
  click('addText');
  click('btnUndo');
  assert.equal($('editor').querySelector('video'), video);
  click('btnRedo');
  click('nextSection');
  assert.ok(!$('editor').classList.contains('positioned') && $('mediaPanel').hidden);
  open('notes.txt', '<p>other tab</p>');
  tabs().find(el => el.textContent.includes('positioned.pptx')).click();
  click('prevSection');
  assert.ok($('editor').classList.contains('positioned'));
  assert.equal($('editor').querySelector('video'), video);
  assert.doesNotMatch(JSON.stringify({ ...window.localStorage }), /data:video/);
  click('btnSave');
  assert.doesNotMatch(last().html, /data:video|<figure/);
  assert.match(last().html, /Modified.*新文本框/);
  const full = host.getCurrentHtml();
  assert.equal(full.match(/data:video/g).length, 1);
  assert.match(full, /Modified.*data:video.*<\/section>.*Notes/);
  assert.ok(labels().some(label => label.includes('positioned.pptx')));
});

test('sheet anchors respect the grid, column growth and sidebar fallback for broken geometry', t => {
  const { $, open, click, last, host } = fixture(t);
  const picture = '<figure data-oaiof-media="image" data-oaiof-rect="10 20 60 40">' +
    '<img alt="still" src="data:image/png;base64,AA"></figure>';
  open('sheet.xlsx', '<section data-oaiof-sheet="A" data-oaiof-grid-size="100 60">' +
    '<table style="width:100px;table-layout:fixed"><colgroup><col style="width:100px"></colgroup>' +
    '<tr><td>A</td></tr></table>' + picture + picture.replace('10 20 60 40', '1 NaN 60 0') + '</section>');
  assert.equal($('editor').querySelectorAll('figure').length, 1);
  assert.equal($('editor').querySelector('figure').style.top, '20px');
  assert.equal($('mediaItems').querySelectorAll('figure').length, 1);
  assert.ok(!$('mediaPanel').hidden);
  click('addColumn');
  assert.equal($('editor').querySelector('table').style.width, '164px');
  assert.equal($('editor').querySelectorAll('col').length, 2);
  click('btnUndo');
  assert.equal($('editor').querySelector('table').style.width, '100px');
  assert.equal(host.getCurrentHtml().match(/data:image/g).length, 2);
  click('btnSave');
  assert.doesNotMatch(last().html, /data:image|<figure/);
});

test('slide and page sections are individually editable and included in saved HTML', t => {
  const { $, open, input, click, last, host } = fixture(t);
  open('slides.pptx', '<section data-oaiof-slide="1"><h2 data-oaiof-shape="0">First</h2></section>');
  const heading = $('editor').querySelector('h2');
  assert.equal(heading.getAttribute('contenteditable'), 'true');
  heading.textContent = 'Edited';
  input(heading);
  click('addSection');
  click('addText');
  click('btnSave');
  assert.equal(last().forcedExt, '.pptx');
  assert.match(last().html, /data-oaiof-shape="0">Edited/);
  assert.match(last().html, /data-oaiof-slide="2".*新文本框/);
  open('source.pdf', '<section data-oaiof-page="1"><p>Hello</p></section>' +
    '<section data-oaiof-page="2"><p>World</p></section>');
  click('nextSection');
  assert.equal($('sectionPicker').selectedIndex, 1);
  assert.match(host.getCurrentHtml(), /data-oaiof-page="2"/);
  click('btnSave');
  assert.equal($('convTargetExt').value, '.docx');
  assert.ok($('convertModal').classList.contains('open'));
  click('doConvertCurrent');
  assert.equal(last().isSaveAs, true);
  assert.equal(last().path, '/tmp/source.pdf');
});

test('new documents and macro sources choose appropriate non-macro output formats', t => {
  const { $, open, click, host, last } = fixture(t);
  click('btnNewWorkbook');
  click('btnSave');
  assert.equal(last().forcedExt, '.xlsx');
  click('btnNewSlides');
  click('btnSave');
  assert.equal(last().forcedExt, '.pptx');
  open('macro.xlsm', '<section data-oaiof-sheet="Sheet1"><table><tr><td>2</td></tr></table></section>');
  click('btnSave');
  assert.equal($('convTargetExt').value, '.xlsx');
  assert.equal($('convTargetExt').querySelector('[value=".xlsm"]'), null);
  assert.ok($('convTargetExt').querySelector('[value=".ods"]'));
  click('closeConvertModal');
  host.setPlatformLabel('iOS WKWebView');
  click('btnConvert');
  assert.equal($('convTargetExt').querySelector('[value=".ods"]'), null);
  assert.ok($('doConvertDiskFile').hidden);
});
