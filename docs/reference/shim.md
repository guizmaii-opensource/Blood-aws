---
title: The C shim
description: The one C file between Blood and the AWS Common Runtime - its functions, its conventions, its limits, and how it is checked.
---

# The C shim

The only C in the project that is not AWS's is one file, <SourceLink path="aws/crt/shim.c" />:
{{ $n($facts.lines.shim) }} lines, {{ $facts.native_functions }} functions. It is a small blocking
facade over the AWS Common Runtime (CRT) for the Blood package `aws.crt`.

## Why a shim

The CRT is asynchronous and driven by callbacks: aws-c-http runs requests on event-loop threads, and
aws-c-auth resolves credentials and signs on them too. Blood's FFI is at its best with plain calls that
take slices and return integers or opaque handles.

So every entry point of the shim starts the CRT operation, waits for its callback on a condition
variable, with a deadline, and hands back a result the caller copies out. No CRT type, no callback and
no pointer arithmetic crosses into Blood.

## The functions

Blood binds the shim's symbols in one `extern service`, <SourceLink path="aws/crt/crt.blood" />:

<<< @/.vitepress/excerpts/crt-native.blood

| Function | What it does |
|---|---|
| `runtime_new`, `runtime_free` | Start and stop one CRT: event loops, DNS cache, TLS context, connection pools, the default credential chain |
| `http_send` | Send one request and wait for the whole response, or for the deadline |
| `sign` | Sign one request with Signature Version 4, with the default chain's credentials or with the ones it is given |
| `credentials_get` | Resolve credentials from the default chain |
| `result_status`, `result_headers_len`, `result_body_len`, `result_copy_headers`, `result_copy_body`, `result_free` | Read a result out, and release it |
| `error_text` | The text of an error code |

The package's manifest says which symbols may be bound, which C file is compiled, what is linked, and
where the libraries are looked for:

<<< @/.vitepress/excerpts/crt-package.blood

## Conventions

- A pointer and a length are a byte slice. Slices are never NUL-terminated and may be empty.
- A list of headers crosses as one blob of `name\nvalue\n` pairs. Names and values are checked for line
  breaks on both sides of the boundary.
- A call that fails returns a null handle or a negative code, writes a code where the caller asked for
  one, and writes a message into a buffer the caller gave it.
- A context that is shared with a CRT callback is reference counted, so a caller that gives up at its
  deadline never frees memory that a late callback still writes to.

## Errors

The shim has {{ $word($facts.shim.error_codes) }} codes. The binding turns each failure into an [`aws.Error`](/guide/errors) with a
kind, a code of its own and the CRT's message. The table lists every code made on this side of the
boundary, the runtime's included; the binding's are the rows made in `aws/crt/crt.blood`:

<!--@include: @/.vitepress/excerpts/error-codes.md-->

`Timeout` and `ConnectionError` are retryable.

## Limits built into it

| Limit | Value |
|---|---|
| A response body | at most {{ $size($facts.shim.max_body_bytes) }}; a larger one is refused instead of buffered |
| Any wait | at most {{ $n($facts.shim.max_wait_hours) }} hours, whatever timeout it is given |
| Stopping a runtime | waits up to {{ $n($facts.shim.stop_wait_seconds) }} seconds for the CRT's threads, then leaves them to finish alone |

## Starting and stopping

`aws.crt.Live` starts one runtime when its `provide` block begins and frees it when the block ends.
`runtime_free` waits for the CRT's threads to be gone, for no longer than the table above says.
Without that, a program that exits right after its last call races the CRT's own cleanup at exit.

## Credentials stay in C

When a request is signed with the default chain, the credentials are resolved and used inside C. They
only cross into Blood when a program asks for them, through `aws.CredentialsProvider.credentials()`.

## Threads

One runtime serves every worker of a program: requests can be sent from several threads at once, which
the shim's own checks do under ThreadSanitizer.

A call blocks the Blood worker it runs on until the CRT answers. That is the main thing a second
version of this boundary would change: see [Roadmap](/project/roadmap).

## How it is checked {#checked}

<SourceLink path="aws/crt/shim_check.c" /> is a C program of
{{ $n($facts.lines.shim_check) }} lines that drives the shim directly, without Blood, so that it can run
under sanitizers. `scripts/check-shim.sh` runs it three times: plain, under AddressSanitizer with
UndefinedBehaviorSanitizer, and under ThreadSanitizer. The sanitizer runs link copies of the CRT built
with the same sanitizer, so the checks reach into the CRT.

It covers:

- starting and stopping;
- signing: a published test vector, bad input, signing again;
- requests to a local server from many threads at once;
- a server that never answers, which is the deadline path;
- a refused connection;
- a response the caller abandons, and stopping the runtime right after;
- the default credential chain with and without credentials in the environment;
- that a freed runtime leaves no CRT thread behind.

CI runs it on every push. The Blood side has its own tests in the package `aws.crt`: against a local
server, and the CRT's signatures compared with those of the signer written in Blood.

## Two signers

`aws.crt.Live` signs with the CRT. `aws.Signer.SigV4` signs in pure Blood, with the SHA-256 and HMAC of
Blood's standard library. The tests sign the same requests with both and require identical output, so
each checks the other, and both are checked against AWS's published SigV4 test vectors and the signed
examples of the Amazon S3 API reference.

## What is built underneath

`scripts/build-crt.sh` builds these libraries, at pinned tags, as static libraries:

<table>
  <thead><tr><th>Library</th><th>Tag</th></tr></thead>
  <tbody>
    <tr v-for="lib in $facts.crt" :key="lib.name">
      <td><a :href="lib.repository" target="_blank" rel="noreferrer">{{ lib.name }}</a></td>
      <td><code>{{ lib.tag }}</code></td>
    </tr>
  </tbody>
</table>

Nothing in that build is specific to Blood: it is the same chain of dependencies that the CRT bindings
for Python, Java and Swift build before they add their own glue.
