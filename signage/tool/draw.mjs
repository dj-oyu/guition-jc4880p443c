#!/usr/bin/env node
// 作品を、実機と同じコードで描いて確かめる
//   node tool/draw.mjs pieces/<名前>            全部のページを、時刻をずらした 6 コマの一覧にする → out/<名前>/p1.png …
//   node tool/draw.mjs pieces/<名前> --page 2 --at 3.5   1 ページの 1 瞬を、画面と同じ大きさで → out/<名前>/p2_3.5s.png
// pieces/<名前>/piece.json: {"title", "about", "tool": "robot_draw|robot_slides|robot_doc", "input": {道具の引数}}。svg は "@p1.svg" と書けば、隣のファイルから読む
import fs from 'node:fs'; import path from 'node:path'; import zlib from 'node:zlib'; import os from 'node:os'
import { WASI } from 'node:wasi'
import { lint, loadFont, missing, textSizes } from './lint.mjs'
const ROOT = path.resolve(import.meta.dirname, '..'), FONT = path.join(ROOT, 'bin/jp_sans.ttf'), W = 800, H = 480
loadFont(FONT)
export function png(w, h, rgb) {
  const t = new Uint32Array(256).map((_, n) => { for (let k = 0; k < 8; k++) n = n & 1 ? 0xEDB88320 ^ (n >>> 1) : n >>> 1; return n >>> 0 })
  const crc = b => { let c = ~0; for (const x of b) c = t[(c ^ x) & 255] ^ (c >>> 8); return ~c >>> 0 }
  const chunk = (n, d) => { const b = Buffer.alloc(d.length + 12); b.writeUInt32BE(d.length); b.write(n, 4, 'latin1'); d.copy(b, 8); b.writeUInt32BE(crc(b.subarray(4, d.length + 8)), d.length + 8); return b }
  const raw = Buffer.alloc((w * 3 + 1) * h); for (let y = 0; y < h; y++) rgb.copy(raw, y * (w * 3 + 1) + 1, y * w * 3, (y + 1) * w * 3)
  const hd = Buffer.alloc(13); hd.writeUInt32BE(w); hd.writeUInt32BE(h, 4); hd[8] = 8; hd[9] = 2
  return Buffer.concat([Buffer.from('\x89PNG\r\n\x1a\n', 'latin1'), chunk('IHDR', hd), chunk('IDAT', zlib.deflateSync(raw, { level: 6 })), chunk('IEND', Buffer.alloc(0))])
}
export function load(dir) {
  const piece = JSON.parse(fs.readFileSync(path.join(dir, 'piece.json'), 'utf8'))
  const walk = v => { if (Array.isArray(v)) v.forEach(walk); else if (v && typeof v === 'object') for (const k in v) { if (k === 'svg' && typeof v[k] === 'string' && v[k][0] === '@') v[k] = fs.readFileSync(path.join(dir, v[k].slice(1)), 'utf8'); else walk(v[k]) } }
  walk(piece); return piece
}
export async function render(piece, times) {
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), 'draw-')), kind = { robot_draw: 'draw', robot_slides: 'slides', robot_doc: 'doc' }[piece.tool]
  if (!kind) throw new Error('tool は robot_draw、robot_slides、robot_doc のどれか')
  if (kind === 'slides') for (const p of piece.input.pages ?? []) p.say ??= '。'   // 流すだけなので話さない
  fs.writeFileSync(path.join(tmp, 'in.json'), JSON.stringify(piece.input)); fs.copyFileSync(FONT, path.join(tmp, 'font.ttf'))
  const out = fs.openSync(path.join(tmp, 'log'), 'w+')
  const wasi = new WASI({ version: 'preview1', args: ['render', '/t/font.ttf', '/t/in.json', '/t/out.raw', kind, String(W), String(H), times.map(t => Math.round(t * 1000)).join(','), '/t/out.bin'], preopens: { '/t': tmp }, stdout: out, returnOnExit: true })
  try {
    const inst = await WebAssembly.instantiate(await WebAssembly.compile(fs.readFileSync(path.join(ROOT, 'bin/render.wasm'))), wasi.getImportObject())
    wasi.start(inst); fs.closeSync(out)
    const info = JSON.parse(fs.readFileSync(path.join(tmp, 'log'), 'utf8')), raw = info.ok ? fs.readFileSync(path.join(tmp, 'out.raw')) : null
    return { info, blob: info.ok ? fs.readFileSync(path.join(tmp, 'out.bin')) : null, frame: (p, i) => { const o = (p * times.length + i) * W * H * 2, f = Buffer.alloc(W * H * 3); for (let k = 0; k < W * H; k++) { const v = raw.readUInt16LE(o + k * 2); f[k * 3] = (v >> 11) * 255 / 31; f[k * 3 + 1] = (v >> 5 & 63) * 255 / 63; f[k * 3 + 2] = (v & 31) * 255 / 31 } return f } }
  } finally { fs.rmSync(tmp, { recursive: true, force: true }) }
}
const changed = (a, b) => { let n = 0; for (let i = 0; i < a.length; i += 3) if (Math.abs(a[i] - b[i]) + Math.abs(a[i + 1] - b[i + 1]) + Math.abs(a[i + 2] - b[i + 2]) > 24) n++; return n / (a.length / 3) }
export const svgs = p => p.tool === 'robot_draw' ? [p.input.svg] : p.tool === 'robot_slides' ? p.input.pages.map(x => x.svg) : (p.input.pictures ?? []).map(x => x.svg)
export async function report(dir, { write = true } = {}) {
  const piece = load(dir), T = [0, 0.7, 1.6, 3.1, 5.3, 8.9], name = path.basename(dir), outDir = path.join(ROOT, 'out', name), r = await render(piece, T), res = { name, tool: piece.tool, ok: r.info.ok, why: r.info.why, notes: [], pages: [] }
  svgs(piece).forEach((s, i) => { if (!s) return res.notes.push(`${i + 1} 枚目の svg がない`); for (const n of lint(s)) res.notes.push(`${i + 1} 枚目: ${n}`); if (s.length > 40000) res.notes.push(`${i + 1} 枚目: svg が ${s.length} 字で長すぎる（40000 字まで）`) })
  if (piece.tool === 'robot_doc') { const g = missing(piece.input.text); if (g.length) res.notes.push(`字形がない文字: ${g.join(' ')}`) }
  if (!res.ok) return res
  if (piece.tool !== 'robot_doc') res.small = svgs(piece).flatMap(textSizes).sort((a, b) => a.mm - b.mm)[0]
  if (write) { fs.rmSync(outDir, { recursive: true, force: true }); fs.mkdirSync(outDir, { recursive: true }) }
  r.info.pages.forEach((p, k) => {
    const f = T.map((_, i) => r.frame(k, i)), still = !p.tracks, sheetW = still ? W : 1200, sheetH = still ? H : 480, move = still ? 0 : Math.max(...f.slice(1).map((x, i) => changed(x, f[i])))
    if (p.dropped) res.notes.push(`${k + 1} ページ目: 動きが多すぎて、${p.dropped} 個が捨てられた（動く部品 64、動き 96、1 つの動きの値 12 まで）`)
    if (!p.ok) res.notes.push(`${k + 1} ページ目: 画面が受け付けない`)
    if (write) {
      let img = f[0]
      if (!still) { img = Buffer.alloc(sheetW * sheetH * 3, 40); f.forEach((x, i) => { const ox = i % 3 * 400, oy = (i / 3 | 0) * 240; for (let y = 0; y < 239; y++) for (let q = 0; q < 399; q++) for (let c = 0; c < 3; c++) { const o = (y * 2 * W + q * 2) * 3 + c; img[((oy + y) * sheetW + ox + q) * 3 + c] = (x[o] + x[o + 3] + x[o + W * 3] + x[o + W * 3 + 3]) >> 2 } }) }
      fs.writeFileSync(path.join(outDir, `p${k + 1}.png`), png(sheetW, sheetH, img))
    }
    res.pages.push({ file: `out/${name}/p${k + 1}.png`, ir: p.ir, nodes: p.nodes, tracks: p.tracks, ms: p.ms, move: +move.toFixed(4) })
  })
  return res
}
if (process.argv[1] && path.resolve(process.argv[1]) === path.resolve(import.meta.filename)) {
  const a = process.argv.slice(2), dir = a[0], opt = k => { const i = a.indexOf(k); return i < 0 ? null : +a[i + 1] }
  if (!dir) { console.log('使い方: node tool/draw.mjs pieces/<名前> [--page 1 --at 2.5]'); process.exit(2) }
  const r = await report(dir, { write: opt('--at') === null })   // 1 瞬だけ描くときは、ほかの絵を残す
  if (!r.ok) console.log('絵を断った: ' + r.why)
  else if (opt('--at') !== null) { const p = opt('--page') ?? 1, t = opt('--at'), s = await render(load(dir), [0, t]), f = path.join('out', r.name, `p${p}_${t}s.png`); fs.mkdirSync(path.join(ROOT, 'out', r.name), { recursive: true }); fs.writeFileSync(path.join(ROOT, f), png(W, H, s.frame(p - 1, 1))); console.log('描いた: ' + f) }
  else { console.log('画面に出した。'); for (const p of r.pages) console.log(p.tracks ? `${p.file}（0、0.7、1.6、3.1、5.3、8.9 秒の絵を左上から順に並べた）` : `${p.file}（止まった絵）`) }
  if (r.ok && r.small) console.log(`いちばん小さい字は、画面の上で高さ ${r.small.mm} mm（「${r.small.s.slice(0, 16)}」）`)
  if (r.ok) { const p = r.pages.reduce((a, b) => a.ir > b.ir ? a : b); console.log(`画面に送る量は ${(p.ir / 1024).toFixed(0)} KB（1 枚 64 KB まで）、動く部品 ${p.nodes}（64 まで）、動き ${p.tracks}（96 まで）`) }
  if (r.notes.length) console.log('書いたとおりに出ない所:\n- ' + r.notes.join('\n- '))
}
