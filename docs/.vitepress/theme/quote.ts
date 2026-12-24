// What a markdown page imports when it quotes a fact: see ./quotes.ts.
import { data } from './data/facts.data'
import { quotes } from './quotes'

export const { $facts, $t, $n, $pct, $spoken, $missing, $list, $word, $size } = quotes(data)
