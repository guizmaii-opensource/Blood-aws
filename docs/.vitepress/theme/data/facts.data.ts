// What every page may quote: facts read from the sources, the numbers measured by hand
// (docs/data/facts.json), the totals of the coverage data (docs/data/coverage.json) and what
// the endpoint conformance program found (docs/data/conformance.json).
import { readFileSync } from 'node:fs'
import { join } from 'node:path'
// @ts-ignore: a plain JavaScript module, shared with the page generator.
import { DOCS, repoFacts } from '../../../scripts/lib/repo.mjs'

declare const data: any
export { data }

export default {
  watch: ['../../../data/*.json', '../../../../aws/**/service.blood', '../../../../workspace.blood'],
  load() {
    const coverage = JSON.parse(readFileSync(join(DOCS, 'data/coverage.json'), 'utf8'))
    const conformance = JSON.parse(readFileSync(join(DOCS, 'data/conformance.json'), 'utf8'))
    const measured = JSON.parse(readFileSync(join(DOCS, 'data/facts.json'), 'utf8'))
    const repository = (process.env.DOCS_REPOSITORY_URL || 'https://github.com/guizmaii-opensource/blood-aws').replace(/\/+$/, '')
    return {
      ...repoFacts(),
      repository,
      // How `blood pkg add` names the repository: `github:owner/name` for one on GitHub.
      package_source: repository.replace(/^https:\/\/github\.com\//, 'github:'),
      measured,
      conformance,
      coverage: {
        totals: coverage.totals,
        protocols: coverage.protocols,
        refusals: coverage.refusals,
        skips: coverage.skips,
        auth: coverage.auth,
        written_out: coverage.written_out,
        streams: coverage.streams,
      },
    }
  },
}
