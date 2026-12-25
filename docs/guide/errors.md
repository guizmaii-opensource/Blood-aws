---
title: Errors
description: aws.Error - its kinds, codes, the constants generated from the model, the members of an error read with error.of on the branch of 0.5.0, the kind of a wait that fails on the branch of 0.6.0, and what makes an error retryable.
---

# Errors

Every operation of every service fails with one type, `aws.Error`. It is an ordinary structure:

<<< @/.vitepress/excerpts/error.blood

<!--@include: @/.vitepress/excerpts/error.md-->

`headers` and `body` are on the branch of 0.5.0, in no release. In 0.4.0 the structure ends at
`retryable`, and nothing of the error response is kept beside what the other fields say. The kind
`Wait` is on the branch of 0.6.0, in no release: in 0.4.0 the kinds end at `Config`.

## Matching an error of the service

An error that AWS answered with has the kind `Service` and the service's own code. The generator
writes a constant for each code the model names, in the `error` namespace of the package:

<<< @/../examples/guide.blood#errors-match{blood}

`e.is(code)` is true only for an error of the kind `Service` with that code, so it never matches a
failure of the network that happens to carry the same text.

<<< @/.vitepress/excerpts/error-functions.blood

This is the file the generator writes for EventBridge Scheduler, without four of its six errors:

<<< @/.vitepress/excerpts/generated-errors.blood

In 0.4.0 the file holds the constants and nothing else. The enum `Modeled` and the function `of`
are on the branch of 0.5.0, in no release: see [the members of an error](#members).

The doc comment of each operation lists the errors its model names, and the page of each
[checked-in client](/services/) shows them. A code that is not in the model, such as `AccessDenied`,
is matched by its text: `e.code == "AccessDenied"`.

## The members of an error {#members}

*On the branch of 0.5.0, in no release.* The model gives an error a structure: what the service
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
| `Transport` | No answer: the connection could not be opened, broke, or ran out of time. On the branch of 0.7.0, in no release, also an answer whose body does not have [the checksum it states](/guide/s3#checksums): `ChecksumMismatch` |
| `Credentials` | No credentials were found, or they could not be resolved in time; or a service that takes a bearer token was given none |
| `Signing` | The request could not be signed |
| `Serialization` | A request could not be written, or an answer was not what the model describes |
| `Config` | The client is not set up, or cannot make this call: no region, an endpoint that is not a URL, [no endpoint for the call](/guide/endpoints#errors), a task that calls after [its layer has ended](/guide/pagination-concurrency#tasks-and-layers) |
| `Wait` | On the branch of 0.6.0, in no release: a [waiter](/guide/pagination-concurrency#waiters) ended without what was waited for. An answer said it will not come (`WaiterFailed`), or the time ran out (`WaiterTimeout`). 0.4.0 has no such kind |

### Codes made on this side

An error whose kind is not `Service` was made by the runtime or the binding. These are all of them,
read from the sources when this site is built:

<!--@include: @/.vitepress/excerpts/error-codes.md-->

The three codes made in `aws/waiter.blood` are on the branch of 0.6.0, in no release. Two are on
the branch of 0.7.0, in no release:

- `ChecksumMismatch`: the body of an answer does not have the checksum the answer states. The
  message names the algorithm, the checksum that was found and the one that was stated. `status` is
  that of the answer, 200 for one, when the answer came whole, and `request_id` is the answer's.
- `NoPresigning`: the `aws.Call` or the `aws.Signer` in scope [presigns nothing](/guide/s3#presigned).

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

On the branch of 0.6.0, in no release, it is also `true` for an error the model of the service
marks as one another try can get past (`smithy.api#retryable`), whatever its status: see
[What a model marks retryable](/guide/retries-logging#model-marks).

On the branch of 0.7.0, in no release, `ChecksumMismatch` is marked retryable too, and no retry
layer sends the call again for it: the body is checked after the layers have passed the answer on.
A caller that wants another try makes the call again.

Nothing is retried unless [`aws.Call.Retry`](/guide/retries-logging) is in the stack. It reads this
field and nothing else. On the branch of 0.6.0, in no release, there are
[two more retry layers](/guide/retries-logging#sdk-strategies), which go by the same field, and
all three also read it in [an error S3 sends after answering 200](/guide/retries-logging#late-errors).

## An error in the middle of an answer {#in-a-stream}

An answer that is [read as it arrives](/guide/streams) can fail after its call has returned. The
failure is then that of the read, `next()` or `read()`, and it is an `aws.Error` like any other:

- A service that ends a stream of events with an error fails the `next()` that meets it, with
  `kind: .Service` and the code of the error. `status` is `0`, because the response began as a
  success, and `request_id` is that of the response. On the branch of 0.5.0, in no release, its
  `body` is the payload of the message that carried the error, and
  [`error.of`](#members) reads the members of the error from it.
- A connection that breaks inside a body fails the read as `ConnectionError`, and a wait for more
  that runs out as `Timeout`, after which [the read can be asked again](/guide/streams#waiting).
  Both carry the `request_id` of the response, and no status.
- An event that cannot be read fails as `MalformedEvent`, a `Serialization` error.
- On the branch of 0.7.0, in no release, a body whose answer stated a checksum fails at its end as
  `ChecksumMismatch`, a `Transport` error, when the bytes that were handed over do not have it.
  The `next()` that would have answered `.None` fails, and fails again each time it is asked.
  [Streams](/guide/streams#checked) says what that means for a reader.

`retryable` says whether making the call again can succeed, as for any error. An error the service
sends in a stream comes without a status, so the client goes by the one the model gives that error:
Bedrock's `internalServerException`, a 500 in the model, is as retryable in a stream as it is in the
answer of a call. On the branch of 0.6.0, in no release, an error the model marks as retryable is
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

On the branch of 0.5.0, in no release, a fake gives an error its members by giving it the body of
the answer. An error made from a code alone is its variant all the same, with no member set but
the message:

<<< @/../examples/guide_tests.blood#test-error-members{blood}

## What is not there

Each operation's model lists the errors it can answer with. A function's `fails` does not: it says
`aws.Error` whatever the function calls, and nothing in a signature says which errors one operation
has. The doc comment of the operation lists them.

In 0.4.0 the errors of a model are codes to match and nothing more: there is no `error.of`, and what
a service sends beside the code and the message is not kept. On the branch of 0.5.0, in no release,
`error.of` gives [the members of an error](#members), for the errors of the whole service and not
for those of one operation. [Limits](/project/limits#errors) says why, and what is left.
