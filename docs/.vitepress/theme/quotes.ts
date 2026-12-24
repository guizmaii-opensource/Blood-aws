// The values and helpers a markdown page may quote in `{{ ... }}`:
//
//     $facts                     everything in data/facts.data.ts
//     $t                         the totals of docs/data/coverage.json
//     $n(20028)                  "20,028"
//     $pct(part, whole)          "95%", and "99.8%" where "100%" would not be true
//     $spoken, $missing          the protocols a client is generated for, and the others
//     $list(['a', 'b', 'c'])     "a, b and c"
//     $word(6)                   "six": a small count in a sentence, as a word
//     $size(1073741824)          "1 GiB": a number of bytes that is a power of two
//
// A page that uses one of them imports them from ./quote: the rule in config.mts adds the
// import, so a page stays whole wherever it is rendered, the search box's excerpts included.

import { share } from './share'

export const QUOTE_NAMES = ['$facts', '$t', '$n', '$pct', '$spoken', '$missing', '$list', '$word', '$size'] as const

/** Matches a text that uses one of the names. */
export const QUOTES = /\$(?:facts|t|n|pct|spoken|missing|list|word|size)\b/

const WORDS = ['no', 'one', 'two', 'three', 'four', 'five', 'six', 'seven', 'eight', 'nine', 'ten', 'eleven', 'twelve']

const format = new Intl.NumberFormat('en-US')

export function quotes(facts: any) {
  const generated = (p: any) => p.generated_services > 0
  return {
    $facts: facts,
    $t: facts.coverage.totals,
    $n: (value: number) => format.format(value),
    $pct: (part: number, whole: number) => share(part, whole),
    $spoken: facts.coverage.protocols.filter(generated).map((p: any) => p.name) as string[],
    $missing: facts.coverage.protocols.filter((p: any) => !generated(p)).map((p: any) => p.name) as string[],
    $list: (items: string[]) => (items.length <= 1 ? items.join('') : `${items.slice(0, -1).join(', ')} and ${items[items.length - 1]}`),
    $word: (value: number) => (Number.isInteger(value) && value >= 0 && value < WORDS.length ? WORDS[value] : format.format(value)),
    $size: (bytes: number) => {
      const units = ['bytes', 'KiB', 'MiB', 'GiB', 'TiB']
      let value = bytes
      let unit = 0
      while (unit < units.length - 1 && value >= 1024 && value % 1024 === 0) {
        value /= 1024
        unit += 1
      }
      return `${format.format(value)} ${units[unit]}`
    },
  }
}
