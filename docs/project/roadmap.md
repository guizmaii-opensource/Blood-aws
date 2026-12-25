---
title: Roadmap
description: What is still missing for production use, version by version, up to 1.0.0.
---

# Roadmap

This is what separates blood-aws from an SDK you would run in production, in the order it is planned.
Each version has an issue in the repository that lists what it holds. None has a date.

| Version | What it is about | Issue |
|---|---|---|
| 0.3.0 | Read a response as it arrives | <a :href="$facts.repository + '/issues/2'" target="_blank" rel="noreferrer">#2</a>, done |
| 0.4.0 | Send a stream, and speak HTTP/2 | <a :href="$facts.repository + '/issues/3'" target="_blank" rel="noreferrer">#3</a>, done but for what is said [below](#streaming) |
| 0.5.0 | Typed errors, real unions, the models' defaults | <a :href="$facts.repository + '/issues/4'" target="_blank" rel="noreferrer">#4</a>, four parts done on its branch, in no release: see [below](#typed-errors-unions-and-defaults) |
| 0.6.0 | Retries like the SDKs', pagination helpers and waiters | <a :href="$facts.repository + '/issues/5'" target="_blank" rel="noreferrer">#5</a>, its four parts done on its branch, in no release: see [below](#retries-pagination-and-waiters) |
| 0.7.0 | The rest of Amazon S3 and of signing | <a :href="$facts.repository + '/issues/6'" target="_blank" rel="noreferrer">#6</a>, two of its six parts done on its branch, in no release: see [below](#s3-and-signing) |
| 0.8.0 | Credentials and endpoints, the remaining gaps | <a :href="$facts.repository + '/issues/7'" target="_blank" rel="noreferrer">#7</a>, four of its seven parts done on its branch, in no release: see [below](#endpoints-and-credentials) |
| 0.9.0 | Every client one command away, and Windows | <a :href="$facts.repository + '/issues/8'" target="_blank" rel="noreferrer">#8</a> |
| 1.0.0 | The promise | <a :href="$facts.repository + '/issues/9'" target="_blank" rel="noreferrer">#9</a> |

## Done so far

Every protocol of AWS's models: the awsJson protocols, restJson1, restXml with Amazon S3, awsQuery,
ec2Query and rpcv2Cbor; idempotency tokens; endpoint rules; bearer tokens and operations without a
signature; answers [read as they arrive](/guide/streams), a body of any size and a stream of events;
CI; the runs against AWS's own emulator, where an example speaks each protocol; a client generated for
{{ $n($t.generated_services) }} of {{ $n($t.services) }} services.

## What remains

### The other half of streaming {#streaming}

*0.4.0.* What a service sends is read as it arrives. Of what a program sends, the three parts are
done:

- **Done:** a request body [written piece by piece](/guide/streams#uploads), for an upload to
  Amazon S3 first: request streaming, for the {{ $n($t.upload_variants) }} operations whose input
  holds a stream of bytes;
- **Done:** [HTTP/2](/guide/streams#http2) in the transport, for the calls that ask for it. It has
  been spoken to peers the tests play, without TLS, and to no service;
- **Done:** event streams from the program to the service, each event signed in a chain behind the
  signature of the request: [calls that go both ways](/guide/streams#duplex), for the
  {{ $n($t.duplex_operations) }} operations whose input and output are both streams of events, and
  Kinesis `SubscribeToShard`, which only receives, over HTTP/2.

What is left of it before it can be said to work:

- one such call against a service or an emulator: none has been made, and over TLS, where HTTP/2
  is asked for in the handshake, the transport has not been run at all;
- the one operation the generator still leaves out, whose events carry a member in the headers of
  their message:

<CoverageNumbers show="skips" />

[Limits](/project/limits#streaming) has the whole list. What the reviews of 0.3.0 found and left
is still open too: a limit on
[a line that a server never ends](/project/limits#streaming) behind the head of an answer that is read as
it arrives, which takes a second patch to aws-c-http, and tests that call a generated client for the
two forms of event streams that no checked-in client has.

### Typed errors, unions and defaults

*0.5.0.* Each operation lists its errors in the model, and each error has a structure. In 0.4.0
every operation fails with one `aws.Error`, an error is matched by its code, and its structure is
not generated. A union is a structure of optional members where it could be a sum type, and the
generator does not read the defaults the models give. Limits says what a caller sees of each
today, under [errors](/project/limits#errors), [unions](/project/limits#unions) and
[defaults](/project/limits#defaults).

Four parts are done on the branch of 0.5.0, and are in no release. What is left of 0.5.0 is one
decision: what an instant is. Today it is [a number of nanoseconds](/project/limits#dates).

- **Done:** the [defaults of the models](/project/limits#defaults). A required member whose model
  gives it a default other than the zero value starts at that default:
  {{ $n($t.required_members_with_default) }} members in {{ $t.services_with_such_defaults }}
  services. Left: 6 of them are members of the output of a REST operation or of an error of a REST
  service, and are still read as the zero value when an answer leaves them out;
- **Done:** [NaN and the infinities in a JSON body](/project/limits#floats), written and read as
  the strings Smithy names them by;
- **Done:** [unions](/project/limits#unions). A union is an `enum` with one variant for each member,
  in the seven protocols and in the streams of events, read and sent:
  {{ $n($t.unions) }} unions in {{ $t.services_with_unions }} services. A member this client does not
  know is read as `Unknown`, with its name. Left: its content is not kept, so it cannot be written
  back, and an event this client does not know is still passed over. Code that builds or reads a
  union changes: see [From 0.4.0 to the branch](/project/limits#unions-upgrading);
- **Done, in another form than planned:** [the errors of a model](/project/limits#errors), with
  their members. Each generated package has an enum of the errors its model names, each variant
  with the structure of its error, and `error.of(e)`, which reads the members from the response
  the error came with: {{ $n($t.modeled_errors) }} errors in
  {{ $t.services_with_modeled_errors }} services. Every operation still fails with one
  `aws.Error`, and no calling code changes. Left: a `fails` row for each operation, which
  [Blood 0.0.23 does not take](/project/limits#errors-rows), and the error members that travel in
  a header of an awsJson or rpcv2Cbor answer.

### Retries, pagination and waiters

*0.6.0.* The standard and adaptive retry strategies of the SDKs, with their retry quotas. Helpers
generated from the marks in the models: {{ $n($t.paginated_operations) }} paginated operations and
{{ $n($t.waitable_operations) }} to wait for. In 0.4.0 there is one retry policy and none of the
helpers. Limits says what a caller sees today, under [retries](/project/limits#retries).

The five parts are done on the branch of 0.6.0, and are in no release. What is left before a
release can say that they work:

- nothing of 0.6.0 has met AWS, and the pages and the waiters have not met the emulator either;
- the constants of the adaptive limiter were written from memory, and were not checked against
  the source of an SDK;
- of {{ $n($t.generated_pages) }} page functions and {{ $n($t.generated_waiters) }} waiters, only
  those named in the tests ran: the pages of seven operations and ten waiters, against a fake.
  The others are type-checked.

An independent review of the branch was made, and what it found was fixed:

- the pages of an operation whose answer has `IsTruncated` went on past a page that said false.
  S3 `ListParts` names a marker on its last page too, and its pages never ended. They now end
  there, for 53 operations of IAM, CloudFront, Route 53 and S3;
- the adaptive limiter took a token that was not there, and slept in one piece for a time worked
  out once. It now takes a token only when one is there, and sleeps in slices of at most
  `max_delay_ms`. Each sleep is bounded, the wait in all is not;
- a waiter trapped on a wait too long to count in milliseconds. A wait is now taken as at most
  1,000,000,000 seconds, some thirty years, and the pause is worked out safely for any input;
- a JMESPath expression nested deep enough overflowed the stack. One deeper than 64 is refused;
- the SDK retry layers copied the request for every try and added their two `amz-sdk-*` headers
  to those it had. They copy it once, and set the two headers by name;
- an error document after a 200 was missed behind a byte-order mark or a comment. Both are
  passed over now, like the XML declaration.

The parts:

- **Done:** [the retry strategies of the SDKs](/guide/retries-logging#sdk-strategies).
  `aws.Call.Retry.Standard` has a pause with full jitter, honours `Retry-After`, and draws on a
  retry quota of 500 tokens for each service. `aws.Call.Retry.Adaptive` adds a limit on the rate of
  sending to a service that throttles. Left: nothing of it has met AWS, and the constants of the
  adaptive limiter were written from memory, not checked against the source of an SDK;
- **Done:** [what a model marks retryable](/guide/retries-logging#model-marks). The generator
  reads the trait `smithy.api#retryable`: 276 errors in 125 services, 81 of them as throttling.
  An error with such a code is retried whatever its status, and one marked as throttling slows
  `aws.Call.Retry.Adaptive` down. 27 errors in 21 services were not retried before. Left: no
  test has seen a service send one;
- **Done:** [an error S3 sends after answering 200](/guide/retries-logging#late-errors) is sent
  again by every retry layer, `aws.Call.Retry` included, when its code is a retryable one. Left:
  no test has seen S3 itself answer so;
- **Done:** [the pages of a paginated operation](/guide/pagination-concurrency#pages). Each
  generated package has a function for each paginated operation of its model, which gives the
  next page or nothing after the last: {{ $n($t.generated_pages) }} of
  {{ $n($t.paginated_operations) }} operations, in {{ $t.services_with_pages }} packages. Left:
  no function gives the items of all pages one at a time, and only the functions of seven
  operations are called by a test, against a fake. The others are type-checked;
- **Done:** [waiters](/guide/pagination-concurrency#waiters). Each generated package has a
  function for each waiter of its model, which calls the operation until an acceptor of the model
  says success or failure, pausing as Smithy has it: {{ $n($t.generated_waiters) }} of
  {{ $n($t.waiters) }} waiters, on {{ $n($t.generated_waited_operations) }} operations, in
  {{ $t.services_with_waiters }} packages. Their paths are JMESPath, read by an evaluator in
  Blood of the forms the models use. Left: ten waiters are called by a test, against a fake, and
  the others are type-checked. [Limits](/project/limits#pagination) has the rest.

### The rest of Amazon S3 and of signing {#s3-and-signing}

*0.7.0.* 0.4.0 sends `Content-MD5` where Amazon S3 requires a checksum, checks no answer, presigns
nothing, and signs with Signature Version 4 alone.

Two of the six parts are done on the branch of 0.7.0, and are in no release. Neither has met AWS.

- **Done:** [flexible checksums](/guide/s3#checksums). A request whose body is at hand carries a
  CRC32, or the checksum of the algorithm it names: CRC32, CRC32C, CRC64NVME, SHA-1, SHA-256 or
  SHA-512, computed in Blood. An answer that states a checksum is checked against its body, a
  streamed one at its end, and a mismatch fails the call as `ChecksumMismatch`.
  `aws.Config.request_checksums` and `response_checksums` turn the defaults off. Left: a checksum
  in a trailer behind a body that is [written piece by piece](/guide/streams#uploads), which
  carries none; and the default puts new headers on `PutObject`, `UploadPart` and `GetObject`,
  which a store that speaks S3's protocol may refuse;
- **Done:** [presigned URLs](/guide/s3#presigned), for Amazon S3. `aws.s3.presign` has a function
  for each operation of S3 but the one that answers with events, and `aws.Call.presign` takes a
  request written by hand. The signatures are those of the example in the Amazon S3 API reference,
  of eleven `query-*` vectors of aws-c-auth and of eight URLs signed by botocore. The S3 example
  fetches one presigned `GET` from AWS Emulator in CI. Left: the operations that take a presigned
  URL of themselves, EC2 `CopySnapshot` and the copies of RDS across regions among them, are not
  given one.

The four parts that are left:

- SigV4A, which the CRT signs, for Multi-Region Access Points, CloudFront KeyValueStore and the global
  endpoints of EventBridge and SES. All of them are refused before anything is sent;
- S3 Express session authentication, which directory buckets sign with;
- a transfer manager: an upload in parts and a download in ranges, in parallel;
- following a redirect to the bucket's region, transfer acceleration, and the Outposts ARNs of
  S3 Control.

[Limits](/project/limits#checksums) has what is left of the two parts that are done.

### The rest of endpoint resolution and of credentials {#endpoints-and-credentials}

*0.8.0.* The endpoint rule sets of the models are evaluated: [Where a call goes](/guide/endpoints).
In 0.4.0 a rule set is parsed for every call, the rules never learn the account of the credentials,
the paths of `smithy.rules#operationContextParams` are not read, and an operation that needs a
discovered endpoint is sent to the regional one.

Four of the seven parts are done on the branch of 0.8.0, and are in no release. None of the four
has met AWS or the emulator.

- **Done:** [a cache](/guide/endpoints#cost). `aws.Call.Live` parses the rule set of a service once
  and keeps it. Left: no resolved endpoint is kept, and `aws.Config.target` and `aws.rules.resolve`,
  which do not use the cache, parse for every call more slowly than before;
- **Done:** [the account of the credentials](/guide/endpoints#account) as a parameter of the rules,
  with `aws.Config.account_id_endpoint_mode`, for the endpoints per account of DynamoDB, DynamoDB
  Streams, EventBridgeV2 and Kinesis. Left: with `aws.crt.Live` it costs a second resolution of the
  credentials for each call to one of them, and the account has come out of the CRT's chain from
  `AWS_ACCOUNT_ID` only;
- **Done:** [`smithy.rules#operationContextParams`](/guide/endpoints#request), for the five
  operations of DynamoDB that have them;
- **Done:** [endpoint discovery](/guide/endpoints#discovery) where a model requires it, for the
  {{ $n($t.discovered_operations) }} operations of {{ $list($t.services_with_discovered) }}: the
  layer `aws.Call.Discovery` asks `DescribeEndpoints`, keeps the answer for as long as it says, and
  sends the call there. Without the layer such an operation is refused before it is sent. Left:
  what Timestream really answers has not been seen.

The three parts that are left:

- the SSO and login credential providers. The CRT has both, but its default chain does not reach
  them yet: the profile provider in aws-c-auth
  {{ $facts.crt.find((l) => l.name === 'aws-c-auth').tag }} marks SSO and login profiles as not yet
  supported;
- a source of bearer tokens that refreshes them;
- signing and resolving credentials without holding a worker: [below](#the-rest-of-the-waiting).

Two things are open beside them, and in no part of the issue: endpoint discovery where a model
allows it and does not require it, which is 46 operations of DynamoDB, and the Outposts ARNs of
S3 Control.

Limits says what a caller sees of each today, under [signatures](/project/limits#sigv4),
[Amazon S3](/project/limits#s3), [endpoints](/project/limits#endpoints) and
[endpoint discovery](/project/limits#discovery).

### The rest of the waiting

*0.8.0, as far as Blood allows it.* A request waits for its response on a descriptor, which is a wait
Blood's scheduler knows about. Signing and resolving credentials still wait inside a C call, and so
does a request on Windows. And a task that waits is still a parked thread. Blood has no public way yet
to say that a C call blocks
([anomalyco/blood#1558](https://github.com/anomalyco/blood/issues/1558)), nor one for a C thread to
complete a task without a descriptor
([anomalyco/blood#3776](https://github.com/anomalyco/blood/issues/3776)).

### Windows

*0.9.0.* Linux and macOS are covered, and on Windows the workspace builds and its tests pass in CI: see
[Limits](/project/limits#platform). Two things are missing there. A program that depends on `aws.crt`
from Git has no place to find the CRT, because Blood lets a package name directories outside itself
only under trees that Windows has not. And a request waits for its response inside a C call, because
Blood's poller takes sockets only on Windows. Both are Blood's to change: the first with a tree of
Windows among those a package may name, or a way for a package to build what it links.

### Distribution

*0.9.0.* Blood has no registry: a package is published by pushing a Git repository and tagging it, and
it is fetched as source. Blood {{ $facts.blood_version }} fetches this repository from GitHub, and its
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

### Before 1.0.0

A signed request accepted by AWS itself, which has never happened: the project has no credentials.
That holds for every protocol, and rpcv2Cbor has the least behind it. It has met a service since
[the EventBridgeV2 example](/guide/examples#eventbridgev2) runs against AWS Emulator, which serves
EventBridgeV2, one of the
{{ $word($facts.coverage.protocols.find((x) => x.name === 'rpcv2Cbor').services) }} services that
speak nothing else. But an emulator is not AWS, and no answer of the real service in this protocol
has been read, not even a recorded one in a test. One read-only call to EventBridgeV2 with real
credentials would say whether AWS and the client agree as the emulator and the client do. See
[Limits](/project/limits#protocols).

Then what a promise takes: a program that has run on it for a while, fuzzing of everything that reads
bytes from the network, a review of the public API, and a written policy on what a version may change.

## The main risk

Blood itself: pre-alpha, with an FFI and a capability model that may change. The split used here
limits the exposure. The FFI surface is {{ $facts.native_functions }} C functions, the generated
packages contain no logic, and the generator's output format is the only contract between them.
