<script setup lang="ts">
// Every AWS service model and what the generator makes of it, from docs/data/coverage.json.
// The whole table is in the page as built; the controls only narrow and sort it.
import { computed, onMounted, ref, watch } from 'vue'
import { withBase } from 'vitepress'
import { data } from '../data/coverage.data'

type Service = (typeof data.services)[number]
type Status = 'all' | 'generated' | 'skipped' | 'refused' | 'checked-in'

const number = new Intl.NumberFormat('en-US')
const n = (value: number) => number.format(value)

const query = ref('')
const protocol = ref('all')
const status = ref<Status>('all')
const sort = ref<'model' | 'title' | 'operations'>('model')
const descending = ref(false)

const STATUSES: { value: Status; label: string }[] = [
  { value: 'all', label: 'Every service' },
  { value: 'generated', label: 'Generated' },
  // Offered only where a service has one.
  ...(data.services.some((s: Service) => s.skipped.length > 0) ? [{ value: 'skipped' as Status, label: 'Generated, with skipped operations' }] : []),
  { value: 'refused', label: 'Refused' },
  { value: 'checked-in', label: 'Checked into the repository' },
]

const searchable = new Map<Service, string>(
  data.services.map((s: Service) => [s, [s.model, s.title, s.package, s.protocol, s.reason, ...s.skipped].join(' ').toLowerCase()]),
)

function matchesStatus(s: Service): boolean {
  switch (status.value) {
    case 'generated':
      return s.status === 'generated'
    case 'skipped':
      return s.skipped.length > 0
    case 'refused':
      return s.status === 'refused'
    case 'checked-in':
      return s.page !== ''
    default:
      return true
  }
}

const rows = computed(() => {
  const words = query.value.toLowerCase().split(/\s+/).filter(Boolean)
  const out = data.services.filter((s: Service) => {
    if (protocol.value !== 'all' && s.protocol !== protocol.value) return false
    if (!matchesStatus(s)) return false
    const text = searchable.get(s) || ''
    return words.every((word) => text.includes(word))
  })
  const direction = descending.value ? -1 : 1
  if (sort.value === 'operations') {
    out.sort((a: Service, b: Service) => direction * (a.operations - b.operations) || a.model.localeCompare(b.model))
  } else if (sort.value === 'title') {
    out.sort((a: Service, b: Service) => direction * a.title.localeCompare(b.title, 'en', { sensitivity: 'base' }))
  } else if (descending.value) {
    out.reverse()
  }
  return out
})

const summary = computed(() => {
  const shown = rows.value
  return {
    services: shown.length,
    operations: shown.reduce((sum: number, s: Service) => sum + s.operations, 0),
    generated: shown.reduce((sum: number, s: Service) => sum + s.generated, 0),
  }
})

const counts = computed(() => {
  const out: Record<string, number> = { all: data.services.length }
  for (const s of data.services as Service[]) out[s.protocol] = (out[s.protocol] || 0) + 1
  return out
})

function sortBy(column: 'model' | 'title' | 'operations') {
  if (sort.value === column) descending.value = !descending.value
  else {
    sort.value = column
    descending.value = column === 'operations'
  }
}

function ariaSort(column: string) {
  if (sort.value !== column) return 'none'
  return descending.value ? 'descending' : 'ascending'
}

function reset() {
  query.value = ''
  protocol.value = 'all'
  status.value = 'all'
}

/** The generator's words, with what it wrote in backticks set as code. */
function parts(text: string) {
  return text.split('`').map((value, at) => ({ value, code: at % 2 === 1 }))
}

// The filters live in the address, so a filtered table can be linked to.
onMounted(() => {
  const params = new URLSearchParams(window.location.search)
  const wantedProtocol = params.get('protocol')
  if (wantedProtocol && data.protocols.includes(wantedProtocol)) protocol.value = wantedProtocol
  const wantedStatus = params.get('status') as Status | null
  if (wantedStatus && STATUSES.some((s) => s.value === wantedStatus)) status.value = wantedStatus
  query.value = params.get('q') || ''

  watch([query, protocol, status], () => {
    const next = new URLSearchParams()
    if (query.value.trim() !== '') next.set('q', query.value.trim())
    if (protocol.value !== 'all') next.set('protocol', protocol.value)
    if (status.value !== 'all') next.set('status', status.value)
    const search = next.toString()
    window.history.replaceState(window.history.state, '', window.location.pathname + (search ? `?${search}` : '') + window.location.hash)
  })
})
</script>

<template>
  <div class="coverage">
    <div class="controls">
      <div class="search">
        <label for="coverage-search">Search</label>
        <input
          id="coverage-search"
          v-model="query"
          type="search"
          placeholder="A name, a package, an operation: lambda, aws.kms, ConverseStream…"
          autocomplete="off"
          spellcheck="false"
        />
      </div>
      <div class="status">
        <label for="coverage-status">Status</label>
        <select id="coverage-status" v-model="status">
          <option v-for="s in STATUSES" :key="s.value" :value="s.value">{{ s.label }}</option>
        </select>
      </div>
    </div>

    <div class="chips" role="group" aria-label="Protocol">
      <button type="button" :aria-pressed="protocol === 'all'" @click="protocol = 'all'">
        All protocols <span>{{ n(counts.all) }}</span>
      </button>
      <button v-for="p in data.protocols" :key="p" type="button" :aria-pressed="protocol === p" @click="protocol = p">
        {{ p }} <span>{{ n(counts[p] || 0) }}</span>
      </button>
    </div>

    <p class="summary" aria-live="polite">
      <b>{{ n(summary.services) }}</b> of {{ n(data.services.length) }} services ·
      <b>{{ n(summary.generated) }}</b> of {{ n(summary.operations) }} operations generated
      <button v-if="query !== '' || protocol !== 'all' || status !== 'all'" type="button" class="reset" @click="reset">Clear the filters</button>
    </p>

    <table>
      <thead>
        <tr>
          <th scope="col" :aria-sort="sort === 'operations' ? 'none' : ariaSort(sort)">
            <button type="button" @click="sortBy('title')">Service <span class="arrow" aria-hidden="true">{{ sort === 'title' ? (descending ? '↓' : '↑') : '' }}</span></button>
            <button type="button" class="second" @click="sortBy('model')">Model directory <span class="arrow" aria-hidden="true">{{ sort === 'model' ? (descending ? '↓' : '↑') : '' }}</span></button>
          </th>
          <th scope="col">Protocol</th>
          <th scope="col" class="num" :aria-sort="ariaSort('operations')">
            <button type="button" @click="sortBy('operations')">Operations <span class="arrow" aria-hidden="true">{{ sort === 'operations' ? (descending ? '↓' : '↑') : '' }}</span></button>
          </th>
          <th scope="col">Status</th>
          <th scope="col">Package, skipped operations or reason</th>
        </tr>
      </thead>
      <tbody>
        <tr v-for="s in rows" :key="s.model">
          <th scope="row" class="title">
            <a v-if="s.page" :href="withBase(`/services/${s.page}`)">{{ s.title }}</a>
            <template v-else>{{ s.title }}</template>
            <code class="model">{{ s.model }}</code>
          </th>
          <td data-label="Protocol">
            <code>{{ s.protocol }}</code>
          </td>
          <td class="num" data-label="Operations">
            <template v-if="s.status === 'generated' && s.generated === s.operations">{{ n(s.operations) }}</template>
            <template v-else-if="s.status === 'generated'">{{ n(s.generated) }} of {{ n(s.operations) }}</template>
            <template v-else>{{ n(s.operations) }}</template>
          </td>
          <td data-label="Status">
            <span v-if="s.status === 'refused'" class="badge refused"><i aria-hidden="true">○</i> refused</span>
            <span v-else-if="s.skipped.length > 0" class="badge partial"><i aria-hidden="true">◐</i> {{ s.skipped.length }} skipped</span>
            <span v-else class="badge generated"><i aria-hidden="true">●</i> generated</span>
          </td>
          <td class="details" data-label="Details">
            <template v-if="s.status === 'generated'">
              <code>{{ s.package }}</code>
              <span v-if="s.page" class="checked-in">checked in</span>
              <span v-if="s.skipped.length > 0" class="skipped">
                without
                <template v-for="(name, at) in s.skipped" :key="name"><code>{{ name }}</code><template v-if="at + 1 < s.skipped.length">, </template></template>
              </span>
            </template>
            <span v-else class="reason">
              <template v-for="(part, at) in parts(s.reason)" :key="at"><code v-if="part.code">{{ part.value }}</code><template v-else>{{ part.value }}</template></template>
            </span>
          </td>
        </tr>
        <tr v-if="rows.length === 0">
          <td colspan="5" class="empty">No service matches. <button type="button" class="reset" @click="reset">Clear the filters</button></td>
        </tr>
      </tbody>
    </table>
  </div>
</template>

<style scoped>
.coverage {
  margin: 24px 0;
  container-type: inline-size;
}

.controls {
  display: grid;
  grid-template-columns: 1fr minmax(200px, 300px);
  gap: 12px;
}

label {
  display: block;
  margin-bottom: 4px;
  color: var(--vp-c-text-2);
  font-size: 0.75rem;
  font-weight: 600;
  letter-spacing: 0.04em;
  text-transform: uppercase;
}

input,
select {
  width: 100%;
  height: 42px;
  padding: 0 12px;
  border: 1px solid var(--vp-c-border);
  border-radius: 10px;
  background: var(--vp-c-bg-soft);
  color: var(--vp-c-text-1);
  font-size: 0.95rem;
}

select {
  appearance: auto;
}

input:focus-visible,
select:focus-visible {
  border-color: var(--vp-c-brand-1);
  outline: 2px solid var(--vp-c-brand-soft);
}

input::placeholder {
  color: var(--vp-c-text-3);
}

.chips {
  display: flex;
  flex-wrap: wrap;
  gap: 8px;
  margin: 14px 0 4px;
}

.chips button {
  padding: 4px 12px;
  border: 1px solid var(--vp-c-border);
  border-radius: 999px;
  color: var(--vp-c-text-2);
  font-size: 0.85rem;
  font-weight: 500;
  line-height: 1.6;
  transition: border-color 0.15s, color 0.15s, background-color 0.15s;
}

.chips button span {
  margin-left: 4px;
  color: var(--vp-c-text-3);
  font-size: 0.78rem;
  font-variant-numeric: tabular-nums;
}

.chips button:hover {
  border-color: var(--vp-c-brand-1);
  color: var(--vp-c-text-1);
}

.chips button[aria-pressed='true'] {
  border-color: var(--vp-c-brand-1);
  background: var(--vp-c-brand-soft);
  color: var(--vp-c-brand-1);
}

.chips button[aria-pressed='true'] span {
  color: inherit;
}

.summary {
  margin: 12px 0;
  color: var(--vp-c-text-2);
  font-size: 0.9rem;
  font-variant-numeric: tabular-nums;
}

.summary b {
  color: var(--vp-c-text-1);
}

.reset {
  margin-left: 8px;
  color: var(--vp-c-brand-1);
  font-size: 0.85rem;
  font-weight: 500;
  text-decoration: underline;
  text-underline-offset: 3px;
}

table {
  display: table;
  width: 100%;
  margin: 0;
  border-collapse: collapse;
  font-size: 0.875rem;
}

thead th {
  position: sticky;
  top: var(--vp-nav-height);
  z-index: 2;
  padding: 8px 12px;
  border: 0;
  border-bottom: 1px solid var(--vp-c-border);
  background: var(--vp-c-bg);
  color: var(--vp-c-text-2);
  font-size: 0.75rem;
  font-weight: 600;
  letter-spacing: 0.03em;
  text-align: left;
  text-transform: uppercase;
  white-space: nowrap;
}

thead th button {
  color: inherit;
  font: inherit;
  letter-spacing: inherit;
  text-transform: inherit;
}

thead th button:hover {
  color: var(--vp-c-text-1);
}

.arrow {
  display: inline-block;
  width: 0.8em;
  color: var(--vp-c-brand-1);
}

tbody tr {
  border: 0;
  border-bottom: 1px solid var(--vp-c-divider);
  background: none;
}

tbody tr:hover {
  background: var(--vp-c-default-soft);
}

tbody th,
tbody td {
  padding: 9px 12px;
  border: 0;
  background: none;
  text-align: left;
  vertical-align: top;
}

tbody th.title {
  min-width: 12rem;
  color: var(--vp-c-text-1);
  font-weight: 600;
  white-space: normal;
}

tbody th.title .model {
  display: block;
  width: fit-content;
  max-width: 100%;
  margin-top: 4px;
  padding: 0 5px;
  font-size: 0.76rem;
  color: var(--vp-c-text-2);
  font-weight: 400;
  white-space: normal;
  overflow-wrap: anywhere;
}

thead th button.second {
  margin-left: 14px;
  color: var(--vp-c-text-3);
}

.num {
  text-align: right !important;
  font-variant-numeric: tabular-nums;
  white-space: nowrap;
}

td code {
  padding: 2px 5px;
  font-size: 0.8rem;
  white-space: nowrap;
}

.details {
  min-width: 12rem;
  color: var(--vp-c-text-2);
  line-height: 1.6;
}

.details code {
  white-space: normal;
  overflow-wrap: anywhere;
}

.skipped {
  display: block;
  margin-top: 2px;
  font-size: 0.82rem;
}

.checked-in {
  margin-left: 8px;
  padding: 1px 8px;
  border-radius: 999px;
  background: var(--vp-c-brand-soft);
  color: var(--vp-c-brand-1);
  font-size: 0.72rem;
  font-weight: 600;
  white-space: nowrap;
}

.badge {
  display: inline-flex;
  align-items: center;
  gap: 6px;
  color: var(--vp-c-text-1);
  font-size: 0.82rem;
  white-space: nowrap;
}

.badge i {
  font-style: normal;
  font-size: 0.7rem;
}

.badge.generated i {
  color: var(--ba-get);
}

.badge.partial i {
  color: var(--ba-post);
}

.badge.refused {
  color: var(--vp-c-text-2);
}

.empty {
  padding: 32px 12px;
  color: var(--vp-c-text-2);
  text-align: center;
}

@media (max-width: 640px) {
  .controls {
    grid-template-columns: 1fr;
  }
}

/* The header sticks under what sticks above it: below 1280 px a bar names the page, and
   below 960 px the navigation scrolls away and leaves that bar alone. */
@media (max-width: 1279px) {
  thead th {
    top: calc(var(--vp-nav-height) + 48px);
  }
}

@media (max-width: 959px) {
  thead th {
    top: 48px;
  }
}

/* Where the page is too narrow for the table, a row is a card: the title, then each cell
   under its name. */
@container (max-width: 820px) {

  table,
  tbody,
  tbody tr,
  tbody th,
  tbody td {
    display: block;
    width: 100%;
  }

  thead {
    display: none;
  }

  tbody tr {
    padding: 12px 0;
  }

  tbody th,
  tbody td {
    padding: 2px 0;
  }

  tbody th.title {
    min-width: 0;
    margin-bottom: 4px;
    font-size: 0.98rem;
  }

  /* The cell's name stands in a margin of its own, so what the cell holds flows as it
     does in the table. */
  tbody td[data-label] {
    position: relative;
    padding-left: 7rem;
  }

  tbody td[data-label]::before {
    content: attr(data-label);
    position: absolute;
    top: 0.45em;
    left: 0;
    color: var(--vp-c-text-3);
    font-size: 0.72rem;
    font-weight: 600;
    letter-spacing: 0.04em;
    line-height: 1.4;
    text-transform: uppercase;
  }

  .coverage tbody tr,
  .coverage tbody tr:hover {
    background: none;
  }

  .num {
    text-align: left !important;
  }

  .details {
    min-width: 0;
  }

  td.empty {
    display: block;
  }
}
</style>
