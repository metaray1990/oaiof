const fs = require('node:fs');
const path = require('node:path');
const { finished } = require('node:stream/promises');
const PDFDocument = require('pdfkit');
const { generateMedia } = require('./scene.cjs');
const { docx, xlsx, pptx, olePackage, stamp, title } = require('./office.cjs');

async function createPDF({ cover, video }) {
  const date = new Date(stamp);
  const pdf = new PDFDocument({ size: 'A4', pdfVersion: '1.7', compress: false,
    info: { Title: title, Author: 'oaiof', CreationDate: date, ModDate: date } });
  const stream = fs.createWriteStream('media.pdf');
  const done = finished(stream);
  pdf.pipe(stream);
  pdf.font(path.resolve(__dirname, '../../assets/fonts/OaiofSans.ttf'));
  const text = (s, x, y, size, color = '#172E50') =>
    pdf.fillColor(color).fontSize(size).text(s, x, y, { lineBreak: false });
  text('OAIOF   /   MOTION STUDY    01', 52, 56, 10, '#AC492F');
  text(title, 52, 81, 34);
  text('太阳升起，飞鸟从远山前掠过。下图是短片的最后一帧。', 52, 146, 13);
  pdf.image(cover, 52, 193, { width: 490 });
  text('视频附件', 52, 508, 20);
  text('从 PDF 阅读器的附件面板中打开 clip.mp4。', 52, 555, 13);
  pdf.moveTo(52, 610).lineTo(542, 610).strokeColor('#BDCAD5').stroke();
  for (const [i, [label, value]] of [['编码', 'H.264'], ['分辨率', '640 × 360'], ['帧率', '24 fps'], ['时长', '3 秒']].entries()) {
    text(label, 52 + i * 125, 632, 11, '#AC492F');
    text(value, 52 + i * 125, 657, 16);
  }
  pdf.file(video, { name: 'clip.mp4', type: 'video/mp4', relationship: 'Supplement',
    description: 'Sunrise over a lake', creationDate: date, modifiedDate: date });
  pdf.end();
  await done;
}

async function main() {
  const dir = path.resolve(__dirname, '../../dist/media-examples');
  fs.mkdirSync(dir, { recursive: true });
  process.chdir(dir);
  const { cover, poster } = generateMedia();
  const video = fs.readFileSync('clip.mp4');
  const media = { cover, poster, video, ole: olePackage(video) };
  fs.writeFileSync('cover.png', cover);
  fs.writeFileSync('poster.png', poster);
  fs.writeFileSync('media.docx', docx(media));
  fs.writeFileSync('media.xlsx', xlsx(media));
  fs.writeFileSync('media.pptx', await pptx(media));
  await createPDF(media);
  console.log('Wrote original media and four fixtures to ' + dir);
}
main().catch(error => { console.error(error); process.exitCode = 1; });
