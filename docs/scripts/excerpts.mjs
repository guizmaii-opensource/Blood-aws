// What the hand-written pages quote from the sources, by name instead of by copy.
//
// `pages.mjs` writes each entry into docs/.vitepress/excerpts/ when the site is built, and a
// page includes it:
//
//   <<< @/.vitepress/excerpts/error.blood             a declaration, as it is written
//   <!--@include: @/.vitepress/excerpts/config.md-->  a table of a structure's fields
//
// A declaration that is renamed or removed fails the build here, with its name, instead of
// leaving a page that describes code that is gone.
import { declaration, serviceExcerpt, structFields } from './lib/blood.mjs'
import { read } from './lib/repo.mjs'

/** A structure that stands for a string enum, and the constants declared after it. */
function enumSource(text, name) {
  const lines = text.split('\n')
  const head = declaration(text, 'struct', name)
  const at = lines.findIndex((line) => line.startsWith(`pub struct ${name} {`))
  let i = at
  while (i < lines.length && lines[i] !== '}') i++
  const constants = []
  for (let j = i + 1; j < lines.length; j++) {
    if (lines[j].startsWith(`pub const ${name}.`)) constants.push(lines[j])
    else if (lines[j].trim() !== '' || constants.length > 0) break
  }
  if (constants.length === 0) throw new Error(`no constants after struct ${name}`)
  return [head, '', ...constants].join('\n')
}

const decl = (file, kind, name, options) => () => declaration(read(file), kind, name, options)
const service = (file, fns) => () => serviceExcerpt(read(file), fns)
const stringEnum = (file, name) => () => enumSource(read(file), name)
const comment = (text) => () => `// ${text}`

/** `name -> parts`: the parts are joined by a blank line. */
export const SOURCES = {
  // The landing page: what a generated package says, and nothing more.
  'declarations.blood': [
    decl('aws/scheduler/types.blood', 'struct', 'GetScheduleInput'),
    service('aws/scheduler/service.blood', ['get_schedule']),
  ],

  // The runtime, where a guide page explains a declaration.
  'api.blood': [decl('aws/call.blood', 'struct', 'Api')],
  'request.blood': [decl('aws/call.blood', 'struct', 'Request')],
  'call.blood': [decl('aws/call.blood', 'service', 'Call')],
  'call-live.blood': [decl('aws/call.blood', 'layer', 'Call.Live')],
  'call-retry.blood': [decl('aws/call.blood', 'layer', 'Call.Retry')],
  'call-logged.blood': [decl('aws/call.blood', 'layer', 'Call.Logged')],
  'retry-policy.blood': [decl('aws/call.blood', 'struct', 'RetryPolicy'), decl('aws/call.blood', 'fn', 'RetryPolicy.delay_ms')],
  'config.blood': [decl('aws/config.blood', 'struct', 'Config'), decl('aws/config.blood', 'fn', 'Config.from_env')],
  'dns-suffix.blood': [decl('aws/config.blood', 'fn', 'dns_suffix')],
  'credentials.blood': [
    decl('aws/credentials.blood', 'struct', 'Credentials'),
    decl('aws/credentials.blood', 'service', 'CredentialsProvider'),
    decl('aws/credentials.blood', 'layer', 'CredentialsProvider.Static'),
  ],
  'error.blood': [decl('aws/error.blood', 'enum', 'ErrorKind'), decl('aws/error.blood', 'struct', 'Error')],
  'error-functions.blood': [decl('aws/error.blood', 'fn', 'Error.describe'), decl('aws/error.blood', 'fn', 'Error.is')],
  'http.blood': [
    decl('aws/http.blood', 'struct', 'Header'),
    decl('aws/http.blood', 'struct', 'HttpRequest'),
    decl('aws/http.blood', 'struct', 'HttpResponse'),
  ],
  'transport.blood': [decl('aws/http.blood', 'service', 'Transport'), decl('aws/sigv4.blood', 'service', 'Signer')],
  'boxed.blood': [decl('aws/boxed.blood', 'struct', 'Boxed')],
  'client-deriver.blood': [decl('aws/client.blood', 'trait', 'api'), decl('aws/client.blood', 'trait', 'op'), decl('aws/client.blood', 'trait', 'Client')],
  'crt-options.blood': [decl('aws/crt/crt.blood', 'struct', 'Options'), decl('aws/crt/crt.blood', 'fn', 'Options.from_env')],
  'crt-layers.blood': [decl('aws/crt/crt.blood', 'layer', 'Live'), decl('aws/crt/crt.blood', 'layer', 'Live.WithProvider')],
  'crt-native.blood': [decl('aws/crt/crt.blood', 'service', 'Native')],

  // A generated package, file by file.
  'generated-json.blood': [decl('aws/sqs/types.blood', 'struct', 'ListQueuesRequest')],
  'generated-rest.blood': [decl('aws/scheduler/types.blood', 'struct', 'GetScheduleInput')],
  'generated-xml.blood': [decl('aws/s3/types.blood', 'struct', 'Tag')],
  'generated-union.blood': [decl('aws/s3/types.blood', 'struct', 'AnalyticsFilter')],
  'generated-enum.blood': [stringEnum('aws/dynamodb/enums.blood', 'BillingMode')],
  'generated-service-json.blood': [comment('aws/sqs/service.blood'), service('aws/sqs/service.blood', ['send_message'])],
  'generated-service-rest.blood': [comment('aws/scheduler/service.blood'), service('aws/scheduler/service.blood', ['create_schedule_group'])],
  'generated-service-xml.blood': [comment('aws/s3/service.blood'), service('aws/s3/service.blood', ['put_object', 'delete_objects'])],
}

/**
 * `name -> { file, struct, columns }`: a table with a row for each field of a structure.
 * `as: 'keys'` writes the fields as the keys of an attribute: `label: "..."`, `flattened: true`.
 */
export const TABLES = {
  'config.md': { file: 'aws/config.blood', struct: 'Config' },
  'credentials.md': { file: 'aws/credentials.blood', struct: 'Credentials' },
  'error.md': { file: 'aws/error.blood', struct: 'Error' },
  'retry-policy.md': { file: 'aws/call.blood', struct: 'RetryPolicy' },
  'request.md': { file: 'aws/call.blood', struct: 'Request' },
  'crt-options.md': { file: 'aws/crt/crt.blood', struct: 'Options' },
  'http-parts.md': { file: 'aws/rest.blood', struct: 'HttpParts' },
  'keys-api.md': { file: 'aws/call.blood', struct: 'Api', as: 'keys' },
  'keys-op.md': { file: 'aws/rest.blood', struct: 'RestOp', as: 'keys' },
  'keys-http.md': { file: 'aws/rest.blood', struct: 'HttpAttrs', as: 'keys' },
  'keys-xml.md': { file: 'aws/xml_value.blood', struct: 'XmlAttrs', as: 'keys' },
}

const cell = (text) => text.replace(/\|/g, '\\|')

/** The prose of a `///` comment, safe in a table cell: nothing in it is read as HTML or as a template. */
function prose(text) {
  return text
    .split(/(`[^`]*`)/)
    .map((part, at) => (at % 2 === 1 ? part : part.replace(/&/g, '&amp;').replace(/</g, '&lt;').replace(/\{\{/g, '&#123;&#123;')))
    .join('')
}

/**
 * What a field's comment says. A field without one is often explained by the comment of the
 * field before it (`ns_prefix` and `ns_uri`, `key` and `value`): the table then points there.
 */
function meaning(fields, at) {
  const field = fields[at]
  if (field.doc !== '') return field.doc
  for (let i = at - 1; i >= 0; i--) {
    if (fields[i].doc === '') continue
    const names = new RegExp('[`<]' + field.name.replace(/^r#/, '') + '[`>]')
    return names.test(fields[i].doc) ? `See \`${fields[i].name}\`.` : ''
  }
  return ''
}

function fieldsTable({ file, struct, as }) {
  const fields = structFields(declaration(read(file), 'struct', struct))
  if (fields.length === 0) throw new Error(`struct ${struct} of ${file} has no fields`)
  const out = []
  if (as === 'keys') {
    out.push('| Key | Value | Meaning |', '|---|---|---|')
    fields.forEach((f, at) => {
      const value = f.type === 'bool' ? '`true`' : f.type === 'str' ? 'text' : `\`${f.type}\``
      out.push(`| \`${f.name}\` | ${value} | ${cell(prose(meaning(fields, at)))} |`)
    })
  } else {
    out.push('| Field | Type | Default | Meaning |', '|---|---|---|---|')
    fields.forEach((f, at) => {
      out.push(`| \`${f.name}\` | \`${cell(f.type)}\` | ${f.default === '' ? 'required' : `\`${cell(f.default)}\``} | ${cell(prose(meaning(fields, at)))} |`)
    })
  }
  return out.join('\n') + '\n'
}

/** `{ name: text }` for every excerpt and table. */
export function excerpts() {
  const out = {}
  for (const [name, parts] of Object.entries(SOURCES)) {
    try {
      out[name] = parts.map((part) => part()).join('\n\n') + '\n'
    } catch (e) {
      throw new Error(`excerpt ${name}: ${e.message}`)
    }
  }
  for (const [name, spec] of Object.entries(TABLES)) {
    try {
      out[name] = fieldsTable(spec)
    } catch (e) {
      throw new Error(`table ${name}: ${e.message}`)
    }
  }
  return out
}
