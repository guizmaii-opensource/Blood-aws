#!/usr/bin/env node
// Draws docs/public/social.png, the picture a link to the website is shown with.
//
//     node docs/scripts/card.mjs
//
// The picture is docs/assets/social-card.html at 1200 by 630 pixels, with three numbers of
// docs/data/coverage.json written into it: the services and the operations that are
// generated, and the protocols they speak. It is checked in, because it takes a browser to
// draw it and the build of the site has none.
//
// So that it cannot fall behind, the picture says what it was drawn from, in a line of text
// inside the file, and docs/scripts/pages.mjs refuses to build a site whose picture was
// drawn from other numbers or from another page (`cardProblem` below). When it does, run
// this script and check the picture in.
//
// Drawing needs `npm ci` in docs/, for the font, and Playwright with its Chromium:
// `npm install --global playwright`, then `npx playwright install chromium`.
import { createHash } from 'node:crypto'
import { readFileSync, writeFileSync } from 'node:fs'
import { createRequire } from 'node:module'
import { join, resolve } from 'node:path'
import { fileURLToPath, pathToFileURL } from 'node:url'
import { DOCS } from './lib/repo.mjs'

const PAGE = join(DOCS, 'assets/social-card.html')
const PICTURE = join(DOCS, 'public/social.png')
const COVERAGE = join(DOCS, 'data/coverage.json')
const WIDTH = 1200
const HEIGHT = 630
/** The name of the line of text, in the picture, that says what it was drawn from. */
const KEYWORD = 'blood-aws'

/** The numbers the picture shows, written as it shows them. The landing page counts the same. */
function facts() {
  const coverage = JSON.parse(readFileSync(COVERAGE, 'utf8'))
  const number = (n) => n.toLocaleString('en-US')
  return {
    services: number(coverage.totals.generated_services),
    operations: number(coverage.totals.generated_operations),
    protocols: number(coverage.protocols.filter((p) => p.generated_services > 0).length),
  }
}

/** What a picture drawn now would say it was drawn from: the numbers, and the page as it is. */
function stamp() {
  const shown = facts()
  // A checkout may have turned the ends of the page's lines into Windows' own.
  const page = createHash('sha256').update(readFileSync(PAGE, 'utf8').replaceAll('\r\n', '\n')).digest('hex')
  return `services=${shown.services} operations=${shown.operations} protocols=${shown.protocols} page=${page}`
}

// A PNG file is eight bytes, then chunks: a length, four letters, that many bytes, a checksum
// of the letters and the bytes. A `tEXt` chunk holds a keyword, a zero byte and a text.

const CRC = Array.from({ length: 256 }, (_, n) => {
  let c = n
  for (let k = 0; k < 8; k++) c = c & 1 ? 0xedb88320 ^ (c >>> 1) : c >>> 1
  return c >>> 0
})

function crc32(bytes) {
  let c = 0xffffffff
  for (const byte of bytes) c = CRC[(c ^ byte) & 0xff] ^ (c >>> 8)
  return (c ^ 0xffffffff) >>> 0
}

function chunks(png) {
  const found = []
  for (let at = 8; at + 12 <= png.length; ) {
    const length = png.readUInt32BE(at)
    found.push({ type: png.toString('latin1', at + 4, at + 8), data: png.subarray(at + 8, at + 8 + length), at, end: at + 12 + length })
    at += 12 + length
  }
  return found
}

/** The text a picture carries under the keyword, or null. */
function stampOf(png) {
  for (const chunk of chunks(png)) {
    if (chunk.type !== 'tEXt') continue
    const zero = chunk.data.indexOf(0)
    if (zero > 0 && chunk.data.toString('latin1', 0, zero) === KEYWORD) return chunk.data.toString('latin1', zero + 1)
  }
  return null
}

/** The picture with the text under the keyword, right behind its header. */
function stamped(png, text) {
  const header = chunks(png)[0]
  if (!header || header.type !== 'IHDR') throw new Error('the browser did not hand over a PNG picture')
  const body = Buffer.concat([Buffer.from('tEXt', 'latin1'), Buffer.from(KEYWORD, 'latin1'), Buffer.from([0]), Buffer.from(text, 'latin1')])
  const length = Buffer.alloc(4)
  length.writeUInt32BE(body.length - 4)
  const checksum = Buffer.alloc(4)
  checksum.writeUInt32BE(crc32(body))
  return Buffer.concat([png.subarray(0, header.end), length, body, checksum, png.subarray(header.end)])
}

/** What is wrong with the picture that is checked in, in a sentence, or null. */
export function cardProblem() {
  const png = readFileSync(PICTURE)
  const size = chunks(png)[0]
  if (!size || size.type !== 'IHDR' || size.data.readUInt32BE(0) !== WIDTH || size.data.readUInt32BE(4) !== HEIGHT) {
    return `docs/public/social.png is not a PNG picture of ${WIDTH} by ${HEIGHT} pixels: draw it with \`node docs/scripts/card.mjs\``
  }
  const carried = stampOf(png)
  const wanted = stamp()
  if (carried === wanted) return null
  const numbers = (text) => text.replace(/ page=.*/, '')
  if (carried === null) return 'docs/public/social.png does not say what it was drawn from: draw it again with `node docs/scripts/card.mjs`'
  if (numbers(carried) !== numbers(wanted)) {
    return `docs/public/social.png shows ${numbers(carried)}, and docs/data/coverage.json now says ${numbers(wanted)}: draw it again with \`node docs/scripts/card.mjs\``
  }
  return 'docs/assets/social-card.html changed since docs/public/social.png was drawn from it: draw it again with `node docs/scripts/card.mjs`'
}

async function draw() {
  let playwright
  try {
    playwright = createRequire(import.meta.url)('playwright')
  } catch {
    throw new Error('drawing takes Playwright: `npm install --global playwright`, then `npx playwright install chromium`')
  }
  const browser = await playwright.chromium.launch()
  try {
    const page = await browser.newPage({ viewport: { width: WIDTH, height: HEIGHT }, deviceScaleFactor: 1 })
    await page.goto(pathToFileURL(PAGE).href)
    const left = await page.evaluate((shown) => {
      const places = [...document.querySelectorAll('[data-fact]')]
      for (const place of places) place.textContent = shown[place.dataset.fact] ?? ''
      return Object.keys(shown).filter((name) => !places.some((place) => place.dataset.fact === name))
    }, facts())
    if (left.length > 0) throw new Error(`docs/assets/social-card.html has no place for: ${left.join(', ')}`)
    // Without its font the page would be drawn in another one, and nothing would say so.
    const fonts = await page.evaluate(async () => {
      await document.fonts.ready
      return [...document.fonts].map((font) => `${font.family}: ${font.status}`)
    })
    if (fonts.length === 0 || fonts.some((font) => !font.endsWith(': loaded'))) {
      throw new Error(`the page's font did not load (${fonts.join(', ') || 'none declared'}): run \`npm ci\` in docs/`)
    }
    // Nothing of the page may be cut off by the edge of the picture.
    const outside = await page.evaluate(
      ([width, height]) =>
        [...document.body.children]
          .filter((part) => {
            const box = part.getBoundingClientRect()
            return box.left < 0 || box.top < 0 || box.right > width || box.bottom > height
          })
          .map((part) => part.className || part.tagName.toLowerCase()),
      [WIDTH, HEIGHT],
    )
    if (outside.length > 0) throw new Error(`these parts of the page do not fit in the picture: ${outside.join(', ')}`)
    const png = await page.screenshot({ type: 'png' })
    writeFileSync(PICTURE, stamped(png, stamp()))
  } finally {
    await browser.close()
  }
  const problem = cardProblem()
  if (problem) throw new Error(problem)
  console.log(`card.mjs: docs/public/social.png drawn, ${stampOf(readFileSync(PICTURE)).replace(/ page=.*/, '')}`)
}

if (process.argv[1] && resolve(process.argv[1]) === fileURLToPath(import.meta.url)) {
  draw().catch((error) => {
    console.error(`card.mjs: ${error.message}`)
    process.exit(1)
  })
}
