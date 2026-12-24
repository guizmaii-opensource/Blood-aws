<script setup lang="ts">
// Tables of the coverage data (docs/data/coverage.json), so that no page states a number
// of services or operations by hand.
//
//   <CoverageNumbers show="protocols" />   one row for each protocol
//   <CoverageNumbers show="refusals" />    why services are refused, and which
//   <CoverageNumbers show="skips" />       why operations are skipped
//   <CoverageNumbers show="unsupported" /> the protocols nothing is generated for
import { computed } from 'vue'
import { withBase } from 'vitepress'
import { data as facts } from '../data/facts.data'
import { share as shareOf } from '../share'

const props = defineProps<{ show: 'protocols' | 'refusals' | 'skips' | 'unsupported' }>()
const number = new Intl.NumberFormat('en-US')
const n = (value: number) => number.format(value)
const coverage = facts.coverage
const totals = coverage.totals

// In a table every share has its decimal, so the small ones can be told apart.
const share = (part: number, whole: number) => shareOf(part, whole, 1)

function reasonText(refusal: any): string {
  if (refusal.kind === 'protocol') return `Speaks ${refusal.detail}, which is not implemented`
  if (refusal.kind === 'auth') return 'Not signed with SigV4'
  if (refusal.kind === 'wide-structure') return 'A JSON structure too wide for the JSON deriver'
  return 'Another reason'
}

const unsupported = computed(() => coverage.protocols.filter((p: any) => p.generated_services === 0))
const filtered = (protocol: string) => withBase(`/services/?protocol=${encodeURIComponent(protocol)}`)
</script>

<template>
  <table v-if="props.show === 'protocols'">
    <thead>
      <tr>
        <th>Protocol</th>
        <th class="num">Services</th>
        <th class="num">Generated</th>
        <th class="num">Operations</th>
        <th class="num">Generated</th>
        <th class="num">Skipped</th>
      </tr>
    </thead>
    <tbody>
      <tr v-for="p in coverage.protocols" :key="p.name">
        <td>
          <a :href="filtered(p.name)"><code>{{ p.name }}</code></a>
        </td>
        <td class="num">{{ n(p.services) }}</td>
        <td class="num">{{ p.generated_services === 0 ? 'none' : n(p.generated_services) }}</td>
        <td class="num">{{ n(p.operations) }}</td>
        <td class="num">{{ p.generated_operations === 0 ? 'none' : `${n(p.generated_operations)} (${share(p.generated_operations, p.operations)})` }}</td>
        <td class="num">{{ n(p.skipped_operations) }}</td>
      </tr>
    </tbody>
    <tfoot>
      <tr>
        <th>All</th>
        <th class="num">{{ n(totals.services) }}</th>
        <th class="num">{{ n(totals.generated_services) }}</th>
        <th class="num">{{ n(totals.operations) }}</th>
        <th class="num">{{ n(totals.generated_operations) }} ({{ share(totals.generated_operations, totals.operations) }})</th>
        <th class="num">{{ n(totals.skipped_operations) }}</th>
      </tr>
    </tfoot>
  </table>

  <table v-else-if="props.show === 'refusals'">
    <thead>
      <tr>
        <th>Why</th>
        <th class="num">Services</th>
        <th class="num">Operations</th>
        <th>Which (model directories)</th>
      </tr>
    </thead>
    <tbody>
      <tr v-for="r in coverage.refusals" :key="r.kind + r.detail">
        <td>{{ reasonText(r) }}</td>
        <td class="num">{{ n(r.services) }}</td>
        <td class="num">{{ n(r.operations) }}</td>
        <td class="wrap">
          <template v-for="(model, at) in r.models" :key="model"><code>{{ model }}</code><template v-if="at + 1 < r.models.length">, </template></template>
        </td>
      </tr>
    </tbody>
    <tfoot>
      <tr>
        <th>All refused</th>
        <th class="num">{{ n(totals.refused_services) }}</th>
        <th class="num">{{ n(totals.refused_operations) }}</th>
        <th></th>
      </tr>
    </tfoot>
  </table>

  <table v-else-if="props.show === 'skips'">
    <thead>
      <tr>
        <th>The operation has</th>
        <th class="num">Operations</th>
        <th class="num">In services</th>
      </tr>
    </thead>
    <tbody>
      <tr v-for="s in coverage.skips" :key="s.kind">
        <td>{{ s.label }}</td>
        <td class="num">{{ n(s.operations) }}</td>
        <td class="num">{{ n(s.services) }}</td>
      </tr>
    </tbody>
    <tfoot>
      <tr>
        <th>All skipped</th>
        <th class="num">{{ n(totals.skipped_operations) }}</th>
        <th class="num">{{ n(totals.services_with_skipped) }}</th>
      </tr>
    </tfoot>
  </table>

  <table v-else-if="props.show === 'unsupported'">
    <thead>
      <tr>
        <th>Protocol</th>
        <th class="num">Services</th>
        <th class="num">Operations</th>
        <th class="num">Of all operations</th>
      </tr>
    </thead>
    <tbody>
      <tr v-for="p in unsupported" :key="p.name">
        <td>
          <a :href="filtered(p.name)"><code>{{ p.name }}</code></a>
        </td>
        <td class="num">{{ n(p.services) }}</td>
        <td class="num">{{ n(p.operations) }}</td>
        <td class="num">{{ share(p.operations, totals.operations) }}</td>
      </tr>
      <tr v-if="unsupported.length === 0">
        <td colspan="4">Every protocol in the models has generated clients.</td>
      </tr>
    </tbody>
  </table>
</template>

<style scoped>
.num {
  text-align: right;
  font-variant-numeric: tabular-nums;
  white-space: nowrap;
}

tfoot th {
  background: var(--vp-c-bg-soft);
}
</style>
