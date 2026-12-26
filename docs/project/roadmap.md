---
title: Roadmap
description: What 0.5.0 holds, what 0.6.0 will hold and how much of it is done, and what is still missing for production use, up to 1.0.0.
---

# Roadmap

This is what separates blood-aws from an SDK you would run in production, in the order it is planned.
None of the versions to come has a date.

| Version | What it is about | Issue |
|---|---|---|
| 0.3.0 | Read a response as it arrives | <a :href="$facts.repository + '/issues/2'" target="_blank" rel="noreferrer">#2</a>, released |
| 0.4.0 | Send a stream, and speak HTTP/2 | <a :href="$facts.repository + '/issues/3'" target="_blank" rel="noreferrer">#3</a>, released, but for what is said [below](#streaming) |
| 0.5.0 | Typed errors, unions and defaults; the retry strategies of the SDKs, pagination and waiters; checksums and presigned URLs for Amazon S3; the endpoints of an account and endpoint discovery | <a :href="$facts.repository + '/issues/4'" target="_blank" rel="noreferrer">#4</a> and <a :href="$facts.repository + '/issues/5'" target="_blank" rel="noreferrer">#5</a>, and the parts of #6 and #7 named [below](#released-0-5-0). Released |
| 0.6.0 | Every feature that is left: the rest of Amazon S3 and of signing, the rest of credentials and of endpoints | <a :href="$facts.repository + '/issues/6'" target="_blank" rel="noreferrer">#6</a> and <a :href="$facts.repository + '/issues/7'" target="_blank" rel="noreferrer">#7</a>. Not released: it is on the `main` branch but for what is said [below](#next-0-6-0) |
| 0.7.0 | Distribution: every client one command away, the rule for versions, the CRT without building it by hand, Windows for a program of your own | <a :href="$facts.repository + '/issues/8'" target="_blank" rel="noreferrer">#8</a> |
| 1.0.0 | The promise | <a :href="$facts.repository + '/issues/9'" target="_blank" rel="noreferrer">#9</a> |

The plan has fewer releases than it had. The issues were written when this work was planned as more
versions, and what was left moved up twice: 0.5.0 was released as one version where four were
planned, and 0.6.0 now holds what issues #6 and #7 list, where each had a version of its own. An issue
may still carry an older number in its title. This page is the plan.

The latest release is 0.5.0, and `blood pkg add` of the tag `v0.5.0` is what the guide installs. The
`main` branch is ahead of it. Where a page of this site describes something that is on `main` and in
no release, it says so with this mark: <Badge type="warning" text="coming in 0.6.0" />. v0.5.0 does
not have what is marked so.

## Done so far

Every protocol of AWS's models: the awsJson protocols, restJson1, restXml with Amazon S3, awsQuery,
ec2Query and rpcv2Cbor; idempotency tokens; endpoint rules; bearer tokens and operations without a
signature; answers [read as they arrive](/guide/streams), a body of any size and a stream of events;
request bodies [written piece by piece](/guide/streams#uploads), and
[calls that go both ways](/guide/streams#duplex) over HTTP/2; everything 0.5.0 holds,
[below](#released-0-5-0); CI; the runs against AWS's own emulator, where an example speaks each
protocol; a client generated for {{ $n($t.generated_services) }} of {{ $n($t.services) }} services.

## Released in 0.5.0 {#released-0-5-0}

0.5.0 holds what was planned for four versions. Each part is done, and each leaves something, which
[Limits](/project/limits) has in full. None of it has met AWS.

### Typed errors, unions and defaults {#typed-errors-unions-and-defaults}

- **[The defaults of the models](/project/limits#defaults).** A required member whose model
  gives it a default other than the zero value starts at that default:
  {{ $n($t.required_members_with_default) }} members in {{ $t.services_with_such_defaults }}
  services. Left: 6 of them are members of the output of a REST operation or of an error of a REST
  service, and are still read as the zero value when an answer leaves them out.
- **[NaN and the infinities in a JSON body](/project/limits#floats)**, written and read as
  the strings Smithy names them by.
- **[Unions](/project/limits#unions).** A union is an `enum` with one variant for each member,
  in the seven protocols and in the streams of events, read and sent:
  {{ $n($t.unions) }} unions in {{ $t.services_with_unions }} services. A member this client does not
  know is read as `Unknown`, with its name. Left: its content is not kept, so it cannot be written
  back, and an event this client does not know is still passed over. Code that builds or reads a
  union changes: see [Upgrading from 0.4.0](/project/limits#unions-upgrading).
- **[The errors of a model](/project/limits#errors), with their members**, in another form than
  planned. Each generated package has an enum of the errors its model names, each variant
  with the structure of its error, and `error.of(e)`, which reads the members from the response
  the error came with: {{ $n($t.modeled_errors) }} errors in
  {{ $t.services_with_modeled_errors }} services. Every operation still fails with one
  `aws.Error`, and no calling code changes. Left: a `fails` row for each operation, which
  [Blood 0.0.23 does not take](/project/limits#errors-rows), and the error members that travel in
  a header of an awsJson or rpcv2Cbor answer.

### Retries, pagination and waiters {#retries-pagination-and-waiters}

- **[The retry strategies of the SDKs](/guide/retries-logging#sdk-strategies).**
  `aws.Call.Retry.Standard` has a pause with full jitter, honours `Retry-After`, and draws on a
  retry quota of 500 tokens for each service. `aws.Call.Retry.Adaptive` adds a limit on the rate of
  sending to a service that throttles. Left: the constants of the adaptive limiter were written from
  memory, not checked against the source of an SDK.
- **[What a model marks retryable](/guide/retries-logging#model-marks).** The generator
  reads the trait `smithy.api#retryable`: 276 errors in 125 services, 81 of them as throttling.
  An error with such a code is retried whatever its status, and one marked as throttling slows
  `aws.Call.Retry.Adaptive` down. 27 errors in 21 services were not retried before. Left: no
  test has seen a service send one.
- **[An error S3 sends after answering 200](/guide/retries-logging#late-errors)** is sent
  again by every retry layer, `aws.Call.Retry` included, when its code is a retryable one. Left:
  no test has seen S3 itself answer so.
- **[The pages of a paginated operation](/guide/pagination-concurrency#pages).** Each
  generated package has a function for each paginated operation of its model, which gives the
  next page or nothing after the last: {{ $n($t.generated_pages) }} of
  {{ $n($t.paginated_operations) }} operations, in {{ $t.services_with_pages }} packages. Left:
  no function gives the items of all pages one at a time. The functions of seven operations are
  called by a test, against a fake, and two by the list example against AWS Emulator. The others
  are type-checked.
- **[Waiters](/guide/pagination-concurrency#waiters).** Each generated package has a
  function for each waiter of its model, which calls the operation until an acceptor of the model
  says success or failure, pausing as Smithy has it: {{ $n($t.generated_waiters) }} of
  {{ $n($t.waiters) }} waiters, on {{ $n($t.generated_waited_operations) }} operations, in
  {{ $t.services_with_waiters }} packages. Their paths are JMESPath, read by an evaluator in
  Blood of the forms the models use. Left: ten waiters are called by a test, against a fake, and
  the others are type-checked. None has met the emulator.
  [Limits](/project/limits#pagination) has the rest.

### Checksums and presigned URLs {#s3-and-signing}

- **[Flexible checksums](/guide/s3#checksums).** A request whose body is at hand carries a
  CRC32, or the checksum of the algorithm it names: CRC32, CRC32C, CRC64NVME, SHA-1, SHA-256 or
  SHA-512, computed in Blood. An operation that requires a checksum is sent a CRC32 where 0.4.0
  sent `Content-MD5`. An answer that states a checksum is checked against its body: a whole one
  inside `aws.Call.Live`, where a retry layer sends the call again after a mismatch, and a streamed
  one at its end. `aws.Config.request_checksums` and `response_checksums` turn the defaults off.
  Left in 0.5.0: a checksum in a trailer, which is [done for 0.6.0](#next-0-6-0), and the default
  puts new headers on `PutObject`, `UploadPart` and `GetObject`, which a store that speaks S3's
  protocol may refuse.
- **[Presigned URLs](/guide/s3#presigned), for Amazon S3.** `aws.s3.presign` has a function
  for each operation of S3 but the one that answers with events, and `aws.Call.presign` takes a
  request written by hand. The signatures are those of the example in the Amazon S3 API reference,
  of eleven `query-*` vectors of aws-c-auth and of URLs signed by botocore. The S3 example
  fetches one presigned `GET` from AWS Emulator in CI. Left in 0.5.0: the operations that take a
  presigned URL of themselves, which is [done for 0.6.0](#next-0-6-0).

### Endpoints {#endpoints-and-credentials}

- **[A cache of rule sets](/guide/endpoints#cost).** `aws.Call.Live` parses the rule set of a
  service once and keeps it. Left: no resolved endpoint is kept, and `aws.Config.target` and
  `aws.rules.resolve`, which do not use the cache, parse for every call more slowly than before.
- **[The account of the credentials](/guide/endpoints#account)** as a parameter of the rules,
  with `aws.Config.account_id_endpoint_mode`, for the endpoints per account of DynamoDB, DynamoDB
  Streams, EventBridgeV2 and Kinesis. Left: with `aws.crt.Live` it costs a second resolution of the
  credentials for each call to one of them, the account has come out of the CRT's chain from
  `AWS_ACCOUNT_ID` only, and no call has been sent to such an endpoint.
- **[`smithy.rules#operationContextParams`](/guide/endpoints#request)**, for the five
  operations of DynamoDB that have them.
- **[Endpoint discovery](/guide/endpoints#discovery) where a model requires it**, for the
  {{ $n($t.discovered_operations) }} operations of {{ $list($t.services_with_discovered) }}: the
  layer `aws.Call.Discovery` asks `DescribeEndpoints`, keeps the answer for as long as it says, and
  sends the call there. Without the layer such an operation is refused before it is sent. Left:
  what Timestream really answers has not been seen.

### What the reviews found

Each of the four parts was reviewed independently before the release, and what the reviews found
was fixed. Among it:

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
  passed over now, like the XML declaration;
- a presigned upload carried the checksum of a body nobody would send. A presigned request now
  carries what its input states in headers and nothing computed from a body;
- an operation that requires a checksum was sent `Content-MD5`, where the AWS SDKs send a CRC32.
  It is sent a CRC32;
- a whole answer with the wrong checksum was marked retryable and never retried. It is now checked
  beneath the retry layers, which send the call again;
- a range of an object was held against the checksum of the whole object. A range is not checked,
  and a read of a range asks for no checksum;
- an address a discovery gave was used as it came, with whatever scheme, port or path it named. It
  is taken as a host name and called over HTTPS, and it is kept for the caller it was found for;
- a full cache of rule sets was emptied, so a program with more than 64 services parsed every rule
  set again and again. A new rule set now takes one place;
- asking for the account of the credentials copied the secret key into Blood memory. The account
  and the access key id are read without it.

## What remains

### The other half of streaming {#streaming}

*Left of 0.4.0, and in no version's plan yet.* A request body is
[written piece by piece](/guide/streams#uploads), the transport speaks
[HTTP/2](/guide/streams#http2) for the calls that ask for it, and a program sends a stream of
events while it is answered with one: [calls that go both ways](/guide/streams#duplex), for the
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

### 0.6.0: the features that are left {#next-0-6-0}

<Badge type="warning" text="coming in 0.6.0" /> Not released. 0.6.0 holds what issues #6 and #7
list: the rest of Amazon S3 and of signing, and the rest of credentials and of endpoints. Every item
of the two lists is done on the `main` branch but two, which are named below, and v0.5.0 has none
of it. None of it has met AWS, and
[Limits](/project/limits#next) says what has met AWS Emulator and what has met nothing.

Done on the branch:

- **[A checksum in a trailer](/guide/s3#trailer-checksums)** behind a body that is
  [written piece by piece](/guide/streams#uploads): the body goes out `aws-chunked` over TLS and
  ends with a CRC32, or with the checksum of the algorithm the caller names.
- **[The presigned URL of a copy from another region](/guide/calling-services#presigned-copies)**,
  filled in for the ten operations of EC2, RDS, Neptune and DocumentDB that take a presigned URL
  of themselves.
- **[SigV4A](/guide/endpoints#sigv4a)**, signed by the CRT, for an endpoint that offers nothing
  else: a Multi-Region Access Point of Amazon S3, a global endpoint of EventBridge and
  CloudFront KeyValueStore. `aws.Signer.SigV4`, the signer in Blood, refuses such a call as
  `NoSigV4A`.
- **[S3 Express session authentication](/guide/s3#directory-buckets)** for directory buckets: the
  layer `aws.Call.S3Express` asks `CreateSession`, keeps the session and signs with it, and
  presigns with it.
- **[The endpoint settings of Amazon S3 and of STS](/guide/endpoints#s3-settings)**: Transfer
  Acceleration, the addressing style, the region of an ARN, a switch for Multi-Region Access
  Points, and regional or legacy endpoints. Access points on Outposts are reached by their ARN.
- **[SSO and `aws login` profiles](/guide/credentials#sso)** in the default chain of
  `aws.crt.Live`, with the token of an IAM Identity Center session renewed where it can be.
- **[A source of bearer tokens that renews them](/guide/credentials#token-provider)**:
  `aws.TokenProvider`, and the layer `aws.Call.Bearer.WithProvider`.
- **[A transfer manager for Amazon S3](/guide/s3#transfer-manager)**, the package
  `aws.s3transfer`: an upload in parts and a download in ranges, several at once. It resumes
  nothing, copies no directory and reports no progress.
- **[A redirect to the region of a bucket](/guide/s3#region-redirect)**: the layer
  `aws.Call.S3Redirect` sends a call that Amazon S3 refuses for the wrong region once more, to
  the region the answer names, and remembers it. It is a layer a program adds, where the AWS
  SDKs follow by themselves.
- **[The Outposts ARNs of Amazon S3 Control](/guide/endpoints#s3-control)**, with `aws.s3control`
  as the twelfth checked-in client. It does not fill the account of a call from the ARN.
- **[Endpoint discovery where a model allows it](/guide/endpoints#discovery-settings)** and does
  not require it, which is 46 operations of DynamoDB: `aws.Config.endpoint_discovery`, read from
  `AWS_ENDPOINT_DISCOVERY_ENABLED`. It is off unless asked for, as in the AWS SDKs.

Not in 0.6.0, of what the two issues list:

- **A decision on what an instant is.** It is still open. Today an instant is
  [a number of nanoseconds](/project/limits#dates), which reaches from 1677 to 2262. The decision
  may move to the review of the public API [before 1.0.0](#before-1-0-0).
- **Signing and resolving credentials without holding a worker.** Moved out of 0.6.0, and now a
  [limit](/project/limits#blocking). Signing was measured at a median of some 6 microseconds,
  which is not worth a wait. A lookup of credentials holds its worker on the first call and when
  the credentials expire, and at no other time. See [below](#the-rest-of-the-waiting).

And one thing the work brought that stays a limit: `role_arn` over a `source_profile` that signs
in through IAM Identity Center [is not followed](/guide/credentials#sso-not-supported).

### The rest of the waiting {#the-rest-of-the-waiting}

*No version: when Blood allows it.* It was planned for 0.6.0. A request waits for its response on a descriptor, which is a wait
Blood's scheduler knows about. Signing and resolving credentials still wait inside a C call, and so
does a request on Windows. And a task that waits is still a parked thread. Blood has no public way yet
to say that a C call blocks
([anomalyco/blood#1558](https://github.com/anomalyco/blood/issues/1558)), nor one for a C thread to
complete a task without a descriptor
([anomalyco/blood#3776](https://github.com/anomalyco/blood/issues/3776)).

### 0.7.0: distribution {#distribution}

*0.7.0.* It was planned as 0.8.0. Blood has no registry: a package is published by pushing a Git repository and tagging it, and
it is fetched as source. Blood {{ $facts.blood_version }} fetches this repository from GitHub, and its
releases are tags. Four things are open:

- **All the clients.** <span class="capitalize">{{ $word($facts.clients.length) }}</span> are checked
  in. A repository, or a branch, that holds every generated package for a release would make each of
  the {{ $n($t.generated_services) }} services one `blood pkg add` away, at the price of
  {{ $n($t.generated_lines) }} lines in Git.
- **The rule for versions.** One tag covers the runtime, the generator and the clients as generated
  from the models of {{ $facts.measured.models.date }}. How an update of the models is told apart
  from a change to the runtime is not decided.
- **The CRT without building it by hand.** It stays a build from source on the user's machine until
  Blood has a way to ship native libraries with a package, or for a package to build what it links.
  [In a project of your own](/guide/your-project) is what works today.
- **aws-c-http as it is released.** `scripts/build-crt.sh` builds aws-c-http with
  [one patch](/reference/shim#answered-early), one line. It goes when a release of aws-c-http has
  that check.

### Windows

*0.7.0, with distribution.* Linux and macOS are covered, and on Windows the workspace builds and its tests pass in CI: see
[Limits](/project/limits#platform). Two things are missing there. A program that depends on `aws.crt`
from Git has no place to find the CRT, because Blood lets a package name directories outside itself
only under trees that Windows has not. And a request waits for its response inside a C call, because
Blood's poller takes sockets only on Windows. Both are Blood's to change: the first with a tree of
Windows among those a package may name, or a way for a package to build what it links.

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
