// A procedurally drawn sunrise. Every frame uses the same camera and geometry.
const { Resvg } = require('@resvg/resvg-js');
const { spawnSync } = require('node:child_process');

const width = 640, height = 360, fps = 24, duration = 3;
function frame(t) {
  const time = t * Math.PI * 2;
  const y = 220 - 110 * t;
  const ribbons = Array.from({ length: 25 }, (_, i) => {
    const x = 402 + 12 * Math.sin(i * 4 + time);
    const w = (65 - i * 1.7) * (1 + .3 * Math.cos(i * 8 - time));
    return `<path d="M${x-w} ${226+i*5.4}h${2*w}" stroke="#ffedba"
      stroke-width="${1 + (i % 3)}" stroke-linecap="round" opacity="${(25-i)/36}"/>`;
  }).join('');
  const birds = [0, 1, 2].map(i => {
    const wing = 7 * Math.sin(time * 2 + i);
    return `<path transform="translate(${104 + 147*t + i*32} ${90 + 6*Math.sin(time+i) - i*10})"
      d="M-10 ${wing}Q-3 -4 0 2Q3 -4 10 ${wing}" stroke="#273954" stroke-width="2" fill="none"/>`;
  }).join('');
  const svg = `<svg xmlns="http://www.w3.org/2000/svg" width="640" height="360">
  <defs>
    <linearGradient id="sky" x2="0" y2="1">
      <stop stop-color="#263b69"/><stop offset=".65" stop-color="#f38b73"/><stop offset="1" stop-color="#ffdb9a"/>
    </linearGradient>
    <linearGradient id="lake" x2="0" y2="1">
      <stop stop-color="#e89076"/><stop offset=".75" stop-color="#425480"/><stop offset="1" stop-color="#203859"/>
    </linearGradient>
  </defs>
  <path fill="url(#sky)" d="M0 0H640V224H0Z"/>
  <circle cx="402" cy="${y}" r="64" fill="#ffdb99" opacity=".24"/>
  <circle cx="402" cy="${y}" r="47" fill="#ffeab3"/>
  ${birds}
  <path fill="#96617b" d="M0 155L64 130L107 149L170 92L215 146L244 133L313 192L344 176L409 216L512 139L542 158L640 91V224H0Z"/>
  <path fill="#57486a" d="M0 102L76 164L104 144L187 195L227 172L312 219L420 221L558 168L640 123V224H0Z"/>
  <path fill="url(#lake)" d="M0 224H640V360H0Z"/>
  ${ribbons}
  <path fill="#273553" d="M0 163Q87 186 130 216L258 234L0 245ZM640 177L507 235L640 238Z"/>
  <path fill="#162943" d="M0 273L63 289L119 313L261 344L310 360H0ZM640 292L529 324L483 351L450 360H640Z"/>
  </svg>`;
  return new Resvg(svg, { font: { loadSystemFonts: false } }).render();
}

function generateMedia() {
  const frames = Array.from({ length: fps * duration }, (_, i) => frame(i / (fps * duration - 1)).pixels);
  const args = ['-loglevel', 'error', '-f', 'rawvideo', '-pix_fmt', 'rgba', '-s', width + 'x' + height,
    '-r', String(fps), '-i', 'pipe:0', '-an', '-c:v', 'libx264', '-profile:v', 'baseline', '-pix_fmt', 'yuv420p',
    '-crf', '20', '-threads', '1', '-movflags', '+faststart', '-y', 'clip.mp4'];
  const run = spawnSync(process.env.FFMPEG || 'ffmpeg', args, { input: Buffer.concat(frames) });
  if (run.error) throw run.error;
  if (run.status) throw Error(String(run.stderr));
  return { cover: frame(1).asPng(), poster: frame(.42).asPng() };
}

module.exports = { generateMedia, width, height, fps, duration };
