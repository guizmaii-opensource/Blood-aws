#!/usr/bin/env node
// Writes docs/data/conformance.json: what the endpoint conformance program found.
//
//     node docs/scripts/conformance.mjs REPORT [OUT_JSON]
//
// REPORT is a file with what `aws.conformance.main MODELS_DIR GENERATED_DIR` printed on its
// standard output (CI keeps it as `conformance.out` and shows it in the job summary):
//
//     blood build aws.conformance.main --release -o conformance
//     ./conformance MODELS_DIR GENERATED_DIR > conformance.out
//
// The output is a function of that file alone and is written the same way every time. The
// website quotes the endpoint tests (how many, on what, how many pass) from it and from
// nowhere else. A report this script cannot read fails it: the program's words changed, and
// this script has to follow.
import { readFileSync, writeFileSync, existsSync } from 'node:fs'
import { resolve, dirname } from 'node:path'
import { fileURLToPath } from 'node:url'

const HERE = dirname(fileURLToPath(import.meta.url))
const DEFAULT_OUT = resolve(HERE, '../data/conformance.json')

function fail(message) {
  console.error(`conformance.mjs: ${message}`)
  process.exit(1)
}

function main() {
  const args = process.argv.slice(2)
  if (args.length < 1 || args.length > 2) {
    console.error('usage: node docs/scripts/conformance.mjs REPORT [OUT_JSON]')
    process.exit(2)
  }
  const reportPath = resolve(args[0])
  const outPath = args[1] ? resolve(args[1]) : DEFAULT_OUT
  if (!existsSync(reportPath)) fail(`no report at ${reportPath}`)
  const lines = readFileSync(reportPath, 'utf8').split('\n')
  while (lines.length > 0 && lines[lines.length - 1] === '') lines.pop()

  const tests = /^endpoint tests: (\d+) of (\d+) pass: (\d+) on the rule sets of (\d+) models, (\d+) on those of (\d+) generated packages$/.exec(lines[0] || '')
  if (!tests) fail(`${reportPath}:1: expected "endpoint tests: N of N pass: N on the rule sets of N models, N on those of N generated packages": run the program with both directories`)
  const reach = /^(\d+) of (\d+) generated services reach an endpoint for every operation \((\d+) operations asked by name\)$/.exec(lines[1] || '')
  if (!reach) fail(`${reportPath}:2: expected "N of N generated services reach an endpoint for every operation (N operations asked by name)"`)

  const out = {
    '//': 'Written by docs/scripts/conformance.mjs from what aws.conformance.main printed. Do not edit.',
    tests: Number(tests[2]),
    passed: Number(tests[1]),
    model_tests: Number(tests[3]),
    models: Number(tests[4]),
    package_tests: Number(tests[5]),
    packages: Number(tests[6]),
    services_asked: Number(reach[2]),
    services_reaching_every_operation: Number(reach[1]),
    operations_asked: Number(reach[3]),
    // Services with operations that reach an endpoint only with members of their input.
    input_needed: [],
    // Services with operations that reach no endpoint, and how many of them the program
    // does not know for it.
    unexpected_services: 0,
    not_reached: [],
  }

  let at = 2
  const withInput = 'with the members of their input the rules ask for, and not without:'
  if ((lines[at] || '').startsWith(withInput)) {
    // ` s3-control (92) s3tables (2)`
    const listed = lines[at].slice(withInput.length)
    out.input_needed = [...listed.matchAll(/ (\S+) \((\d+)\)/g)].map((m) => ({ service: m[1], operations: Number(m[2]) }))
    const again = out.input_needed.map((entry) => ` ${entry.service} (${entry.operations})`).join('')
    if (out.input_needed.length === 0 || again !== listed) fail(`${reportPath}:${at + 1}: cannot read "${lines[at]}"`)
    at += 1
  }
  const notReached = /^not reached \((\d+) of these services are not known for it\):$/.exec(lines[at] || '')
  if (notReached) {
    out.unexpected_services = Number(notReached[1])
    at += 1
    for (; at < lines.length && lines[at].startsWith('  '); at++) {
      // `  service: OpA, OpB, OpC and 3 more: why`
      const m = /^ {2}([^:]+): ([^:]+?)(?: and (\d+) more)?: (.*)$/.exec(lines[at])
      if (!m) fail(`${reportPath}:${at + 1}: cannot read "${lines[at]}"`)
      const named = m[2].split(', ')
      out.not_reached.push({ service: m[1], operations: named.length + (m[3] ? Number(m[3]) : 0), named, why: m[4] })
    }
  }
  // The last line, since 0.5.0: the operation inputs of the endpoint tests, run as calls. A
  // report of an older program has none, and the two fields are then left out.
  const inputs = /^operation inputs of those cases, run as calls with the parameters a client finds: (\d+) of (\d+) reach what their case expects$/.exec(lines[at] || '')
  if (inputs) {
    out.inputs = Number(inputs[2])
    out.inputs_reaching = Number(inputs[1])
    if (out.inputs_reaching > out.inputs) fail(`${reportPath}:${at + 1}: more operation inputs reach their endpoint than there are`)
    at += 1
  }
  if (at !== lines.length) fail(`${reportPath}:${at + 1}: a line this script does not know: "${lines[at]}"`)

  if (out.passed > out.tests || out.model_tests + out.package_tests !== out.tests) fail(`${reportPath}: the counts of the first line do not add up`)
  // A service has a line for each reason its operations are not reached.
  const listed = new Set(out.not_reached.map((entry) => entry.service)).size
  if (out.services_asked - out.services_reaching_every_operation !== listed) {
    fail(`${reportPath}: ${out.services_asked - out.services_reaching_every_operation} services do not reach every operation, and ${listed} are listed`)
  }

  writeFileSync(outPath, `${JSON.stringify(out, null, 2)}\n`)
  console.log(
    `${outPath}: ${out.passed} of ${out.tests} endpoint tests pass (${out.model_tests} on ${out.models} models, ${out.package_tests} on ${out.packages} packages); ` +
      `${out.services_reaching_every_operation} of ${out.services_asked} services reach an endpoint for every operation`,
  )
}

main()
