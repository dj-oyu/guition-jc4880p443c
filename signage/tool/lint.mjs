// 書いた SVG の中の「画面には出ない書き方」を探し、道具の結果に書く文にする。違いは Edge の表示と比べて確かめたもの
import fs from 'node:fs'
const TAGS = new Set('svg g defs symbol use rect circle ellipse line polyline polygon path text tspan linearGradient radialGradient stop clipPath mask marker animate animateTransform animateMotion set mpath title desc a metadata style filter feGaussianBlur feOffset feDropShadow feFlood feMerge feMergeNode feTurbulence feDisplacementMap feColorMatrix feComponentTransfer feFuncA feComposite feBlend'.split(' '))
const MOVES = new Set('x y cx cy r width height fill stroke stroke-width opacity fill-opacity stroke-opacity visibility display d points x1 y1 x2 y2 rx ry stroke-dashoffset'.split(' ')), FX_MOVES = new Set('stdDeviation dx dy scale baseFrequency seed'.split(' '))
const IGNORED = ['transform-box', 'vector-effect', 'mix-blend-mode', 'paint-order', 'font-family', 'font-weight', 'writing-mode', 'textLength', 'clipPathUnits']
let glyphs, widths
export function loadFont(path) {   // cmap format 4
  const b = fs.readFileSync(path), n = b.readUInt16BE(4), table = {}; widths = new Map()
  for (let i = 0; i < n; i++) table[b.toString('latin1', 12 + i * 16, 16 + i * 16)] = b.readUInt32BE(20 + i * 16)
  const at = table.cmap, em = b.readUInt16BE(table.head + 18), long = b.readUInt16BE(table.hhea + 34)
  glyphs = new Set([0x2212, 0x2013, 0x2014, 0x2022, 0xFF5E, 0x2264, 0x2265])   // 道具が、あるものに替える字
  for (let i = 0, k = b.readUInt16BE(at + 2); i < k; i++) {
    const t = at + b.readUInt32BE(at + 8 + i * 8); if (b.readUInt16BE(t) !== 4) continue
    const s = b.readUInt16BE(t + 6) / 2
    for (let j = 0; j < s; j++) {
      const end = b.readUInt16BE(t + 14 + j * 2), st = b.readUInt16BE(t + 16 + s * 2 + j * 2), d = b.readUInt16BE(t + 16 + s * 4 + j * 2), rp = t + 16 + s * 6 + j * 2, r = b.readUInt16BE(rp)
      for (let c = st; c <= end && c < 0xFFFF; c++) { let g = r ? b.readUInt16BE(rp + r + (c - st) * 2) : c; if (r && !g) continue; g = (g + d) & 0xFFFF; if (g) { glyphs.add(c); widths.set(c, b.readUInt16BE(table.hmtx + Math.min(g, long - 1) * 4) / em) } }
    }
  }
}
export function missing(s) { return [...new Set([...s.replace(/\s/g, '')])].filter(c => !glyphs.has(c.codePointAt(0))) }
const plain = t => t.replace(/&lt;/g, '<').replace(/&gt;/g, '>').replace(/&amp;/g, '&').replace(/&#x([\da-f]+);/gi, (_, h) => String.fromCodePoint(parseInt(h, 16))).replace(/&#(\d+);/g, (_, h) => String.fromCodePoint(+h)).replace(/\s+/g, ' ')
const attrs = body => { const a = Object.fromEntries([...body.matchAll(/([\w:-]+)\s*=\s*(?:"([^"]*)"|'([^']*)')/g)].map(q => [q[1], q[2] ?? q[3]])); for (const part of (a.style ?? '').split(';')) { const i = part.indexOf(':'); if (i > 0) a[part.slice(0, i).trim()] ??= part.slice(i + 1).trim() } return a }
// 字の行が画面からはみ出す所と、重なる所。動く字、回った字、折り返す字は測らない
function lines(x) {
  const box = (/<svg[^>]*viewBox\s*=\s*["']([^"']+)/.exec(x)?.[1] ?? '0 0 800 480').trim().split(/[\s,]+/).map(Number), out = [], stack = []; let cur = null
  const end = () => { if (cur?.s.trim()) { const s = plain(cur.s).trim(), w = [...s].reduce((q, c) => q + (widths.get(c.codePointAt(0)) ?? 1), 0) * cur.size, x0 = cur.x - (cur.anchor === 'middle' ? w / 2 : cur.anchor === 'end' ? w : 0); out.push({ s, x0, x1: x0 + w, y0: cur.y - cur.size * 0.8, y1: cur.y + cur.size * 0.1, size: cur.size, skip: cur.skip }) } cur = null }
  for (const m of x.matchAll(/<(\/?)([\w:]+)((?:[^>"']|"[^"]*"|'[^']*')*?)(\/?)>|([^<]+)/g)) {
    if (m[5]) { if (cur) cur.s += m[5]; continue }
    const [, close, tag, body, self] = m, up = stack.at(-1) ?? { x: 0, y: 0, dx: 0, dy: 0, k: 1, size: 16, anchor: 'start', skip: false }
    if (close) { if (tag === 'text') end(); if (tag === 'tspan' && cur) { const s = stack.at(-2); if (s && cur.own) end() } stack.pop(); continue }
    const a = attrs(body), e = { ...up, tag, from: out.length }, t = a.transform
    // 動くのは、アニメーションを直接持つ部品と、その中の字だけ。先に書いた兄弟の字にもさかのぼる
    if (/^(animate\w*|set)$/.test(tag) && a.attributeName !== 'fill') { const p = stack.at(-1); if (p) { p.skip = true; for (const l of out.slice(p.from)) l.skip = true } if (cur) cur.skip = true }
    if (/^(defs|symbol|mask|clipPath|marker)$/.test(tag)) e.skip = true
    if (t) { const r = /^\s*translate\(\s*([-\d.]+)(?:[\s,]+([-\d.]+))?\s*\)\s*$/.exec(t); if (r) { e.dx += +r[1] * e.k; e.dy += +(r[2] ?? 0) * e.k } else e.skip = true }
    if (a['inline-size']) e.skip = true
    if (parseFloat(a.opacity ?? 1) === 0) e.skip = true
    if (a['font-size']) e.size = parseFloat(a['font-size']); if (a['text-anchor']) e.anchor = a['text-anchor']
    if (tag === 'text' || tag === 'tspan') {
      const moved = a.x !== undefined || a.y !== undefined || a.dy !== undefined
      if (tag === 'text') { e.x = parseFloat(a.x ?? 0); e.y = parseFloat(a.y ?? 0) } else if (moved) { if (a.x !== undefined) e.x = parseFloat(a.x); if (a.y !== undefined) e.y = parseFloat(a.y); if (a.dy) { const p = stack.at(-1); e.y = (p.last ?? p.y) + parseFloat(a.dy); p.last = e.y } }
      if (tag === 'text' || moved) { if (tag === 'tspan') end(); cur = { x: e.x + e.dx, y: e.y + e.dy, size: e.size, anchor: e.anchor, s: '', skip: e.skip, own: tag === 'tspan' } }
    }
    if (!self) stack.push(e)
  }
  return { box, all: out, out: out.filter(l => !l.skip) }
}
// 字ごとの、画面の上での高さ（横 800 が 94 mm）。
export const textSizes = svg => { const { box, all: out } = lines(svg.replace(/<!--[\s\S]*?-->/g, '')); return out.map(l => ({ s: l.s, mm: +(l.size * Math.min(800 / box[2], 480 / box[3]) * 94 / 800).toFixed(1) })) }
// path の d の数字が足りない所。描く側は、そこから先を黙って捨てたり、別の形にしたりする
const NEED = { m: 2, l: 2, h: 1, v: 1, c: 6, s: 4, q: 4, t: 2, a: 7, z: 0 }, NUM = /^[\s,]*([-+]?(?:\d+\.?\d*|\.\d+)(?:e[-+]?\d+)?)/i, FLAG = /^[\s,]*([01])/
function pathError(d) {
  for (const [whole, c, rest] of d.matchAll(/([a-df-z])([^a-df-z]*)/gi)) {
    const need = NEED[c.toLowerCase()]; let r = rest, n = 0
    if (need === undefined) return `path の d に読めない命令 ${c} がある`
    while (r.trim().replace(/^,/, '')) { const k = n % 7, m = (c.toLowerCase() === 'a' && (k === 3 || k === 4) ? FLAG : NUM).exec(r); if (!m) break; r = r.slice(m[0].length); n++ }
    if (r.trim() || (need ? !n || n % need : n)) return `path の d の「${whole.trim().slice(0, 40)}」は、数字の数か並びが合わない（${c} は ${need} 個ずつ${c.toLowerCase() === 'a' ? '。rx ry 傾き 大きい弧 向き x y' : ''}）`
  }
}
export function lint(svg) {
  const out = new Set(), x = svg.replace(/<!--[\s\S]*?-->/g, ''), ids = new Set([...x.matchAll(/\sid\s*=\s*["']([^"']+)/g)].map(m => m[1]))
  for (const n of ['deep', 'fade', 'fade1', 'fade2', 'fade3', 'fade4']) ids.add(n)
  let depth = 0, stack = []
  for (const m of x.matchAll(/<(\/?)([\w:]+)((?:[^>"']|"[^"]*"|'[^']*')*?)(\/?)>/g)) {
    const [whole, close, tag, body, self] = m
    if (close) { const i = stack.lastIndexOf(tag); if (i < 0) out.add(`</${tag}> に対応する開始タグがない`); else { stack.length = i } continue }
    if (!TAGS.has(tag)) out.add(`${tag} は描かれない`)
    const a = Object.fromEntries([...body.matchAll(/([\w:-]+)\s*=\s*(?:"([^"]*)"|'([^']*)')/g)].map(q => [q[1], q[2] ?? q[3]]))
    for (const part of (a.style ?? '').split(';')) { const i = part.indexOf(':'); if (i > 0) a[part.slice(0, i).trim() + (part.slice(0, i).trim() === 'transform' || part.slice(0, i).trim() === 'animation' ? '(style)' : '')] ??= part.slice(i + 1).trim() }
    for (const k of IGNORED) if (k in a) out.add(`${k} は無視される`)
    if ('animation(style)' in a) out.add('CSS の animation は動かない')
    if (tag === 'path' && a.d) { const e = pathError(a.d); if (e) out.add(e) }
    for (const v of Object.values(a)) for (const u of v.matchAll(/url\(\s*#([^)\s]+)/g)) if (!ids.has(u[1])) out.add(`#${u[1]} がない`)
    const href = a.href ?? a['xlink:href']; if (href?.startsWith('#') && !ids.has(href.slice(1))) out.add(`${href} がない`)
    if (/^(animate|set|animateTransform|animateMotion)$/.test(tag)) {
      const name = a.attributeName, up = stack.at(-1)
      if (/^(animate|set)$/.test(tag) && !(MOVES.has(name) || /^fe[A-Z]/.test(up ?? '') && FX_MOVES.has(name))) out.add(`${name} のアニメーションは動かない`)
      if (/Gradient$|^stop$/.test(up ?? '') || name === 'gradientTransform') out.add('グラデーションのアニメーションは動かない')
      if (up === 'rect' && /^r[xy]$/.test(name)) out.add('rect の角の丸みのアニメーションは動かない')
      const count = v => v.split(';').filter(q => q.trim()).length
      if (a.keyTimes && a.values && count(a.keyTimes) !== count(a.values)) out.add(`keyTimes が ${count(a.keyTimes)} 個で values が ${count(a.values)} 個。同じ数でないと、標準では動かない（${tag} ${name ?? ''} values="${a.values.slice(0, 30)}"）`)
      if (tag === 'animateMotion' && !a.path && !a.values && !a.to && !a.by && !(self ? '' : x.slice(m.index, x.indexOf('</animateMotion', m.index))).includes('<mpath')) out.add(`animateMotion に道筋がない（path="…" に書く${a.d ? '。d は path 要素の属性' : ''}）`)
      if (tag === 'set' && !a.dur && a.repeatCount) out.add('set は dur がないとくり返さない（repeatCount が効かず、1 回だけになる）')
      if (!a.dur && tag !== 'set') out.add(`${tag} に dur がない`)
    }
    if (!self) stack.push(tag)
  }
  if (stack.length) out.add(`閉じていないタグ: ${stack.join(' ')}`)
  if (!/<svg[^>]*viewBox/.test(x)) out.add('svg に viewBox がない')
  const { box: [bx, by, bw, bh], out: t } = lines(x)
  for (const l of t) if (l.x0 < bx - 1 || l.x1 > bx + bw + 1 || l.y0 < by - 1 || l.y1 > by + bh + 1) out.add(`字が画面からはみ出す: 「${l.s.slice(0, 16)}」（横 ${Math.round(l.x0)}〜${Math.round(l.x1)}）`)
  t.forEach((l, i) => { for (const o of t.slice(i + 1)) { const w = Math.min(l.x1, o.x1) - Math.max(l.x0, o.x0), h = Math.min(l.y1, o.y1) - Math.max(l.y0, o.y0); if (w > 2 && h > 0.25 * Math.min(l.y1 - l.y0, o.y1 - o.y0) && l.s !== o.s) out.add(`字が重なる: 「${l.s.slice(0, 12)}」と「${o.s.slice(0, 12)}」`) } })
  const gone = missing([...x.matchAll(/>([^<]+)</g)].map(m => m[1]).join('').replace(/&#x?\w+;|&\w+;/g, ''))
  if (gone.length) out.add(`字形がない文字: ${gone.join(' ')}`)
  return [...out]
}
