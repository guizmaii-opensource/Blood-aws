// The coverage table: one row for each AWS service model, from docs/data/coverage.json.
import { readFileSync } from 'node:fs'
import { join } from 'node:path'
// @ts-ignore: a plain JavaScript module, shared with the page generator.
import { DOCS, clients } from '../../../scripts/lib/repo.mjs'

declare const data: any
export { data }

export default {
  watch: ['../../../data/coverage.json', '../../../../aws/**/service.blood'],
  load() {
    const coverage = JSON.parse(readFileSync(join(DOCS, 'data/coverage.json'), 'utf8'))
    const checkedIn = new Map(clients().map((c: any) => [c.package, c.dir]))
    return {
      totals: coverage.totals,
      protocols: coverage.protocols.map((p: any) => p.name),
      services: coverage.services.map((s: any) => ({
        model: s.model,
        title: s.title,
        protocol: s.protocol,
        operations: s.operations,
        generated: s.generated,
        status: s.status,
        package: s.package || '',
        page: checkedIn.get(s.package) || '',
        skipped: (s.skipped || []).map((k: any) => k.operation),
        reason: s.reason || '',
        reasonKind: s.reason_kind || '',
      })),
    }
  },
}
