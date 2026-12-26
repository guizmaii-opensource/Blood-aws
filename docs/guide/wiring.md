---
title: Wiring a program
description: What each layer of a provide block does, what it needs, and the order to write them in.
---

# Wiring a program

A program that calls AWS provides a stack of layers once, in `main`. Everything else in the program
says which services it needs and never how they are made.

<<< @/../examples/guide.blood#wiring-main{blood}

## The stack

Written innermost first. Each layer may use what the layers before it provide.

| Layer | Provides | Needs | What it does |
|---|---|---|---|
| `aws.crt.Native` | `aws.crt.Native` | | The C functions of the shim. It must stand next to a layer of `aws.crt` |
| `aws.crt.Live(options)` | `aws.Transport`, `aws.Signer`, `aws.CredentialsProvider` | `Native`, `std.sys.Clock`, `std.sys.Poll` | HTTP over TLS, Signature Version 4 and the default credential chain, all from the AWS Common Runtime |
| `aws.Call.Live(config)` | `aws.Call` | `aws.Signer`, `aws.Transport`, `std.sys.Random` | Sends one call: works out the URL, adds `host` and `user-agent`, signs, sends, and turns an error response into an `aws.Error` |
| `aws.Call.Retry(policy)` | `aws.Call` | `aws.Call`, `std.sys.Clock` | Sends a failed call again when its error says a retry can succeed |
| `aws.Call.Logged` | `aws.Call` | `aws.Call`, `std.Log`, `std.sys.Clock` | Logs every call: service, operation, status, duration |
| `aws.Call.Bearer(signing_name, token)` | `aws.Call` | `aws.Call` | Gives the calls of one service their [bearer token](/guide/credentials#bearer) |
| `aws.s3.S3.Live`, `aws.sqs.Sqs.Live`, ... | the client | `aws.Call` | Encodes each operation for the service's protocol and decodes the answer. Written by `@derive(aws.Client)` |

`aws.Call.Retry.Standard(strategy)` and
`aws.Call.Retry.Adaptive(strategy)`, new in 0.5.0, can stand where `aws.Call.Retry(policy)` does. They need
`std.sys.Random` as well: [The retry strategies of the SDKs](/guide/retries-logging#sdk-strategies).

There is one more layer, new in 0.5.0, for the two Amazon Timestream
services and no other:

| Layer | Provides | Needs | What it does |
|---|---|---|---|
| `aws.Call.Discovery(config)` | `aws.Call` | `aws.Call`, `aws.Signer`, `std.sys.Clock` | Asks the service's `DescribeEndpoints` where an operation with a discovered endpoint goes, keeps the address, and sends the call there. Every other call passes untouched |

It stands directly after `aws.Call.Live(config)`, with the same `config`, and before a retry layer.
Without it `aws.Call.Live` refuses such an operation before anything is sent:
[Endpoint discovery](/guide/endpoints#discovery). `aws.Call.Live` keeps the
endpoint rule sets it has parsed for as long as it is provided:
[What it costs](/guide/endpoints#cost).

Since 0.6.0 the same layer also serves the 46 operations of Amazon DynamoDB that can
go to a discovered address, where `aws.Config.endpoint_discovery` is `.Enabled`. It is `.Auto`
unless a program or `AWS_ENDPOINT_DISCOVERY_ENABLED` says otherwise, and those calls then pass
untouched: [Where a model allows it](/guide/endpoints#discovery-settings).

Four more are new in 0.6.0:

| Layer | Provides | Needs | What it does |
|---|---|---|---|
| `aws.Call.S3Express(config)` | `aws.Call` | `aws.Call`, `aws.Signer`, `std.sys.Clock` | Asks `CreateSession` for the session a call to a [directory bucket](/guide/s3#directory-buckets) is signed with, keeps it for the bucket and the caller, and renews it. Every other call passes untouched |
| `aws.Call.S3Redirect(config)` | `aws.Call` | `aws.Call` | Sends a call that Amazon S3 refuses because its bucket is in another region once more, to that region and signed for it, when the region is one of the partition of the settings, and remembers the region for the bucket once Amazon S3 has answered there: [A bucket in another region](/guide/s3#region-redirect). Every other call passes untouched. Without it nothing is followed |
| `aws.Call.Bearer.WithProvider(signing_name)` | `aws.Call` | `aws.Call`, `aws.TokenProvider` | Gives the calls of one service a bearer token it asks for at each call: [A token that is asked for](/guide/credentials#token-provider) |
| `aws.TokenProvider.Static(token)` | `aws.TokenProvider` | | A token that does not change, for a test |

`aws.crt.Live` provides `aws.TokenProvider` there as well as the three services of the table above:
the token of the IAM Identity Center session of the profile.

`aws.Call.S3Express(config)` stands where `aws.Call.Discovery(config)` does: after
`aws.Call.Live(config)`, with the same `config`, and before a retry layer, so that a try that
finds its session refused is made again with a new one. A stack that needs both has both there, in
either order: each passes on the calls that are not its own. `aws.Call.S3Redirect(config)` stands
after `aws.Call.Live(config)` too, with the same `config`. Put a retry layer in the stack with it:
when the `HeadBucket` that looks for the region fails with a retryable error, the call fails with
that error, and the layer does not send it again itself. A retry layer provided after
`aws.Call.S3Redirect` tries the whole call again, the lookup included, and a try after the first
finds the region remembered. A retry layer between `aws.Call.Live` and `aws.Call.S3Redirect`
retries each request the layer sends by itself, the `HeadBucket` too. Either place works. `aws.Call.Bearer.WithProvider` stands
where `aws.Call.Bearer` does: after `aws.Call.Live`, and after what provides `aws.TokenProvider`.

```blood
provide {
    ...,
    aws.Call.Live(config),
    aws.Call.S3Express(config),
    aws.Call.Retry(aws.RetryPolicy {}),
    aws.s3.S3.Live,
} { ... }
```

`std.sys.Host`, which `main` needs, brings the clock, the poller, the random numbers, the environment
and standard output that these layers use.

### `aws.crt.Native` and `aws.crt.Live`

<<< @/.vitepress/excerpts/crt-layers.blood

`aws.crt.Live` starts one CRT for the block: its event loops, a DNS cache, a TLS context, pools of
connections for each endpoint and the default credential provider chain. It closes it when the block
ends. Its `Options` are these:

<!--@include: @/.vitepress/excerpts/crt-options.md-->

`aws.crt.Options.from_env()` is the defaults, with the bundle that `AWS_CA_BUNDLE` names as the trust
store when that variable is set.

These two layers can only be provided from the `main`, or a test, of a package that depends on
`aws.crt` with `allow_ffi: true`. Blood does not let a library hide C code from the program that links
it.

### `aws.Call.Live`

<<< @/.vitepress/excerpts/call-live.blood

Every client of every service calls through this one service, which is why there is one connection
pool, one set of credentials and one retry policy however many clients a program provides.

`config` says which region to call. From there the endpoint rule set of each service decides where a
call goes and what it is signed for: [Where a call goes](/guide/endpoints).
[Configuration](/guide/configuration) covers the structure itself.

### Wrapping layers

`aws.Call.Retry` and `aws.Call.Logged` provide `aws.Call` and need `aws.Call`: each wraps whatever was
provided before it. They are optional, and [you can write your own](/guide/retries-logging).

`aws.Call` has one more operation, `presign`, new in 0.5.0, which gives
a request as a [presigned URL](/guide/s3#presigned) and sends nothing. `aws.Call.Live` gives it:
it resolves the endpoint and asks `aws.Signer.presign`. The two wrapping layers pass it on
untouched, so a presigned request is neither retried nor logged. In the declaration of `aws.Call`
it has a body that fails as `NoPresigning`, which is what a layer without it answers.

### The clients

A client layer needs `aws.Call` and nothing else, so it goes after it. Provide one for each service the
program calls. They are independent of each other: a program with twenty clients still has one
`aws.Call`.

## Order

Two rules cover it.

**A layer goes after what it needs.** `aws.Call.Live` after `aws.crt.Live`, a client after
`aws.Call.Live`.

**Among wrapping layers, the one written last is outermost**: it sees a call first. Here each try is
logged, because `Retry` is outside `Logged` and calls it once for every try:

<<< @/../examples/guide.blood#wiring-logged{blood}

Written the other way round, `aws.Call.Retry(...)` before `aws.Call.Logged`, the log has one line for
the whole call, however many tries it took. Both orders are tested:

<<< @/../examples/guide_tests.blood#test-order{blood}

The rule holds for layers written as bare names too, such as `aws.Call.Logged` and a `Metered` of your
own. Blood 0.0.19, which `v0.1.0` of this library was written against, stacked two of those in an order
of its own, whichever was written first.

## Variations

### Your own keys, another endpoint

`aws.crt.Live` reads credentials from the default chain. To give the program its keys yourself, provide
`aws.CredentialsProvider` and use `aws.crt.Live.WithProvider`, which takes credentials from the layer
before it:

<<< @/../examples/guide.blood#wiring-static{blood}

See [Credentials](/guide/credentials).

### Calls in parallel

`std.tasks.for_n_bounded` and `fork` run on `std.tasks.Tasks`, which `std.sys.Host` does not bring. A
program that makes calls in parallel provides a pool of threads:

<<< @/../examples/guide.blood#wiring-parallel{blood}

See [Pagination and parallel calls](/guide/pagination-concurrency).

### No C at all

`aws.Signer.SigV4` signs in pure Blood, from whatever provides `aws.CredentialsProvider`. With a
transport of your own it makes a stack with no `aws.crt` in it, which is how the runtime's own tests
run. [Testing your code](/guide/testing) shows the layers to swap.

<<< @/.vitepress/excerpts/transport.blood

Since 0.6.0 there is Signature Version 4A, which `aws.Signer.SigV4` does not sign: a call to one of the few
[endpoints that take nothing else](/guide/endpoints#sigv4a) fails as `NoSigV4A` in a stack without
`aws.crt`. `aws.Signer.SigV4` does sign for a directory bucket.

`presign`, `account_id` and `key_id` of `aws.Signer` are new in 0.5.0. Each has a body, so a signer
of your own that only signs requests compiles unchanged: `presign` fails as `NoPresigning`, and
`account_id` and `key_id` answer the empty text, which keeps its calls on the regional endpoints. `aws.Signer.SigV4`, `aws.crt.Live` and `aws.crt.Live.WithProvider` give it, and all three
sign a [presigned URL](/guide/s3#presigned) in Blood, with `aws.sigv4.presign`.

## What happens in one call

1. Your code calls `aws.sqs.Sqs.send_message(request)`.
2. `aws.sqs.Sqs.Live` encodes the request for the service's protocol and hands an `aws.Request` to
   `aws.Call.send`.
3. The wrapping layers see it, outermost first.
4. `aws.Call.Live` works out the URL and how the endpoint is signed, adds `host` and `user-agent`, and asks `aws.Signer` to sign,
   unless the service takes a [bearer token](/guide/credentials#bearer) or the model leaves the
   operation [unsigned](/guide/credentials#unsigned).
5. `aws.Transport` sends it. With `aws.crt.Live`, signing is one call into the CRT, and sending
   starts the request there and [waits for its end](/reference/shim#waiting) with `std.sys.Poll`.
6. A 2xx answer goes back up and the client decodes it into the response structure. Anything else
   becomes an [`aws.Error`](/guide/errors).

[Architecture](/project/architecture) has the same path with the code behind each step.
