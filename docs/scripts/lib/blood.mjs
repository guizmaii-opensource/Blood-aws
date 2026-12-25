// Reads Blood source the way a reader does, not the way a compiler does: line by line,
// relying on how the repository's sources are laid out (`blood fmt`-style: a top-level item
// starts in column 0 and its closing brace stands alone in column 0).
//
// Two readers: `scanSource` lists the public items of a runtime file with their `///`
// comments and signatures, `parseService` reads a generated `service.blood`.

/** The text between a `(` at `text[open]` and its match, honouring strings. */
function balanced(text) {
  let depth = 0
  let inString = false
  for (let i = 0; i < text.length; i++) {
    const c = text[i]
    if (inString) {
      if (c === '\\') i++
      else if (c === '"') inString = false
      continue
    }
    if (c === '"') inString = true
    else if (c === '(' || c === '[') depth++
    else if (c === ')' || c === ']') depth--
  }
  return depth === 0
}

function stripDoc(line) {
  // `/// text` or a bare `///`.
  return line.replace(/^\s*\/\/\/ ?/, '')
}

const KINDS = [
  [/^const ([\w.]+)/, 'const'],
  [/^fn ([\w.#]+)/, 'fn'],
  [/^layer ([\w.]+)/, 'layer'],
  // A linear structure is a structure to a reader: what `linear` asks of its holder is in the code shown.
  [/^(?:linear )?struct (\w+)/, 'struct'],
  [/^enum (\w+)/, 'enum'],
  [/^trait (\w+)/, 'trait'],
  [/^(?:shareable )?(?:extern )?service (\w+)/, 'service'],
]

/**
 * The public surface of one source file.
 *
 * Returns `{ header, items, impls }`. `header` is the `///` comment in front of the first
 * `namespace` line. An item is `{ kind, name, namespace, doc, attrs, code, line }`: `code` is
 * the signature of a function or layer and the whole declaration of anything else, `attrs`
 * the attribute lines in front of it. `impls` are the `impl Trait for Type` headers.
 */
export function scanSource(text) {
  const lines = text.split('\n')
  const items = []
  const impls = []
  let header = ''
  let namespace = ''
  let doc = []
  let attrs = []
  const reset = () => {
    doc = []
    attrs = []
  }

  // Skips a body: from the line after `i` to the line that is `}` alone.
  const endOfBody = (i) => {
    let j = i + 1
    while (j < lines.length && lines[j] !== '}') j++
    return j
  }

  for (let i = 0; i < lines.length; i++) {
    const line = lines[i]
    if (line.startsWith('///')) {
      doc.push(stripDoc(line))
      continue
    }
    if (line.startsWith('@')) {
      let attr = line
      while (!balanced(attr) && i + 1 < lines.length) attr += '\n' + lines[++i]
      attrs.push(attr)
      continue
    }
    if (line.startsWith('namespace ')) {
      if (namespace === '' && doc.length > 0) header = doc.join('\n')
      namespace = line.slice('namespace '.length).trim()
      reset()
      continue
    }
    if (line.startsWith('impl')) {
      impls.push({ namespace, code: line.replace(/\s*\{\s*\}?$/, ''), line: i + 1 })
      if (!line.trimEnd().endsWith('}')) i = endOfBody(i)
      reset()
      continue
    }
    const visible = /^(pub|priv) (.*)$/.exec(line)
    if (!visible) {
      // A blank line, a plain comment or a test: whatever was collected belongs to nothing.
      if (/^test "/.test(line) && !line.trimEnd().endsWith('}')) i = endOfBody(i)
      reset()
      continue
    }
    const rest = visible[2]
    let kind = ''
    let name = ''
    for (const [pattern, k] of KINDS) {
      const m = pattern.exec(rest)
      if (m) {
        kind = k
        name = m[1]
        break
      }
    }
    const start = i
    let code = line
    if (kind === 'const') {
      // One line.
    } else if (kind === 'fn' || kind === 'layer') {
      // The signature runs to the `{` that opens the body, maybe some lines further.
      while (!(balanced(code) && code.trimEnd().endsWith('{')) && !code.trimEnd().endsWith('}') && i + 1 < lines.length) {
        code += '\n' + lines[++i]
      }
      if (code.trimEnd().endsWith('{')) {
        code = code.trimEnd().slice(0, -1).trimEnd()
        i = endOfBody(i)
      }
    } else if (kind !== '') {
      if (!line.trimEnd().endsWith('}')) {
        const end = endOfBody(i)
        code = lines.slice(i, end + 1).join('\n')
        i = end
      }
    } else {
      // Something this reader does not know: skip it whole if it has a body.
      if (line.trimEnd().endsWith('{')) i = endOfBody(i)
    }
    if (visible[1] === 'pub' && kind !== '') {
      items.push({ kind, name, namespace, doc: doc.join('\n'), attrs, code, line: start + 1 })
    }
    reset()
  }
  return { header, items, impls }
}

/**
 * The pairs of one attribute's argument list: `key: "text"`, `key: true`, and `key: a.path`,
 * which names a function (`endpoint_rules: aws.sqs.endpoint_rules`). A path is kept as text;
 * where the code calls the function instead of naming it, the call's parentheses are dropped.
 */
function attrArgs(text) {
  const out = {}
  const pattern = /(\w+): (?:"((?:[^"\\]|\\.)*)"|(true|false)\b|([A-Za-z_][\w.]*)(?:\(\))?)/g
  let m
  while ((m = pattern.exec(text))) {
    if (m[4] !== undefined) out[m[1]] = m[4]
    else out[m[1]] = m[3] !== undefined ? m[3] === 'true' : m[2].replace(/\\(.)/g, '$1')
  }
  return out
}

const NOT_AN_END = /(?:\b(?:e\.g|i\.e|etc|vs|cf|approx|incl|max|min|no)|\b[A-Z])\.$/

/** The first sentence of a paragraph of prose. */
export function firstSentence(paragraph) {
  const text = paragraph.replace(/\s+/g, ' ').trim()
  const pattern = /[.!?](?=\s|$)/g
  let m
  while ((m = pattern.exec(text))) {
    const upTo = text.slice(0, m.index + 1)
    if (NOT_AN_END.test(upTo)) continue
    return upTo
  }
  return text
}

/**
 * A generated `service.blood`: the service, its `@aws.api` values, and every operation.
 *
 * An operation is `{ fn, name, method, uri, host_prefix, bucket, checksum, checksum_algorithm,
 * checksum_mode, checksum_answers, token, input,
 * output, doc, summary, errors }`. `skipped` lists the operations of the model the generator
 * left out, with its reason.
 */
/**
 * For the largest services the generator writes `fn T.api()` and `layer T.Live` out instead of
 * leaving them to `@derive(aws.Client)`: the service then carries no `@aws.api` and no
 * `@aws.op`, and what they would say is read from the code after the service.
 */
function writtenOut(lines, from, service) {
  const byFn = new Map(service.operations.map((op) => [op.fn, op]))
  let inLayer = false
  let current = null
  for (let i = from; i < lines.length; i++) {
    const line = lines[i]
    const trimmed = line.trim()
    if (line.startsWith(`pub fn ${service.name}.api() -> aws.Api {`)) {
      const literal = /aws\.Api \{(.*)\}/.exec(lines[i + 1] || '')
      if (!literal) throw new Error(`service ${service.name}: cannot read what ${service.name}.api() returns`)
      // An empty text is a key the attribute would not give.
      service.api = Object.fromEntries(Object.entries(attrArgs(literal[1])).filter(([, value]) => value !== ''))
      service.written_out = true
    } else if (line.startsWith(`pub layer ${service.name}.Live:`)) {
      inLayer = true
    } else if (inLayer && line === '}') {
      inLayer = false
    } else if (inLayer && trimmed.startsWith('fn ')) {
      const m = /^fn ([\w#]+)\(/.exec(trimmed)
      current = m ? byFn.get(m[1]) || null : null
    } else if (inLayer && current && current.name === '') {
      // `aws.internal.call_query<In, Out>(Ec2.api(), "AcceptAddressTransfer", ...)`, where an
      // operation that authenticates its own way has
      // `aws.internal.with_auth(Ec2.api(), "none")` for `Ec2.api()`.
      let call = trimmed
      const how = /aws\.internal\.with_auth\((\w+\.api\(\)), "([^"]+)"\)/.exec(call)
      if (how) {
        current.auth = how[2]
        call = call.replace(how[0], how[1])
      }
      const m = /\.api\(\), "([^"]+)"/.exec(call)
      if (m) current.name = m[1]
      const rest = /method: "([^"]*)", uri: "([^"]*)"/.exec(trimmed)
      if (rest) {
        current.method = rest[1]
        current.uri = rest[2]
      }
    }
  }
  if (service.written_out) {
    const unnamed = service.operations.filter((op) => op.name === '')
    if (unnamed.length > 0) throw new Error(`service ${service.name}: no operation name for ${unnamed[0].fn} in ${service.name}.Live`)
  }
}

/**
 * The operations of the model a generated service has, as distinct from its functions: a
 * variant (`{operation}_stream`, `{operation}_upload`) is one more function of the operation
 * before it and names the same operation, so it is counted once.
 */
export function modelOperations(operations) {
  return new Set(operations.map((op) => op.name)).size
}

export function parseService(text) {
  const lines = text.split('\n')
  const service = { generated_from: '', namespace: '', name: '', doc: '', api: {}, operations: [], skipped: [], written_out: false }
  const from = /^\/\/ Generated by aws\.codegen from (\S+)\. Do not edit\.$/.exec(lines[0] || '')
  if (from) service.generated_from = from[1]

  let doc = []
  let op = null
  let inside = false
  for (let i = 0; i < lines.length; i++) {
    const line = lines[i]
    const trimmed = line.trim()
    if (!inside) {
      if (line.startsWith('namespace ')) service.namespace = line.slice('namespace '.length).trim()
      else if (line.startsWith('///')) doc.push(stripDoc(line))
      else if (line.startsWith('@aws.api(')) {
        let attr = line
        while (!balanced(attr) && i + 1 < lines.length) attr += '\n' + lines[++i]
        service.api = attrArgs(attr)
      } else {
        const m = /^pub (?:shareable )?service (\w+) \{/.exec(line)
        if (m) {
          service.name = m[1]
          service.doc = doc.join('\n')
          doc = []
          inside = true
        } else if (trimmed === '') doc = []
      }
      continue
    }
    if (line === '}') {
      writtenOut(lines, i + 1, service)
      break
    }
    if (trimmed.startsWith('///')) {
      doc.push(stripDoc(line))
    } else if (trimmed.startsWith('@aws.op(')) {
      let attr = trimmed
      while (!balanced(attr) && i + 1 < lines.length) attr += '\n' + lines[++i].trim()
      op = attrArgs(attr)
    } else if (trimmed.startsWith('// skipped: ')) {
      const m = /^\/\/ skipped: (\w+): (.*)$/.exec(trimmed)
      if (m) service.skipped.push({ operation: m[1], reason: m[2] })
      doc = []
    } else if (trimmed.startsWith('fn ')) {
      // One input structure or none; an operation whose body is written piece by piece takes
      // its `aws.UploadOptions` as well.
      const m = /^fn ([\w#]+)\((?:\w+: ([^,)]+)(?:, \w+: (aws\.UploadOptions))?)?\)(?: -> (.+?))? fails \{ aws\.Error \}$/.exec(trimmed)
      if (!m) throw new Error(`service ${service.name}: cannot read the operation at line ${i + 1}: ${trimmed}`)
      const paragraphs = doc.join('\n').split(/\n\s*\n/)
      const errorsAt = paragraphs.findIndex((p) => p.startsWith('Errors: '))
      const errors = errorsAt < 0 ? [] : [...paragraphs[errorsAt].matchAll(/`([^`]+)`/g)].map((e) => e[1])
      const prose = paragraphs.filter((_, at) => at !== errorsAt)
      const o = op || {}
      service.operations.push({
        fn: m[1],
        name: o.name || '',
        method: o.method || '',
        uri: o.uri || '',
        host_prefix: o.host_prefix || '',
        bucket: o.bucket || '',
        checksum: o.checksum === true,
        checksum_algorithm: o.checksum_algorithm || '',
        checksum_mode: o.checksum_mode || '',
        checksum_answers: o.checksum_answers || '',
        unsigned_payload: o.unsigned_payload === true,
        http2: o.http2 === true,
        endpoint_params: o.endpoint_params || '',
        auth: o.auth || '',
        token: o.token === true ? 'in the request' : o.token || '',
        input: m[2] || '',
        options: m[3] || '',
        output: m[4] || '',
        doc: prose.join('\n\n').trim(),
        summary: prose.length > 0 ? firstSentence(prose[0]) : '',
        errors,
      })
      doc = []
      op = null
    } else if (trimmed === '') {
      doc = []
    }
  }
  if (service.name === '') throw new Error('no `pub service` in this file')
  return service
}

/** Text for an HTML element's content. */
export function escapeHtml(text) {
  return String(text).replace(/&/g, '&amp;').replace(/</g, '&lt;').replace(/>/g, '&gt;').replace(/"/g, '&quot;')
}

/**
 * A `///` comment as Markdown that VitePress can render without reading it as HTML or as a
 * Vue template: `<` outside code becomes an entity, `{{` is broken up, and a block indented
 * by four spaces (how these comments write code) becomes a fenced block.
 */
export function docToMarkdown(doc, language = 'blood') {
  const out = []
  const lines = doc.split('\n')
  let i = 0
  const escapeProse = (line) =>
    line
      .split(/(`[^`]*`)/)
      .map((part, at) => {
        if (at % 2 === 1) return part
        return part.replace(/&/g, '&amp;').replace(/</g, '&lt;').replace(/\{\{/g, '&#123;&#123;').replace(/\}\}/g, '&#125;&#125;')
      })
      .join('')
  while (i < lines.length) {
    const line = lines[i]
    const previousBlank = i === 0 || lines[i - 1].trim() === ''
    if (line.startsWith('```')) {
      // A fenced block is code already: it goes through as it is, to its closing fence.
      out.push(line)
      i++
      while (i < lines.length && !lines[i].startsWith('```')) out.push(lines[i++])
      if (i < lines.length) out.push(lines[i++])
      continue
    }
    if (/^ {4}\S/.test(line) && previousBlank) {
      const block = []
      while (i < lines.length && (/^ {4}/.test(lines[i]) || (lines[i].trim() === '' && i + 1 < lines.length && /^ {4}/.test(lines[i + 1])))) {
        block.push(lines[i].replace(/^ {4}/, ''))
        i++
      }
      // A command line or a tree is not Blood.
      const looksLikeBlood = block.some((l) => /[{}()=]|^\s*(pub|fn|let|@)/.test(l)) && !block.every((l) => /^\s*[A-Z_]+=|^\s*(blood|scripts\/|sh |curl |eval )/.test(l) || l.trim() === '')
      out.push('```' + (looksLikeBlood ? language : 'text'), ...block, '```')
      continue
    }
    out.push(escapeProse(line))
    i++
  }
  return out.join('\n')
}

/**
 * One top-level declaration of a source file as it is written, with the `///` comment and
 * the attributes in front of it: `declaration(text, 'struct', 'Config')`. A function comes
 * with its body. Throws when the file has no such declaration, so that a page that quotes
 * one cannot outlive it.
 */
export function declaration(text, kind, name, { doc = true } = {}) {
  const lines = text.split('\n')
  const escaped = name.replace(/[.#]/g, '\\$&')
  const head = {
    struct: new RegExp(`^(pub|priv) (linear )?struct ${escaped}\\b`),
    enum: new RegExp(`^(pub|priv) enum ${escaped}\\b`),
    trait: new RegExp(`^(pub|priv) trait ${escaped}\\b`),
    service: new RegExp(`^(pub|priv) (shareable )?(extern )?service ${escaped}\\b`),
    layer: new RegExp(`^(pub|priv) layer ${escaped}\\b`),
    fn: new RegExp(`^(pub|priv) fn ${escaped}[(<]`),
    const: new RegExp(`^(pub|priv) const ${escaped}\\b`),
  }[kind]
  if (!head) throw new Error(`declaration: unknown kind ${kind}`)
  const at = lines.findIndex((line) => head.test(line))
  if (at < 0) throw new Error(`no ${kind} ${name} in the file`)
  let start = at
  for (;;) {
    const previous = lines[start - 1]
    if (previous === undefined) break
    if (previous.startsWith('///') || previous.startsWith('@')) {
      start--
    } else if (previous === ')') {
      // The end of an attribute written over several lines: `@deriver(` ... `)`.
      let open = start - 1
      while (open > 0 && !lines[open].startsWith('@')) open--
      if (!lines[open].startsWith('@')) break
      start = open
    } else break
  }
  if (!doc) while (start < at && lines[start].startsWith('///')) start++
  let end = at
  if (!/\}\s*$/.test(lines[at]) || /\{\s*$/.test(lines[at])) {
    if (kind !== 'const') {
      // To the closing brace in column 0; a signature may run over several lines first.
      while (end < lines.length - 1 && lines[end] !== '}') end++
    }
  }
  return lines.slice(start, end + 1).join('\n')
}

/**
 * The header of a generated service and the operations named, as they are written; what is
 * left out is said in a comment.
 */
export function serviceExcerpt(text, fns) {
  const lines = text.split('\n')
  const at = lines.findIndex((line) => /^pub (shareable )?service \w+ \{/.test(line))
  if (at < 0) throw new Error('no service in the file')
  let start = at
  while (start > 0 && lines[start - 1].startsWith('@')) start--
  const out = lines.slice(start, at + 1)
  const total = lines.filter((line) => /^ {4}fn /.test(line)).length
  for (const name of fns) {
    const escaped = name.replace(/#/g, '\\#')
    const fnAt = lines.findIndex((line) => new RegExp(`^ {4}fn ${escaped}\\(`).test(line))
    if (fnAt < 0) throw new Error(`no operation ${name} in the service`)
    let from = fnAt
    while (from > 0 && lines[from - 1].trim() !== '' && !/^pub /.test(lines[from - 1])) from--
    if (out.length > at - start + 1) out.push('')
    out.push(...lines.slice(from, fnAt + 1))
  }
  const left = total - fns.length
  if (left > 0) out.push('', `    // ... and ${left} more ${left === 1 ? 'operation' : 'operations'}`)
  out.push('}')
  return out.join('\n')
}

/**
 * The lines of a comment as one text. An item of a list (`- ...`) starts on a line of its
 * own, so that whoever renders the text can keep the list.
 */
function joinDoc(lines) {
  let out = ''
  for (const raw of lines) {
    const line = raw.trim()
    if (line === '') continue
    out += out === '' ? line : line.startsWith('- ') ? `\n${line}` : ` ${line}`
  }
  return out
}

/**
 * The fields of a structure's declaration: `{ name, type, default, doc, attrs }` each.
 */
export function structFields(code) {
  const fields = []
  let doc = []
  let attrs = []
  for (const line of code.split('\n').slice(1)) {
    const trimmed = line.trim()
    if (trimmed.startsWith('///')) doc.push(trimmed.replace(/^\/\/\/ ?/, ''))
    else if (trimmed.startsWith('@')) attrs.push(trimmed)
    else {
      const m = /^(?:pub )?((?:r#)?\w+): (.+?)(?: = (.+))?$/.exec(trimmed)
      if (m) fields.push({ name: m[1], type: m[2], default: m[3] === undefined ? '' : m[3], doc: joinDoc(doc), attrs })
      doc = []
      attrs = []
    }
  }
  return fields
}
