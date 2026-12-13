const CFB = require('cfb');
const { zipSync, unzipSync } = require('fflate');
const PptxGenJS = require('pptxgenjs');

const xml = '<?xml version="1.0" encoding="UTF-8" standalone="yes"?>';
const ns = 'http://schemas.openxmlformats.org';
const rel = ns + '/officeDocument/2006/relationships';
const drawing = ns + '/drawingml/2006';
const workbook = ns + '/spreadsheetml/2006/main';
const vml = 'urn:schemas-microsoft-com:vml';
const office = 'urn:schemas-microsoft-com:office:office';
const picture = 'http://schemas.openxmlformats.org/drawingml/2006/picture';
const title = '湖畔日出';
const stamp = '2024-01-01T12:00:00Z';
const encode = s => Buffer.from(s, 'utf8');
function archive(parts) {
  const files = {};
  for (const [name, part] of Object.entries(parts)) {
    if (name.endsWith('/')) continue;
    files[name] = typeof part === 'string' ? encode(xml + part) : part;
  }
  return zipSync(files, { level: 6, mtime: new Date(2024, 0, 1, 12) });
}

function relationships(entries) {
  return `<Relationships xmlns="${ns}/package/2006/relationships">` +
    entries.map(([id, type, target]) =>
      `<Relationship Id="${id}" Type="${rel}/${type}" Target="${target}"/>`).join('') + '</Relationships>';
}

function types(overrides) {
  const defaults = { xml: 'application/xml', rels: 'application/vnd.openxmlformats-package.relationships+xml',
    png: 'image/png', bin: 'application/vnd.openxmlformats-officedocument.oleObject',
    vml: 'application/vnd.openxmlformats-officedocument.vmlDrawing' };
  return `<Types xmlns="${ns}/package/2006/content-types">` +
    Object.entries(defaults).map(([ext, type]) => `<Default Extension="${ext}" ContentType="${type}"/>`).join('') +
    Object.entries(overrides).map(([name, type]) =>
      `<Override PartName="/${name}" ContentType="application/vnd.openxmlformats-officedocument.${type}+xml"/>`).join('') + '</Types>';
}

// Standard Packager CLSID {0003000C-0000-0000-C000-000000000046} in CFB byte order.
// The native stream contains a filename and binary payload. No linked resource.
function olePackage(video) {
  const dword = n => { const b = Buffer.alloc(4); b.writeUInt32LE(n); return b; };
  const name = encode('clip.mp4\0');
  const body = Buffer.concat([Buffer.from([2, 0]), name, name, Buffer.from([0, 0, 3, 0]),
    dword(name.length), name, dword(video.length), video, Buffer.alloc(2)]);
  const container = CFB.utils.cfb_new({ CLSID: '0C00030000000000C000000000000046' });
  CFB.utils.cfb_add(container, '\x01Ole', Buffer.concat([dword(0x02000001), Buffer.alloc(16)]));
  CFB.utils.cfb_add(container, '\x01Ole10Native', Buffer.concat([dword(body.length), body]));
  return CFB.write(container, { type: 'buffer' });
}

const shapeType = `<v:shapetype id="_x0000_t75" coordsize="21600,21600" o:spt="75" o:preferrelative="t"
  path="m@4@5l@4@11@9@11@9@5xe" filled="f" stroked="f">
  <v:stroke joinstyle="miter"/><v:formulas>${['if lineDrawn pixelLineWidth 0', 'sum @0 1 0', 'sum 0 0 @1',
    'prod @2 1 2', 'prod @3 21600 pixelWidth', 'prod @3 21600 pixelHeight', 'sum @0 0 1',
    'prod @6 1 2', 'prod @7 21600 pixelWidth', 'sum @8 21600 0', 'prod @7 21600 pixelHeight',
    'sum @10 21600 0'].map(eqn => `<v:f eqn="${eqn}"/>`).join('')}</v:formulas>
  <v:path o:extrusionok="f" gradientshapeok="t" o:connecttype="rect"/>
  <o:lock v:ext="edit" aspectratio="t"/></v:shapetype>`;

function docx({ cover, poster, ole }) {
  const para = (text, size = 22, color = '223858', bold = false) => `<w:p><w:pPr><w:spacing w:after="140"/></w:pPr>
    <w:r><w:rPr><w:rFonts w:ascii="Arial" w:eastAsia="Microsoft YaHei"/>${bold ? '<w:b/>' : ''}
    <w:color w:val="${color}"/><w:sz w:val="${size}"/></w:rPr><w:t>${text}</w:t></w:r></w:p>`;
  return archive({
    '[Content_Types].xml': types({ 'word/document.xml': 'wordprocessingml.document.main' }),
    '_rels/.rels': relationships([['rId1', 'officeDocument', 'word/document.xml']]),
    'word/_rels/document.xml.rels': relationships([
      ['rId1', 'image', 'media/cover.png'], ['rId2', 'oleObject', 'embeddings/oleObject1.bin'],
      ['rId3', 'image', 'media/poster.png']]),
    'word/media/cover.png': cover, 'word/media/poster.png': poster, 'word/embeddings/oleObject1.bin': ole,
    'word/document.xml': `<w:document xmlns:w="${ns}/wordprocessingml/2006/main" xmlns:r="${rel}" xmlns:v="${vml}"
      xmlns:o="${office}" xmlns:wp="${drawing}/wordprocessingDrawing" xmlns:a="${drawing}/main" xmlns:pic="${picture}">
      <w:body>
      ${para('OAIOF   /   MOTION STUDY    01', 20, 'AC492F', true)}
      ${para(title, 48, '172E50', true)}
      ${para('太阳升起，飞鸟从远山前掠过。下图是短片的最后一帧。')}
      <w:p><w:r><w:drawing><wp:inline><wp:extent cx="5486400" cy="3086100"/>
        <wp:docPr id="1" name="日出静帧" descr="湖面上的太阳和飞鸟"/>
        <a:graphic><a:graphicData uri="${picture}"><pic:pic>
          <pic:nvPicPr><pic:cNvPr id="1" name="cover.png"/><pic:cNvPicPr/></pic:nvPicPr>
          <pic:blipFill><a:blip r:embed="rId1"/><a:stretch><a:fillRect/></a:stretch></pic:blipFill>
          <pic:spPr><a:xfrm><a:off x="0" y="0"/><a:ext cx="5486400" cy="3086100"/></a:xfrm>
          <a:prstGeom prst="rect"><a:avLst/></a:prstGeom></pic:spPr>
        </pic:pic></a:graphicData></a:graphic></wp:inline></w:drawing></w:r></w:p>
      ${para('视频附件', 30, '172E50', true)}
      ${para('clip.mp4    /    H.264    /    640 × 360    /    24 fps    /    3 秒')}
      <w:p><w:r><w:object w:dxaOrig="3520" w:dyaOrig="1980">
        ${shapeType}<v:shape id="_x0000_i1025" type="#_x0000_t75" style="width:176pt;height:99pt" o:ole="">
          <v:imagedata r:id="rId3" o:title="clip.mp4"/>
        </v:shape>
        <o:OLEObject Type="Embed" ProgID="Package" ShapeID="_x0000_i1025"
          DrawAspect="Icon" ObjectID="_1840000001" r:id="rId2"/>
      </w:object></w:r></w:p>
      ${para('视频以 OLE Package 附件嵌入。上方小图为附件预览。', 19, '4B607C')}
      <w:sectPr><w:pgSz w:w="11906" w:h="16838"/><w:pgMar w:top="1200" w:right="1440"
        w:bottom="1200" w:left="1440" w:header="600" w:footer="600" w:gutter="0"/></w:sectPr>
      </w:body></w:document>`
  });
}

function xlsx({ cover, poster, ole }) {
  const row = (i, texts, style) => `<row r="${i}" ht="26" customHeight="1">` +
    texts.map((s, c) => `<c r="${String.fromCharCode(65+c)}${i}" t="inlineStr" s="${style}"><is><t>${s}</t></is></c>`).join('') + '</row>';
  const font = (size, color, bold) => `<font>${bold ? '<b/>' : ''}<sz val="${size}"/><color rgb="FF${color}"/><name val="Microsoft YaHei"/></font>`;
  return archive({
    '[Content_Types].xml': types({ 'xl/workbook.xml': 'spreadsheetml.sheet.main', 'xl/styles.xml': 'spreadsheetml.styles',
      'xl/worksheets/sheet1.xml': 'spreadsheetml.worksheet', 'xl/drawings/drawing1.xml': 'drawing' }),
    '_rels/.rels': relationships([['rId1', 'officeDocument', 'xl/workbook.xml']]),
    'xl/workbook.xml': `<workbook xmlns="${workbook}" xmlns:r="${rel}"><sheets>
      <sheet name="媒体清单" sheetId="1" r:id="rId1"/></sheets></workbook>`,
    'xl/_rels/workbook.xml.rels': relationships([
      ['rId1', 'worksheet', 'worksheets/sheet1.xml'], ['rId2', 'styles', 'styles.xml']]),
    'xl/styles.xml': `<styleSheet xmlns="${workbook}">
      <fonts count="3">${font(11,'243D59',false)}${font(16,'172E50',true)}${font(11,'AC492F',true)}</fonts>
      <fills count="2"><fill><patternFill patternType="none"/></fill><fill><patternFill patternType="gray125"/></fill></fills>
      <borders count="1"><border><left/><right/><top/><bottom/><diagonal/></border></borders>
      <cellStyleXfs count="1"><xf numFmtId="0" fontId="0" fillId="0" borderId="0"/></cellStyleXfs>
      <cellXfs count="3">${[0,1,2].map(i => `<xf numFmtId="0" fontId="${i}" fillId="0" borderId="0" xfId="0" applyFont="1"/>`).join('')}</cellXfs>
      <cellStyles count="1"><cellStyle name="Normal" xfId="0" builtinId="0"/></cellStyles></styleSheet>`,
    'xl/worksheets/sheet1.xml': `<worksheet xmlns="${workbook}" xmlns:r="${rel}">
      <dimension ref="A1:F5"/><sheetViews><sheetView showGridLines="0" workbookViewId="0"/></sheetViews>
      <sheetFormatPr defaultRowHeight="15"/><cols><col min="1" max="6" width="18" customWidth="1"/></cols>
      <sheetData>
        ${row(1, [title], 1)}
        ${row(2, ['文件','类型','画面尺寸','帧率','时长','嵌入方式'], 2)}
        ${row(3, ['cover.png','静帧','640 × 360','—','—','图片'], 0)}
        ${row(4, ['clip.mp4','短片','640 × 360','24 fps','3 秒','OLE Package'], 0)}
        ${row(5, ['静帧','','','视频附件'], 2)}
      </sheetData>
      <drawing r:id="rId1"/><legacyDrawing r:id="rId2"/>
      <oleObjects><oleObject progId="Package" dvAspect="DVASPECT_ICON" shapeId="1025" r:id="rId3"/></oleObjects>
    </worksheet>`,
    'xl/worksheets/_rels/sheet1.xml.rels': relationships([
      ['rId1', 'drawing', '../drawings/drawing1.xml'], ['rId2', 'vmlDrawing', '../drawings/vmlDrawing1.vml'],
      ['rId3', 'oleObject', '../embeddings/oleObject1.bin']]),
    'xl/drawings/drawing1.xml': `<xdr:wsDr xmlns:xdr="${drawing}/spreadsheetDrawing" xmlns:a="${drawing}/main" xmlns:r="${rel}">
      <xdr:oneCellAnchor>
       <xdr:from><xdr:col>0</xdr:col><xdr:colOff>0</xdr:colOff><xdr:row>5</xdr:row><xdr:rowOff>0</xdr:rowOff></xdr:from>
       <xdr:ext cx="3352800" cy="1885950"/><xdr:pic>
        <xdr:nvPicPr><xdr:cNvPr id="2" name="cover.png" descr="湖面日出"/><xdr:cNvPicPr/></xdr:nvPicPr>
        <xdr:blipFill><a:blip r:embed="rId1"/><a:stretch><a:fillRect/></a:stretch></xdr:blipFill>
        <xdr:spPr><a:xfrm><a:off x="0" y="0"/><a:ext cx="3352800" cy="1885950"/></a:xfrm>
          <a:prstGeom prst="rect"><a:avLst/></a:prstGeom></xdr:spPr></xdr:pic>
       <xdr:clientData/>
      </xdr:oneCellAnchor></xdr:wsDr>`,
    'xl/drawings/_rels/drawing1.xml.rels': relationships([['rId1', 'image', '../media/cover.png']]),
    'xl/drawings/vmlDrawing1.vml': `<xml xmlns:v="${vml}" xmlns:o="${office}" xmlns:x="urn:schemas-microsoft-com:office:excel">
      <o:shapelayout v:ext="edit"><o:idmap v:ext="edit" data="1"/></o:shapelayout>
      ${shapeType}
      <v:shape id="_x0000_s1025" type="#_x0000_t75" style="position:absolute;margin-left:285pt;margin-top:130pt;width:264pt;height:148.5pt;z-index:1" o:ole="">
        <v:imagedata o:relid="rId1" o:title="clip.mp4"/>
        <x:ClientData ObjectType="Pict"><x:MoveWithCells/><x:Anchor>3, 0, 5, 0, 5, 100, 14, 18</x:Anchor>
          <x:AutoFill>False</x:AutoFill><x:Pict/></x:ClientData>
      </v:shape></xml>`,
    'xl/drawings/_rels/vmlDrawing1.vml.rels': relationships([['rId1', 'image', '../media/poster.png']]),
    'xl/media/cover.png': cover, 'xl/media/poster.png': poster, 'xl/embeddings/oleObject1.bin': ole
  });
}

async function pptx({ cover, video, poster }) {
  const ppt = new PptxGenJS();
  ppt.layout = 'LAYOUT_WIDE';
  ppt.author = 'oaiof';
  ppt.title = title;
  const slide = ppt.addSlide();
  slide.background = { color: 'F8F6F0' };
  const text = (s, x, y, w, size, color = '1A3555', bold = false) =>
    slide.addText(s, { x, y, w, h: size / 52, margin: 0, fontFace: 'Microsoft YaHei',
      fontSize: size, bold, color, lang: 'zh-CN', align: 'left' });
  const dataURL = (mime, data) => 'data:' + mime + ';base64,' + data.toString('base64');
  text(title, .6, .64, 10, 36, '172E50', true);
  slide.addImage({ data: dataURL('image/png', cover), x: .6, y: 2.05, w: 5.9, h: 3.31875,
    altText: '湖面上的太阳和飞鸟', objectName: 'cover.png' });
  slide.addMedia({ type: 'video', data: dataURL('video/mp4', video), cover: dataURL('image/png', poster),
    x: 6.83, y: 2.05, w: 5.9, h: 3.31875, objectName: 'clip.mp4' });
  text('OAIOF   /   MOTION STUDY    01', .61, .32, 10, 10, 'AC492F', true);
  text('静帧    /    cover.png', .6, 1.58, 5.9, 15, '172E50', true);
  text('内嵌视频    /    clip.mp4', 6.83, 1.58, 5.9, 15, '172E50', true);
  text('太阳升起，飞鸟从远山前掠过。左图取自短片的最后一帧。', .6, 5.72, 12.2, 18);
  text('H.264     /     640 × 360     /     24 fps     /     3 秒', .6, 6.42, 12.2, 14, 'AC492F');
  const parts = unzipSync(await ppt.write({ outputType: 'nodebuffer' }));
  const change = (key, fn) => { parts[key] = encode(fn(Buffer.from(parts[key]).toString('utf8'))); };
  const rels = 'ppt/slides/_rels/slide1.xml.rels';
  for (const [generated, stable] of [
    ['image-1-1.png', 'cover.png'], ['media-1-2.mp4', 'clip.mp4'], ['image-1-4.png', 'poster.png']
  ]) {
    if (!parts['ppt/media/' + generated]) throw Error('Missing PPTX part ' + generated);
    parts['ppt/media/' + stable] = parts['ppt/media/' + generated];
    delete parts['ppt/media/' + generated];
    change(rels, str => str.replaceAll(generated, stable));
  }
  change('docProps/core.xml', s => s.replace(/\d{4}-\d\d-\d\dT\d\d:\d\d:\d\dZ/g, stamp));
  return archive(parts);
}

module.exports = { docx, xlsx, pptx, olePackage, stamp, title };
