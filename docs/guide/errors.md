---
title: Errors
description: aws.Error - its kinds, codes, the constants generated from the model, the members of an error read with error.of, the kind of a wait that fails, and what makes an error retryable.
---

# Errors

Every operation of every service fails with one type, `aws.Error`. It is an ordinary structure:

<<< @/.vitepress/excerpts/error.blood

<!--@include: @/.vitepress/excerpts/error.md-->

`headers` and `body` are new in 0.5.0. In 0.4.0 the structure ended at `retryable`, and nothing of
the error response was kept beside what the other fields say. The kind `Wait` is new in 0.5.0 too:
in 0.4.0 the kinds ended at `Config`, so a `match` on the kind that names every one of them needs
an arm more.

## Matching an error of the service

An error that AWS answered with has the kind `Service` and the service's own code. The generator
writes a constant for each code the model names, in the `error` namespace of the package:

<<< @/../examples/guide.blood#errors-match{blood}

`e.is(code)` is true only for an error of the kind `Service` with that code, so it never matches a
failure of the network that happens to carry the same text.

<<< @/.vitepress/excerpts/error-functions.blood

This is the file the generator writes for EventBridge Scheduler, without four of its six errors:

<<< @/.vitepress/excerpts/generated-errors.blood

In 0.4.0 the file held the constants and nothing else. The enum `Modeled` and the function `of`
are new in 0.5.0: see [the members of an error](#members).

The doc comment of each operation lists the errors its model names, and the page of each
[checked-in client](/services/) shows them. A code that is not in the model, such as `AccessDenied`,
is matched by its text: `e.code == "AccessDenied"`.

## The members of an error {#members}

*New in 0.5.0.* The model gives an error a structure: what the service
sends with it beside its code. `error.of(e)`, in the `error` namespace of each generated package,
tells which error of the model an `aws.Error` is, and gives that structure:

<<< @/../examples/guide.blood#errors-members{blood}

The operation still fails with `aws.Error`, as every operation does. `of` takes that error and
returns a variant of the enum `Modeled` of the package: one variant for each error the model names,
which holds the structure of the error, and `Unknown`.

- **The code decides.** An error of the kind `Service` whose code is one the model names is the
  variant of that code. Any other is `Unknown`: an error the service has and its model does not,
  such as `AccessDeniedException` from DynamoDB, and every failure whose kind is not `Service`,
  whatever its code.
- **A variant is called as the shape is in the model**, and the structure too:
  `aws.dynamodb.error.of(e)` gives `.ConditionalCheckFailedException(failure)`, where `failure` is
  an `aws.dynamodb.ConditionalCheckFailedException`. Where the code of an error is not the name of
  its shape, the variant has the name of the shape: IAM answers `NoSuchEntity`, and the variant is
  `NoSuchEntityException`.
- **The members are read from the error response**, which `aws.Error` keeps in `headers` and
  `body`: from the JSON object of the body in the awsJson protocols, from the children of the
  `Error` element in restXml, awsQuery and ec2Query, from the CBOR map in rpcv2Cbor. In restJson1
  an error is read as an output is, so a member that travels in a header is read too:
  `retry_after_seconds` of Lambda's `TooManyRequestsException` is the `Retry-After` header.
- **Reading never fails.** `of` returns a value, with no `fails`. A body that cannot be read, or
  that is not what the model describes, gives the variant of the code with no member of the body
  set.
- **The message of the structure is the message of the error.** A service may spell the member
  another way than its model does, `message` for `Message`. A text member of the body that the
  model calls `message` or `errorMessage`, in any case, takes `e.message` when it was not read.
- **An error that ends a stream of events has its members too.** Its `body` is the payload of the
  message that carried it. See [below](#in-a-stream).

What is not read is said under [Limits](/project/limits#errors-left): a member that travels in a
header of an awsJson or rpcv2Cbor error stays unset, and a body of more than 1 MiB is not kept.

Match `Modeled` with an arm for `_`: AWS adds errors to its models over time, and a client generated
from a newer model has more variants.

## Kinds

The kind says which stage failed, and so who has to act:

<<< @/../examples/guide.blood#errors-kind{blood}

| Kind | Meaning |
|---|---|
| `Service` | AWS answered, with a status that is not 2xx. `code`, `message`, `status` and `request_id` are the service's |
| `Transport` | No answer: the connection could not be opened, broke, or ran out of time. Also an answer whose body does not have [the checksum it states](/guide/s3#checksums): `ChecksumMismatch` |
| `Credentials` | No credentials were found, or they could not be resolved in time; or a service that takes a bearer token was given none. <Badge type="warning" text="coming in 0.6.0" /> Also credentials that cannot be written into a header: `InvalidCredentials` |
| `Signing` | The request could not be signed |
| `Serialization` | A request could not be written, or an answer was not what the model describes |
| `Config` | The client is not set up, or cannot make this call: no region, an endpoint that is not a URL, [no endpoint for the call](/guide/endpoints#errors), a task that calls after [its layer has ended](/guide/pagination-concurrency#tasks-and-layers) |
| `Wait` | A [waiter](/guide/pagination-concurrency#waiters) ended without what was waited for. An answer said it will not come (`WaiterFailed`), or the time ran out (`WaiterTimeout`). New in 0.5.0 |

### Codes made on this side

An error whose kind is not `Service` was made by the runtime or the binding. These are all of them,
read from the sources when this site is built:

<!--@include: @/.vitepress/excerpts/error-codes.md-->

<Badge type="warning" text="coming in 0.6.0" /> The table is read from the `main` branch. These codes are not in v0.5.0: `ConcurrentWrite`,
`EndpointDiscoveryRequired`, `InvalidBucketRegion`, `InvalidCredentials`,
`InvalidEndpointDiscovery`, `InvalidRegionalEndpoints`, `NoS3ExpressSession`, `NoSessionSigning`,
`NoSigV4A` and `S3ExpressSessionFailed`. And these are made in more places than in v0.5.0:
`InvalidEndpoint`, `InvalidRegion`, `InvalidRequest`, `NoToken` and `UnsupportedAuth`.

Some of them, in more words:

- `ChecksumMismatch`: the body of an answer does not have the checksum the answer states. The
  message names the algorithm, the checksum that was found and the one that was stated. `status` is
  that of the answer, 200 for one, when the answer came whole, and `request_id` is the answer's.
- `NoPresigning`: the `aws.Call` or the `aws.Signer` in scope [presigns nothing](/guide/s3#presigned).
- `InvalidRequest`, from `aws.Call.presign`: the request is marked as one whose body comes
  afterwards or as one of HTTP/2, and such a request is not presigned.
- `InvalidChecksumSetting`: `AWS_REQUEST_CHECKSUM_CALCULATION` or `AWS_RESPONSE_CHECKSUM_VALIDATION`
  holds a word that is neither `when_supported` nor `when_required`. `aws.Config.from_env()` fails
  with it, and the message names the variable.
- `InvalidEndpoint`: the `address` of an `aws.Request` is not `https://` and a host name. See
  [Endpoint discovery](/guide/endpoints#discovery). <Badge type="warning" text="coming in 0.6.0" /> Also an `address` on a call whose operation
  has no discovered endpoint: no other call is sent anywhere but where its rules say.
- `NoSigV4A`: <Badge type="warning" text="coming in 0.6.0" /> the endpoint of the call takes Signature Version 4A alone, and the signer in the
  stack signs Signature Version 4 alone, as `aws.Signer.SigV4` does. The layers of `aws.crt` sign
  both. See [How an endpoint is signed](/guide/endpoints#sigv4a).
- `NoS3ExpressSession`: <Badge type="warning" text="coming in 0.6.0" /> the call goes to a directory bucket, whose calls are signed with a
  session, and no `aws.Call.S3Express` is in the stack. The message names the layer and the setting
  that turns sessions off. Also a request that carries the session of another bucket.
- `S3ExpressSessionFailed`: <Badge type="warning" text="coming in 0.6.0" /> the answer to `CreateSession` holds no credentials, or credentials
  with a control character in them. A `CreateSession` that S3 refuses fails the call with S3's own
  error instead. See [Directory buckets](/guide/s3#directory-buckets).
- `NoSessionSigning`: <Badge type="warning" text="coming in 0.6.0" /> a signer of your own that does not implement `sign_s3express` was asked to
  sign for a directory bucket.
- `InvalidCredentials`: <Badge type="warning" text="coming in 0.6.0" /> the access key id or the session token holds a control character, a
  line break for one. Both are written into headers as they are, so nothing is signed with them.
  The message names the member and not what it holds. Made by the signer written in Blood.
- `ConcurrentWrite`: <Badge type="warning" text="coming in 0.6.0" /> a `write`, a `finish` or an `end` came for an upload while another task was
  writing a piece of it, and the upload ends with a checksum of its pieces in order. The upload
  goes on undisturbed. See [A checksum behind a streamed upload](/guide/s3#trailer-checksums).
- `InvalidRequest`, from an upload: <Badge type="warning" text="coming in 0.6.0" /> the upload names a checksum algorithm, or goes to an
  operation that requires a checksum, and no trailer can carry the checksum: the call goes over
  plain HTTP, or its options give a SHA-256, or it carries a token in place of a signature. Nothing
  is sent. The message says to state the checksum in the input or to send the body whole.
- `InvalidRegionalEndpoints`: <Badge type="warning" text="coming in 0.6.0" /> `AWS_S3_US_EAST_1_REGIONAL_ENDPOINT` or
  `AWS_STS_REGIONAL_ENDPOINTS` holds a word that is neither `regional` nor `legacy`.
  `aws.Config.from_env()` fails with it, and the message names the variable.
- `InvalidRegion`: <Badge type="warning" text="coming in 0.6.0" /> also `AWS_SIGV4A_SIGNING_REGION_SET` or `sigv4a_signing_region_set` that is
  not `*` or region names with commas between them, and a `source_region` of a
  [copy from another region](/guide/calling-services#presigned-copies) that is not a region name.
- `NoToken`: <Badge type="warning" text="coming in 0.6.0" /> also what `aws.crt.Live` answers as an `aws.TokenProvider` when the IAM Identity
  Center session of the profile has no token that holds: the message says to run `aws sso login`.
  See [A token that is asked for](/guide/credentials#token-provider).
- `NoCredentials`: <Badge type="warning" text="coming in 0.6.0" /> also a profile whose IAM Identity Center or `aws login` session gives no
  credentials. See [what you see when a session has ended](/guide/credentials#sso).
- `UnsupportedAuth`: <Badge type="warning" text="coming in 0.6.0" /> no longer what a Multi-Region Access Point or a directory bucket fails
  with. It is a way of signing this client does not know, a stream of events or a presigned URL
  for an endpoint that is not signed with `sigv4`, and a copy from another region whose endpoint
  is not signed with `sigv4`.
- `NoEndpointDiscovery` and `EndpointDiscoveryFailed`: see
  [Where a call goes](/guide/endpoints#errors).
- `EndpointDiscoveryRequired`: <Badge type="warning" text="coming in 0.6.0" /> the operation goes to a discovered endpoint and nowhere
  else, and `aws.Config.endpoint_discovery` is `.Disabled`. Nothing is sent. The constant is
  `aws.DISCOVERY_REQUIRED`. See [Endpoint discovery](/guide/endpoints#discovery-settings).
- `InvalidEndpointDiscovery`: <Badge type="warning" text="coming in 0.6.0" /> `AWS_ENDPOINT_DISCOVERY_ENABLED` holds a word that is not
  `true`, `false` or `auto`. `aws.Config.from_env()` fails with it, and the message names the
  variable.
- `InvalidBucketRegion`: <Badge type="warning" text="coming in 0.6.0" /> a request carries a region for its bucket (`Request.bucket_region`)
  and is not a call of Amazon S3 to that same bucket by its name, or the settings have an
  `endpoint_url`. Nothing is sent. Only `aws.Call.S3Redirect` makes such a request, so a program
  sees this where that layer and `aws.Call.Live` were given different settings. The constant is
  `aws.BUCKET_REGION_REFUSED`. See [A bucket in another region](/guide/s3#region-redirect).

<Badge type="warning" text="coming in 0.6.0" /> The [transfer manager](/guide/s3#transfer-manager), `aws.s3transfer`, makes codes of its own,
which the table above does not list: it is another package. `InvalidOptions`, `InvalidRequest`,
`NotARegularFile` and `ObjectTooLarge` are `Config` errors, made before anything is sent or, for
the last, once the length is known. `IncompleteBody` and `TooManyParts` are `Serialization`
errors for a body that cannot be sent as it turned out to be, and so are `NoUploadId`, `NoETag`
and `NoContentLength` for an answer of S3 that lacks what the transfer needs. `FileError`,
`Cancelled`, `PartsLost`, `RangeMismatch` and `ChecksumMismatch` are `Transport` errors.
[The errors of a transfer](/guide/s3#transfer-errors) says when each is made.

## How a service's answer becomes an error

`aws.Call.Live` fails a call whose status is not 2xx, and reads the error out of the response the way
the service's protocol writes it:

- **JSON protocols** (awsJson, restJson1): the code is the `x-amzn-errortype` header, or else the
  `__type` or `code` of the body, without its namespace: `com.amazonaws.sqs#QueueDoesNotExist` is
  `QueueDoesNotExist`. The message is the body's `message`, `Message` or `errorMessage`.
- **XML protocols** (restXml, awsQuery, ec2Query): the `Code` and `Message` of the `Error` element.
- **rpcv2Cbor**: the `__type` of the CBOR body, without its namespace, and its `message`. The header
  and the `code` member that name an error in the JSON protocols are not read here.
- **A response with no body to read**, as the answer to a `HEAD` request is: a code that names the
  status. 404 is `NotFound`, 403 is `Forbidden`, 412 is `PreconditionFailed`.

The request id is the `x-amzn-requestid` or `x-amz-request-id` header, or the `RequestId` of an XML
error document. Quote it when you ask AWS about a failed call.

## Retryable errors

`retryable` says whether sending the same request again can succeed. It is `true` for:

- throttling: status 429, and the codes services use for it, such as `ThrottlingException`,
  `TooManyRequestsException`, `ProvisionedThroughputExceededException`, `RequestLimitExceeded` and
  `SlowDown`;
- failures of the service itself: status 500, 502, 503 and 504, and codes such as `InternalFailure`,
  `ServiceUnavailable` and `RequestTimeout`;
- failures of the transport: `Timeout` and `ConnectionError`. A call that was ended from outside, by
  a `with_timeout` around it or by the cancellation of its task, fails as `Cancelled`, which is not
  retryable. Neither is one that was made when its scope was cancelled already, and was not sent.

Since 0.5.0 it is also `true` for an error the model of the service marks as one another try can
get past (`smithy.api#retryable`), whatever its status: see
[What a model marks retryable](/guide/retries-logging#model-marks).

`ChecksumMismatch` is retryable when the answer came whole. `aws.Call.Live` checks such an answer
before it hands it over, beneath the retry layers, so they send the call again. For an answer that
is [read as it arrives](#in-a-stream) the same code is not retryable: the bytes were handed over
before the end could be checked.

Nothing is retried unless a retry layer is in the stack: [`aws.Call.Retry`](/guide/retries-logging),
or one of the [two SDK retry layers](/guide/retries-logging#sdk-strategies). All three go by this
field, and also read it in
[an error S3 sends after answering 200](/guide/retries-logging#late-errors).

## An error in the middle of an answer {#in-a-stream}

An answer that is [read as it arrives](/guide/streams) can fail after its call has returned. The
failure is then that of the read, `next()` or `read()`, and it is an `aws.Error` like any other:

- A service that ends a stream of events with an error fails the `next()` that meets it, with
  `kind: .Service` and the code of the error. `status` is `0`, because the response began as a
  success, and `request_id` is that of the response. Its
  `body` is the payload of the message that carried the error, and
  [`error.of`](#members) reads the members of the error from it.
- A connection that breaks inside a body fails the read as `ConnectionError`, and a wait for more
  that runs out as `Timeout`, after which [the read can be asked again](/guide/streams#waiting).
  Both carry the `request_id` of the response, and no status.
- An event that cannot be read fails as `MalformedEvent`, a `Serialization` error.
- A body whose answer stated a checksum fails at its end as `ChecksumMismatch`, a `Transport`
  error with `retryable: false`, when the bytes that were handed over do not have it.
  The `next()` that would have answered `.None` fails, and fails again each time it is asked.
  [Streams](/guide/streams#checked) says what that means for a reader.

`retryable` says whether making the call again can succeed, as for any error. An error the service
sends in a stream comes without a status, so the client goes by the one the model gives that error:
Bedrock's `internalServerException`, a 500 in the model, is as retryable in a stream as it is in the
answer of a call. An error the model marks as retryable is
retryable in a stream whatever that status is: the union of the events says so in
`error_retryable`. `aws.Call.Retry` does not make the call again: it sends one again only until its
response has begun.

## Your own failures

Because `aws.Error` is a structure, your code can fail with one in the same channel:

<<< @/../examples/guide.blood#errors-own{blood}

## At the end of `main`

`describe()` gives one line for a log or for the last `catch` of a program. A program started without
a region prints:

```text
config error NoRegion: set AWS_REGION or AWS_DEFAULT_REGION
```

A service error also has its status and request id in that line.

## Testing how your code handles an error

A fake `aws.Call` can answer with any error, so the paths that are hard to reach against AWS are easy
to test:

<<< @/../examples/guide_tests.blood#test-error{blood}

[Testing your code](/guide/testing) shows the `Scripted` layer this uses.

A fake gives an error its members by giving it the body of
the answer. An error made from a code alone is its variant all the same, with no member set but
the message:

<<< @/../examples/guide_tests.blood#test-error-members{blood}

## What is not there

Each operation's model lists the errors it can answer with. A function's `fails` does not: it says
`aws.Error` whatever the function calls, and nothing in a signature says which errors one operation
has. The doc comment of the operation lists them.

`error.of` gives [the members of an error](#members) for the errors of the whole service, and not
for those of one operation. [Limits](/project/limits#errors) says why, and what is left.
