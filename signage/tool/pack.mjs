// 作品をまとめて、画面の storage の領域に書く形にする: node tool/pack.mjs <出す先.bin> [名前 …]   名前を省くと、あるもの全部
// 頭: "SVGS"、ページの数、全体の大きさ、ir_spec の版、構造体の大きさ 3 つ（u32 が 7 つ）。次にページの表（u32 が 4 つ: 場所、大きさ、出しておく ms、作品の番号）。次にページの中身（src/main.cpp の keep）
import fs from 'node:fs'; import path from 'node:path'; import { load, render } from './draw.mjs'
const ROOT = path.resolve(import.meta.dirname, '..'), [file, ...names] = process.argv.slice(2), all = names.length ? names : fs.readdirSync(path.join(ROOT, 'pieces')), table = [], parts = []; let sizes
for (const [i, n] of all.entries()) {
  const p = load(path.join(ROOT, 'pieces', n)), r = await render(p, [0])
  if (!r.info.ok) throw new Error(`${n}: ${r.info.why}`)
  sizes = r.info.sizes; let at = 0
  r.info.pages.forEach((g, k) => {
    const s = p.tool === 'robot_draw' ? p.seconds ?? 45 : p.tool === 'robot_slides' ? p.input.pages[k].seconds ?? 12 : 14   // 文書のページは、読む時間
    table.push([g.kept, Math.round(Math.min(120, Math.max(5, s)) * 1000), i]); parts.push(r.blob.subarray(at, at += g.kept))
  })
  console.log(n, r.info.pages.length, 'ページ', at, 'バイト')
}
const head = Buffer.alloc(28 + table.length * 16); let at = head.length
head.write('SVGS', 0, 'latin1'); head.writeUInt32LE(table.length, 4); sizes.forEach((x, i) => head.writeUInt32LE(x, 12 + i * 4))
table.forEach(([size, ms, i], k) => { [at, size, ms, i].forEach((x, j) => head.writeUInt32LE(x, 28 + k * 16 + j * 4)); at += size })
head.writeUInt32LE(at, 8); fs.writeFileSync(file, Buffer.concat([head, ...parts])); console.log(`${table.length} ページ、${at} バイト`)
