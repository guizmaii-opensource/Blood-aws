#!/usr/bin/env node
// Writes the pages of the website that are read out of the sources:
//
//   docs/reference/api/*.md   the runtime's public items, from the `///` comments and the
//                             signatures in aws/*.blood and aws/crt/crt.blood
//   docs/services/<client>.md one page for each generated client that is checked in, from
//                             aws/<client>/service.blood
//   docs/.vitepress/excerpts/ the declarations and tables the hand-written pages quote
//                             (see excerpts.mjs)
//
// `npm run build` and `npm run dev` run it first. None of this is checked in: it is whatever
// the sources say when the site is built. It also checks what VitePress would let through:
// that every `<<< @/file#region` of a page names a file and a region that exist, and that the
// picture a link to the site is shown with was drawn from today's numbers (see card.mjs).
import { existsSync, mkdirSync, readFileSync, readdirSync, rmSync, writeFileSync } from 'node:fs'
import { join, relative } from 'node:path'
import { DOCS, clients, examples, exists, read, runtimeSources } from './lib/repo.mjs'
import { docToMarkdown, escapeHtml, firstSentence, modelOperations, scanSource } from './lib/blood.mjs'
import { excerpts } from './excerpts.mjs'
import { cardProblem } from './card.mjs'

/** A client with more operations than this lists them in the page, not in the outline beside it. */
const OUTLINED_OPERATIONS = 40
const MARK = 'generated: true'

function write(rel, text) {
  const path = join(DOCS, rel)
  mkdirSync(join(path, '..'), { recursive: true })
  writeFileSync(path, text)
}

/** Removes the pages an earlier run wrote, so a client that is gone leaves no page. */
/** The `///` comment above each public function of a generated file, on one line, with the function's first line. */
function documentedFunctions(text) {
  const out = []
  const lines = text.split('\n')
  lines.forEach((line, at) => {
    if (!line.startsWith('pub fn ')) return
    const doc = []
    for (let i = at - 1; i >= 0 && lines[i].startsWith('///'); i--) doc.unshift(lines[i].slice(3).trim())
    let end = at
    while (end < lines.length - 1 && lines[end] !== '}') end++
    out.push({ fn: /^pub fn (\w+)\(/.exec(line)[1], doc: doc.join(' '), body: lines.slice(at, end + 1).join('\n') })
  })
  return out
}

/**
 * The functions of a generated pages.blood, by name: which member of an answer is the token
 * of the next request, and whether a false `IsTruncated` ends the pages too, as the comment
 * the generator writes says it.
 */
function pagesOf(dir) {
  const path = `aws/${dir}/pages.blood`
  const out = new Map()
  if (!exists(path)) return out
  for (const f of documentedFunctions(read(path))) {
    // The second sentence is there where the answer has an `IsTruncated` beside its token.
    const m = /`([^`]+)` of an answer is `([^`]+)` of the next request\.( An answer whose `IsTruncated` is false is the last page, whatever token it names\.)?$/.exec(f.doc)
    if (!m) throw new Error(`${path}: the comment of ${f.fn} does not name its tokens`)
    out.set(f.fn, { fn: f.fn, output: m[1], input: m[2], truncated: m[3] !== undefined })
  }
  return out
}

/** The waiters of a generated waiters.blood, by the function of the service each one calls. */
function waitersOf(dir) {
  const path = `aws/${dir}/waiters.blood`
  const out = new Map()
  if (!exists(path)) return out
  for (const f of documentedFunctions(read(path))) {
    const said = /The waiter `(\w+)`: calls `(\w+)` until its answer is the one waited for, pausing between (\d+) and (\d+) seconds\./.exec(f.doc)
    const called = /\{ => try [\w.]+\.(\w+)\(/.exec(f.body)
    if (!said || !called) throw new Error(`${path}: ${f.fn} is not laid out as the generator writes a waiter`)
    if (!out.has(called[1])) out.set(called[1], [])
    out.get(called[1]).push({ fn: f.fn, name: said[1], min: Number(said[3]), max: Number(said[4]) })
  }
  return out
}

function clean(relDir) {
  const dir = join(DOCS, relDir)
  if (!existsSync(dir)) return
  for (const name of readdirSync(dir)) {
    if (!name.endsWith('.md')) continue
    const path = join(dir, name)
    const text = readFileSync(path, 'utf8')
    const frontmatter = text.startsWith('---\n') ? text.slice(0, text.indexOf('\n---', 4) + 1) : ''
    if (frontmatter.split('\n').includes(MARK)) rmSync(path)
  }
}

const yaml = (text) => JSON.stringify(text)
const anchor = (name) => name.replace(/[^\w-]+/g, '-')
const number = (n) => n.toLocaleString('en-US')
const plural = (n, one, many = one + 's') => `${number(n)} ${n === 1 ? one : many}`

// ---------------------------------------------------------------------------------------
// The runtime API reference
// ---------------------------------------------------------------------------------------

const KIND_LABEL = { const: 'constant', fn: 'function', layer: 'layer', struct: 'structure', enum: 'enum', trait: 'trait', service: 'service' }

/** The attribute lines worth showing: what a type derives, not the list of what a deriver calls. */
function shownAttrs(attrs) {
  return attrs
    .filter((attr) => !attr.startsWith('@budget('))
    .map((attr) => attr.replace(/\n {4}uses: \[[\s\S]*?\n {4}\],?/, '').replace(/, uses: \[[^\]]*\]/, ''))
}

/** A trait that is an attribute or a deriver reads better under what a program writes. */
function describeTrait(item) {
  const deriver = item.attrs.find((attr) => attr.startsWith('@deriver('))
  if (deriver && /derive_nothing/.test(deriver)) return 'attribute'
  if (deriver) return 'deriver'
  if (/^[a-z]/.test(item.name)) return 'attribute'
  return 'trait'
}

function apiSlug(path) {
  return path.slice(path.lastIndexOf('/') + 1, -'.blood'.length)
}

function renderItem(item) {
  const full = `${item.namespace}.${item.name}`
  const kind = item.kind === 'trait' ? describeTrait(item) : KIND_LABEL[item.kind]
  const code = [...shownAttrs(item.attrs), item.code].join('\n')
  const out = []
  out.push(`### ${full} <span class="api-kind api-kind-${kind}">${kind}</span> {#${anchor(full)}}`, '')
  out.push('```blood', code, '```', '')
  if (item.doc.trim() !== '') out.push(docToMarkdown(item.doc), '')
  return out.join('\n')
}

function apiPage(path) {
  const source = scanSource(read(path))
  const slug = apiSlug(path)
  const namespaces = []
  for (const item of source.items) {
    if (!namespaces.includes(item.namespace)) namespaces.push(item.namespace)
  }
  // What a program uses first; what derived code calls last.
  namespaces.sort((a, b) => Number(a === 'aws.internal') - Number(b === 'aws.internal'))
  const lead = source.header.trim() !== '' ? source.header : ''
  const summary = lead !== '' ? firstSentence(lead.split(/\n\s*\n/)[0]) : `The public items of ${path}.`

  const out = []
  out.push('---', `title: ${yaml(path)}`, `description: ${yaml(summary.replace(/`/g, ''))}`, 'outline: [2, 3]', MARK, '---', '')
  out.push(`# ${path}`, '')
  out.push(
    `<p class="api-source">Read from <SourceLink path="${path}" />: ${plural(source.items.length, 'public item')}` +
      (source.impls.length > 0 ? `, ${plural(source.impls.length, 'trait implementation')}` : '') +
      '.</p>',
    '',
  )
  if (lead !== '') out.push(docToMarkdown(lead), '')
  if (source.items.length === 0) {
    out.push('This file has no public items: what it holds is used by the rest of the runtime.', '')
  }
  for (const namespace of namespaces) {
    const items = source.items.filter((item) => item.namespace === namespace)
    out.push(`## Namespace ${namespace} {#${anchor('ns-' + namespace)}}`, '')
    if (namespace === 'aws.internal') {
      out.push(
        'Public so that the code the derivers and the generator write can call it. A program does not call these: they change with the derivers and the generator.',
        '',
      )
    }
    for (const item of items) out.push(renderItem(item))
  }
  if (source.impls.length > 0) {
    out.push('## Trait implementations {#implementations}', '')
    out.push('```blood', ...source.impls.map((impl) => impl.code), '```', '')
  }
  write(`reference/api/${slug}.md`, out.join('\n'))
  return { path, slug, source, summary, namespaces }
}

function apiIndex(pages) {
  const out = []
  out.push('---', 'title: Runtime API', 'description: "Every public item of the aws and aws.crt packages, read from their sources."', 'outline: 2', MARK, '---', '')
  out.push('# Runtime API', '')
  const items = pages.flatMap((page) => page.source.items.map((item) => ({ ...item, page })))
  const visible = items.filter((item) => item.namespace !== 'aws.internal')
  out.push(
    `The public surface of the runtime (\`aws\`) and of the binding to the AWS Common Runtime (\`aws.crt\`): ` +
      `${plural(visible.length, 'item')} a program may use, and ${plural(items.length - visible.length, 'function')} in \`aws.internal\` that only derived and generated code calls.`,
    '',
    'These pages are written when the site is built, from the `///` comments and the signatures in the sources. They say what the code says.',
    '',
  )
  out.push('## By source file {#files}', '')
  out.push('| File | Namespaces | Public items | What it holds |', '|---|---|---:|---|')
  for (const page of pages) {
    const namespaces = page.namespaces.map((n) => `\`${n}\``).join(', ') || '-'
    out.push(`| [${page.path}](./${page.slug}) | ${namespaces} | ${page.source.items.length} | ${docToMarkdown(page.summary).replace(/\|/g, '\\|')} |`)
  }
  out.push('')
  out.push('## Every item {#items}', '')
  out.push('What a program may use, by name. The functions of `aws.internal` are on the page of their file.', '')
  out.push('| Item | Kind | File |', '|---|---|---|')
  const sorted = [...visible].sort((a, b) => {
    const x = `${a.namespace}.${a.name}`.toLowerCase()
    const y = `${b.namespace}.${b.name}`.toLowerCase()
    return x < y ? -1 : x > y ? 1 : 0
  })
  for (const item of sorted) {
    const full = `${item.namespace}.${item.name}`
    const kind = item.kind === 'trait' ? describeTrait(item) : KIND_LABEL[item.kind]
    out.push(`| [\`${full}\`](./${item.page.slug}#${anchor(full)}) | ${kind} | ${item.page.path} |`)
  }
  out.push('')
  write('reference/api/index.md', out.join('\n'))
}

// ---------------------------------------------------------------------------------------
// One page for each checked-in client
// ---------------------------------------------------------------------------------------

/** `struct -> field` for the REST inputs that carry an idempotency token. */
function tokenMembers(dir) {
  const path = `aws/${dir}/types.blood`
  const out = new Map()
  let struct = ''
  let pending = false
  for (const line of read(path).split('\n')) {
    const s = /^pub struct (\w+)/.exec(line)
    if (s) struct = s[1]
    else if (/@aws\.Http\(.*token: true/.test(line)) pending = true
    else if (pending) {
      const f = /^\s*pub ([\w#]+):/.exec(line)
      if (f) {
        out.set(struct, f[1])
        pending = false
      }
    }
  }
  return out
}

function errorCodes(dir) {
  const path = `aws/${dir}/errors.blood`
  const out = []
  let doc = []
  for (const line of read(path).split('\n')) {
    if (line.startsWith('///')) doc.push(line.replace(/^\/\/\/ ?/, ''))
    else {
      const m = /^pub const (\w+): str = "([^"]*)"/.exec(line)
      if (m) out.push({ name: m[1], code: m[2], doc: doc.join(' ') })
      if (line.trim() !== '' || m) doc = []
    }
  }
  return out
}

function clientPage(client) {
  const { service } = client
  const pkg = client.package
  const api = service.api
  const tokens = tokenMembers(client.dir)
  const errors = errorCodes(client.dir)
  const pages = pagesOf(client.dir)
  const waiters = waitersOf(client.dir)
  const waiterCount = [...waiters.values()].reduce((sum, list) => sum + list.length, 0)
  for (const fn of [...pages.keys(), ...waiters.keys()]) {
    if (!service.operations.some((op) => op.fn === fn)) throw new Error(`pages.mjs: ${pkg} has pages or a waiter for ${fn}, which is no function of its service`)
  }
  const json = api.protocol === 'awsJson1_0' || api.protocol === 'awsJson1_1'
  const query = api.protocol === 'awsQuery' || api.protocol === 'ec2Query'
  // The example programs that call this client; the one named after it is shown whole.
  const users = examples().filter((e) => read(e.path).includes(`${pkg}.`))
  const first = service.operations.find((op) => op.input !== '') || service.operations[0]
  // The operations of the model, which a `_stream` or an `_upload` variant adds no one to: the
  // functions of the service are the operations and their variants.
  const operationCount = modelOperations(service.operations)
  const variantCount = service.operations.length - operationCount

  const out = []
  out.push(
    '---',
    `title: ${yaml(client.title)}`,
    `description: ${yaml(`The generated client ${pkg}: ${operationCount} operations of ${client.title}.`)}`,
    // The outline names each operation of a small client. A large one has the filter instead.
    service.operations.length > OUTLINED_OPERATIONS ? 'outline: 2' : 'outline: [2, 3]',
    MARK,
    '---',
    '',
  )
  out.push(`# ${escapeHtml(client.title)}`, '')
  out.push(
    '<div class="svc-facts" v-pre>',
    `<div><span>Package</span><code>${escapeHtml(pkg)}</code></div>`,
    `<div><span>Service</span><code>${escapeHtml(`${pkg}.${service.name}`)}</code></div>`,
    `<div><span>Protocol</span><code>${escapeHtml(api.protocol || '')}</code></div>`,
    `<div><span>API version</span><code>${escapeHtml(api.version || '')}</code></div>`,
    `<div><span>Operations</span><b>${number(operationCount)}</b></div>`,
    `<div><span>Structures</span><b>${number(client.structures)}</b></div>`,
    `<div><span>Unions</span><b>${number(client.unions)}</b></div>`,
    `<div><span>Enums</span><b>${number(client.enums)}</b></div>`,
    `<div><span>Error codes</span><b>${number(client.errors)}</b></div>`,
    `<div><span>Paginated</span><b>${number(pages.size)}</b></div>`,
    `<div><span>Waiters</span><b>${number(waiterCount)}</b></div>`,
    '</div>',
    '',
  )
  if (service.doc.trim() !== '') out.push('> ' + docToMarkdown(service.doc).split('\n').join('\n> '), '')
  out.push(
    `Generated by \`aws.codegen\` from \`${service.generated_from}\` of AWS's API models, into <SourceLink path="aws/${client.dir}" />: ` +
      `${number(client.lines)} lines. This page is read from <SourceLink path="${client.path}" /> when the site is built.`,
    '',
  )

  out.push('## Use it {#use}', '')
  out.push(
    `- Depend on the package: \`Dep { name: "${pkg}" }\` in your \`package.blood\`.`,
    `- Provide its layer, \`${pkg}.${service.name}.Live\`, on top of \`aws.Call\`: see [Wiring a program](../guide/wiring).`,
    `- A function that calls it says \`needs { ${pkg}.${service.name} } fails { aws.Error }\`, and an operation is a function of the service: \`${pkg}.${service.name}.${first ? first.fn : 'operation'}(...)\`. [Calling services](../guide/calling-services) shows how requests are built and answers read.`,
    '',
  )
  if (client.unions > 0) {
    out.push(
      `The ${plural(client.unions, 'union')} of this package ${client.unions === 1 ? 'is an `enum`' : 'are `enum`s'}, with a variant for each member and \`Unknown\`: ` +
        'in 0.4.0 a union was a structure of optional members. ' +
        'See [Unions](../project/limits#unions).',
      '',
    )
  }
  if (pages.size > 0 || waiterCount > 0) {
    const parts = []
    if (pages.size > 0) {
      parts.push(
        `\`${pkg}.pages\` has a function for ${pages.size === 1 ? 'the one paginated operation' : `each of the ${number(pages.size)} paginated operations`}, which gives the next page`,
      )
    }
    if (waiterCount > 0) {
      parts.push(`\`${pkg}.waiters\` has ${plural(waiterCount, 'waiter')}, on ${plural(waiters.size, 'operation')}`)
    }
    out.push(
      `${parts.join(', and ')}. New in 0.5.0. ` +
        'Each is named under its operation below. See ' +
        [pages.size > 0 ? '[Pagination](../guide/pagination-concurrency#pagination)' : '', waiterCount > 0 ? '[Waiting for a resource](../guide/pagination-concurrency#waiting-for-a-resource)' : '']
          .filter((link) => link !== '')
          .join(' and ') +
        '.',
      '',
    )
  }
  if (client.presign > 0) {
    out.push(
      `\`${pkg}.presign\` has ${plural(client.presign, 'function')}, one for each operation but those that answer with events: ` +
        'each gives the request with its signature in its URL, and sends nothing. New in 0.5.0. See [Presigned URLs](../guide/s3#presigned).',
      '',
    )
  }
  const own = users.find((e) => e.name === client.dir)
  const others = users.filter((e) => e !== own)
  if (own) {
    out.push(
      `A whole program with this client is in the repository, <SourceLink path="${own.path}" />. \`scripts/integration.sh ${own.name}\` runs it against AWS Emulator.`,
      '',
      `::: details The program, ${number(own.lines)} lines`,
      `<<< @/../${own.path}{blood}`,
      ':::',
      '',
    )
  }
  if (others.length > 0) {
    out.push(
      `${own ? 'It is also called by' : 'In the repository it is called by'} ${others.map((e) => `<SourceLink path="${e.path}" />`).join(', ')}: see [the example programs](../guide/examples).`,
      '',
    )
  }
  out.push('## The service {#service}', '')
  if (service.written_out) {
    out.push(
      `What \`${pkg}.${service.name}.api()\` returns, which is all the client knows about the service. ` +
        `This service is one of the few too large for one derive, so the generator writes \`${service.name}.api\` and \`${service.name}.Live\` out ` +
        'instead of leaving them to `@derive(aws.Client)`: see [Generated packages](../reference/generated-packages#written-out).',
      '',
    )
  } else {
    out.push('What `@aws.api(...)` says on the declaration, which is all the client knows about the service:', '')
  }
  out.push('| Key | Value |', '|---|---|')
  for (const key of ['sdk_id', 'endpoint_prefix', 'signing_name', 'protocol', 'version', 'target_prefix', 'xml_namespace', 'auth', 'endpoint_rules']) {
    if (api[key] !== undefined) out.push(`| \`${key}\` | \`${String(api[key]).replace(/\|/g, '\\|')}\` |`)
  }
  out.push('')
  if (api.endpoint_rules !== undefined && client.rules) {
    const handing = modelOperations(service.operations.filter((op) => op.endpoint_params !== ''))
    out.push(
      `Where a call goes is not in that table: \`${api.endpoint_rules}\` returns the endpoint rule set of the model, a JSON document, ` +
        `and \`aws.Call.Live\` evaluates it for every call. It is in <SourceLink path="${client.rules.path}" /> (${number(Math.round(client.rules.bytes / 1024))} KB)` +
        (handing > 0
          ? `, with the functions through which ${plural(handing, 'operation')} of the ${number(operationCount)} hand the rules members of their input`
          : '') +
        '. See [Where a call goes](../guide/endpoints).',
      '',
    )
  }

  // Endpoint discovery, where the model has it: the operation that is asked, the operations
  // that must go where it says and those that can (`discovered` and `discoverable`).
  if (api.discovery !== undefined) {
    const marked = (key) => String(api[key] || '').split(' ').filter((name) => name !== '')
    const must = marked('discovered')
    const may = marked('discoverable')
    const parts = []
    if (must.length > 0) parts.push(`${plural(must.length, 'operation')} must go to an address that \`${api.discovery}\` returns (\`discovered\`)`)
    if (may.length > 0) {
      parts.push(
        `${plural(may.length, 'operation')} can go to an address that \`${api.discovery}\` returns, and the regional endpoint handles ${may.length === 1 ? 'it' : 'them'} too (\`discoverable\`)`,
      )
    }
    if (parts.length > 0) {
      out.push(
        `Endpoint discovery: ${parts.join(', and ')}. The layer \`aws.Call.Discovery\` looks the address up` +
          (may.length === 0 ? '' : must.length === 0 ? ' only where `aws.Config.endpoint_discovery` is `.Enabled`' : ', for those that can only where `aws.Config.endpoint_discovery` is `.Enabled`') +
          '. See [Endpoint discovery](../guide/endpoints#discovery).',
        '',
      )
    }
  }

  // What an operation answers with: a structure of the package, or one with the rest of the
  // answer as it arrives.
  const responseOf = (pkg, output) => {
    if (output === '') return 'none'
    const type = (name) => `<code>${escapeHtml(`${pkg}.${name}`)}</code>`
    const streamed = /^aws\.Streamed<(\w+)>$/.exec(output)
    if (streamed) {
      return `${type(streamed[1])} without its payload, and the payload <a href="../guide/streams#bytes">as it arrives</a>: an <code>aws.Streamed</code>, which has to be closed`
    }
    const events = /^aws\.Events<(\w+), (\w+)>$/.exec(output)
    if (events) {
      return `${type(events[1])}, and its <a href="../guide/streams#events">events as they arrive</a>, each a ${type(events[2])}: an <code>aws.Events</code>, which has to be closed`
    }
    const upload = /^aws\.Upload<([\w.]+)>$/.exec(output)
    if (upload) {
      const stored = upload[1] === 'aws.NoOutput' ? '<code>aws.NoOutput</code>, since the operation has no output' : type(upload[1])
      return `an <code>aws.Upload</code>, which takes the body <a href="../guide/streams#uploads">piece by piece</a> and has to be closed; its <code>finish</code> gives ${stored}`
    }
    const duplex = /^aws\.Duplex<(\w+), (\w+), (\w+)>$/.exec(output)
    if (duplex) {
      return `an <code>aws.Duplex</code>, which is <a href="../guide/streams#duplex">sent events</a>, each a ${type(duplex[1])}, while the service answers, and has to be closed; its <code>answer</code> gives ${type(duplex[2])} and the events of the service as they arrive, each a ${type(duplex[3])}`
    }
    if (output.startsWith('aws.')) throw new Error(`pages.mjs: an operation of ${pkg} returns ${output}, which this script cannot describe`)
    return type(output)
  }

  out.push(`## Operations {#operations}`, '')
  out.push(
    `${plural(operationCount, 'operation')}` +
      (variantCount > 0 ? `, in ${plural(service.operations.length, 'function')}` : '') +
      (service.skipped.length > 0 ? `, and ${plural(service.skipped.length, 'operation')} of the model the generator [leaves out](#skipped)` : '') +
      '. Each is a function of the service: it takes one request structure, or nothing, and fails with `aws.Error`.' +
      (variantCount > 0
        ? ` ${plural(variantCount, 'function')} of them ${variantCount === 1 ? 'is a variant' : 'are variants'}: an operation once more, under a name that ends in \`_stream\` or \`_upload\`, and no operation of its own.`
        : '') +
      (service.operations.some((op) => op.options !== '')
        ? ' A function whose name ends in `_upload` takes an `aws.UploadOptions` as well, and has its body [written piece by piece](../guide/streams#uploads).'
        : '') +
      (service.operations.some((op) => /^aws\.Duplex</.test(op.output))
        ? ' A function that returns an `aws.Duplex` is [sent events while it answers](../guide/streams#duplex).'
        : ''),
    '',
  )
  out.push('<OperationFilter />', '')
  for (const op of service.operations) {
    const errorList = op.errors.map((e) => `<code>${escapeHtml(e)}</code>`).join(' ')
    const words = [op.fn, op.name, op.input, op.options, op.output, op.method, op.uri].join(' ').toLowerCase()
    out.push(`<section class="op" data-op="${escapeHtml(words)}">`, '')
    out.push(`### ${op.fn} {#${anchor(op.fn)}}`, '')
    out.push('<div class="op-body" v-pre>')
    out.push(
      `<p class="op-sig"><code>${escapeHtml(`${pkg}.${service.name}.`)}<b>${escapeHtml(op.fn)}</b>(${op.input !== '' ? `<i>${escapeHtml(op.input)}</i>` : ''}${op.options !== '' ? `, <i>${escapeHtml(op.options)}</i>` : ''})` +
        `${op.output !== '' ? ` -&gt; <i>${escapeHtml(op.output)}</i>` : ''}</code></p>`,
    )
    if (op.summary !== '') out.push(`<p class="op-doc">${escapeHtml(op.summary)}</p>`)
    out.push('<dl>')
    out.push(`<dt>Operation</dt><dd><code>${escapeHtml(op.name)}</code></dd>`)
    if (op.method !== '') {
      out.push(`<dt>HTTP</dt><dd><span class="op-method op-${escapeHtml(op.method.toLowerCase())}">${escapeHtml(op.method)}</span> <code>${escapeHtml(op.uri)}</code></dd>`)
    } else if (json) {
      out.push(`<dt>HTTP</dt><dd><span class="op-method op-post">POST</span> <code>/</code> with <code>X-Amz-Target: ${escapeHtml(`${api.target_prefix}.${op.name}`)}</code></dd>`)
    } else if (query) {
      out.push(`<dt>HTTP</dt><dd><span class="op-method op-post">POST</span> <code>/</code> with a form that starts <code>${escapeHtml(`Action=${op.name}&Version=${api.version}`)}</code></dd>`)
    }
    out.push(`<dt>Request</dt><dd>${op.input !== '' ? `<code>${escapeHtml(`${pkg}.${op.input}`)}</code>` : 'none'}</dd>`)
    if (op.options !== '') {
      out.push('<dt>Body</dt><dd>written to the upload piece by piece; <code>aws.UploadOptions</code> says its length and, where the service signs the body, its SHA-256</dd>')
    }
    if (/^aws\.Duplex</.test(op.output)) {
      out.push('<dt>Body</dt><dd>the events the program sends, one event-stream message each, over HTTP/2</dd>')
    } else if (op.http2) {
      out.push('<dt>HTTP version</dt><dd>HTTP/2, which the service sends its events over and nothing else</dd>')
    }
    out.push(`<dt>Response</dt><dd>${responseOf(pkg, op.output)}</dd>`)
    const token = op.token !== '' ? op.token : tokens.get(op.input) || ''
    if (token !== '') {
      out.push(`<dt>Idempotency token</dt><dd><code>${escapeHtml(token)}</code>: the client makes one when the request leaves it unset</dd>`)
    }
    if (op.bucket !== '') out.push(`<dt>Bucket</dt><dd>the label <code>${escapeHtml(op.bucket)}</code> names the bucket the call is about</dd>`)
    if (op.host_prefix !== '') out.push(`<dt>Host prefix</dt><dd><code>${escapeHtml(op.host_prefix)}</code></dd>`)
    if (op.endpoint_params !== '') {
      out.push(`<dt>Endpoint</dt><dd><code>${escapeHtml(op.endpoint_params)}</code> gives the endpoint rules members of the request</dd>`)
    }
    if (op.auth === 'none') {
      out.push('<dt>Signature</dt><dd>none: the model leaves this operation unsigned, and it is <a href="../guide/credentials#unsigned">sent as it is</a></dd>')
    } else if (op.auth !== '') {
      out.push(`<dt>Authentication</dt><dd><code>${escapeHtml(op.auth)}</code>, which is not the service's way</dd>`)
    }
    const paged = pages.get(op.fn)
    if (paged) {
      out.push(
        `<dt>Pages</dt><dd><code>${escapeHtml(`${pkg}.pages.${paged.fn}`)}</code>: <code>${escapeHtml(paged.output)}</code> of an answer is <code>${escapeHtml(paged.input)}</code> of the next request${paged.truncated ? '. An answer whose <code>IsTruncated</code> is false is the last page' : ''}</dd>`,
      )
    }
    const waited = waiters.get(op.fn)
    if (waited) {
      out.push(
        `<dt>Waiters</dt><dd>${waited.map((w) => `<code>${escapeHtml(`${pkg}.waiters.${w.fn}`)}</code>, pausing between ${w.min} and ${w.max} seconds`).join('; ')}</dd>`,
      )
    }
    // What a request carries as a checksum of its body: aws/rest.blood (`request_of`).
    const named = 'a request that names an algorithm in <code>' + escapeHtml(op.checksum_algorithm) + '</code> is sent the checksum of that algorithm'
    if (op.checksum && op.checksum_algorithm !== '') {
      out.push(`<dt>Checksum</dt><dd>required: the client sends a CRC32 of the body in <code>x-amz-checksum-crc32</code>, whatever <code>aws.Config.request_checksums</code> says, and ${named} instead</dd>`)
    } else if (op.checksum) {
      out.push('<dt>Checksum</dt><dd>required: the client sends a CRC32 of the body in <code>x-amz-checksum-crc32</code>, whatever <code>aws.Config.request_checksums</code> says</dd>')
    } else if (op.checksum_algorithm !== '') {
      out.push(`<dt>Checksum</dt><dd>${named}, and one that names none a CRC32 of the body, unless <code>aws.Config.request_checksums</code> says <code>.WhenRequired</code></dd>`)
    }
    if (op.checksum_mode !== '') {
      out.push(
        `<dt>Checksum of the answer</dt><dd>the client asks for it with <code>${escapeHtml(op.checksum_mode)}: ENABLED</code>, unless <code>aws.Config.response_checksums</code> says <code>.WhenRequired</code> or the request asks for a range, and checks the body against the checksum the answer states, unless the answer is a range</dd>`,
      )
    }
    if (errorList !== '') out.push(`<dt>Error codes</dt><dd class="op-errors">${errorList}</dd>`)
    out.push('</dl>', '</div>', '', '</section>', '')
  }

  if (service.skipped.length > 0) {
    out.push('## Not generated {#skipped}', '')
    out.push('Operations of the model that the generator does not write, with its reason. See [Limits](../project/limits).', '')
    out.push('| Operation | Why |', '|---|---|')
    for (const skip of service.skipped) out.push(`| \`${skip.operation}\` | ${docToMarkdown(skip.reason).replace(/\|/g, '\\|')} |`)
    out.push('')
  }

  if (errors.length > 0) {
    out.push('## Error codes {#errors}', '')
    out.push(
      `The codes the model names, as constants of \`${pkg}.error\`. Match one with \`e.is(${pkg}.error.${errors[0].name})\`: see [Errors](../guide/errors).`,
      '',
    )
    if (client.modeled > 0) {
      out.push(
        `\`${pkg}.error.of(e)\` tells which of them an \`aws.Error\` is, as a variant of \`${pkg}.error.Modeled\` ` +
          `that holds the structure of the error: ${client.modeled === errors.length ? (errors.length === 1 ? 'the one code has its variant' : `each of the ${number(errors.length)} codes has its variant`) : `${number(client.modeled)} of the ${number(errors.length)} codes have a variant`}. ` +
          'See [The members of an error](../guide/errors#members).',
        '',
      )
    }
    out.push('<div class="error-codes" v-pre>', '<table>', '<thead><tr><th>Constant</th><th>Code</th><th>What the model says</th></tr></thead>', '<tbody>')
    for (const e of errors) {
      out.push(`<tr><td><code>${escapeHtml(e.name)}</code></td><td><code>${escapeHtml(e.code)}</code></td><td>${escapeHtml(e.doc !== '' ? firstSentence(e.doc) : '')}</td></tr>`)
    }
    out.push('</tbody>', '</table>', '</div>', '')
  }
  write(`services/${client.dir}.md`, out.join('\n'))
}

// ---------------------------------------------------------------------------------------

/**
 * Every `<<< @/file#region` of the pages has to name a file that exists and a region that
 * file holds. VitePress would build all the same: where it finds no such region it shows the
 * whole file.
 */
function checkSnippets() {
  const problems = []
  const walk = (dir) => {
    for (const entry of readdirSync(dir, { withFileTypes: true })) {
      if (entry.name === 'node_modules' || entry.name === 'dist' || entry.name === 'cache') continue
      const path = join(dir, entry.name)
      if (entry.isDirectory()) {
        walk(path)
        continue
      }
      if (!entry.name.endsWith('.md')) continue
      let fence = ''
      readFileSync(path, 'utf8')
        .split('\n')
        .forEach((line, at) => {
          const mark = /^\s*(```+|~~~+)/.exec(line)
          if (mark) {
            if (fence === '') fence = mark[1]
            else if (mark[1].startsWith(fence)) fence = ''
            return
          }
          if (fence !== '') return
          const quote = /^\s*<<<\s*@\/([^\s#{]+)(?:#([\w-]+))?/.exec(line)
          if (!quote) return
          const [, file, region] = quote
          const where = `${relative(DOCS, path)}:${at + 1}`
          const source = join(DOCS, file)
          if (!existsSync(source)) {
            problems.push(`${where} quotes ${file}, which does not exist`)
          } else if (region && !readFileSync(source, 'utf8').split('\n').some((text) => new RegExp(`#region ${region}\\s*$`).test(text))) {
            problems.push(`${where} quotes the region ${region} of ${file}, which holds no region of that name`)
          }
        })
    }
  }
  walk(DOCS)
  if (problems.length > 0) {
    for (const problem of problems) console.error(`pages.mjs: ${problem}`)
    process.exit(1)
  }
}

function main() {
  clean('reference/api')
  clean('services')

  const excerptsDir = join(DOCS, '.vitepress/excerpts')
  rmSync(excerptsDir, { recursive: true, force: true })
  const quoted = excerpts()
  for (const [name, text] of Object.entries(quoted)) write(`.vitepress/excerpts/${name}`, text)

  const pages = runtimeSources().map(apiPage)
  apiIndex(pages)

  const generated = clients()
  for (const client of generated) {
    // A hand-written page of the same name would be overwritten.
    const page = join(DOCS, `services/${client.dir}.md`)
    if (existsSync(page)) throw new Error(`docs/services/${client.dir}.md is not a generated page: rename it, the client ${client.package} needs that name`)
    clientPage(client)
  }

  // The examples page includes each example by name: a new one must be added there.
  const examplesPage = join(DOCS, 'guide/examples.md')
  if (existsSync(examplesPage)) {
    const text = readFileSync(examplesPage, 'utf8')
    const missing = examples().filter((e) => !text.includes(`examples/${e.name}.blood`))
    if (missing.length > 0) {
      console.error(`docs/guide/examples.md does not include: ${missing.map((e) => e.path).join(', ')}`)
      process.exit(1)
    }
  }

  checkSnippets()

  // The preview picture is checked in, and nothing here can draw it: it must not fall behind.
  const card = cardProblem()
  if (card) {
    console.error(`pages.mjs: ${card}`)
    process.exit(1)
  }

  console.log(
    `pages.mjs: ${pages.length + 1} API pages, ${generated.length} client pages (${generated.map((c) => c.dir).join(', ')}), ${Object.keys(quoted).length} excerpts`,
  )
}

main()
