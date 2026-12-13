// Full playback test in an isolated Chromium profile. Serve only the app
// and in-memory, locally generated fixtures over the loopback interface.
const { createServer } = require('node:http');
const { spawn } = require('node:child_process');
const { statSync } = require('node:fs');
const { join, resolve } = require('node:path');
const { app, extensions, input, locateMedia, roundtrip } = require('./roundtrip.cjs');
const { referenceLayout, checkLayout } = require('./layout.cjs');
const assert = require('node:assert/strict');

async function testInPage(names, reference, shot) {
  const report = [];
  const settle = () => new Promise(done => requestAnimationFrame(() => requestAnimationFrame(done)));
  async function open(name) {
    const html = await (await fetch('/file/' + name)).text();
    window.oaiofHost.openDocument(name, name, html);
    const media = locateMedia(document, name.split('.')[1]);
    await media.image.decode();
    await document.fonts.ready;
    await settle();
    return media;
  }
  try {
    for (const name of names) {
      const media = await open(name), { image, video } = media;
      if (image.naturalWidth < 300 || image.naturalHeight < 160) throw Error(name + ' missing image');
      const ext = name.split('.')[1];
      let layout = '';
      if (ext === 'pptx') {
        const measure = () => checkLayout(name, media, reference.pptx);
        const wide = measure();
        const slider = document.getElementById('zoomRange');
        for (const percent of [80, 100]) {
          slider.value = percent;
          slider.dispatchEvent(new Event('input', { bubbles: true }));
          await settle();
          if (Math.abs(measure() / wide - percent / 100) > 0.01) {
            throw Error(name + ' failed to scale at ' + percent + '%');
          }
        }
        window.frameElement.style.width = '720px';
        await settle();
        const narrow = measure();
        if (narrow >= wide * 0.85 || media.section.getBoundingClientRect().width > innerWidth + 1) {
          throw Error(name + ' slide did not fit the narrow viewport');
        }
        window.frameElement.style.width = '100%';
        await settle();
        if (Math.abs(measure() - wide) > 0.01) throw Error(name + ' slide failed to resize back');
        layout = 'slide scale ' + wide.toFixed(3) + ' / ' + narrow.toFixed(3) + ', zoom 80% / 100%';
      } else if (ext === 'xlsx') {
        checkLayout(name, media, reference.xlsx);
        const slider = document.getElementById('zoomRange');
        slider.value = 80;
        slider.dispatchEvent(new Event('input', { bubbles: true }));
        await settle();
        checkLayout(name, media, reference.xlsx, 0.8);
        slider.value = 100;
        slider.dispatchEvent(new Event('input', { bubbles: true }));
        window.frameElement.style.width = '700px';
        await settle();
        const editor = document.getElementById('editor');
        editor.scrollLeft = 64;
        await settle();
        if (editor.scrollLeft < 1) throw Error(name + ' sheet did not scroll');
        checkLayout(name, media, reference.xlsx);
        editor.scrollLeft = 0;
        window.frameElement.style.width = '100%';
        await settle();
        checkLayout(name, media, reference.xlsx);
        layout = 'A6 / D6 after row 5, zoom 80% / 100% and scroll';
      }
      const canvas = document.createElement('canvas');
      canvas.width = 64;
      canvas.height = 36;
      const ctx = canvas.getContext('2d', { willReadFrequently: true });
      video.muted = true;
      let frames = 0, different = 0, first;
      const sample = () => {
        ctx.drawImage(video, 0, 0, canvas.width, canvas.height);
        const pixels = ctx.getImageData(0, 0, canvas.width, canvas.height).data;
        if (!first) first = pixels;
        else if (pixels.some((v, i) => Math.abs(v - first[i]) > 32)) ++different;
        ++frames;
        if (!video.ended) video.requestVideoFrameCallback(sample);
      };
      const done = new Promise((ok, fail) => {
        video.onended = ok;
        video.onerror = () => fail(Error(name + ' ' + video.error.message));
      });
      video.requestVideoFrameCallback(sample);
      await video.play();
      await done;
      report.push({ name, image: [image.naturalWidth, image.naturalHeight],
        video: [video.videoWidth, video.videoHeight], seconds: video.duration, frames, different, layout });
    }
    // Leave the original tab on screen, with its untouched poster in view.
    const name = 'original.' + shot;
    const media = await open(name);
    const ready = new Promise((ok, fail) => {
      media.video.oncanplay = ok;
      media.video.onerror = () => fail(Error(name + ' cannot reload poster'));
    });
    media.video.preload = 'auto';
    media.video.load();
    const poster = new Image();
    poster.src = media.video.poster;
    await Promise.all([poster.decode(), ready]);
    await settle();
    checkLayout(name, media, reference[shot]);
  } catch (e) { report.push({ error: String(e) }); }
  await fetch('/report', { method: 'POST', body: JSON.stringify(report) });
}

async function capture(browser, pages, dir, shot, reference) {
  const setup = '<script>window.chrome ||= {}; window.chrome.webview = {postMessage(){}};</script>';
  const tests = '<script>' + locateMedia + '\n' + checkLayout + '\n(' + testInPage + ')(' +
    JSON.stringify([...pages.keys()]) + ',' + JSON.stringify(reference).replaceAll('<', '\\u003c') +
    ',' + JSON.stringify(shot) + ');</script>';
  const html = app.replace('<head>', '<head>' + setup).replace('</body>', tests + '</body>');
  // A same-origin frame gives the actual editor two real viewport widths. The
  // pending image delays the outer load event until playback and checks finish.
  const host = '<!doctype html><body style="margin:0;overflow:hidden"><img hidden src="/wait">' +
    '<iframe style="display:block;border:0;width:100%;height:100vh" src="/app"></iframe></body>';
  let wait, results;
  const server = createServer((req, res) => {
    if (req.url === '/' || req.url === '/app') {
      res.writeHead(200, { 'Content-Type': 'text/html;charset=utf-8' });
      return res.end(req.url === '/' ? host : html);
    }
    if (req.url === '/wait') {
      wait = res;
      if (results) res.end();
      return;
    }
    if (req.url.startsWith('/file/') && pages.has(req.url.slice(6))) {
      res.writeHead(200, { 'Content-Type': 'text/plain;charset=utf-8' });
      return res.end(pages.get(req.url.slice(6)));
    }
    if (req.url === '/report' && req.method === 'POST') {
      let data = '';
      req.on('data', chunk => { if (data.length < 20000) data += chunk; });
      req.on('end', () => {
        results = data;
        res.end();
        wait?.end();
      });
      return;
    }
    res.writeHead(404).end();
  });
  await new Promise(ok => server.listen(0, '127.0.0.1', ok));
  try {
    const output = join(dir, shot + '.png');
    const viewport = shot === 'pptx' ? '1360,1030' : '1024,730';
    const child = spawn(browser, ['--headless=new', '--no-first-run', '--no-default-browser-check',
      '--force-device-scale-factor=1', '--window-size=' + viewport, '--user-data-dir=' + join(dir, shot + '-profile'),
      '--screenshot=' + output, 'http://127.0.0.1:' + server.address().port + '/'],
      { windowsHide: true, timeout: 100000, stdio: 'ignore' });
    const code = await new Promise((done, fail) => {
      child.once('error', fail);
      child.once('exit', done);
    });
    assert.equal(code, 0, 'headless browser did not complete');
    if (!results) throw Error('browser closed without reporting');
    const report = JSON.parse(results);
    for (const row of report) {
      if (row.error) throw Error(row.error);
      console.log(row.name, row.image.join('x'), row.seconds, 's', row.frames, 'frames,', row.different, 'changed', row.layout);
      assert.deepEqual(row.video, [640, 360]);
      assert.ok(Math.abs(row.seconds-3) < 0.05 && row.frames >= 2 && row.different >= 1);
    }
    assert.equal(report.length, pages.size);
    assert.ok(statSync(output).size > 0, 'Missing screenshot ' + output);
    console.log('Screenshot:', output);
  } finally {
    server.close();
    server.closeAllConnections();
  }
}

async function run(exe, browser) {
  const { before, after, dir } = roundtrip(exe);
  const reference = referenceLayout(input);
  for (const [other, shot] of [['docx', 'pptx'], ['pdf', 'xlsx']]) {
    const pages = new Map();
    for (const ext of [other, shot]) {
      const i = extensions.indexOf(ext);
      pages.set('original.' + ext, before[i]);
      pages.set('edited.' + ext, after[i]);
    }
    await capture(browser, pages, dir, shot, reference);
  }
}

if (process.argv.length < 4) throw Error('Usage: node tests/media/playback.cjs <oaiof-mcp> <edge-or-chrome>');
run(resolve(process.argv[2]), resolve(process.argv[3])).catch(e => { console.error(e); process.exitCode = 1; });
