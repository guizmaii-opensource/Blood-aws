// Reads facts out of the repository, so that the website states nothing a file does not.
//
// Used by the page generator (docs/scripts/pages.mjs), by the site's configuration and by
// its data loaders. Everything here is a function of the checked-in files.
import { existsSync, readFileSync, readdirSync, statSync } from 'node:fs'
import { dirname, join, resolve } from 'node:path'
import { fileURLToPath } from 'node:url'
import { modelOperations, parseService } from './blood.mjs'

/** The repository root: the directory that holds workspace.blood. */
function findRoot() {
  const starts = [dirname(fileURLToPath(import.meta.url)), process.cwd()]
  for (const start of starts) {
    let dir = resolve(start)
    for (;;) {
      if (existsSync(join(dir, 'workspace.blood'))) return dir
      const up = dirname(dir)
      if (up === dir) break
      dir = up
    }
  }
  throw new Error('cannot find workspace.blood above ' + starts.join(' or '))
}

export const ROOT = findRoot()
export const DOCS = join(ROOT, 'docs')

export function read(rel) {
  return readFileSync(join(ROOT, rel), 'utf8')
}

export function exists(rel) {
  return existsSync(join(ROOT, rel))
}

/** The files of a directory of the repository, sorted, that `keep` accepts. */
export function files(relDir, keep = () => true) {
  const dir = join(ROOT, relDir)
  if (!existsSync(dir)) return []
  return readdirSync(dir)
    .filter((name) => statSync(join(dir, name)).isFile() && keep(name))
    .sort()
    .map((name) => `${relDir}/${name}`)
}

export function directories(relDir) {
  const dir = join(ROOT, relDir)
  return readdirSync(dir)
    .filter((name) => statSync(join(dir, name)).isDirectory())
    .sort()
}

function lineCount(text) {
  if (text === '') return 0
  return text.split('\n').length - (text.endsWith('\n') ? 1 : 0)
}

function linesOf(paths) {
  return paths.reduce((sum, path) => sum + lineCount(read(path)), 0)
}

function testsIn(paths) {
  return paths.reduce((sum, path) => sum + (read(path).match(/^test "/gm) || []).length, 0)
}

function capture(text, pattern, what) {
  const m = pattern.exec(text)
  if (!m) throw new Error(`cannot find ${what}`)
  return m[1]
}

const isBlood = (name) => name.endsWith('.blood')
const isTest = (name) => name.endsWith('_tests.blood')
const isManifest = (name) => name === 'package.blood'

/** The source files of the runtime that hold its public surface, in reading order. */
export function runtimeSources() {
  const order = [
    'aws.blood', 'config.blood', 'credentials.blood', 'error.blood', 'call.blood', 'retry.blood', 'discovery.blood', 'http.blood',
    'pages.blood', 'waiter.blood', 'jmespath.blood', 'stream.blood', 'upload.blood', 'duplex.blood', 'events.blood', 'eventstream.blood',
    'types.blood', 'boxed.blood', 'client.blood', 'json_protocol.blood', 'rest.blood', 'http_value.blood',
    'rest_derive.blood', 'xml.blood', 'xml_value.blood', 'xml_derive.blood', 'xml_protocol.blood', 'sigv4.blood', 'checksum.blood',
    'rules.blood', 'partitions.blood',
  ]
  const rank = (path) => {
    const at = order.indexOf(path.slice('aws/'.length))
    return at < 0 ? order.length : at
  }
  const runtime = files('aws', (name) => isBlood(name) && !isTest(name) && !isManifest(name))
  // A file this list does not know (a new protocol) goes after the known ones, by name.
  runtime.sort((a, b) => rank(a) - rank(b) || (a < b ? -1 : 1))
  return [...runtime, 'aws/crt/crt.blood']
}

/**
 * The file the generator wrote the endpoint rule set of a client into, and its size. The file
 * also holds the functions with which operations hand the rules members of their input.
 */
function rulesOf(path) {
  return exists(path) ? { path, bytes: Buffer.byteLength(read(path)) } : null
}

/** The generated clients that are checked in: every directory of aws/ with a service.blood. */
export function clients() {
  const out = []
  for (const dir of directories('aws')) {
    const servicePath = `aws/${dir}/service.blood`
    if (!exists(servicePath)) continue
    const service = parseService(read(servicePath))
    const manifest = exists(`aws/${dir}/package.blood`) ? read(`aws/${dir}/package.blood`) : ''
    // `/// Amazon Simple Queue Service (`SQS`, API version 2012-11-05), generated from ...`
    const titled = /^\/\/\/ (.+?) \(`/m.exec(manifest)
    const count = (path, pattern) => (exists(path) ? (read(path).match(pattern) || []).length : 0)
    const sources = files(`aws/${dir}`, isBlood)
    out.push({
      dir,
      path: servicePath,
      package: service.namespace,
      title: titled ? titled[1] : service.name,
      service,
      structures: count(`aws/${dir}/types.blood`, /^pub struct /gm),
      // A union is an `enum` with a value in each variant; types.blood has no other enum.
      unions: count(`aws/${dir}/types.blood`, /^pub enum /gm),
      enums: count(`aws/${dir}/enums.blood`, /^pub struct /gm),
      errors: count(`aws/${dir}/errors.blood`, /^pub const /gm),
      // The variants of `error.Modeled` that carry the structure of an error: all but `Unknown`.
      modeled: count(`aws/${dir}/errors.blood`, /^ {4}[\w#]+\(aws\.[\w.#]+\),$/gm),
      // A function for each paginated operation, and one for each waiter: the files are there
      // only when the model has some.
      pages: count(`aws/${dir}/pages.blood`, /^pub fn /gm),
      waiters: count(`aws/${dir}/waiters.blood`, /^pub fn /gm),
      // A function for each operation that can be presigned: the file is there for Amazon S3 alone.
      presign: count(`aws/${dir}/presign.blood`, /^pub fn /gm),
      lines: linesOf(sources),
      rules: rulesOf(`aws/${dir}/endpoint_rules.blood`),
    })
  }
  return out
}

/** The runnable examples: the files of examples/ with a `main`, but for the guide's snippets. */
export function examples() {
  return files('examples', (name) => isBlood(name) && !isTest(name) && !isManifest(name) && !name.startsWith('guide'))
    .filter((path) => /^pub fn main\(/m.test(read(path)))
    .map((path) => {
      const text = read(path)
      const header = []
      for (const line of text.split('\n')) {
        if (!line.startsWith('///')) break
        header.push(line.slice(3).replace(/^ /, ''))
      }
      const name = path.slice('examples/'.length, -'.blood'.length)
      return { name, path, entry: `examples.${name}.main`, summary: header.join('\n'), lines: lineCount(text) }
    })
}

/** The numbers and versions the site quotes that a checked-in file settles. */
/** A constant of the shim: `#define NAME ((type)1 << 30)` or `#define NAME ((type)10 * 1000)`. */
function shimConstant(text, name) {
  const m = new RegExp(`^#define ${name} \\(\\(\\w+\\)([0-9 *<]+)\\)$`, 'm').exec(text)
  if (!m) throw new Error(`aws/crt/shim.c: no "#define ${name} ((type)number ...)"`)
  const shift = /^(\d+) << (\d+)$/.exec(m[1].trim())
  if (shift) return Number(shift[1]) * 2 ** Number(shift[2])
  const factors = m[1].split('*').map((f) => f.trim())
  if (!factors.every((f) => /^\d+$/.test(f))) throw new Error(`aws/crt/shim.c: cannot read the value of ${name}`)
  return factors.reduce((product, f) => product * Number(f), 1)
}

/** How many shards the workflow type-checks the generated clients in: `shard: [1, 2, 3, 4]`. */
function ciShards() {
  const m = /^\s*shard: \[([0-9, ]+)\]$/m.exec(read('.github/workflows/ci.yml'))
  if (!m) throw new Error('.github/workflows/ci.yml: no "shard: [1, 2, ...]"')
  return m[1].split(',').length
}

export function repoFacts() {
  const awsAll = files('aws', isBlood)
  const crtAll = files('aws/crt', isBlood)
  const transferAll = exists('aws/s3transfer/package.blood') ? files('aws/s3transfer', isBlood) : []
  const codegenAll = files('codegen', isBlood)
  const conformanceAll = exists('conformance/package.blood') ? files('conformance', isBlood) : []
  const examplesAll = files('examples', isBlood)
  const runtime = awsAll.filter((p) => !isTest(p) && !p.endsWith('/package.blood'))
  const codegen = codegenAll.filter((p) => !isTest(p) && !p.endsWith('/package.blood'))
  const generated = clients()
  const exampleSources = examples().map((e) => read(e.path))

  const tests = {
    aws: testsIn(awsAll),
    'aws.crt': testsIn(crtAll),
    'aws.s3transfer': testsIn(transferAll),
    'aws.codegen': testsIn(codegenAll),
    examples: testsIn(examplesAll),
  }

  const crt = []
  for (const line of read('scripts/build-crt.sh').split('\n')) {
    const m = /^([a-z0-9-]+)\|(https:\/\/github\.com\/[\w.-]+\/[\w.-]+)\|(v[\w.]+)\|([0-9a-f]{40})$/.exec(line)
    if (m) crt.push({ name: m[1], repository: m[2], tag: m[3], commit: m[4] })
  }
  if (crt.length === 0) throw new Error('cannot find the pinned CRT libraries in scripts/build-crt.sh')

  const shim = read('aws/crt/shim.c')
  const native = [...new Set(read('aws/crt/crt.blood').match(/blood_aws_[a-z_]+/g) || [])]

  return {
    library_version: capture(read('aws/aws.blood'), /pub const VERSION: str = "([^"]+)"/, 'aws.VERSION'),
    blood_version: capture(read('workspace.blood'), /toolchain: "([^"]+)"/, 'the toolchain of workspace.blood'),
    models_commit: capture(read('scripts/fetch-models.sh'), /^COMMIT=([0-9a-f]{40})$/m, 'COMMIT in scripts/fetch-models.sh'),
    emulator_key: capture(read('scripts/install-aws-emulator.sh'), /^FINGERPRINT=([0-9A-F]{40})$/m, 'FINGERPRINT in scripts/install-aws-emulator.sh'),
    crt,
    tests: { ...tests, total: Object.values(tests).reduce((a, b) => a + b, 0) },
    lines: {
      runtime: linesOf(runtime),
      runtime_tests: linesOf(awsAll.filter(isTest)),
      crt_binding: linesOf(['aws/crt/crt.blood']),
      crt_tests: linesOf(crtAll.filter(isTest)),
      shim: lineCount(shim),
      shim_check: exists('aws/crt/shim_check.c') ? lineCount(read('aws/crt/shim_check.c')) : 0,
      generator: linesOf(codegen),
      conformance: linesOf(conformanceAll.filter((p) => !isTest(p) && !p.endsWith('/package.blood'))),
      generator_tests: linesOf(codegenAll.filter(isTest)),
      clients: generated.reduce((sum, c) => sum + c.lines, 0),
      examples: linesOf(examples().map((e) => e.path)),
    },
    native_functions: native.length,
    // The limits and the error codes the C shim is built with, from its `#define`s.
    shim: {
      max_body_bytes: shimConstant(shim, 'BA_MAX_BODY'),
      max_headers_bytes: shimConstant(shim, 'BA_MAX_HEADERS'),
      stream_window_bytes: shimConstant(shim, 'BA_STREAM_WINDOW'),
      max_pools: shimConstant(shim, 'BA_MAX_POOLS'),
      acquire_wait_seconds: shimConstant(shim, 'BA_ACQUIRE_WAIT_MS') / 1000,
      stop_wait_seconds: shimConstant(shim, 'BA_STOP_WAIT_NS') / 1e9,
      max_wait_hours: shimConstant(shim, 'BA_MAX_TIMEOUT_MS') / 3600000,
      error_codes: (shim.match(/^#define BA_ERR_\w+ /gm) || []).length,
    },
    // What the binding is built with, from the constants of `aws/crt/crt.blood`.
    binding: {
      wait_slice_ms: Number(capture(read('aws/crt/crt.blood'), /^priv const WAIT_SLICE_MS: u64 = (\d+)$/m, 'WAIT_SLICE_MS in aws/crt/crt.blood')),
    },
    // The machines CI spreads the type-check of every generated client over.
    ci: { shards: ciShards() },
    // The files every generated package has, as the smallest checked-in one has them.
    // pages.blood, waiters.blood and presign.blood are left out: a package has them only when its
    // model has paginated operations or waiters, or is that of Amazon S3.
    package_files: files('aws/sqs', isBlood)
      .map((path) => path.slice('aws/sqs/'.length))
      .filter((name) => name !== 'pages.blood' && name !== 'waiters.blood' && name !== 'presign.blood'),
    clients: generated.map((c) => ({
      dir: c.dir,
      package: c.package,
      service: c.service.name,
      sdk_id: c.service.api.sdk_id || c.service.name,
      title: c.title,
      protocol: c.service.api.protocol || '',
      // Whether one of the example programs, which run against AWS Emulator, calls the client.
      in_examples: exampleSources.some((text) => text.includes(`${c.package}.`)),
      // The operations of the model, and the functions of the service: an operation with a
      // `_stream` or an `_upload` variant has two.
      operations: modelOperations(c.service.operations),
      functions: c.service.operations.length,
      // The operations that hand the endpoint rules members of their input.
      endpoint_params: modelOperations(c.service.operations.filter((op) => op.endpoint_params !== '')),
      rules_bytes: c.rules ? c.rules.bytes : 0,
      skipped: c.service.skipped.length,
      structures: c.structures,
      unions: c.unions,
      enums: c.enums,
      errors: c.errors,
      pages: c.pages,
      waiters: c.waiters,
      presign: c.presign,
      // What the operations say of checksums (`aws.protocols#httpChecksum`): how many take a
      // checksum of the request or can be asked for one of the answer, the functions whose
      // request is given a CRC32 by default, and those that ask for the checksum of the answer.
      checksum_operations: modelOperations(c.service.operations.filter((op) => op.checksum_algorithm !== '' || op.checksum_mode !== '')),
      checksum_crc32: c.service.operations.filter((op) => op.checksum_algorithm !== '' && !op.checksum).map((op) => op.fn),
      checksum_asked: c.service.operations.filter((op) => op.checksum_mode !== '').map((op) => op.fn),
      lines: c.lines,
    })),
    examples: examples().map((e) => ({ name: e.name, entry: e.entry, lines: e.lines })),
  }
}
