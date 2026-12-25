#!/usr/bin/env node
// Writes docs/data/coverage.json: what the generator makes of every AWS service model.
//
//     node docs/scripts/coverage.mjs MODELS_DIR REPORT_TSV [OUT_JSON]
//
// MODELS_DIR is the `models` directory of a checkout of https://github.com/aws/api-models-aws
// (scripts/fetch-models.sh fetches the pinned commit). REPORT_TSV is the `report.tsv` that
// `scripts/generate.sh --all` writes: one line per model, `generated` or `refused`, the
// model's directory, and the generator's summary line or its reason for refusing. It is read
// where the script wrote it, at the top of the generated workspace: the packages the report
// lists are measured too (their lines, their size, the size of their endpoint rule sets).
//
// The output is a function of those two inputs alone, and is written the same way every
// time: services sorted by model directory, keys in a fixed order, two-space indentation, a
// final newline. So `git diff docs/data/coverage.json` after a run shows what changed, and a
// CI job can require that the checked-in file is current.
//
// Everything the website says about coverage (how many services, operations, protocols,
// what is refused and why, how much Blood the generator writes) is read from this file.
import { readFileSync, readdirSync, writeFileSync, existsSync, statSync } from 'node:fs'
import { join, resolve, dirname } from 'node:path'
import { fileURLToPath } from 'node:url'

const HERE = dirname(fileURLToPath(import.meta.url))
const DEFAULT_OUT = resolve(HERE, '../data/coverage.json')

// A service that declares several protocols is counted under the first of these it has.
// This is the generator's own order of preference (PROTOCOLS in codegen/plan.blood).
// rpcv2Cbor is its last choice, so a service counted under it speaks nothing else.
const PREFERENCE = ['awsJson1_0', 'awsJson1_1', 'restJson1', 'restXml', 'awsQuery', 'ec2Query', 'rpcv2Cbor']

// The operations a resource binds besides `operations` and `collectionOperations`
// (LIFECYCLE in codegen/model.blood).
const LIFECYCLE = ['create', 'put', 'read', 'update', 'delete', 'list']

function fail(message) {
  console.error(`coverage.mjs: ${message}`)
  process.exit(1)
}

function usage() {
  console.error('usage: node docs/scripts/coverage.mjs MODELS_DIR REPORT_TSV [OUT_JSON]')
  process.exit(2)
}

/** The newest model of the service directory `dir`, the way scripts/generate.sh picks it. */
function newestModel(modelsDir, service) {
  const versions = join(modelsDir, service, 'service')
  if (!existsSync(versions)) return null
  let found = null
  // The shell glob `service/*/<service>-*.json` yields sorted paths; the last one wins.
  for (const version of readdirSync(versions).sort()) {
    const dir = join(versions, version)
    if (!statSync(dir).isDirectory()) continue
    for (const file of readdirSync(dir).sort()) {
      if (file.startsWith(`${service}-`) && file.endsWith('.json')) found = join(dir, file)
    }
  }
  return found
}

function shapeName(id) {
  const hash = id.indexOf('#')
  return hash < 0 ? id : id.slice(hash + 1)
}

function targets(node, key) {
  const list = node[key]
  if (!Array.isArray(list)) return []
  return list.map((entry) => entry && entry.target).filter((target) => typeof target === 'string')
}

/** Every operation of the service: its own and, recursively, its resources'. */
function operationIds(shapes, serviceId) {
  const out = []
  const seenOps = new Set()
  const seenOwners = new Set()
  const stack = [serviceId]
  while (stack.length > 0) {
    const id = stack.pop()
    if (seenOwners.has(id)) continue
    seenOwners.add(id)
    const owner = shapes[id]
    if (!owner) continue
    const ops = [...targets(owner, 'operations'), ...targets(owner, 'collectionOperations')]
    for (const step of LIFECYCLE) {
      const target = owner[step] && owner[step].target
      if (typeof target === 'string') ops.push(target)
    }
    for (const op of ops) {
      if (!seenOps.has(op)) {
        seenOps.add(op)
        out.push(op)
      }
    }
    for (const resource of targets(owner, 'resources')) stack.push(resource)
  }
  return out
}

/** What a model says about its service, as far as the coverage table needs it. */
function readModel(path) {
  const doc = JSON.parse(readFileSync(path, 'utf8'))
  const shapes = doc.shapes || {}
  const serviceIds = Object.keys(shapes).filter((id) => shapes[id].type === 'service')
  if (serviceIds.length !== 1) fail(`${path} defines ${serviceIds.length} services; a model must define one`)
  const serviceId = serviceIds[0]
  const service = shapes[serviceId]
  const traits = service.traits || {}
  const protocols = Object.keys(traits)
    .filter((name) => name.includes('protocols#'))
    .map((name) => name.slice(name.indexOf('protocols#') + 'protocols#'.length))
  const api = traits['aws.api#service'] || {}
  const operations = operationIds(shapes, serviceId)
  const withTrait = (trait) => operations.filter((id) => shapes[id] && shapes[id].traits && trait in shapes[id].traits).length
  const endpointTests = traits['smithy.rules#endpointTests']
  return {
    bytes: statSync(path).size,
    // The tests of its endpoint rule set that the model carries.
    endpointTests: endpointTests && Array.isArray(endpointTests.testCases) ? endpointTests.testCases.length : 0,
    endpointRules: 'smithy.rules#endpointRuleSet' in traits,
    paginated: withTrait('smithy.api#paginated'),
    waitable: withTrait('smithy.waiters#waitable'),
    // An operation to wait for may have several waiters: `TableExists` and `TableNotExists`.
    waiters: operations.reduce((sum, id) => {
      const trait = shapes[id] && shapes[id].traits && shapes[id].traits['smithy.waiters#waitable']
      return sum + (trait ? Object.keys(trait).length : 0)
    }, 0),
    // The operations the regional endpoint does not handle: they go to an address the
    // service's discovery operation gives. 0.4.0 does not look it up; on the branch of 0.8.0
    // the layer `aws.Call.Discovery` does.
    discovered: operations.filter((id) => {
      const trait = shapes[id] && shapes[id].traits && shapes[id].traits['aws.api#clientDiscoveredEndpoint']
      return Boolean(trait && trait.required)
    }).length,
    // The members that are required and have a default other than the zero value of their
    // type: the generated structure starts them at that default. The structure of an error
    // counts as any other does: the generator writes it, for `error.of` to read.
    nonZeroDefaults: Object.values(shapes).reduce((count, shape) => {
      if (shape.type !== 'structure') return count
      for (const member of Object.values(shape.members || {})) {
        const memberTraits = member.traits || {}
        if (!('smithy.api#required' in memberTraits) || 'smithy.api#clientOptional' in memberTraits) continue
        const value = memberTraits['smithy.api#default']
        const zero =
          value === undefined || value === null || value === 0 || value === false || value === '' ||
          (typeof value === 'object' && Object.keys(value).length === 0)
        if (!zero) count += 1
      }
      return count
    }, 0),
    shapes,
    title: typeof traits['smithy.api#title'] === 'string' ? traits['smithy.api#title'] : '',
    sdkId: typeof api.sdkId === 'string' ? api.sdkId : '',
    version: typeof service.version === 'string' ? service.version : '',
    protocols,
    sigv4: Boolean(traits['aws.auth#sigv4']),
    operations,
  }
}

function preferred(protocols) {
  for (const known of PREFERENCE) {
    if (protocols.includes(known)) return known
  }
  return protocols.length > 0 ? [...protocols].sort()[0] : 'none'
}

/** The structure an operation takes or returns, or null. */
function role(shapes, op, key) {
  const target = op[key] && op[key].target
  if (typeof target !== 'string' || target === 'smithy.api#Unit') return null
  return shapes[target] || null
}

function isStreaming(shape) {
  return Boolean(shape && shape.traits && 'smithy.api#streaming' in shape.traits)
}

/**
 * Why the generator skips an operation, as one of a few kinds. The reason itself is the
 * generator's (it writes it next to the operation in service.blood); this only sorts the
 * skipped operations the report names into the kinds the website counts.
 */
function skipKind(shapes, opId) {
  const op = shapes[opId]
  if (!op) return 'other'
  // The input first, as the generator looks: an operation that streams both ways counts as
  // one with an event stream in its input.
  for (const key of ['input', 'output']) {
    const shape = role(shapes, op, key)
    if (!shape) continue
    for (const member of Object.values(shape.members || {})) {
      const target = shapes[member.target]
      if (isStreaming(target) && target.type === 'union') return key === 'input' ? 'event-stream-input' : 'event-stream-output'
    }
  }
  for (const key of ['input', 'output']) {
    const shape = role(shapes, op, key)
    if (!shape) continue
    if (isStreaming(shape)) return 'stream'
    for (const member of Object.values(shape.members || {})) {
      if (isStreaming(shapes[member.target])) return 'stream'
    }
  }
  return 'other'
}

const SKIP_LABELS = {
  'event-stream-input': 'an event stream in the input',
  'event-stream-headers': 'an event to send with a member that travels as a header of its message',
  'event-stream-http2': 'an event stream the service sends over HTTP/2 only',
  'event-stream-output': 'an event stream in the output that the generator has no form for',
  stream: 'a stream the client cannot hold in memory',
  other: 'another reason',
}

/**
 * The kind of a skipped operation, from the generator's own reason where that says more than
 * the model does: an operation that is sent events while it answers is generated, but for one
 * whose events carry a member in the headers of the message; and an event stream in an output
 * is read as it arrives, but for one the generator has no HTTP/2 form for.
 */
function skipKindOf(shapes, opId, reason) {
  if (/^its input event `[^`]+` has a member that travels as a header of the message /.test(reason ?? '')) return 'event-stream-headers'
  if (/ is an event stream the service sends over HTTP\/2 only /.test(reason ?? '')) return 'event-stream-http2'
  return skipKind(shapes, opId)
}

/** Sorts a refusal into a kind, from the generator's own words. */
function refusal(reason) {
  let m = /speaks (.+?); only/.exec(reason)
  if (m) return { kind: 'protocol', detail: m[1] }
  if (/not signed with SigV4/.test(reason)) return { kind: 'auth', detail: 'not signed with SigV4' }
  m = /structure `([^`]+)` has (\d+) members/.exec(reason)
  if (m) return { kind: 'wide-structure', detail: `${m[1]} has ${m[2]} members` }
  return { kind: 'other', detail: reason }
}

/**
 * `aws.sqs: service Sqs (SQS 2012-11-05), protocol awsJson1_0, 23 operations, ...`. The line
 * says the pages and the waiters where the model has some, `, 7 paginated, 8 waiters`, and
 * those that are not written with the reason, `, 4 paginated and 2 not (...)`, which no model
 * of AWS has today. It may end with the defaults of the model that the generator did not
 * write, which no model of AWS has today either: that part is read past. The name of an
 * operation holds no parenthesis.
 */
function parseSummary(line, where) {
  const m =
    /^(\S+): service (\S+) \((.*) (\S+)\), protocol (\S+), (\d+) operations?, (\d+) structures?, (\d+) enums?, (\d+) errors?, (\d+) skipped(?: \(([^)]*)\))?(?:, (\d+) paginated(?: and (\d+) not \(.*?\))?)?(?:, (\d+) waiters?(?: and (\d+) not \(.*?\))?)?(?:, \d+ defaults? not written \(.*\))?$/.exec(
      line,
    )
  if (!m) fail(`${where}: cannot read the generator's summary line: ${line}`)
  return {
    package: m[1],
    service: m[2],
    sdkId: m[3],
    version: m[4],
    protocol: m[5],
    generated: Number(m[6]),
    structures: Number(m[7]),
    enums: Number(m[8]),
    errors: Number(m[9]),
    skippedCount: Number(m[10]),
    skipped: m[11] ? m[11].split(', ') : [],
    pages: Number(m[12] ?? 0),
    pagesNotWritten: Number(m[13] ?? 0),
    waiters: Number(m[14] ?? 0),
    waitersNotWritten: Number(m[15] ?? 0),
  }
}

/**
 * What the generator wrote for the package `name` (`aws.sqs`) in the workspace at `root`:
 * the lines and the bytes of its Blood files, and the bytes of its endpoint rule set.
 */
function measurePackage(root, name) {
  const dir = join(root, ...name.split('.'))
  if (!existsSync(dir) || !statSync(dir).isDirectory()) {
    fail(`the report lists the package ${name}, and there is no ${dir}: pass the report.tsv where scripts/generate.sh --all wrote it`)
  }
  const out = { lines: 0, bytes: 0, rules: 0, auth: 'sigv4', unsigned: 0, writtenOut: false, unions: 0, modeled: 0, pages: 0, waiters: 0, waited: 0, wideJson: 0, floatJson: 0, floatMembers: 0, events: [], streamed: [], uploaded: [], duplex: [], http2: [], reasons: new Map() }
  for (const file of readdirSync(dir).sort()) {
    // The sources alone: `.blood` is also the name of the directory Blood kept its cache in, up to 0.0.22.
    if (!file.endsWith('.blood') || statSync(join(dir, file)).isDirectory()) continue
    const text = readFileSync(join(dir, file))
    out.bytes += text.length
    // Lines as `wc -l` counts them.
    for (const byte of text) if (byte === 10) out.lines += 1
    if (file === 'endpoint_rules.blood') out.rules += text.length
    if (file === 'service.blood') {
      const service = text.toString('utf8')
      Object.assign(out, authOf(service, join(dir, file)))
      // A client too large for one derive has `{Service}.api` and `{Service}.Live` written out.
      out.writtenOut = /^pub fn \w+\.api\(\) -> aws\.Api \{$/m.test(service)
      Object.assign(out, streamsOf(service, join(dir, file)))
    }
    // A union is an `enum` whose variants carry values, and types.blood has no other enum: a
    // string enum of the model is a structure in enums.blood. The report counts the unions
    // among the structures.
    // `error.Modeled` has a variant with a structure for each error of the model that `error.of`
    // tells, and `Unknown`, which carries nothing.
    // pages.blood has one function for each paginated operation. waiters.blood has one for each
    // waiter, and one that is not public for each operation a waiter calls.
    if (file === 'pages.blood') out.pages += (text.toString('utf8').match(/^pub fn /gm) ?? []).length
    if (file === 'waiters.blood') {
      out.waiters += (text.toString('utf8').match(/^pub fn /gm) ?? []).length
      out.waited += new Set(text.toString('utf8').match(/\{ => try [\w.]+\(/g) ?? []).size
    }
    if (file === 'errors.blood') out.modeled += modeledOf(text.toString('utf8')).length
    if (file === 'types.blood') out.unions += (text.toString('utf8').match(/^pub enum \w+ \{$/gm) ?? []).length
    // A structure too wide for `@derive(std.Json)` has its `impl std.Json` written out, under
    // a comment that says so.
    out.wideJson += (text.toString('utf8').match(/^\/\/ \d+ members are more than `@derive\(std\.Json\)` expands\.$/gm) ?? []).length
    // So has a structure of a JSON body with a float among its members, under a comment of
    // its own. A float that is a member of the JSON body of a REST input or output is marked
    // for the derivers instead.
    out.floatJson += (text.toString('utf8').match(/^\/\/ Written out, not derived: `std\.Json` cannot write a float that is no number\.$/gm) ?? []).length
    out.floatMembers += (text.toString('utf8').match(/^ {4}@aws\.Http\(.*\bfloat: true.*\)$/gm) ?? []).length
  }
  return out
}

/** The variants of `error.Modeled` in a generated errors.blood, but for `Unknown`. */
function modeledOf(text) {
  const block = /^pub enum Modeled \{$([\s\S]*?)^\}$/m.exec(text)
  return block ? [...block[1].matchAll(/^ {4}([\w#]+)\(/gm)].map((m) => m[1]) : []
}

// What a generated client reads as it arrives, read from the declaration of its service: the
// operations that answer with events (`-> aws.Events<Output, Events>`), the variants that hand a
// payload over in pieces (`{operation}_stream`, `-> aws.Streamed<Output>`), the variants that take
// a body piece by piece (`{operation}_upload`, `-> aws.Upload<Output>`), the operations that are
// sent events while they answer (`-> aws.Duplex<Sent, Output, Events>`), the operations that ask
// for HTTP/2 without being one of those (`@aws.op(..., http2: true)`), and the generator's reason
// next to each operation it left out (`// skipped: Name: reason`).
function streamsOf(text, path) {
  const block = /^pub shareable service \w+ \{$([\s\S]*?)^\}$/m.exec(text)
  if (!block) fail(`${path}: found no \`pub shareable service\` declaration`)
  const reasons = new Map()
  for (const m of block[1].matchAll(/^ {4}\/\/ skipped: (\w+): (.*)$/gm)) reasons.set(m[1], m[2])
  // The functions by name, in the order of the file, which is the alphabet's.
  const named = (pattern) => [...block[1].matchAll(pattern)].map((m) => m[1])
  return {
    events: named(/^ {4}fn ([\w#]+)\(.*\) -> aws\.Events</gm),
    streamed: named(/^ {4}fn ([\w#]+_stream)\(.*\) -> aws\.Streamed</gm),
    uploaded: named(/^ {4}fn ([\w#]+_upload)\(.*\) -> aws\.Upload</gm),
    duplex: named(/^ {4}fn ([\w#]+)\(.*\) -> aws\.Duplex</gm),
    http2: named(/^ {4}@aws\.op\(.*\bhttp2: true.*\)\n {4}fn ([\w#]+)\(/gm),
    reasons,
  }
}

// How a generated client authenticates, read from its service.blood: what `auth` says for the
// service (`sigv4` when it says nothing) and how many operations say `auth: "none"`. Both forms
// the generator writes are read: the attributes of a derived client, and the `aws.Api` value
// and `aws.internal.with_auth` calls of a client that is written out.
function authOf(text, path) {
  const api = /^@aws\.api\((.*)\)$/m.exec(text) ?? /\baws\.Api \{([^}]*)\}/.exec(text)
  if (!api) fail(`${path}: found neither @aws.api(...) nor an aws.Api value`)
  const said = /\bauth: "([^"]*)"/.exec(api[1])
  const ops = text.match(/^\s*@aws\.op\(.*\bauth: "none".*\)$/gm) ?? []
  const calls = text.match(/\baws\.internal\.with_auth\([^\n]*, "none"\)/g) ?? []
  return { auth: said ? said[1] : 'sigv4', unsigned: ops.length + calls.length }
}

function main() {
  const args = process.argv.slice(2)
  if (args.length < 2 || args.length > 3) usage()
  const modelsDir = resolve(args[0])
  const reportPath = resolve(args[1])
  const outPath = args[2] ? resolve(args[2]) : DEFAULT_OUT
  if (!existsSync(modelsDir) || !statSync(modelsDir).isDirectory()) fail(`no models directory at ${modelsDir}`)
  if (!existsSync(reportPath)) fail(`no report at ${reportPath}: scripts/generate.sh --all writes it`)

  const report = new Map()
  const lines = readFileSync(reportPath, 'utf8').split('\n')
  lines.forEach((line, i) => {
    if (line === '') return
    const fields = line.split('\t')
    if (fields.length !== 3 || (fields[0] !== 'generated' && fields[0] !== 'refused')) {
      fail(`${reportPath}:${i + 1}: expected "generated|refused<TAB>model<TAB>text"`)
    }
    if (report.has(fields[1])) fail(`${reportPath}:${i + 1}: ${fields[1]} is reported twice`)
    report.set(fields[1], { status: fields[0], text: fields[2] })
  })

  const services = []
  const workspace = dirname(reportPath)
  const modelStats = { shapes: 0, paginated: 0, waitable: 0, waiters: 0, bytes: 0, endpointTests: 0, endpointRules: 0, discovered: 0, discoveredServices: [], nonZeroDefaults: 0, servicesWithDefaults: 0 }
  const written = { lines: 0, bytes: 0, rules: 0, endpointTests: 0 }
  // Byte order, as `LC_ALL=C sort` gives it: the same on every machine.
  const dirs = readdirSync(modelsDir)
    .filter((name) => statSync(join(modelsDir, name)).isDirectory())
    .sort((a, b) => (a < b ? -1 : a > b ? 1 : 0))
  for (const dir of dirs) {
    const path = newestModel(modelsDir, dir)
    if (!path) continue
    const model = readModel(path)
    const reported = report.get(dir)
    if (!reported) fail(`${dir} has a model but no line in ${reportPath}: regenerate the report from these models`)
    report.delete(dir)
    modelStats.shapes += Object.keys(model.shapes).length
    modelStats.paginated += model.paginated
    modelStats.waitable += model.waitable
    modelStats.waiters += model.waiters
    modelStats.discovered += model.discovered
    if (model.discovered > 0) modelStats.discoveredServices.push(model.title || model.sdkId || dir)
    modelStats.nonZeroDefaults += model.nonZeroDefaults
    if (model.nonZeroDefaults > 0) modelStats.servicesWithDefaults += 1
    modelStats.bytes += model.bytes
    modelStats.endpointTests += model.endpointTests
    if (model.endpointRules) modelStats.endpointRules += 1

    const entry = {
      model: dir,
      title: model.title || model.sdkId || dir,
      sdk_id: model.sdkId,
      version: model.version,
      protocol: preferred(model.protocols),
      protocols: [...model.protocols].sort(),
      operations: model.operations.length,
      status: reported.status,
    }
    if (reported.status === 'generated') {
      const s = parseSummary(reported.text, dir)
      if (s.skippedCount !== s.skipped.length) fail(`${dir}: the summary counts ${s.skippedCount} skipped operations and names ${s.skipped.length}`)
      if (s.generated + s.skipped.length !== model.operations.length) {
        fail(`${dir}: the report has ${s.generated} generated and ${s.skipped.length} skipped operations, the model has ${model.operations.length}: the report is not of these models`)
      }
      const byName = new Map(model.operations.map((id) => [shapeName(id), id]))
      const measured = measurePackage(workspace, s.package)
      written.lines += measured.lines
      written.bytes += measured.bytes
      written.rules += measured.rules
      written.endpointTests += model.endpointTests
      if (measured.auth !== 'sigv4') entry.auth = measured.auth
      if (measured.unsigned > 0) entry.unsigned = measured.unsigned
      if (measured.writtenOut) entry.written_out = true
      if (measured.unions > 0) entry.unions = measured.unions
      if (measured.modeled > 0) entry.modeled_errors = measured.modeled
      // The pages and the waiters: what the files hold has to be what the report says, and
      // with what the report says is not written, what the model marks.
      if (measured.pages !== s.pages || measured.waiters !== s.waiters) {
        fail(`${dir}: the report has ${s.pages} paginated operations and ${s.waiters} waiters, the package has ${measured.pages} and ${measured.waiters}`)
      }
      if (s.pages + s.pagesNotWritten !== model.paginated || s.waiters + s.waitersNotWritten !== model.waiters) {
        fail(`${dir}: the report has ${s.pages + s.pagesNotWritten} paginated operations and ${s.waiters + s.waitersNotWritten} waiters, the model has ${model.paginated} and ${model.waiters}`)
      }
      if (measured.pages > 0) entry.pages = measured.pages
      if (measured.waiters > 0) entry.waiters = measured.waiters
      if (measured.waited > 0) entry.waited_operations = measured.waited
      if (measured.wideJson > 0) entry.wide_json = measured.wideJson
      if (measured.floatJson > 0) entry.float_json = measured.floatJson
      if (measured.floatMembers > 0) entry.float_members = measured.floatMembers
      if (measured.events.length > 0) entry.event_functions = measured.events
      if (measured.streamed.length > 0) entry.streamed_functions = measured.streamed
      if (measured.uploaded.length > 0) entry.upload_functions = measured.uploaded
      if (measured.duplex.length > 0) entry.duplex_functions = measured.duplex
      if (measured.http2.length > 0) entry.http2_functions = measured.http2
      entry.protocol = s.protocol
      entry.package = s.package
      entry.service = s.service
      entry.generated = s.generated
      entry.structures = s.structures
      entry.enums = s.enums
      entry.errors = s.errors
      entry.skipped = s.skipped.map((name) => {
        const id = byName.get(name)
        if (!id) fail(`${dir}: the report skips ${name}, which the model does not have`)
        if (!measured.reasons.has(name)) fail(`${dir}: the report skips ${name}, and the service of ${s.package} gives no reason for it`)
        return { operation: name, kind: skipKindOf(model.shapes, id, measured.reasons.get(name)) }
      })
    } else {
      const sorted = refusal(reported.text)
      entry.generated = 0
      entry.reason = reported.text
      entry.reason_kind = sorted.kind
      entry.reason_detail = sorted.detail
    }
    services.push(entry)
  }
  if (report.size > 0) fail(`the report names models that ${modelsDir} does not have: ${[...report.keys()].join(', ')}`)
  if (services.length === 0) fail(`no models under ${modelsDir}`)

  // Totals, and the same per protocol.
  const totals = {
    services: services.length,
    operations: 0,
    generated_services: 0,
    generated_operations: 0,
    skipped_operations: 0,
    services_with_skipped: 0,
    refused_services: 0,
    refused_operations: 0,
    // The structures and the unions together, as the generator's report counts them.
    structures: 0,
    // The unions among them, and the services that have one.
    unions: 0,
    services_with_unions: 0,
    enums: 0,
    errors: 0,
    // The errors that are a variant of `error.Modeled`, with their structure, and the services
    // that have one.
    modeled_errors: 0,
    services_with_modeled_errors: 0,
    shapes: modelStats.shapes,
    paginated_operations: modelStats.paginated,
    waitable_operations: modelStats.waitable,
    // The waiters of those operations, and what the generator wrote from the marks: a
    // function for a paginated operation in pages.blood, one for a waiter in waiters.blood,
    // and the operations those waiters call.
    waiters: modelStats.waiters,
    generated_pages: 0,
    services_with_pages: 0,
    generated_waiters: 0,
    services_with_waiters: 0,
    generated_waited_operations: 0,
    // What the limits page counts: operations that want a discovered endpoint, and required
    // members whose default is not the zero value.
    discovered_operations: modelStats.discovered,
    services_with_discovered: modelStats.discoveredServices,
    required_members_with_default: modelStats.nonZeroDefaults,
    services_with_such_defaults: modelStats.servicesWithDefaults,
    // The size of the models read, and of what the generator wrote from them.
    model_bytes: modelStats.bytes,
    generated_lines: written.lines,
    generated_bytes: written.bytes,
    // Endpoints: the models with a rule set, the tests of the rule sets the models carry
    // (all of them, and those of the generated services), and the size of the rule sets the
    // generator wrote next to the clients.
    endpoint_rule_sets: modelStats.endpointRules,
    endpoint_tests: modelStats.endpointTests,
    generated_endpoint_tests: written.endpointTests,
    generated_endpoint_rules_bytes: written.rules,
    // Authentication other than a signature, as the generated clients say it: the services
    // that take a bearer token, and the operations sent without a signature.
    bearer_services: 0,
    unsigned_operations: 0,
    services_with_unsigned: 0,
    // What the generator writes out because one derive cannot do it: whole clients, and the
    // JSON of single structures.
    written_out_clients: 0,
    wide_json_structures: 0,
    services_with_wide_json: 0,
    // The JSON structures written out because one of their members is a float, and the
    // floats in the JSON bodies of REST inputs and outputs, which are marked `float: true`.
    float_json_structures: 0,
    services_with_float_json: 0,
    float_body_members: 0,
    services_with_float_body_members: 0,
    // What is read as it arrives: the operations that answer with events, and the variants
    // that hand a payload over in pieces (`{operation}_stream`), which are counted beside
    // the operations and not among them.
    event_stream_operations: 0,
    services_with_event_streams: 0,
    streamed_variants: 0,
    services_with_streamed_variants: 0,
    upload_variants: 0,
    services_with_upload_variants: 0,
    // What goes over HTTP/2: the operations that are sent events while they answer, and those
    // that only answer with events and whose service sends them over nothing else.
    duplex_operations: 0,
    services_with_duplex: 0,
    http2_event_operations: 0,
    services_with_http2_events: 0,
  }
  const auth = { bearer: [], unsigned: [] }
  const writtenOut = { clients: [], json: [] }
  const streams = { events: [], streamed: [], uploaded: [], duplex: [], http2: [] }
  const perProtocol = new Map()
  const perRefusal = new Map()
  const perSkip = new Map()
  for (const s of services) {
    let p = perProtocol.get(s.protocol)
    if (!p) {
      p = { name: s.protocol, services: 0, offered_by: 0, operations: 0, generated_services: 0, generated_operations: 0, skipped_operations: 0 }
      perProtocol.set(s.protocol, p)
    }
    totals.operations += s.operations
    p.services += 1
    p.operations += s.operations
    if (s.status === 'generated') {
      totals.generated_services += 1
      totals.generated_operations += s.generated
      totals.skipped_operations += s.skipped.length
      if (s.skipped.length > 0) totals.services_with_skipped += 1
      if (s.auth === 'bearer') {
        totals.bearer_services += 1
        auth.bearer.push({ model: s.model, title: s.title })
      } else if (s.auth) {
        fail(`${s.model}: the generated client says auth: "${s.auth}", which this script does not know`)
      }
      if (s.pages) {
        totals.generated_pages += s.pages
        totals.services_with_pages += 1
      }
      if (s.waiters) {
        totals.generated_waiters += s.waiters
        totals.services_with_waiters += 1
        totals.generated_waited_operations += s.waited_operations
      }
      if (s.unsigned) {
        totals.unsigned_operations += s.unsigned
        totals.services_with_unsigned += 1
        auth.unsigned.push({ model: s.model, title: s.title, operations: s.unsigned })
      }
      if (s.written_out) {
        totals.written_out_clients += 1
        writtenOut.clients.push({ model: s.model, title: s.title, operations: s.generated })
      }
      if (s.unions) {
        totals.unions += s.unions
        totals.services_with_unions += 1
      }
      if (s.modeled_errors) {
        totals.modeled_errors += s.modeled_errors
        totals.services_with_modeled_errors += 1
      }
      if (s.wide_json) {
        totals.wide_json_structures += s.wide_json
        totals.services_with_wide_json += 1
        writtenOut.json.push({ model: s.model, title: s.title, structures: s.wide_json })
      }
      if (s.float_json) {
        totals.float_json_structures += s.float_json
        totals.services_with_float_json += 1
      }
      if (s.float_members) {
        totals.float_body_members += s.float_members
        totals.services_with_float_body_members += 1
      }
      if (s.event_functions) {
        totals.event_stream_operations += s.event_functions.length
        totals.services_with_event_streams += 1
        streams.events.push({ model: s.model, title: s.title, package: s.package, functions: s.event_functions })
      }
      if (s.streamed_functions) {
        totals.streamed_variants += s.streamed_functions.length
        totals.services_with_streamed_variants += 1
        streams.streamed.push({ model: s.model, title: s.title, package: s.package, functions: s.streamed_functions })
      }
      if (s.upload_functions) {
        totals.upload_variants += s.upload_functions.length
        totals.services_with_upload_variants += 1
        streams.uploaded.push({ model: s.model, title: s.title, package: s.package, functions: s.upload_functions })
      }
      if (s.duplex_functions) {
        totals.duplex_operations += s.duplex_functions.length
        totals.services_with_duplex += 1
        streams.duplex.push({ model: s.model, title: s.title, package: s.package, functions: s.duplex_functions })
      }
      if (s.http2_functions) {
        totals.http2_event_operations += s.http2_functions.length
        totals.services_with_http2_events += 1
        streams.http2.push({ model: s.model, title: s.title, package: s.package, functions: s.http2_functions })
      }
      totals.structures += s.structures
      totals.enums += s.enums
      totals.errors += s.errors
      p.generated_services += 1
      p.generated_operations += s.generated
      p.skipped_operations += s.skipped.length
      for (const skip of s.skipped) {
        let k = perSkip.get(skip.kind)
        if (!k) {
          k = { kind: skip.kind, label: SKIP_LABELS[skip.kind], operations: 0, services: new Set() }
          perSkip.set(skip.kind, k)
        }
        k.operations += 1
        k.services.add(s.model)
      }
    } else {
      totals.refused_services += 1
      totals.refused_operations += s.operations
      const key = s.reason_kind === 'protocol' ? `protocol:${s.reason_detail}` : s.reason_kind
      let r = perRefusal.get(key)
      if (!r) {
        r = { kind: s.reason_kind, detail: s.reason_kind === 'protocol' ? s.reason_detail : '', services: 0, operations: 0, models: [] }
        perRefusal.set(key, r)
      }
      r.services += 1
      r.operations += s.operations
      r.models.push(s.model)
    }
  }

  const order = (name) => {
    const at = PREFERENCE.indexOf(name)
    return at < 0 ? PREFERENCE.length : at
  }
  const protocols = [...perProtocol.values()].sort((a, b) => order(a.name) - order(b.name) || (a.name < b.name ? -1 : 1))
  // `services` counts a service under one protocol; `offered_by` counts every service whose
  // model names the protocol, whichever one its client speaks.
  for (const p of protocols) p.offered_by = services.filter((s) => s.protocols.includes(p.name)).length
  const refusals = [...perRefusal.values()].sort((a, b) => b.operations - a.operations || (a.kind + a.detail < b.kind + b.detail ? -1 : 1))
  const skipOrder = Object.keys(SKIP_LABELS)
  const skips = [...perSkip.values()]
    .sort((a, b) => skipOrder.indexOf(a.kind) - skipOrder.indexOf(b.kind))
    .map((k) => ({ kind: k.kind, label: k.label, operations: k.operations, services: k.services.size }))

  const out = {
    '//': 'Written by docs/scripts/coverage.mjs from the Smithy models and the report of scripts/generate.sh --all. Do not edit.',
    totals,
    protocols,
    refusals,
    skips,
    auth,
    written_out: writtenOut,
    streams,
    services,
  }
  writeFileSync(outPath, `${JSON.stringify(out, null, 2)}\n`)
  console.log(
    `${outPath}: ${totals.services} services, ${totals.operations} operations; generated ${totals.generated_services} services, ${totals.generated_operations} operations; ${totals.skipped_operations} operations skipped in ${totals.services_with_skipped} services; ${totals.refused_services} services refused`,
  )
}

main()
