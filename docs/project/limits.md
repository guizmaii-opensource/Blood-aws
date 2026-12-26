---
title: Limits
description: What blood-aws does not do - a request accepted by AWS itself, a protocol that has met only an emulator, signing other than SigV4, calls that go both ways and HTTP/2 that have met no service, S3 features, the gaps in endpoint resolution, what is left of pagination, waiters, checksums and presigned URLs, an error type for each operation, platforms.
---

# Limits

blood-aws is complete enough to call most of AWS's APIs, and it is not finished. This page lists what
is missing, most important first. [Roadmap](/project/roadmap) says what each would take.

## Not verified against AWS itself {#not-verified}

No signed request has been accepted by AWS itself with real credentials: the project was built without
any. The signer is checked against AWS's published test vectors and against AWS Emulator, which
verifies every signature with the signer of the AWS SDK for Rust. A read-only program,
`examples.list.main`, run with real credentials would close that gap. See
[What is tested](/project/testing#not-verified).

A stream of events has met the emulator for one service: Amazon Bedrock Runtime, whose
`ConverseStream` and `InvokeModelWithResponseStream` the Bedrock example reads there. For every
other service the codec reads the test vectors the AWS SDKs share, and the clients read events from
a scripted server over a real connection. A body read as it arrives has met the emulator as well:
see [What is tested](/project/testing#end-to-end).

## What 0.6.0 added has met almost no service {#met}

Nothing of what 0.6.0 added has met AWS, like everything else here. Two parts of it have met AWS
Emulator in CI. The rest has met only peers the tests script:

| What | Has met |
|---|---|
| The checksum behind a streamed upload | AWS Emulator, in CI: the S3 example writes 3 MiB in 49 pieces through `put_object_upload` over TLS, and the emulator takes it |
| The transfer manager | AWS Emulator, in CI: the S3 example uploads 5 MiB in two parts and reads them back in three ranges, checked against the CRC32 of the object. The rest is tested against a fake of the S3 client |
| The redirect to the region of a bucket | Nothing. The tests answer from a script what botocore 1.45.8 is answered, and compare the requests with its |
| Optional endpoint discovery | Nothing. The tests play `DescribeEndpoints` from a script |
| `aws.s3control` and its Outposts ARNs | Nothing. The addresses are those of the endpoint tests of the model and of botocore 1.45.8. No example calls the client |
| Signature Version 4A | Nothing. The signature of the CRT is verified in a test with the public key the test suite of aws-c-auth publishes for its credentials, and the addresses are those of the endpoint tests of the models |
| Directory buckets and their sessions | Nothing. The tests play `CreateSession` from a script |
| IAM Identity Center and `aws login` profiles | Nothing that answers with credentials. The tests renew a token at an SSO OIDC service they play, and see through a proxy which hosts the chain asks. No test has the portal or the sign-in service answer |
| The presigned URL of a copy | Nothing. The forms are compared with those botocore sends |
| The settings of S3 and STS | Nothing. The addresses are those of the endpoint tests of the models, and of botocore where a test says so |

The limits of what 0.6.0 added:

- **SigV4A needs the CRT.** Only `aws.crt.Live` and `aws.crt.Live.WithProvider` sign it.
  `aws.Signer.SigV4` fails such a call as `NoSigV4A`. A stream of events and a presigned URL are
  not signed with it.
- **Directory buckets need a layer**, `aws.Call.S3Express`, and without it are refused as
  `NoS3ExpressSession`. A presigned URL for one is good for one to five minutes, the life of its
  session, whatever was asked.
- **The trailer is for an unsigned payload over HTTPS.** Over plain HTTP, with a SHA-256 in the
  options of the upload, and for a service that signs its payload, no checksum follows the body,
  and an upload that has to carry one is refused as `InvalidRequest`.
- **An SSO or login profile is the whole chain.** The environment comes first and nothing comes
  after the session. `role_arn` over a `source_profile` that signs in through IAM Identity Center
  is not followed. A session that has ended is not renewed past its refresh token: the message
  says which command to run. Nothing here signs in.
- **Asking for an expired bearer token holds a worker**, as a lookup of credentials and signing
  do: see [What still blocks](#blocking).
- **The transfer manager keeps parts in memory**, up to as many as it has requests under way, and
  resumes nothing: a failed upload is aborted, and a failed download starts again. It copies no
  directory, syncs nothing and reports no progress:
  [What it does not do](/guide/s3#transfer-limits).
- **A redirect to the region of a bucket is followed with a layer, and not without it.**
  `aws.Call.S3Redirect` is not in a stack unless a program puts it there. It follows a bucket to
  a region of the partition of the settings alone, sends no streamed upload again, follows
  nothing under `endpoint_url`, and where the answer names no region it sends one `HeadBucket`
  more. A `HeadBucket` that fails with a retryable error fails the call with that error, and only
  a retry layer in the stack sends it again. It remembers 1024 buckets, and a call to a
  remembered bucket holds its body once more.
- **Optional endpoint discovery is off unless asked for**, and with it on, a caller that may not
  call `DescribeEndpoints` fails every call of the 46 operations.
- **`aws.s3control` does not fill `account_id` from an ARN**, and ignores `s3_accelerate`:
  [S3 Control](/guide/endpoints#s3-control).

## Blood is pre-alpha {#blood}

Blood itself is early pre-alpha and makes no compatibility promise. This was written against Blood
{{ $facts.blood_version }}; a later Blood may not compile it.

## Protocols {#protocols}

Every protocol of AWS's models is spoken, and no service is left without a client. Each protocol is
spoken to AWS Emulator by at least one of the [examples](/guide/examples), on every push. One protocol
is less proven than the others:

- **rpcv2Cbor has met AWS Emulator, and not AWS.**
  [`examples.eventbridgev2.main`](/guide/examples#eventbridgev2) speaks it to the emulator's
  EventBridgeV2: it creates an event bus, reads it back, lists it, tags it, puts an event on it, has
  a second bus of that name refused, and deletes it. That is seven operations of one of the
  {{ $word($facts.coverage.protocols.find((x) => x.name === 'rpcv2Cbor').services) }} services that
  speak nothing else, first answered by AWS Emulator 1.0.1386. The emulator is not AWS: no request of
  this protocol has been sent to AWS itself. Nor is an answer of the real service in the tests: the
  answers the EventBridgeV2 client reads there are written from its model, and the protocol's other
  tests are the examples of RFC 8949 and the cases of Smithy's protocol tests.
- **No big numbers in CBOR.** The generator refuses a model with a `bigInteger` or a `bigDecimal` in a
  CBOR body. No model has one today. A document cannot travel in this protocol at all, by its
  specification.

## Signing: SigV4A needs the CRT, and tokens you bring {#sigv4}

A request is signed with Signature Version 4, carries a bearer token, or is sent as it is: the model of
its service says which, and [Credentials](/guide/credentials#unsigned) shows each. A few endpoints
are signed with Signature Version 4A or with a session instead: their rule set says so. What is
missing:

- **SigV4A without the CRT.** Since 0.6.0 the layers of `aws.crt` sign
  [Signature Version 4A](/guide/endpoints#sigv4a), the signature for more than one region:
  every operation of CloudFront KeyValueStore, the global endpoints of EventBridge (`PutEvents`
  with an `EndpointId`), the multi-region endpoints of SES and the Multi-Region Access Points of
  S3. `aws.Signer.SigV4`, the signer written in Blood, fails such a call as `NoSigV4A` before
  anything is sent. No such call has met a service.
- **A session without its layer.** Since 0.6.0 the directory buckets of S3 Express are signed
  with a session that the layer [`aws.Call.S3Express`](/guide/s3#directory-buckets) asks for.
  Without the layer such a call is refused as `NoS3ExpressSession`.
- **A signature of another name** than `sigv4`, `sigv4a` and `sigv4-s3express` is refused before
  anything is sent, with a `Config` error whose code is `UnsupportedAuth`. So are a stream of
  events and a presigned URL for an endpoint that is not signed with `sigv4`.
- **Finding a bearer token.** `aws.Call.Bearer` sends the token the program gives it and never
  refreshes it. Since 0.6.0 `aws.Call.Bearer.WithProvider` asks an
  [`aws.TokenProvider`](/guide/credentials#token-provider) at each call, and `aws.crt.Live` is
  one, for the IAM Identity Center session of a profile with `sso_session`. Nothing finds a token
  for a profile without one, and nothing renews the token of an API key.

## Streams: what is missing {#streaming}

An answer can be read as it arrives: a body of any size, and a stream of events. A request body
that is a stream of bytes can be [written piece by piece](/guide/streams#uploads): request
streaming, for the {{ $n($t.upload_variants) }} operations in
{{ $t.services_with_upload_variants }} services whose model has one, Amazon S3 `PutObject` and
`UploadPart` among them. And a program can send a stream of events while the service answers with
one, over HTTP/2: [a call that goes both ways](/guide/streams#duplex), for the
{{ $n($t.duplex_operations) }} operations in {{ $t.services_with_duplex }} services whose model has
both. [Streams](/guide/streams) shows each.

The calls that go both ways and HTTP/2 came with 0.4.0. What they do not do, or have not done:

- **They have met no service.** No call that goes both ways, and no request over HTTP/2, has been
  sent to AWS or to AWS Emulator, and no example program makes one. What has run is the transport
  against peers the tests play, and the clients against scripted transports:
  [Streams](/guide/streams#duplex-tested) lists it. The four operations of Amazon Transcribe
  Streaming, Lex Runtime V2 `StartConversation`, Polly `StartSpeechSynthesisStream`, Amazon Q
  Business `Chat`, Connect Health `StartMedicalScribeListeningSession` and Kinesis `SubscribeToShard`
  are generated and type-checked, and nothing more: no package of theirs is checked in. Bedrock
  Runtime `InvokeModelWithBidirectionalStream` is checked in: a test writes one of its events into
  a message and sees the call refused where it cannot be made, and none carries it through.
- **HTTP/2 has been spoken without TLS only.** The peers of the tests are on the loopback address
  and speak HTTP/2 from the first byte. Over TLS the transport asks for HTTP/2 in the handshake
  (ALPN `h2`), which is how every AWS endpoint would be reached, and no test has made that
  handshake.
- **One exchange on a connection.** A connection of HTTP/2 carries one call at a time, as one of
  HTTP/1.1 does: nothing is multiplexed, and a call that goes both ways holds its connection for as
  long as it is open. HTTP/2 is asked for by the calls that need it, and by no other.
- **Over HTTP/2, an early answer is seen by its length.** A service that refuses an upload before
  its end is noticed when its answer says its length, or when it resets the stream. One that
  does neither is noticed at the end of the body, or as a `Timeout` when it stops reading.
- **`:scheme` is `https`**, also on a cleartext connection to an emulator or a peer of your own:
  aws-c-http writes it so.
- **The time of a call that goes both ways runs while the service is to move**, not while the
  program is: a pause between two events is as long as the program likes, and a reader that waits
  for the answer meanwhile waits with it. What bounds such a wait is the program's own
  `with_timeout`.
- **Events are signed in Blood, not by the CRT.** The request of such a call is signed by the CRT,
  as every request is. The signature of each event is computed by `aws.sigv4.sign_event`, in Blood,
  and checked against the test vector of the CRT's own signer; no service has verified one. For
  that, the secret key is in Blood's memory while an event is signed, where a request leaves it in C.
  And a call that goes both ways does not outlive its credentials: once they are replaced, the next
  event fails as `CredentialsChanged`.
- **A member of an event can travel as a header of its message, with limits.** One operation of
  AWS's models has such members, SageMaker Runtime HTTP/2
  `InvokeEndpointWithBidirectionalStream`, and it has been run against neither SageMaker nor an
  emulator. [Events with header members](/guide/streams#event-headers) shows what is written.
  - A header holds at most 32,767 bytes. A longer value fails the send, and nothing goes out.
  - A timestamp in a header is in milliseconds. What is finer is dropped when one is sent.
  - A header of another type than its member, an integer of another width included, fails that
    event as `MalformedEvent`.
  - An error in a stream is not read from headers. No model has an error with such a member.
  - The generator skips an operation, with its reason, where a header member is a float, a double,
    a big integer, a document, a structure or a streaming blob, where a member is both a header
    and the payload, or where members that are no headers stand beside the payload. No model has
    any of these.
- **Other forms the generator does not take**, each skipped with its reason should a model bring
  one: an event stream in the input of a protocol other than restJson1, outside the payload, or
  without one in the output to answer with; and an operation of a REST or rpcv2Cbor service that
  only answers with events, over HTTP/2 alone. No model at the pinned commit has any of them.
- **A call that goes both ways is sent once.** [`aws.Call.Retry`](/guide/retries-logging) passes
  it on, and a call that breaks is the caller's to start again from its first event.
- **It needs every layer to pass it on.** Through a layer of your own that wraps `aws.Call` or
  `aws.Transport` and does not end in `..`, such a call fails before anything is sent, as
  `NoUploads`: there is no way to send it whole. With a signer of your own that only signs
  requests, a signed call fails at its first event, as `NoEventSigning`.
  [Streams](/guide/streams#duplex-layers) says what a layer has to pass on.
- **One sender.** The events of a call are signed in a chain, so they go out in one order from
  one place. Reading the answer from one task while another sends is tested on the transport, and
  not with an `aws.Duplex`.

What writing a body piece by piece does not do:

- **A checksum is computed for it in one case.** Since 0.6.0 one follows the body in a trailer
  (`aws-chunked`), for Amazon S3 over HTTPS, where the payload is not signed:
  [A checksum behind a streamed upload](/guide/s3#trailer-checksums). Anywhere else the client
  sends no trailer behind such a body, and no `x-amz-checksum-*` or `Content-MD5` of its own
  making. A checksum the caller knows goes in a header of the input.
  A body that is at hand whole [is given a checksum](/guide/s3#checksums).
- **A service that signs the body wants its hash first.** Amazon S3, and an operation whose model
  says `aws.auth#unsignedPayload`, are signed without the body. For any other service the caller
  gives the SHA-256 of the whole body in `aws.UploadOptions.sha256` before the first byte, which
  means reading the body twice or knowing its hash from elsewhere. Without it the call fails before
  anything is sent.
- **Amazon S3 wants the length first.** Without `aws.UploadOptions.length` a body goes out in
  chunks, and S3 wants to know the size of a body before it starts.
- **An upload is sent once.** [`aws.Call.Retry`](/guide/retries-logging) passes it on and never
  sends it again: the bytes that went out are not kept. The plain operation, whose body is in
  memory, is retried.
- **Only a payload is written that way.** An operation has an `_upload` variant when it belongs to
  a REST service and its input holds a stream of bytes. Every other request body is whole in
  memory, an `aws.Blob` in a JSON document included.
- **Over HTTP/1.1.** An upload does not ask for HTTP/2.
- **A layer has to pass the writing on.** Through a layer of your own that wraps `aws.Call` or
  `aws.Transport` and does not end in `..`, an upload keeps its pieces and sends them whole, up to
  {{ $size(1073741824) }}: [Streams](/guide/streams#upload-layers) says why.
- **No test calls an `_upload` function of a generated client against a scripted transport.** The
  runtime's tests go through a client declared for them, and the binding's through a local server.
  The one such function that is called is `put_object_upload`, by the
  [S3 example](/guide/examples#s3), which `scripts/integration.sh` runs against AWS Emulator.

What reading as it arrives does not do:

- **The first byte of a body has to come within `request_timeout_ms`.** A streamed call returns with
  the first bytes of its body, so a service that is silent for longer before its first event fails
  the call as `Timeout`. After that, each wait for more has the same bound, and a read that ran out
  of it [can be asked again](/guide/streams#waiting).
- **Nothing puts a broken stream back together.** [`aws.Call.Retry`](/guide/retries-logging) sends a
  call again until its response has begun, and never after: a download that breaks in the middle
  fails the read, and starting again is the caller's.
- **An event is whole in memory**, and so is the answer of a streamed call that did not succeed.
- **A layer has to pass the reading on.** Through a layer of your own that wraps `aws.Call` or
  `aws.Transport` and does not end in `..`, every answer comes whole, as in 0.2.0:
  [Streams](/guide/streams#whole-through-a-layer) says why, and what to change.

An answer that is held whole has a limit. One larger than {{ $size($facts.shim.max_body_bytes) }}, or
one whose headers come to more than {{ $size($facts.shim.max_headers_bytes) }}, fails with a
`Transport` error, code `ResponseTooLarge`, which is not sent again. The body of an answer that is
read as it arrives has no limit; its headers have the same one.

The limit on headers counts whole lines. A line that a server never ends, be it the status line, a
header or the size of a chunk, is held as it arrives, with no limit but `request_timeout_ms`: such a
call fails as `Timeout`, after holding what the server sent until then.

In an answer that is read as it arrives, such a line behind the head, the size of a chunk or a
trailer, has not even that limit. The read fails as `Timeout` and the answer stays open, as it is
meant to, so what the server keeps sending is held until the answer is closed. It takes a server
that means harm, or one that is broken in an unusual way. A reader that
[reads on after a `Timeout`](/guide/streams#waiting) bounds how often it does, as the example there
does.

Whether a body is whole is known where it has a length or comes in chunks: one that stops short
fails the read. A body with neither ends where its connection does, cut off or not. The services
of AWS frame their answers; a gateway or a proxy of your own may not.

## Amazon S3 is the plain path {#s3}

Requests to a bucket or an access point, addressed the way S3's endpoint rules say (virtual-hosted,
path-style, FIPS, dual stack), signed the way S3 wants. [Where a call goes](/guide/endpoints#s3)
shows the addresses. Since 0.5.0 a request whose body is at hand carries a
[flexible checksum](/guide/s3#checksums), an answer that states one is checked, and
[presigned URLs](/guide/s3#presigned) are made: what is left of both is said below.

Not there:

- a body that is [written piece by piece](#streaming) without its length;
- following a redirect to the bucket's region without the layer
  [`aws.Call.S3Redirect`](/guide/s3#region-redirect), to a region of another partition, for a body
  that is written piece by piece, and with `endpoint_url`;
- a directory bucket without the layer [`aws.Call.S3Express`](/guide/s3#directory-buckets), and a
  Multi-Region Access Point without the signer of `aws.crt`;
- a transfer that is resumed, a sync of a directory or a prefix, and a progress callback in the
  [transfer manager](/guide/s3#transfer-limits).

Directory buckets, Multi-Region Access Points, transfer acceleration, the redirect and the
transfer manager are new in 0.6.0, and [none of them has met AWS](#met).

### Checksums {#checksums}

[Checksums](/guide/s3#checksums) says what a request carries and what is checked of an answer. What
is left of it:

- **A body written piece by piece carries one over HTTPS alone.** Since 0.6.0 an `_upload`
  function ends the body with its checksum in a trailer. Over plain HTTP, and with a SHA-256 in
  the options of the upload, it carries none, and an upload that names an algorithm or whose
  operation requires a checksum is refused as `InvalidRequest`.
- **Six algorithms.** CRC32, CRC32C, CRC64NVME, SHA-1, SHA-256 and SHA-512 are computed, in Blood.
  The model of S3 also names MD5, XXHASH64, XXHASH3 and XXHASH128. A request that names one of those
  fails before it is sent, as `InvalidInput`, and an answer that states only one of those is not
  checked. The client computes no `Content-MD5` any more: an operation that requires a checksum is
  sent a CRC32, as the AWS SDKs send it, and an MD5 you compute yourself goes in `content_md5`.
- **The checksum of a multipart object is not checked.** An answer whose checksum ends in `-` and
  the number of its parts states a checksum of the checksums of the parts, not of the body.
- **A range is not checked.** An answer with status 206 or a `Content-Range` is not held against a
  checksum it states, which may be that of the whole object, and a `GET` with a `Range` does not
  ask for one. The one exception is a request that names a part number, whose answer does not say
  that its checksum is of the whole object.
- **A streamed answer fails at its end.** The bytes of `get_object_stream` are handed over before
  their checksum is known, and a body that is closed early is not checked. Such a mismatch is not
  retryable, and no retry layer sees it.
- **A mismatch of a whole answer is retried only behind a retry layer**, and only through
  `aws.Call.Live`, which makes the check. An `aws.Call` of your own that answers in its place
  checks nothing.
- **New headers by default.** `x-amz-sdk-checksum-algorithm` and `x-amz-checksum-crc32` on
  `PutObject`, `UploadPart` and four more operations of S3, and `x-amz-checksum-mode` on `GetObject`,
  `GetObjectAnnotation` and `GetPart`. A store that speaks S3's protocol and refuses them needs
  [`.WhenRequired`](/guide/s3#checksum-settings). An operation that requires a checksum carries
  the CRC32 headers under `.WhenRequired` too, where 0.4.0 sent `Content-MD5`: a store that takes
  only an MD5 there is given one in `content_md5`, by the caller.
- **It has met AWS Emulator through the S3 example, and not AWS.** The example makes no check of the
  checksums itself: it passes with the default headers on its requests.
- **Only the S3 client has been tested with it.** AWS's models mark 36 operations this way, 35 of
  them in S3. No checked-in client has the other one.

### Presigned URLs {#presigned}

[Presigned URLs](/guide/s3#presigned) shows them. What is left:

- **Generated functions for S3 alone.** `aws.Call.presign` takes a request written by hand for any
  service signed with Signature Version 4.
- **A `PresignedUrl` is filled in for ten operations.** Since 0.6.0 the client presigns
  [a copy from another region](/guide/calling-services#presigned-copies) of EC2, RDS, Neptune and
  DocumentDB. No such copy has met a service.
- **No SigV4A.** A URL for a Multi-Region Access Point is refused as `UnsupportedAuth`: a URL is
  presigned with Signature Version 4 alone.
- **No `select_object_content`**, and no `_stream` or `_upload` form: an operation is presigned in
  its whole form only. `aws.Call.presign` refuses a request marked as one whose body comes
  afterwards, or as one of HTTP/2.
- **Nothing is computed from a body.** A presigned upload carries no checksum unless the input
  states one, and whoever sends the request then has to send a body that has it.
- **One URL has met a service.** The S3 example fetches a presigned `GET` from AWS Emulator in CI.
  None has met AWS. The signatures rest on the example of the Amazon S3 API reference, eleven
  `query-*` vectors of aws-c-auth, and URLs whose signatures are botocore's.

Since 0.6.0 the tests send S3 calls to [access points on Outposts](/guide/s3#outposts)
through a scripted transport, and [`aws.s3control`](/guide/endpoints#s3-control) sends the ARN of
an access point or a bucket on an outpost where the SDKs do. It does not fill the account of a
call from the ARN. No such call has met an outpost.

`WriteGetObjectResponse`, the answer of an S3 Object Lambda function, is generated and goes to the host
S3's rules name for it. Its model lets the body travel unsigned. `write_get_object_response`, which
has the body in memory, signs a hash of it all the same, as every request with its body at hand is
signed; `write_get_object_response_upload`, which is [written the body](/guide/streams#uploads)
piece by piece, signs without it. No test has sent either to AWS, and AWS Emulator has no Object
Lambda.

With `aws.Config.endpoint_url` a bucket always goes in the path, the way emulators and most proxies
want it, where the SDKs would put it in the host name unless told otherwise.

An error S3 sends after answering 200 fails the call. A retry layer counts such an answer as a
failed try and sends the call again when the code of the error is a retryable one:
[An error after a 200](/guide/retries-logging#late-errors). That is new in 0.5.0, and no test has
seen S3 itself answer so.

## Endpoints follow the rule sets {#endpoints}

Where a call goes is decided by the endpoint rule set of its service:
[Where a call goes](/guide/endpoints). 0.5.0 closed three gaps of 0.4.0, in which the rules never
learned the account of the credentials, DynamoDB's batch and transaction operations handed the
rules no table, and the rule set was parsed again for every call. Each leaves something:

- **Endpoints per account.** The rules get the account of the credentials and
  `aws.Config.account_id_endpoint_mode`, for the four services whose rule sets ask for them: DynamoDB,
  DynamoDB Streams, EventBridgeV2 and Kinesis. [The endpoint of an account](/guide/endpoints#account)
  says where a call goes then. Left: no call has been sent to such an endpoint, at AWS or at the
  emulator. With `aws.crt.Live` each call to one of the four resolves the credentials twice, once for
  the account and once to sign. And the account has been seen to come out of the CRT's chain from
  `AWS_ACCOUNT_ID` only: no test has a profile, a role or a metadata service name one. An account
  longer than the binding has room for reads as none. `aws.Config.target` and `aws.Config.url` do
  not know the account: they answer the regional endpoint for these four services.
- **`operationContextParams`.** The five operations that have them, all of DynamoDB, hand the rules
  the tables they name: `BatchGetItem`, `BatchWriteItem`, `ImportTable`, `TransactGetItems` and
  `TransactWriteItems`. Left: their paths are read by `aws.jmespath`, which knows the forms the
  models use today and refuses the rest of the language. A path the generator cannot read or follow
  is left out, and its operation hands the rules nothing for it.
- **A cache.** `aws.Call.Live` parses a rule set once and keeps it:
  [What it costs](/guide/endpoints#cost). Left: no resolved endpoint is kept, so the rules are still
  evaluated for every call. The cache holds 64 rule sets, and one more takes the place of one of
  them, so a program that calls more than 64 services parses one now and then.
  `aws.Config.target` and `aws.rules.resolve` do not use it, and parse for every call more slowly
  than 0.4.0 did.

A service [declared by hand](/guide/endpoints#by-hand) without rules gets the regional pattern, which
knows no global service, no FIPS and no dual stack: a call that asks for a FIPS or a dual-stack
endpoint there is refused with `NoEndpoint` before anything is sent.

## Endpoint discovery is a layer you add {#discovery}

{{ $n($t.discovered_operations) }} operations of {{ $list($t.services_with_discovered) }} are not
handled at the regional endpoint: their model says they must go to an address that the service's
`DescribeEndpoints` returns (`aws.api#clientDiscoveredEndpoint`, required). The SDKs look that address
up and keep it for as long as the answer allows. Since 0.5.0 the layer `aws.Call.Discovery(config)`
does it: it asks `DescribeEndpoints`, keeps the address for as long as the answer says, a week at
most, and sends the call there. [Endpoint discovery](/guide/endpoints#discovery) has the layer and
its test. What is left of it:

- **It is a layer you add.** Without it `aws.Call.Live` refuses such an operation before anything is
  sent, as `NoEndpointDiscovery`, where 0.4.0 sent it to the regional endpoint. The snippet below
  works without the layer: with `endpoint_url` nothing is refused and nothing is discovered.
- **It has never met Timestream.** The tests play `DescribeEndpoints` from a script. What the real
  one answers, and that the service takes the call at the address it names, is not verified.
- **A discovery that fails fails the call.** The layer keeps no older address to fall back on.
  For an operation the regional endpoint handles too, it does: see the last item.
- **An address is a host name, reached over HTTPS.** An answer that names a scheme, a port or a
  path is refused, as `EndpointDiscoveryFailed`.
- **One address for each service and caller.** The layer takes the first endpoint of the answer and
  keeps it under the name of the service and the access key id of the signer, or else the account
  of its credentials. A signer of your own that tells neither shares one address among its callers.
  The layer is written for the awsJson protocols, which is what the two Timestream services speak.
- **Optional discovery is off unless asked for.** DynamoDB marks 46 operations as ones that may
  use a discovered endpoint and need not. They go to the endpoint the rules give. Since 0.6.0
  the layer discovers for them where `aws.Config.endpoint_discovery` is
  `.Enabled`, and not otherwise. A discovery that gets no answer, a connection that failed or a
  timeout, then sends the call to the last
  address, else to the endpoint of the rules, and the service is not asked again for 60 seconds.
  A discovery that was cancelled fails the call.
  The caller needs the permission `dynamodb:DescribeEndpoints`. `.Disabled` refuses the
  operations of Timestream as `EndpointDiscoveryRequired`. None of it has met DynamoDB:
  [Where a model allows it](/guide/endpoints#discovery-settings).

Without the layer, ask for the address and build the client with it, as a program for 0.4.0 did:

```blood
let found = aws.timestreamwrite.TimestreamWrite.describe_endpoints(aws.timestreamwrite.DescribeEndpointsRequest {})?
let cell = aws.Config { region_name: "eu-west-1", endpoint_url: "https://${found.endpoints[0].address}" }
// `aws.Call.Live(cell)` sends every call of the client to that address.
```

## What the SDKs add by hand {#by-hand}

A few services want something their model does not say, and each official SDK adds it by hand. The
generator adds two of these, a header on every call of the service
([`aws.Api.headers`](/reference/api/call)):

| Service | Header | Why |
|---|---|---|
| Amazon S3 Glacier | `x-amz-glacier-version`, with the version of its API | the service wants to be told which version a request speaks |
| Amazon API Gateway | `accept: application/json` | it answers in HAL otherwise, which the generated readers do not expect |

Neither has been sent to AWS. The rest of what the SDK for Python adds by hand is left to the caller:

- **Route 53.** An id comes back with its kind in front, `/hostedzone/Z1D633PJN98FT9`, and a request
  takes it bare: pass what follows the last slash.
- **Glacier.** `account_id` is `-` for the account of the credentials. An upload carries the SHA-256
  tree hash of its body in `checksum`, which the caller computes. The SDKs also send the plain
  SHA-256 of the body in `x-amz-content-sha256`, a header this client sends to Amazon S3, and with a
  body its signature does not cover, and not to Glacier. `upload_archive_upload` and
  `upload_multipart_part_upload`, which take the body piece by piece, want that SHA-256 from the
  caller as well, in `aws.UploadOptions.sha256`, for the signature.
- **EC2 `RunInstances`.** `user_data` is the Base64 of the script, which the caller encodes.
- **EC2 `CopySnapshot`, and the copies of RDS across regions.** They take a presigned URL of the
  copy itself. Since 0.6.0 the client [fills the URL in](/guide/calling-services#presigned-copies)
  for ten operations of EC2, RDS, Neptune and DocumentDB, when the input names the source region
  and no URL. In 0.5.0 the caller made the URL and set it.
- **Amazon S3 with a key of your own (SSE-C).** The key travels as Base64 next to the Base64 of its
  MD5, both of which the caller computes. The source of `CopyObject` is `bucket/key` with the key
  percent-encoded by the caller.
- **Machine Learning `Predict`.** The call goes to the address the model's `PredictEndpoint` names:
  give it as `aws.Config.endpoint_url`.

## Pagination and waiters {#pagination}

The models mark {{ $n($t.paginated_operations) }} operations as paginated and
{{ $n($t.waitable_operations) }} as something to wait for, with {{ $n($t.waiters) }} waiters. Since
0.5.0 both are generated from those marks:
[a function that gives the next page](/guide/pagination-concurrency#pages) for each of the
{{ $n($t.generated_pages) }} paginated operations, in {{ $t.services_with_pages }} packages, and
[a function for each waiter](/guide/pagination-concurrency#waiters),
{{ $n($t.generated_waiters) }} in {{ $t.services_with_waiters }} packages. In 0.4.0 both were
loops written by hand. What is left:

- **Nothing of it has met AWS, and almost nothing the emulator.** The list example calls the pages
  of SQS `ListQueues` and DynamoDB `ListTables` against AWS Emulator in CI. No waiter has been
  called against it. The tests call the pages of seven operations and ten waiters, of DynamoDB, S3,
  IAM and EC2, against a fake `aws.Call`. Every other function is type-checked and nothing more.
- **A page is a whole answer.** No function gives the items of all pages one at a time.
- **The token ends the pages, and a false `IsTruncated` beside it.** 53 operations have that
  flag: 39 of IAM, 9 of CloudFront, 3 of Route 53 and 2 of S3. No other member is read: KMS's
  `Truncated` and Data Pipeline's `hasMoreResults` are not. A service that says in such a
  member that there is no more and hands a token over all the same is asked again.
- **The waiters pause as the model says**, 20 seconds at least for DynamoDB `TableExists`.
  `aws.WaitOptions` takes other delays. Against an emulator a loop by hand is quicker, and two
  of the examples keep theirs.
- **The pause of a waiter is not random.** Where it falls between the shortest delay and the
  doubled one is taken from the reading of the clock.
- **JMESPath in part.** The evaluator reads the forms the waiters of the models use: members,
  `[]`, `[*]`, `.*`, filters, a list of expressions, literals, comparisons, `&&`, `||`, `!`,
  `length` and `contains`. It refuses an index, a slice, a hash, an expression reference and
  every other function. The generator writes no waiter for a model that uses one of those, and
  says so in its summary; no model does today. It is not a JMESPath library for other uses.
- **A JMESPath expression is at most 64 deep**, in what is open at once (parentheses, brackets,
  arguments, `!`) and in operators one after the other. A deeper one is refused. The deepest
  waiter of the models is 4 deep and has 10 operators.
- **A wait is at most 1,000,000,000 seconds**, some thirty years. A longer `max_wait_s` or delay
  is taken as that.
- **A waiter the generator cannot write is left out**, with the reason in the generator's
  summary line: an acceptor that matches on the input as well as the output, a comparator
  other than the four of Smithy's strings and booleans, a path that leads to a timestamp. So is
  a paginated operation whose token it cannot follow. Neither happens with today's models.

## Dates from 1677 to 2262 {#dates}

An instant is a number of nanoseconds since 1970 in an `i64`, like Blood's own
`std.time.Timestamp`, and that reaches from 1677-09-21 to 2262-04-11. A date beyond it, such as the
`9999-12-31T23:59:59Z` a service sends for "never", is read as the nearest end of the range:
`std.i64.MAX` or `std.i64.MIN` in the value's `ns`. Nothing fails, and the date that was sent is not
kept.

## Floats that are not numbers {#floats}

A float that is NaN or infinite travels in a JSON body as Smithy has it: as the string `"NaN"`, `"Infinity"` or `"-Infinity"`, written and read, in the awsJson
protocols and in restJson1. Blood's `std.json` writes such a float as `null` and reads no string as a
float, and its `impl std.Json` for the floats cannot be replaced from a package. So the generator
does not hand a float to it. A structure of a JSON body with a float among its members, or a list or
a map of floats, has its `impl std.Json` [written out](/reference/generated-packages#wide-json):
{{ $n($t.float_json_structures) }} structures in {{ $t.services_with_float_json }} services. A float
that is a member of the JSON body of a REST input or output is marked
[`@aws.Http(float: true)`](/reference/attributes#rest):
{{ $n($t.float_body_members) }} members in {{ $t.services_with_float_body_members }} services. A
string in the place of a float that names none of the three fails with `MalformedResponse`.

That is new in 0.5.0. In 0.4.0 and the releases before it such a float did not travel in a JSON
body: a restJson1 input left the member out, an awsJson input sent it as `null`, and an answer that
held one failed with `MalformedResponse`.

In a header, a query parameter, a form, an XML body and a CBOR body they travel as Smithy says, and
did before 0.5.0.

## Unions {#unions}

Since 0.5.0 a union is an `enum`: one variant for each member, which
carries the member's value, and `Unknown(str)`. That holds in the seven protocols and in the streams
of events, read and sent: {{ $n($t.unions) }} unions in {{ $t.services_with_unions }} services. A
value is one member and no more, and the compiler checks it.
[Calling services](/guide/calling-services#unions) is the guide, and
[Generated packages](/reference/generated-packages#unions) shows what is written.

What is left:

- **A member this client does not know loses its content.** AWS adds members to its unions over
  time. A member that the model this client was generated from does not have is read as
  `Unknown(name)`, with the name it has on the wire and nothing of its value.
- **An `Unknown` cannot be sent.** A call whose input holds one fails before anything goes out, with
  `aws.Error { kind: .Config, code: "InvalidRequest" }`, and the message names the union and the
  member. So a program that reads a value and writes it back fails, clearly, where the value holds a
  member this client does not know: a client generated from a newer model is the way out.
  `Unknown("")`, a union of which no member is set, is what `Default` gives and fails the same way.
- **An event this client does not know is passed over.** A stream of events does not hand it over
  as `Unknown`: [`next`](/guide/streams#what-can-come-down-a-stream) waits for the next event.
- **An answer that sets several members is not refused.** It is read as one of them.
- **`std.json.encode` on a value that holds an `Unknown` gives no JSON.** A generated type has the
  public `impl` of `std.Json`, and it is there for the SDK's own way of sending, which checks. The
  text `std.json.encode(value)` returns for such a value holds a mark between two NUL bytes where
  the union would be, with the reason it cannot be sent. Check a value you encode yourself for
  `Unknown` first.
- **In awsQuery and ec2Query a variant whose structure sets no member is not sent.** A form has a
  pair for each member that is set and none for the structure, so the request goes out as it would
  without the union. That is the protocol's own limit. No awsQuery or ec2Query model has such a
  variant today.

In 0.4.0 and the releases before it a union was a structure of optional members. Nothing checked
that exactly one was set, and a member the client did not know was skipped: the value was then read
with no member set.

### Upgrading from 0.4.0 {#unions-upgrading}

This is the breaking change of 0.5.0: code that builds or reads a union no longer compiles until it
is rewritten.

| | 0.4.0 | 0.5.0 |
|---|---|---|
| Build | `AttributeValue { s: .Some(v) }` | `AttributeValue.S(v)`, or `.S(v)` where the type is known |
| Read one member | `if value.s is .Some(s) { ... }` | `if value is .S(s) { ... }` |
| Read several | a chain of `if value.member is .Some(x)` | a `match`, with an arm for `.Unknown(name)` or `_` |
| Read an event | `if event.content_block_delta is .Some(b) { ... }` | `match event { .ContentBlockDelta(b) => ..., _ => () }` |
| Send an event | `AudioStream { audio_event: .Some(e) }` | `AudioStream.AudioEvent(e)` |
| A member without data | a member of the type `Unit`, set to `.Some(Unit {})` | `.Member(Unit {})` |
| No member set | `AttributeValue {}` | `AttributeValue.Unknown("")`, which cannot be sent |

A variant is called as the member is in the model, with a capital first letter: `s` is `S`,
`contentBlockDelta` is `ContentBlockDelta`, and `NULL` stays `NULL`.

## Defaults of the models {#defaults}

A model may give a member a default value (`smithy.api#default`). For a member that is not required,
the generator does nothing with it and nothing is lost: the member is an `Option`, and left unset it
is not sent, so the service applies its default.

A required member starts at Blood's zero value, `0`, `false` or `""`, unless the model's default is
something else. Since 0.5.0 the generator reads that default and writes
it as the initializer of the field, `pub port: i32 = 3128` for Device Farm's `DeviceProxy`:
{{ $n($t.required_members_with_default) }} members in {{ $t.services_with_such_defaults }} services,
of which 23 are string enums, 2 floats, 2 integers, 2 booleans and 1 a long. Such a member has the
model's default in a structure built with `default()` and in a literal that does not name it, and
it is sent. A JSON structure whose answer leaves the member out is read with that default too.

What is left: a member of the output of a REST operation itself, or of an error of a REST service,
which is read from the body one member at a time, is still read as the zero value when the answer
leaves it out. That is 6 of those members: `status` of DataZone's `CreateDataProductOutput`,
`CreateDataProductRevisionOutput` and `GetDataProductOutput`, `costScaleFactor` of Deadline Cloud's
`GetFarmResponse`, and `reason` of the `ValidationException` of `aws.agentregistry` and of
`aws.agentregistrycontrol`. A timestamp, a blob and a document keep the zero value whatever the
model says, and so does a number written with an exponent or one its type cannot hold; today's
models give none of them such a default on a required member, and the generator names in its
summary line each one it did not write, should a model bring one.

### Upgrading from 0.4.0 {#defaults-upgrading}

A required member with a model default is sent with that default where 0.4.0 sent the zero value.
Code that built a structure without naming such a member sends something else than it did:
`assignment_required` of the `PutApplicationAssignmentConfigurationRequest` of AWS Single Sign-On
Admin (`aws.ssoadmin`) is `true` when the literal does not name it, and was `false`. Name the
member to send the zero value.

## One error type {#errors}

Every operation fails with one `aws.Error`. A function's `fails` says `aws.Error` whatever it calls,
and no signature says which errors one operation has. [Errors](/guide/errors) is the guide.

Since 0.5.0 the errors of a model have their members: the item behind DynamoDB's
`ConditionalCheckFailedException`, the storage class behind S3's `InvalidObjectState`. In 0.4.0 and
the releases before it an error of a model was a code to match, with `e.is(code)`, and nothing
more. The `error`
namespace of each generated package has an enum, `Modeled`, with one variant for each error the
model names and `Unknown`, and a function, `of(e: aws.Error) -> Modeled`. A variant holds the
structure of its error, which is generated as a type of the package:
{{ $n($t.modeled_errors) }} errors in {{ $t.services_with_modeled_errors }} of
{{ $n($t.services) }} services. The models of the three others name no error: Amazon EC2, Amazon
SageMaker Metrics and Amazon SageMaker Runtime HTTP2. `aws.Error` has two fields, `headers` and
`body`, which hold the error response, and `of` reads the members from them. It never fails: a body
that cannot be read gives the variant of the code with no member set.
[The members of an error](/guide/errors#members) shows it, and
[Generated packages](/reference/generated-packages#errors-blood) shows what is written.

### Why not a row of errors for each operation {#errors-rows}

The model lists the errors of each operation, and a `fails` row of Blood can name several types. A
row for each operation, `fails { aws.Error, aws.dynamodb.ConditionalCheckFailedException }`, was
not written, because of three things Blood 0.0.23 does:

- **`try` wraps one failure.** `let r = try call(...)` gives a `Result<T, E>` for a call that names
  one failure, and is refused for a call whose row names two. Such a call is caught with
  `try { } catch { }`, or its failures are dropped into an `Option`. Calling code that says
  `try Service.operation(...)`, as the examples of this site do, would no longer compile.
- **A function cannot fail with a type it is given as a parameter.** `fn call<E>(...) fails { aws.Error, E }`
  is refused, `E is not bound`, unless `E` is the failure of a function passed to `call`. The
  calls of the runtime are generic in the input and the output of an operation, and could not be
  generic in its errors.
- **`?` converts nothing.** A function that `fails { aws.Error }` cannot pass on a failure of
  another type with `?`: every row between the call and the `catch` has to name every type.

So the errors are told after the fact, from the one `aws.Error`, and no calling code breaks.

### What is left {#errors-left}

- **Nothing says which errors one operation has**, but the doc comment of the operation.
  `Modeled` has the errors of the whole service, and a `match` on it has an arm for `_`.
- **A member that travels in a header is read in restJson1 only.** There an error is read as an
  output is: `Retry-After` behind Lambda's `TooManyRequestsException`. In the awsJson protocols and
  rpcv2Cbor the members are read from the body alone, and the 28 error members that today's models
  bind to a header in 19 services of those protocols stay unset: 27 of them are the
  `Retry-After` header, and one is a `Location`. `e.headers` still has the header.
- **A body is read whole or not at all.** One member that is not what the model says leaves every
  member of the body unset. In restJson1 the members that travel in headers are still read.
- **An error keeps at most 1 MiB of its body** (`aws.ERROR_BODY_MAX`). A longer body is not kept at
  all, since the start of one would not decode: `e.body` is empty, the code and the message are
  those of the answer, and `error.of` gives the members of the headers and no other.
- **`Unknown` holds nothing.** An error the model does not name is `Unknown`, and so is every
  failure that is no answer of the service. The `aws.Error` has the code, the message and the
  response.
- **An error whose structure the protocol cannot carry has no variant**, and keeps its constant.
  So has the second of two errors that a service calls by the same code. Today's models have
  neither: each of the {{ $n($t.errors) }} constants has its variant.

### Upgrading from 0.4.0 {#errors-upgrading}

Nothing has to change: every operation fails with `aws.Error` as before, and `e.is(code)` matches
as before. Three things are worth knowing:

- `aws.ErrorKind` has one variant more, `Wait`, for a [waiter](/guide/pagination-concurrency#waiters)
  that ends without what was waited for. A `match` on the kind that names every variant and has no
  arm for `_` needs one.

- A layer of your own that builds an `aws.Error` again field by field, to add a request id or to
  change a message, drops `headers` and `body`, and `error.of` then finds no member. Start from
  `e.clone()` and set the field that changes.
- An `aws.Error` of a service is larger: it holds the headers and the body of the error response,
  at most 1 MiB of body, and `clone()` copies them.

## What still blocks {#blocking}

A call returns when AWS has answered: there is no future to hold. Calls made at once are spelled out
with `std.tasks.for_n_bounded`, as <SourceLink path="examples/sqs.blood" /> does, or with `fork`.

The wait for a response keeps no worker of Blood's task pool, and a `with_timeout` around a call ends
it. Three things are still done inside a C call, which keeps its worker until it returns: signing,
resolving credentials, and on Windows the wait for a response itself, which a `with_timeout` ends
there too. A task that waits for a response is a parked thread, of which Blood 0.0.23 allows 254 on a
machine of up to 16 processors, and it holds three descriptors of the process besides its socket. See
[what blocks, and for how long](/guide/pagination-concurrency#what-blocks-and-for-how-long).

The tasks that call through a layer end inside its `provide` block. One that is still running after
it gets a `Config` error, code `RuntimeClosed`, for what it asks then: see
[tasks and their layer](/guide/pagination-concurrency#tasks-and-layers).

## Credentials {#credentials}

Credentials come from the CRT's default chain or from static keys. Since 0.6.0 a profile that
signs in through [IAM Identity Center or `aws login`](/guide/credentials#sso) is read. A role
assumed over such a profile, `role_arn` with a `source_profile` that signs in through IAM Identity
Center, [is not](/guide/credentials#sso-not-supported): the call fails as `NoCredentials`. Whether
credentials come back from IAM Identity Center or from the sign-in service has not been seen.

A question of the chain that its endpoint never answers stays the CRT's to wait for. Until that
endpoint closes the connection, every lookup runs into `credentials_timeout_ms` and fails as
`NoCredentials`, and stopping the layer takes the {{ $n($facts.shim.stop_wait_seconds) }} seconds it
waits for the CRT's threads.

## Retries {#retries}

Three retry layers. `aws.Call.Retry` is one simple policy: exponential backoff with jitter, for
errors marked retryable. `aws.Call.Retry.Standard` and `aws.Call.Retry.Adaptive`, new in 0.5.0, are
the standard and adaptive retry strategies of the official SDKs, with their retry quotas.
[The retry strategies of the SDKs](/guide/retries-logging#sdk-strategies) has the numbers. What is
left:

- Nothing of it has met AWS. The layers run against scripted answers.
- The numbers of the retry quota and of the backoff are those of `aws-c-io`, read in its source. The
  constants of the adaptive rate limiter were written from memory of how the SDKs behave and were
  not checked against the source of an SDK.
- Whether an error is retried comes from tables of statuses and codes in the runtime, and from
  the trait `smithy.api#retryable` of the models, which the generator reads: 276 errors in 125
  services, 81 of them as throttling.
  [What a model marks retryable](/guide/retries-logging#model-marks) has the rules. An
  [error after a 200](/guide/retries-logging#late-errors) is retried by the tables alone.
- `max_delay_ms` bounds each sleep of the adaptive rate limiter, not how long a try waits for its
  token in all. That wait has no bound while a service throttles.
- The quota and the rate limit are kept for each service under one `provide` of the layer. Nothing
  shares them between two `provide`s, and nothing keeps them apart for two regions or two accounts
  of one service.
- A call that is read as it arrives is retried until its response has begun, an upload and a call
  that goes both ways never, as before.

Code written for 0.4.0 compiles unchanged. What behaves differently is under
[Upgrading from 0.4.0](/guide/retries-logging#upgrading).

## Platform {#platform}

Linux on x86-64 and arm64, and macOS on arm64. On each of them CI runs the tests, and builds a
program outside the workspace that depends on the packages from Git. macOS came with `v0.2.0`:
`v0.1.0` links on Linux only.

Windows on x86-64, inside a clone of this repository only. Blood has published a toolchain for it
since 0.0.21 and calls it experimental. CI builds the CRT there in Git Bash, type-checks the
workspace, runs the tests, builds the examples and sends [one request to the real Amazon
SQS](/project/testing#not-verified). Three things are different there:

- **A program of your own does not link.** A package that is fetched from Git holds no CRT, and finds
  one under `/usr/local` on Linux and macOS. On Windows Blood 0.0.23 resolves
  `/usr/local/include/blood-aws-crt` to the drive, does not count it among the directories a package
  may name, and stops with `include directory C:/usr/local/include/blood-aws-crt resolves outside
  package root`. CI tried it with the CRT installed under the drive's root, and the link was turned
  down. So no place the CRT is put makes a program outside a clone link there. A package inside a
  clone of this repository links: the clone has `aws/crt/vendor`.
  Since 0.7.0 `scripts/install-crt.sh --prebuilt --version v0.7.0 --vendor` fills
  that directory from the release's archive, in Git Bash, without CMake or a C build. That is the
  one use of the archive on Windows.
- **The CRT rests on Windows's own TLS and cryptography**, Schannel and BCrypt, in place of s2n-tls
  and AWS-LC. What this site says about s2n, such as [a failed handshake that is reported
  late](/reference/shim#tls-failure), was not looked at there.
- **A request waits for its response inside a C call**, because Blood's poller takes sockets only on
  Windows, and keeps its worker meanwhile: see [what still happens inside C](/guide/pagination-concurrency#in-c).

Three checks do not run on Windows: the shim's own, under sanitizers, the examples against AWS
Emulator, and the program outside the workspace.

The CRT is built from source by a script, into the repository's own directory. That is the
default.

Since 0.7.0 each release also carries the CRT built, as
[archives](/guide/your-project#crt-archive) for four systems. Where there is none, the CRT is
built from source:

| System | Archive since v0.7.0 |
|---|---|
| Linux x86-64 and arm64, glibc | Yes. The archive's manifest names the oldest glibc it takes, and the installer refuses an older one. The archives are built on Ubuntu 22.04, which has glibc 2.35. The x86-64 archive of the rehearsal, `v0.7.0-rc.1`, names 2.33 |
| Linux with musl or another libc | No |
| macOS arm64 | Yes, for macOS 15 or newer |
| macOS x86-64 | No. Blood has no toolchain for it |
| Windows x86-64 | Yes, for `--vendor` in a clone only |
| Any other processor or system | No |

## Proxies {#proxies}

A proxy for `http` endpoints is asked for the whole URL of a request, and the CRT writes that URL by
reading the path and the query once more, as if they were a URL themselves. Two shapes do not survive
that. The shim refuses both with a `Config` error, code `InvalidRequest`, and sends nothing:

- A path or query whose first colon is followed by a slash, such as
  `/redirect?next=http://other.example/page`. Left to itself the CRT would ask the proxy for `/page`
  on the same host, and hand back the answer to that. Written as `%3A`, the colon passes. Every
  generated client encodes a colon in a path and in a query, so this is about a request that a
  program builds itself and gives to `aws.Transport`.
- A host that is an address of IP version 6, as in `http://[fd00::1]:8080/`.

Through a proxy for `https` endpoints, such an address does not work either, and nothing refuses it:
the CRT asks the proxy for a tunnel to the address without its brackets, `CONNECT fd00::1:8443`.

A host that `NO_PROXY` lists is reached directly, and none of this applies to it.

## One response for each request {#http}

Every connection but those of the calls that [ask for HTTP/2](/guide/streams#http2) speaks
HTTP/1.1, where nothing but its place in the stream says which request a response answers. A peer that answers one request twice, as a proxy that is broken can, is found out
in most cases and not in all:

- The second response comes while the first exchange is not over, which is likely behind a request
  with a large body. The call fails as `ConnectionError` and the connection is closed: see
  [The C shim](/reference/shim#two-responses) for what is seen and what is not.
- It comes while the connection waits in the pool. The CRT closes the connection.
- It comes after the next request has gone out on that connection. It is then read as the answer to
  that request, and nothing tells the two apart.

A connection is used again only if its response ended after the CRT had noted the request as written.
Otherwise nobody knows what the CRT has read behind the response: the next request on that connection
may never get its answer, and aws-c-http as it is released can end the process when such a connection
goes down. [The C shim](/reference/shim#answered-early) has why. Over a network that costs next to
nothing. Against a server on the same machine that answers at once, with several callers at once,
about half of the requests open a connection of their own.

A peer has one more way to that end, which the shim cannot close: a status line behind its response
while the request is still being written, and the end of the connection in the very moment the CRT
notes the request as written. The check that is missing is in aws-c-http, and `scripts/build-crt.sh`
builds it with that check: one line, kept as a patch. A CRT that is built another way does not have
it.

## TLS {#tls}

TLS 1.2 is the oldest version spoken with an endpoint. The connection to an `https://` proxy takes the
CRT's defaults instead, which go down to TLS 1.0. A handshake that fails is reported 10 to 30 seconds
late, which is s2n's doing and deliberate: see [The C shim](/reference/shim#tls-failure). An
`https://` proxy is verified against the system's trust store, whatever `ca_file` says, and the layer
does not start while `AWS_PROXY_NO_VERIFY_PEER` is set: see [Proxies](/guide/configuration#proxies).

## Distribution {#distribution}

Blood has no registry: a library is a Git repository, fetched as source, and a release is a tag of
it. Blood {{ $facts.blood_version }} fetches this one from GitHub, and on every push a program
outside the workspace does so, and is checked, built and run. Two things remained in 0.6.0: of the
generated clients only the checked-in ones could be named, and the CRT had to be built and installed on
the machine first. [In a project of your own](/guide/your-project#missing) has the details.

Since 0.7.0 the first of the two is answered:
[one command](/guide/your-project#any-service) generates the client of any service into a project of
your own, as a namespace of its package. The clients are not published generated, and that is
decided: see the [roadmap](/project/roadmap#distribution). What the command leaves open is
[listed with it](/guide/your-project#any-service-limits): the script builds the generator on each
run, fetching the generator from GitHub is not proven, and the command has not
been run on Windows.

The second is answered in part. Since 0.7.0 each release carries the CRT
as archives for Linux x86-64 and arm64, macOS arm64 and Windows x86-64, with their `SHA256SUMS` and a
GitHub attestation of where each was built. `scripts/install-crt.sh --prebuilt`
[checks one and installs it](/guide/your-project#crt-archive). What stays open:

- **No archive** for a Linux with musl, for a glibc older than the archive's manifest names, for
  another processor, or for macOS on x86-64. There the CRT is built from source.
- **Windows outside a clone.** The archive of Windows goes into a clone with `--vendor` and nowhere
  else. A program that depends on `aws.crt` from Git does not link there: see [Platform](#platform).
- **The archive is not part of the package.** `blood pkg add` does not fetch it. It is a second step,
  and it has to be run again with the new tag when the project moves to another release.
- **Without `gh`, only the SHA-256 is checked.** The sum says the file is the release's, not who
  built it. The installer then says `BUILD PROVENANCE: NOT CHECKED` in its last line.
- **Proven on a pre-release, on Linux x86-64.** CI builds, packs, installs and links the archives
  on every push, under the version `v0.0.0`. The whole way was rehearsed on the pre-release
  `v0.7.0-rc.1`: the release workflow built and attested the four archives and attached them with
  `SHA256SUMS`, `scripts/install-crt.sh --prebuilt --version v0.7.0-rc.1` installed one on Linux
  x86-64 and a program outside the checkout linked against it, and `gh attestation verify` passed
  for the archives of Linux, macOS and Windows and refused a wrong tag. No install from the archive
  of a release has been run on macOS or on Windows outside CI.
- **Only the Linux archives were checked to be reproducible.** Two builds gave the same bytes. For
  macOS the same is meant and was not checked. The archive of Windows is not reproducible.

## Very large services {#large}

Not a limit for a caller, but worth knowing: Blood bounds the work of one derive, so for the largest
services ({{ $list($facts.coverage.written_out.clients.map((c) => c.title)) }}) the generator writes
the client's implementation out instead of leaving it to the deriver. See
[Generated packages](/reference/generated-packages#written-out).
