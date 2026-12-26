---
title: FAQ
description: Short answers - is it official, can I use it in production, why C, why Smithy models, which services, which platforms.
---

# FAQ

## Is this an official AWS or Anomaly project?

No. It is an independent project. It is not affiliated with, endorsed by or sponsored by
Amazon Web Services or Anomaly. It uses AWS's public API models and AWS's open-source C libraries.

## Can I use it in production?

No. Blood is early pre-alpha and makes no compatibility promise, and this library is young: a
signed request has not been verified against AWS itself, and the calls that send a stream of events,
over HTTP/2, have met no service at all.
[Limits](/project/limits) has the whole list, and [Roadmap](/project/roadmap) the versions between
here and 1.0.0.

## What is it good for, then?

For trying AWS from Blood, and for seeing what a native AWS SDK for Blood looks like: a client for
{{ $n($t.generated_services) }} of {{ $n($t.services) }} services is generated and type-checks, and
{{ $facts.examples.length }} programs run end to end against AWS's own emulator.
[Roadmap](/project/roadmap) lists what separates it from an SDK you would run in production.

## Why bind C, and not the AWS SDK for Rust or C++?

There is no AWS SDK for C. The Rust and C++ SDKs have every service client, but neither has a C ABI:
each operation would need a C wrapper and then a Blood binding, and every structure would cross the
boundary twice, to reuse code that is itself generated from models.

What C does offer is the AWS Common Runtime: the libraries under most official AWS SDKs, with HTTP,
TLS, Signature Version 4 and the credential chain. So the hard, security-sensitive parts are AWS's own
code, and the clients are generated directly in Blood. [Research](/research#which-native-library)
compares the candidates.

## Where do the clients come from?

From AWS's [Smithy models](https://github.com/aws/api-models-aws), the way they do in the AWS SDKs for
Swift and Kotlin. A generator written in Blood turns one model into one package of declarations, and
derivers write the implementation when it is compiled. See [Generating a service](/guide/generating).

## Which services are supported?

{{ $n($t.generated_services) }} of {{ $n($t.services) }}. The runtime speaks {{ $list($spoken) }},
which is every protocol of AWS's models, and the generator writes a client for every model it can
serve whole: on today's models, {{ $t.refused_services === 0 ? 'all of them' : 'all but ' + $n($t.refused_services) }}.
What is left out is {{ $n($t.skipped_operations) }} operation: SageMaker Runtime HTTP/2
`InvokeEndpointWithBidirectionalStream`, whose events carry a member in the headers of their
message. Generated is not the same as tried: see [What is tested](/project/testing).
{{ $facts.clients.length }} clients are checked into the repository, and any other can be
[generated](/guide/generating). [Coverage](/services/) has the table.

## How much of it is actually tested?

The runtime has unit tests for every protocol, the signer is checked against AWS's test vectors, the C
shim runs under sanitizers, every generated client is type-checked, and the endpoint rules of every
service pass the tests its model carries. {{ $facts.clients.length }} clients are called by tests, and
{{ $word($facts.clients.filter((c) => c.in_examples).length) }} of them by examples against AWS
Emulator. The others are known to compile and to find their endpoints.
[What is tested](/project/testing) is precise about the difference.

## Has it been run against real AWS?

Not with an account. On every push CI sends one request to the real Amazon SQS, signed with
credentials AWS does not know, and AWS answers as expected, with `UnrecognizedClientException`: see
[What is tested](/project/testing#not-verified). A signed request accepted by AWS itself is the one
thing not verified. If you run `examples.list.main`, which only reads, with real credentials, you
close that gap.

## Does it work on macOS or Windows?

On macOS, yes, on arm64, since `v0.2.0`: CI runs the tests there on every push, and builds a program
of its own that depends on the packages from Git.

On Windows, inside a clone of this repository: CI builds the CRT there, runs the tests and sends a
request to AWS on every push. A program of your own that depends on the packages from Git does not
link there yet: Blood 0.0.23 refuses a directory outside the package on Windows. Blood calls its
toolchain for Windows experimental.
[Limits](/project/limits#platform) has the detail.

## Do I need Go, Perl or Rust to build it?

No. `scripts/build-crt.sh` needs `git`, `cmake`, `ninja` or `make`, and a C compiler. The rest is
Blood.

## Do I have to build the C libraries myself? {#build-c}

In v0.6.0, yes: `scripts/build-crt.sh` builds them from pinned sources, in
{{ $facts.measured.timings.build_crt }}.

<Badge type="warning" text="coming in 0.7.0" /> From v0.7.0 on, no, on Linux with glibc, on macOS 15 on arm64, and in a clone on Windows.
Each release carries the CRT as an archive, and `scripts/install-crt.sh --prebuilt --version v0.7.0`
checks it and installs it. With `--vendor` it goes into a clone in place of the build.
[In a project of your own](/guide/your-project#crt-archive) says what is checked and whom you then
trust. Building from source stays the default, and it is the only way on a Linux with musl, on
another processor and on macOS on x86-64.

## Why does every program wire `aws.crt.Live` itself?

Because Blood only lets a layer of a package that binds C be provided from the `main`, or a test, of a
package that was granted that capability. A library cannot hide C code behind a convenience function.
It is a sound rule, and it costs two lines in `main`.

## How do I point it at an emulator?

Set `AWS_ENDPOINT_URL`, and `AWS_CA_BUNDLE` if the emulator has its own certificate, and use
`aws.Config.from_env()` and `aws.crt.Options.from_env()`. `scripts/integration.sh` does exactly that
for AWS Emulator. See [Testing your code](/guide/testing#against-aws-emulator).

## Does it reach IAM, Route 53 and the other global services?

Yes. A client carries the endpoint rule set of its service, so IAM is called at `iam.amazonaws.com`
and signed for `us-east-1` from every commercial region, and FIPS and dual-stack endpoints are
settings of `aws.Config`. [Where a call goes](/guide/endpoints) shows it, and Limits what is missing:
[endpoints that only accept SigV4A](/project/limits#sigv4) need the signer of `aws.crt`.
Since 0.6.0 the layers of `aws.crt` [sign SigV4A](/guide/endpoints#sigv4a). Since 0.5.0
[DynamoDB's endpoints per account](/guide/endpoints#account) are reached too.

## Can I call a service that has no checked-in client?

Yes, in two ways: [generate it](/guide/generating), or
[declare the operations you need by hand](/guide/handwritten-service).

<Badge type="warning" text="coming in 0.7.0" /> On the `main` branch generating it is [one command](/guide/generating#add), in a clone or in
[a project of your own](/guide/your-project#any-service). Not in v0.6.0, where a client is generated
in a clone or a fork.

## Why are not all the clients checked in? {#why-not-all}

<span class="capitalize">{{ $word($facts.clients.length) }}</span> are. All
{{ $n($t.generated_services) }} would be {{ $n($t.generated_lines) }} lines to host and to generate
again at each release. <Badge type="warning" text="coming in 0.7.0" /> The decision is not to publish them generated: on the `main` branch
[one command](/guide/your-project#any-service) generates the one a program needs, from the model at
the commit the release pins. Not in v0.6.0.

## Why is there no `async`?

Blood has none: a function runs when it is called, and a call returns when AWS has answered. The task
that makes it waits without keeping a worker of the pool, so many can wait at once. Calls made at once
use `std.tasks.for_n_bounded` or `fork`. See
[Pagination and parallel calls](/guide/pagination-concurrency).

## Why are some clients written out instead of derived?

Blood bounds the work of one derive. The deriver that writes a client looks at every type its
operations reach, and for the largest services
({{ $list($facts.coverage.written_out.clients.map((c) => c.title)) }}) that is more than the bound
allows, or close to it. The generator writes the same code out for them. See
[Generated packages](/reference/generated-packages#written-out).

## How big is it?

| Part | Lines |
|---|---:|
| The runtime, in Blood | {{ $n($facts.lines.runtime) }} |
| The binding to the CRT, in Blood | {{ $n($facts.lines.crt_binding) }} |
| The C shim | {{ $n($facts.lines.shim) }} |
| The generator | {{ $n($facts.lines.generator) }} |
| The endpoint conformance program | {{ $n($facts.lines.conformance) }} |
| The {{ $facts.clients.length }} checked-in clients, generated | {{ $n($facts.lines.clients) }} |
| All {{ $n($t.generated_services) }} clients, generated | {{ $n($t.generated_lines) }} |

## Is it published somewhere? Is there a registry?

Blood has no registry. A package is a folder of a Git repository, `blood pkg add` fetches it as
source at a tag or a commit, and `package.lock` pins what was fetched. So "published" means pushed and
tagged, and nothing is distributed compiled. A release of this project is a tag of its repository,
`v{{ $facts.library_version }}` being the latest, and Blood {{ $facts.blood_version }} fetches it
from GitHub: [In a project of your own](/guide/your-project) has the commands.

## Which version of Blood?

{{ $facts.blood_version }}, pinned in `workspace.blood`. A later Blood may not compile it.

## How do I update to newer AWS models?

Fetch another commit of the models, regenerate, and read the diff:
[Generating a service](/guide/generating#updating-the-models).

## What is the licence?

Apache License 2.0.
