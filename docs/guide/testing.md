---
title: Testing your code
description: Stub layers, a fake aws.Call under the real clients, answers that arrive in pieces, bodies that are written in pieces, a virtual clock, fixed randomness, and AWS Emulator.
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

On the branch of 0.7.0, in no release, such a test of an S3 `put_object` or `get_object` sees the
[checksum headers](/guide/s3#checksums) the real `aws.Call.Live` adds: `x-amz-sdk-checksum-algorithm`
and `x-amz-checksum-crc32`, or `x-amz-checksum-mode`. A fake `aws.Call` sees none of them, since it
stands where `aws.Call.Live` would add them. And an answer a fake transport gives with an
`x-amz-checksum-` header is checked against its body.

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

## Code that writes a body piece by piece {#uploads}

Code that [writes a request body as it comes](/guide/streams#uploads), with an `_upload` function
and an `aws.Upload`, is tested with the same fakes too. The snippets of this section are not from
the examples package: they are tests of the runtime itself, in
<SourceLink path="aws/upload_tests.blood" />, where `Upload`, `Call` and `Transport` are written
without their `aws.` and the client is one call into the runtime.

### A fake that only sends

A fake `aws.Call` or `aws.Transport` that gives `send` and nothing else for uploads is sent the body
whole. The upload asks `uploads()` first, which answers no unless a layer says otherwise, keeps what
is written to it, and at `finish` makes one ordinary request with the pieces as its body. So the
fakes above this section work unchanged, and a test asserts the body of the request it was sent.

`Taker(false, ...)` in this test is such a transport, under the real `aws.Call.Live`:

<<< @/.vitepress/excerpts/test-upload-whole.blood

Three things differ from the same upload through `aws.crt`:

- nothing goes out before `finish`, so a `write` cannot fail with an answer of the service;
- the body is there when the request is signed, so the signer hashes it, and no
  `aws.UploadOptions.sha256` is needed for a service that would want one;
- the request goes through `send`, so an `aws.Call.Retry` in the stack retries it like any call.

The checks of the upload itself are the same: a body that is longer or shorter than the length it
said fails, and so does an input that holds a `body`.

### A fake that takes the pieces

To test what your code does when a service refuses an upload half way, or to assert the request
before its body, a fake takes the body the way a transport does. It says that it `uploads`; `begin`
is handed the request without a body and returns a number; `write` is handed each piece, and
returns `false` to say that the exchange is over before its body; `finish` returns the response,
whatever its status; and `close` is called with the number when the upload is closed. This
transport does all of it, and is a signer too, so that a test can read what the signature was told
of the body:

<<< @/.vitepress/excerpts/test-upload-pieces.blood

When `write` returns `false`, the client asks `finish` for the answer and fails the `write` of your
code with the error in it. The same file tests an upload that is refused at its end, one that is
refused after four bytes, and a success that came before the body was whole.

`uploads`, `begin`, `write` and `finish` have bodies in the declarations of `aws.Call` and of
`aws.Transport`, which is why a fake without them compiles. One that gives `begin` gives all four:
`begin` is not called while `uploads` says no.

### In place of the client

There is no counterpart of `aws.Streamed.of` here. An `aws.Upload` is made by `aws.Upload.begin`,
on the `aws.Call` in scope, and by nothing else, so a layer that stands in for the client has no
upload of its own to answer `put_object_upload` with. Test code that writes an upload under the
real client, over a fake `aws.Call`.

## Code that makes a call that goes both ways {#duplex}

For a call that is [sent events while it answers](/guide/streams#duplex) it is the other way
round. A layer that stands in for the client answers with `aws.Duplex.of_events(output, events)`:
a call on no wire, which drops the events it is sent, counts them in `sent()`, and answers with
the output and the events it was given. This is the runtime's own test of it, with the fake above
it:

<<< @/.vitepress/excerpts/test-duplex-fake.blood

The test is in the package `aws` itself, so it writes `Duplex`, `Call` and `Error` where a
program writes `aws.Duplex`, `aws.Call` and `aws.Error`.

The code under test still `needs { aws.Call }`, and `aws.Call.Offline` does: such a call asks it
for nothing.

A fake `aws.Call` that gives `send` alone cannot carry such a call. There is no whole form of it to
fall back on, so the real client over that fake fails as `NoUploads`. To see what goes out, the
events and their signatures, play a transport that takes a body piece by piece and gives `end` and
`answer`, as <SourceLink path="aws/duplex_tests.blood" /> does with its `Talker`.

## Code that presigns {#presign}

On the branch of 0.7.0, in no release, code that makes a [presigned URL](/guide/s3#presigned) calls
`aws.Call.presign`, through a function of `aws.s3.presign` or itself. A fake `aws.Call` that gives
`send` alone, and `aws.Call.Offline`, answer it with the body of the declaration: an `aws.Error` of
the kind `Config` and the code `NoPresigning`. So does the real `aws.Call.Live` over a fake
`aws.Signer` that only signs requests. Neither has to change to compile.

To see a URL in a test, provide the real `aws.Call.Live` with `aws.Signer.SigV4`, static credentials
and `std.sys.Clock.Test`, which makes the date in the URL the start of 1970 and the signature the
same in every run. Nothing reaches the transport, so any fake of it will do. The generator's own
test of the S3 client does that:

<<< @/.vitepress/excerpts/test-presign-s3.blood

A fake `aws.Call` of your own that should answer `presign` gives the operation:
`fn presign(req: aws.Request, expires_s: u64) -> aws.Presigned fails { aws.Error }`.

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
