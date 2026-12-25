---
title: Testing your code
description: Stub layers, a fake aws.Call under the real clients, answers that arrive in pieces, a virtual clock, fixed randomness, and AWS Emulator.
---

# Testing your code

Code that calls AWS through this library is tested by swapping a layer. There is no mocking library
and nothing to patch: a test provides a different layer for a service, and the code under test cannot
tell.

Every snippet on this page is a test that runs with `blood test`, in
<SourceLink path="examples/guide_tests.blood" />.

## Which layer to swap

| Swap | The test sees | Use it for |
|---|---|---|
| A service of your own | Your own calls | Logic that should not know AWS exists |
| `aws.Call` | Each call: operation, encoded body | Code that calls a client directly; error paths; retries |
| `aws.Transport` and `aws.Signer` | The HTTP request: URL, headers, body | What actually goes over the wire |
| Nothing, against AWS Emulator | Real answers | Whether the service accepts what you send |

## A service of your own

The most useful test double is the one the code under test already depends on. Put what your program
needs from AWS behind a small service in its own words, with one layer that calls AWS:

<<< @/../examples/guide.blood#port{blood}

A test provides another layer for it. This one keeps what was posted, and a second service lets the
test read it back:

<<< @/../examples/guide_tests.blood#test-stub{blood}

Two details of that layer come back in every test double:

- **State lives in a `std.sync.Mutex`**, made by a helper function, because the layer may be called
  from several workers.
- **The service the test reads from is `shareable`** for the same reason.

## A fake `aws.Call` {#a-fake-aws-call}

Code that calls a generated client directly can be tested with the real client over a fake `aws.Call`.
The client still encodes the request and decodes the answer, so the test covers your use of it.

`Scripted` gives a list of answers in order and keeps the requests it was sent:

<<< @/../examples/guide_tests.blood#test-fake-call{blood}

An answer is the body the service would send. The API reference of each service shows them, and so do
the tests of the generated clients in <SourceLink path="codegen" />.

### Errors

A fake call can fail with any error, which makes the paths that are hard to reach against AWS easy to
test:

<<< @/../examples/guide_tests.blood#test-error{blood}

### Retries, without waiting

`aws.Call.Retry` sleeps on `std.sys.Clock`. On `std.sys.Clock.Test`, sleeping moves the clock's reading
and returns at once, so a test can assert both that a call was retried and how long it would have
waited:

<<< @/../examples/guide_tests.blood#test-retry{blood}

## The request on the wire

To assert the URL, the headers or the exact body, keep the real `aws.Call.Live` and replace what is
under it: a transport that records what it is sent, and a signer that signs nothing.
`std.sys.Random.Fixed` makes the idempotency token the same on every run:

<<< @/../examples/guide_tests.blood#test-wire{blood}

No C code runs in such a test: `aws.crt` is not in the stack at all.

## Code that reads a stream {#streams}

Code that reads [an answer as it arrives](/guide/streams) is tested with the same fakes.

### Under the real client

A fake `aws.Call` answers whole, as it does for any other call, and the client reads that answer from
memory, piece by piece. The client does not even ask for more: a layer that does not say that it
`streams` is asked for whole answers.

<<< @/../examples/guide_tests.blood#test-stream-call{blood}

For an operation that answers with events, the body is the events as the service frames them.
`aws.eventstream.Message.event(name, content_type, payload)` makes one,
`aws.eventstream.Message.exception` and `.error` the two kinds of error a service ends a stream with,
and `aws.eventstream.encode` writes a message:

<<< @/../examples/guide_tests.blood#test-events-call{blood}

The names of the events are the model's. The `impl aws.EventUnion` in the `types.blood` of a client
lists them for each stream.

### In place of the client

A layer that stands in for the client answers with `aws.Streamed.of(output, aws.Body.of_bytes(bytes))`
or with `aws.Events.of_events(output, events)`: nothing is framed, and nothing was ever on a wire.

Reading such an answer still `needs { aws.Call }`, so the test provides one. `aws.Call.Offline`
reaches nothing: a call that gets as far as it fails as `Offline`, and an answer that is in memory
asks it for nothing.

<<< @/../examples/guide_tests.blood#test-stream-layer{blood}

<<< @/../examples/guide_tests.blood#test-events-layer{blood}

### A response that comes open

To test what your code does with a stream that is slow, a fake `aws.Call` hands its response over
the way a transport does. It says that it `streams`; `send` then answers with `stream` set and no
body, the client asks `read` for each piece, and calls `close` when it is done. A `read` that fails
as `Timeout` is a wait that ran out:

<<< @/../examples/guide_tests.blood#test-open-call{blood}

`streams`, `read` and `close` have bodies in the declaration of `aws.Call`, which is why the fakes
above this one do without them.

## The environment

`std.sys.Env.Test` is an environment a test fills in:

<<< @/../examples/guide_tests.blood#test-env{blood}

## Logs and your own layers

A wrapping layer is tested like anything else: provide it over a fake `aws.Call`, and give it
something that records what it reports. This layer is a `std.Log` and the `Meter` of
[the layer written earlier](/guide/retries-logging#your-own-layer):

<<< @/../examples/guide_tests.blood#test-log{blood}

<<< @/../examples/guide_tests.blood#test-order{blood}

## Against AWS Emulator

A fake only answers what you told it to. [AWS Emulator](https://github.com/aws/aws-emulator) is AWS's
own local emulator: it verifies the signature of every request and enforces a good part of what the
services enforce. `scripts/integration.sh` starts it, points a program at it through the environment,
and stops it:

```sh
scripts/install-aws-emulator.sh    # once, on Debian or Ubuntu
scripts/integration.sh sqs s3      # or no argument for every example
```

What the script sets is all a program of yours needs to reach an emulator you started yourself: a
region, `AWS_ENDPOINT_URL`, `AWS_CA_BUNDLE` for the certificate the emulator publishes, and
`AWS_SHARED_CREDENTIALS_FILE` and `AWS_CONFIG_FILE` for the keys the emulator makes. See
[Scripts](/reference/scripts#integration).

## Practical notes

- `blood test` runs every package, `blood test examples` one.
- A test has no standard output. `dbg(value)` prints a value to standard error, which
  `blood test --show-output` shows.
- `blood test` type-checks only what its tests reach. Run `blood check` too.
- A test can provide several stacks one after the other, each in its own `provide` block.
