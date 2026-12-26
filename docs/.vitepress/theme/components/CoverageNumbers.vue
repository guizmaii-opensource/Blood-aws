<script setup lang="ts">
// Tables of the coverage data (docs/data/coverage.json), so that no page states a number
// of services or operations by hand.
//
//   <CoverageNumbers show="protocols" />   one row for each protocol
//   <CoverageNumbers show="refusals" />    why services are refused, and which
//   <CoverageNumbers show="skips" />       why operations are skipped
//   <CoverageNumbers show="unsupported" /> the protocols nothing is generated for
//   <CoverageNumbers show="streams" />     the operations whose answer is read as it arrives
//   <CoverageNumbers show="uploads" />     the operations whose body is written piece by piece
//   <CoverageNumbers show="duplex" />      the operations that are sent events while they answer
import { computed } from 'vue'
import { withBase } from 'vitepress'
import { data as facts } from '../data/facts.data'
import { share as shareOf } from '../share'

const props = defineProps<{ show: 'protocols' | 'refusals' | 'skips' | 'unsupported' | 'streams' | 'uploads' | 'duplex' }>()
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

// One row for each service that answers as it arrives: its events, its bytes, or both.
const streaming = computed(() => {
  const rows = new Map<string, { model: string; title: string; package: string; events: string[]; bytes: string[] }>()
  const row = (s: any) => {
    if (!rows.has(s.model)) rows.set(s.model, { model: s.model, title: s.title, package: s.package, events: [], bytes: [] })
    return rows.get(s.model)!
  }
  for (const s of coverage.streams.events) row(s).events = s.functions
  for (const s of coverage.streams.streamed) row(s).bytes = s.functions
  return [...rows.values()].sort((a, b) => (a.package < b.package ? -1 : 1))
})
// One row for each service with an operation whose body is written piece by piece.
const uploading = computed(() => [...coverage.streams.uploaded].sort((a: any, b: any) => (a.package < b.package ? -1 : 1)))
// One row for each service with an operation that is sent events while it answers.
const twoWay = computed(() => [...coverage.streams.duplex].sort((a: any, b: any) => (a.package < b.package ? -1 : 1)))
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
      <tr v-if="coverage.skips.length === 0">
        <td colspan="3">No operation is skipped.</td>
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

  <table v-else-if="props.show === 'streams'" class="streams">
    <colgroup>
      <col style="width: 30%" />
      <col style="width: 35%" />
      <col style="width: 35%" />
    </colgroup>
    <thead>
      <tr>
        <th>Package</th>
        <th>Events, as an <code>aws.Events</code></th>
        <th>Bytes, as an <code>aws.Streamed</code></th>
      </tr>
    </thead>
    <tbody>
      <tr v-for="s in streaming" :key="s.model">
        <td>
          <code>{{ s.package }}</code><br />
          <span class="title">{{ s.title }}</span>
        </td>
        <td class="wrap">
          <template v-for="(name, at) in s.events" :key="name"><code>{{ name }}</code><template v-if="at + 1 < s.events.length">, </template></template>
        </td>
        <td class="wrap">
          <template v-for="(name, at) in s.bytes" :key="name"><code>{{ name }}</code><template v-if="at + 1 < s.bytes.length">, </template></template>
        </td>
      </tr>
    </tbody>
    <tfoot>
      <tr>
        <th>{{ n(streaming.length) }} services</th>
        <th>{{ n(totals.event_stream_operations) }} operations in {{ n(totals.services_with_event_streams) }} services</th>
        <th>{{ n(totals.streamed_variants) }} operations in {{ n(totals.services_with_streamed_variants) }} services</th>
      </tr>
    </tfoot>
  </table>

  <table v-else-if="props.show === 'uploads'" class="streams">
    <colgroup>
      <col style="width: 40%" />
      <col style="width: 60%" />
    </colgroup>
    <thead>
      <tr>
        <th>Package</th>
        <th>A body written piece by piece, to an <code>aws.Upload</code></th>
      </tr>
    </thead>
    <tbody>
      <tr v-for="s in uploading" :key="s.model">
        <td>
          <code>{{ s.package }}</code><br />
          <span class="title">{{ s.title }}</span>
        </td>
        <td class="wrap">
          <template v-for="(name, at) in s.functions" :key="name"><code>{{ name }}</code><template v-if="at + 1 < s.functions.length">, </template></template>
        </td>
      </tr>
    </tbody>
    <tfoot>
      <tr>
        <th>{{ n(uploading.length) }} services</th>
        <th>{{ n(totals.upload_variants) }} operations</th>
      </tr>
    </tfoot>
  </table>

  <table v-else-if="props.show === 'duplex'" class="streams">
    <colgroup>
      <col style="width: 40%" />
      <col style="width: 60%" />
    </colgroup>
    <thead>
      <tr>
        <th>Package</th>
        <th>Events sent while the service answers, through an <code>aws.Duplex</code></th>
      </tr>
    </thead>
    <tbody>
      <tr v-for="s in twoWay" :key="s.model">
        <td>
          <code>{{ s.package }}</code><br />
          <span class="title">{{ s.title }}</span>
        </td>
        <td class="wrap">
          <template v-for="(name, at) in s.functions" :key="name"><code>{{ name }}</code><template v-if="at + 1 < s.functions.length">, </template></template>
        </td>
      </tr>
    </tbody>
    <tfoot>
      <tr>
        <th>{{ n(twoWay.length) }} services</th>
        <th>{{ n(totals.duplex_operations) }} operations</th>
      </tr>
    </tfoot>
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

.title {
  color: var(--vp-c-text-2);
  font-size: 0.9em;
}

/* Three columns of names that have no place to break: the table keeps to the page, and a name
   breaks where it must. */
.streams {
  display: table;
  width: 100%;
  table-layout: fixed;
}

.streams th,
.streams code {
  overflow-wrap: anywhere;
  white-space: normal;
}
</style>
