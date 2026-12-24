---
title: Roadmap
description: What is still missing for production use, in rough order of value.
---

# Roadmap

Nothing here is scheduled. This is the list of what separates blood-aws from an SDK you would run in
production, in rough order of value, as the [research write-up](/research#what-is-left) has it.

## Done so far

Every protocol of AWS's models: the awsJson protocols, restJson1, restXml with Amazon S3, awsQuery,
ec2Query and rpcv2Cbor; idempotency tokens; endpoint rules; bearer tokens and operations without a
signature; CI; the runs against AWS's own emulator; a client generated for
{{ $n($t.generated_services) }} of {{ $n($t.services) }} services.

## What remains

### Streaming

S3 objects travel whole in memory today, and the operations with event streams are skipped: Bedrock
Runtime `ConverseStream`, Amazon Transcribe's streaming, Kinesis `SubscribeToShard`. The transport has
to hand over bytes as they arrive. The CRT has `aws-c-event-stream` for event streams, and `aws-c-s3`
for parallel transfers.

<CoverageNumbers show="skips" />

### The rest of endpoint resolution

The endpoint rule sets of the models are evaluated: [Where a call goes](/guide/endpoints). What is
left:

- SigV4A, which the CRT signs, for Multi-Region Access Points, CloudFront KeyValueStore and the global
  endpoints of EventBridge and SES;
- S3 Express session authentication;
- the account of the credentials as a parameter of the rules, for DynamoDB's endpoints per account;
- `smithy.rules#operationContextParams`;
- the Outposts ARNs of S3 Control;
- endpoint discovery, for the {{ $n($t.discovered_operations) }} operations of
  {{ $list($t.services_with_discovered) }} whose model requires it: ask `DescribeEndpoints`, keep
  the answer for as long as it says, and send the call there;
- a cache, so that a rule set is parsed once.

Limits says what a caller sees of each today, under [signatures](/project/limits#sigv4),
[Amazon S3](/project/limits#s3), [endpoints](/project/limits#endpoints) and
[endpoint discovery](/project/limits#discovery).

### Typed errors

Each operation lists its errors in the model. Blood's `fails { }` rows could carry them for each
operation, instead of one `aws.Error` matched by code.

### Pagination and waiters

Generated from the marks in the models: {{ $n($t.paginated_operations) }} paginated operations and
{{ $n($t.waitable_operations) }} to wait for.

### The rest of the waiting

A request waits for its response on a descriptor, which is a wait Blood's scheduler knows about.
Signing and resolving credentials still wait inside a C call, and so does a request on Windows. And a
task that waits is still a parked thread. Blood has no public way yet to say that a C call blocks
([anomalyco/blood#1558](https://github.com/anomalyco/blood/issues/1558)), nor one for a C thread to
complete a task without a descriptor
([anomalyco/blood#3776](https://github.com/anomalyco/blood/issues/3776)).

### The rest of the CRT

Standard and adaptive retry strategies with retry quotas, presigned URLs, flexible checksums, a
source of bearer tokens that refreshes them, and the SSO and login credential providers. The CRT has both providers, but its default chain does not
reach them yet: the profile provider in aws-c-auth
{{ $facts.crt.find((l) => l.name === 'aws-c-auth').tag }} marks SSO and login profiles as not yet
supported.

### rpcv2Cbor against a service

The protocol is written and tested against Smithy's protocol tests, and has never met a service: AWS
Emulator has none of the
{{ $word($facts.coverage.protocols.find((x) => x.name === 'rpcv2Cbor').services) }} services that
speak nothing else, and the project has no AWS credentials. One read-only call to EventBridgeV2 with
real credentials would say whether the two agree. See [Limits](/project/limits#protocols).

### Windows

Linux and macOS are covered, and on Windows the workspace builds and its tests pass in CI: see
[Limits](/project/limits#platform). Two things are missing there. A program that depends on `aws.crt`
from Git has no place to find the CRT, because Blood lets a package name directories outside itself
only under trees that Windows has not. And a request waits for its response inside a C call, because
Blood's poller takes sockets only on Windows. Both are Blood's to change: the first with a tree of
Windows among those a package may name, or a way for a package to build what it links.

### Distribution

Blood has no registry: a package is published by pushing a Git repository and tagging it, and it is
fetched as source. Blood {{ $facts.blood_version }} fetches this repository from GitHub, and its
releases are tags. Two things are still open:

- **What a version covers.** One tag covers the runtime, the generator and the clients as generated
  from the models of {{ $facts.measured.models.date }}. How an update of the models is told apart
  from a change to the runtime is not decided.
- **All the clients.** <span class="capitalize">{{ $word($facts.clients.length) }}</span> are checked
  in. A repository, or a branch, that holds every generated package for a release would make each of
  the {{ $n($t.generated_services) }} services one `blood pkg add` away, at the price of
  {{ $n($t.generated_lines) }} lines in Git.

The CRT stays a build from source on the user's machine until Blood has a way to ship native
libraries with a package. [In a project of your own](/guide/your-project) is what works today.

## The main risk

Blood itself: pre-alpha, with an FFI and a capability model that may change. The split used here
limits the exposure. The FFI surface is {{ $facts.native_functions }} C functions, the generated
packages contain no logic, and the generator's output format is the only contract between them.
