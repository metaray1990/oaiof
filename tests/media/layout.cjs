// Reference geometry comes from the original OOXML, independently of the
// editor and MCP. All measurements below are in CSS pixels at 96 dpi.
const { readFileSync } = require('node:fs');
const { join } = require('node:path');
const { DOMParser } = require('@xmldom/xmldom');
const { unzipSync } = require('fflate');

function referenceLayout(input) {
  const parts = ext => unzipSync(readFileSync(join(input, 'media.' + ext)));
  const xml = (files, path) => new DOMParser().parseFromString(Buffer.from(files[path]).toString(), 'application/xml');
  const all = (node, tag) => Array.from(node.getElementsByTagNameNS('*', tag));
  const first = (node, tag) => all(node, tag)[0];
  const emu = (node, key) => Number(node.getAttribute(key)) / 9525;
  const size = node => [emu(node, 'cx'), emu(node, 'cy')];
  const ppt = parts('pptx');
  const slide = xml(ppt, 'ppt/slides/slide1.xml');
  function rect(node) {
    const xfrm = first(node, 'xfrm'), off = first(xfrm, 'off');
    return [emu(off, 'x'), emu(off, 'y'), ...size(first(xfrm, 'ext'))];
  }
  const pptx = {
    size: size(first(xml(ppt, 'ppt/presentation.xml'), 'sldSz')),
    text: all(slide, 'sp').map(shape => ({
      text: all(shape, 't').map(t => t.textContent).join(''),
      fontSize: Number(first(shape, 'rPr').getAttribute('sz')) * 96 / 7200,
      rect: rect(shape)
    }))
  };
  for (const picture of all(slide, 'pic')) {
    pptx[first(picture, 'videoFile') ? 'video' : 'image'] = rect(picture);
  }

  const xls = parts('xlsx');
  const sheet = xml(xls, 'xl/worksheets/sheet1.xml');
  const picture = first(xml(xls, 'xl/drawings/drawing1.xml'), 'oneCellAnchor');
  const origin = first(picture, 'from');
  const shape = first(xml(xls, 'xl/drawings/vmlDrawing1.vml'), 'shape');
  const [col, , row] = first(shape, 'Anchor').textContent.split(',').map(Number);
  const style = Object.fromEntries(shape.getAttribute('style').split(';').filter(Boolean).map(pair => pair.split(':')));
  const pt = value => parseFloat(value) * 96 / 72;
  const xlsx = {
    // The fixture specifies one width in whole character units for A:F.
    columnWidth: Number(first(sheet, 'col').getAttribute('width')) * 7,
    rows: all(sheet, 'row').map(r => ({
      height: pt(r.getAttribute('ht')),
      cells: all(r, 'c').map(cell => cell.textContent)
    })),
    image: { col: Number(first(origin, 'col').textContent), row: Number(first(origin, 'row').textContent),
      size: size(first(picture, 'ext')) },
    video: { col, row, size: [pt(style.width), pt(style.height)] }
  };
  return { pptx, xlsx };
}

// Sent to Edge as source. Check the rendered elements, not just their metadata.
function checkLayout(name, media, ref, sheetZoom = 1) {
  const { section, image, video } = media;
  const box = el => el.getBoundingClientRect();
  const root = box(section);
  const check = (ok, message) => { if (!ok) throw Error(name + ' ' + message); };
  const near = (actual, expected, label, tolerance = 2) => {
    check(Number.isFinite(actual) && Math.abs(actual - expected) <= tolerance,
      label + ' expected ' + expected.toFixed(2) + ', got ' + Number(actual).toFixed(2));
  };
  const text = value => value.replace(/\s+/g, '').replace('湖畔日出',
    name.startsWith('edited.') ? '清晨湖畔' : '湖畔日出');
  const panel = document.getElementById('mediaPanel');
  check(!panel?.getClientRects().length, 'unwanted side panel');
  for (const node of [image, video]) {
    const rect = box(node);
    check(rect.width > 0 && rect.height > 0 && getComputedStyle(node).visibility === 'visible',
      'invisible ' + node.localName);
    const hit = document.elementFromPoint(rect.left + rect.width / 2, rect.top + rect.height / 2);
    check(hit === node || node.contains(hit) || (node === image && hit && hit === node.closest('figure')),
      'obscured ' + node.localName);
  }
  function content(el, expected) {
    check(el && el.textContent.replace(/\s+/g, '') === text(expected), 'missing ' + expected);
    const range = document.createRange();
    range.selectNodeContents(el);
    const ink = box(range), bounds = box(el);
    check(ink.width > 0 && ink.height > 0 && ink.top < bounds.bottom && ink.bottom > bounds.top,
      'invisible text ' + expected);
    return ink;
  }
  if (name.endsWith('.pptx')) {
    check(section.hasAttribute('data-oaiof-slide-size'), 'missing slide size');
    const size = section.dataset.oaiofSlideSize.trim().split(/\s+/).map(Number);
    ref.size.forEach((value, i) => near(size[i], value, 'slide source size'));
    const scale = root.width / ref.size[0];
    near(root.height, ref.size[1] * scale, 'slide aspect ratio');
    function positioned(node, expected, label) {
      const bounds = box(node);
      const actual = [bounds.left - root.left, bounds.top - root.top, bounds.width, bounds.height];
      const meta = node.closest('[data-oaiof-rect]').dataset.oaiofRect.trim().split(/\s+/).map(Number);
      for (const [i, axis] of ['x', 'y', 'width', 'height'].entries()) {
        near(meta[i], expected[i], label + ' source ' + axis);
        near(actual[i], expected[i] * scale, label + ' rendered ' + axis);
      }
    }
    positioned(image, ref.image, 'image');
    positioned(video, ref.video, 'video');
    const blocks = [...section.querySelectorAll('[data-oaiof-rect]')];
    for (const item of ref.text) {
      const node = blocks.find(el => el.textContent.replace(/\s+/g, '') === text(item.text));
      const ink = content(node, item.text);
      positioned(node, item.rect, item.text);
      near(parseFloat(getComputedStyle(node).fontSize), item.fontSize, item.text + ' font size', 1);
      const bounds = box(node);
      check(ink.left >= bounds.left - 2 && ink.right <= bounds.right + 2, 'text overflow ' + item.text);
      check(ink.bottom <= box(image).top || ink.top >= box(image).bottom, 'text overlaps image ' + item.text);
    }
    return scale;
  }

  check(section.hasAttribute('data-oaiof-grid-size'), 'missing grid size');
  const rows = section.querySelector('table').rows;
  check(rows.length >= ref.rows.length, 'missing rows');
  for (const [r, row] of ref.rows.entries()) {
    near(box(rows[r]).height, row.height * sheetZoom, 'row ' + (r + 1) + ' height');
    row.cells.forEach((expected, col) => {
      near(box(rows[r].cells[col]).width, ref.columnWidth * sheetZoom, 'column ' + (col + 1) + ' width');
      if (expected) content(rows[r].cells[col], expected);
    });
  }
  for (const [key, node] of Object.entries({ image, video })) {
    const { col, row, size } = ref[key];
    const preceding = box(rows[row - 1].cells[col]);
    const actual = box(node);
    near(actual.left, preceding.left, key + ' column anchor');
    near(actual.top, preceding.bottom, key + ' row anchor', 3);
    near(actual.width, size[0] * sheetZoom, key + ' width');
    near(actual.height, size[1] * sheetZoom, key + ' height');
  }
  check(box(image).right < box(video).left, 'overlapping sheet media');
}

module.exports = { referenceLayout, checkLayout };
