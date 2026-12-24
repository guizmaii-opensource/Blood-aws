---
title: Idempotency tokens
description: How the client fills in a token the caller leaves unset, why every try carries the same one, and how to test it.
---

# Idempotency tokens

Many operations that create something take a token, often called `ClientToken`, by which the service
tells the retry of a call from a second call. Without one, a request that is sent again after a lost
answer may create a second resource. Some services insist on a token.

The client fills it in.

## Left unset

A request that does not set its token is sent with a fresh one:

<<< @/../examples/guide.blood#token-unset{blood}

The token is a version 4 UUID. This is the request that function sends, with randomness fixed so that
the test sees the same token on every run:

<<< @/../examples/guide_tests.blood#test-wire{blood}

## Set by you

A token of your own is sent as it is. Use one when the same logical action may be attempted by more
than one call, for example by two runs of a job:

<<< @/../examples/guide.blood#token-own{blood}

## One token for every try

A token is only useful if every try of a call carries the same one. So it is not made where a request
is retried, nor where it is encoded:

- `aws.Call` has a second operation, `token`. A client asks for it once for a call, before `send`.
- `aws.Call.Live` answers with a version 4 UUID made from `std.sys.Random`.
- [`aws.Call.Retry`](/guide/retries-logging) sends the request it was given again, token included.

<<< @/.vitepress/excerpts/call.blood

## How a client knows which member it is

The model marks the member, and the generator passes the mark on.

In a service whose requests are one document, one form or one CBOR map (awsJson, awsQuery, ec2Query,
rpcv2Cbor), the operation names the member's key, and the client adds the member when the input does
not have it:

<<< @/.vitepress/excerpts/generated-token-json.blood

In a REST service the member says so itself, wherever it travels: in the body, the query, a header or
the path.

<<< @/.vitepress/excerpts/generated-token-rest.blood

The page of each [checked-in client](/services/) says which operations have a token and which member
it is.

## In tests

A test that looks at requests wants the same token every time. There are two ways:

- Provide `std.sys.Random.Fixed` under the real `aws.Call.Live`, as the test above does.
- Provide a fake `aws.Call` that answers `token` itself. The `Scripted` layer of
  [Testing your code](/guide/testing#a-fake-aws-call) answers `"token-1"`.

## Why it is built this way

The client's encoding of a REST request is a trait method, and in Blood a trait method cannot ask a
service for anything, a random number included. So the encoding notes that a token is wanted, and the
client encodes the input a second time with the token `aws.Call` gave it. [Research](/research#idempotency-tokens)
tells how the gap was found: AWS Emulator refuses to create a schedule group without a token, as the
service does.
