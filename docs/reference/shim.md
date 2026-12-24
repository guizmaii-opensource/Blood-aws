---
title: The C shim
description: The one C file between Blood and the AWS Common Runtime - its functions, its conventions, its limits, and how it is checked.
---

# The C shim

The only C in the project that is not AWS's is one file, <SourceLink path="aws/crt/shim.c" />:
{{ $n($facts.lines.shim) }} lines, {{ $facts.native_functions }} functions for Blood to call. It is a
small blocking facade over the AWS Common Runtime (CRT) for the Blood package `aws.crt`.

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
| `runtime_new`, `runtime_free` | Start and stop one CRT: event loops, DNS cache, TLS context, connection pools, the default credential chain. A runtime is [a number](#handles) |
| `http_send` | Send one request and wait for the whole response, or for the deadline |
| `sign` | Sign one request with Signature Version 4, with the default chain's credentials or with the ones it is given |
| `credentials_get` | Resolve credentials from the default chain |
| `result_status`, `result_headers_len`, `result_body_len`, `result_copy_headers`, `result_copy_body`, `result_free` | Read a result out, and release it |
| `error_text` | The text of an error code |

Two more functions, `blood_aws_runtime_pool_count` and `blood_aws_requests_held`, are there for the
shim's own checks. Blood does not bind them.

The package's manifest says which symbols may be bound, which C file is compiled, what is linked, and
where the libraries are looked for:

<<< @/.vitepress/excerpts/crt-package.blood

## Conventions

- A pointer and a length are a byte slice. Slices are never NUL-terminated and may be empty.
- A list of headers crosses as one blob of `name\nvalue\n` pairs. A name or a value that holds a line
  feed, a carriage return or a NUL byte is refused on both sides of the boundary: by the binding before
  anything crosses, as a `Config` error with the code `InvalidHeader`, and again by the shim.
- A call that fails returns a null handle or a negative code, writes a code where the caller asked for
  one, and writes a message into a buffer the caller gave it.
- A context that is shared with a CRT callback is reference counted, so a caller that gives up at its
  deadline never frees memory that a late callback still writes to.
- A runtime crosses as a number, and a result as an address: see [below](#handles).

### A runtime is a number {#handles}

`runtime_new` gives out a number, and the shim keeps the list of the runtimes that are open. Every
function that takes a runtime looks its number up first. One that is not in the list, because the
runtime was closed or the number never named one, is refused with a code of its own, which the
binding turns into `RuntimeClosed`. No number is given out twice.

An address would not do here. A task is a value in Blood, and one that is handed out of the `provide`
block of its layer still runs when the block ends and the layer closes its runtime. With an address,
what that task called next read memory that had been freed. With a number it gets an error.

`runtime_free` waits for the calls that hold that runtime at that moment, on other threads: a
signature, a lookup of credentials, a request that has no connection pool yet. Each has a deadline of
its own. A request that has its pool does not need the runtime any more, and goes on to its own end.

A result is an address. The binding takes it and releases it in one function, so it does not outlive
the code that knows it.

## Errors

The shim has {{ $word($facts.shim.error_codes) }} codes. The binding turns each failure into an [`aws.Error`](/guide/errors) with a
kind, a code of its own and the CRT's message. The table lists every code made on this side of the
boundary, the runtime's included; the binding's are the rows made in `aws/crt/crt.blood`:

<!--@include: @/.vitepress/excerpts/error-codes.md-->

`Timeout` and `ConnectionError` are retryable, and nothing else is. A request the caller got wrong
(`InvalidRequest`, `InvalidHeader`), a response past a limit (`ResponseTooLarge`) and a call on a
runtime that is closed (`RuntimeClosed`) would fail the same way again. Credentials that are not
resolved in time fail as `NoCredentials`, not as `Timeout`.

## What a request must look like {#requests}

The shim checks a request before the CRT sees it:

- The URL starts with `http://` or `https://`, in either case of the letters, and names a host of at
  most 255 bytes.
- It holds no user information (`user:password@host`) and no fragment (`#...`). Neither is ever sent,
  and a password in a URL ends up in logs. The message of the refusal does not repeat the URL.
- A port is a number from 1 to 65535.
- A query that follows the host directly, as in `https://host?x=1`, is sent and signed as
  `https://host/?x=1`.
- The method is not empty, and neither the method nor the URL holds a line break.
- A `Content-Length` that the caller writes is the length of the body. A caller need not write one:
  the shim does.
- On its way through a proxy for `http` endpoints, the first colon of the path or query is not
  followed by a slash: see [Limits](/project/limits#proxies).

A request that breaks a rule fails with a `Config` error, code `InvalidRequest`. So does a request the
CRT will not write: one with a space in a header name or in the path, or one for a proxy to a host
that is an address of IP version 6. Such a request costs no connection: one that was taken from the
pool for it goes back.

The signer written in Blood refuses user information and a fragment too, with a `Signing` error of
the same code, and signs a query that follows the host directly the same way. The other rules are
the shim's alone: that signer signs any other URL it can read, and it is the transport that then
refuses the request.

An `endpoint_url` of [`aws.Config`](/guide/configuration#aws-config) is a URL like any other here: one
with user information or a fragment fails the first call.

## Limits built into it {#limits}

| Limit | Value |
|---|---|
| A response body | at most {{ $size($facts.shim.max_body_bytes) }}; a larger one fails as `ResponseTooLarge` instead of being buffered |
| The headers of a response | at most {{ $size($facts.shim.max_headers_bytes) }} all together; more fails as `ResponseTooLarge`. Whole lines are counted: one that a server never ends is bounded by the timeout of the request alone |
| The connection pools of a runtime | at most {{ $n($facts.shim.max_pools) }}, one for each scheme, host and port; past that, the pool that was asked for longest ago is given up, and its idle connections close |
| One wait for a connection | a pool ends it after {{ $n($facts.shim.acquire_wait_seconds) }} seconds. A caller that is still there asks again, at the back of the queue; see [below](#leaving) for one that is not |
| A timeout | at most {{ $n($facts.shim.max_wait_hours) }} hours, whatever it is given |
| Stopping a runtime | waits up to {{ $n($facts.shim.stop_wait_seconds) }} seconds for the CRT's event loops, and as long again for its other threads; then leaves them to finish alone |
| TLS | version 1.2 or later with an endpoint; the connection to an `https://` proxy takes the CRT's defaults, which go down to 1.0 |

The first four are constants at the top of the file. `scripts/check-shim.sh` builds the shim with
much smaller ones, so that its checks go past each of them with kilobytes, a handful of servers and
a second.

### Deadlines

A deadline is taken from a monotonic clock, and the shim looks at that clock again after every wake,
because the CRT's condition variables wait on the wall clock. A wall clock that is set forward ends no
wait early. One that is set back while a call waits can lengthen that wait by as much as it was set
back.

One wait has no deadline. A call that has run out of time closes its connection and then waits for the
CRT to say that the exchange is over, because until then the CRT's callbacks write into the call. The
CRT says so as soon as the connection is closed.

### A caller that leaves {#leaving}

A call that runs out of time while it waits for a connection returns, and its wait stays behind: the
CRT has no way to take one back. Such a wait ends in one of three ways. The pool hands it a
connection, which goes straight back to the pool, from a task of the connection's own thread. An
attempt to connect fails, which ends one wait. Or the pool ends the wait itself,
{{ $n($facts.shim.acquire_wait_seconds) }} seconds after it began.

The task matters. A pool that gets a connection back gives it to the next wait in the same call, so a
row of callers that left would otherwise be served one inside the other. Some 1,100 of them were
enough to run a CRT thread with a stack of 1 MiB out of it, and some 9,000 with one of 8 MiB.

What a wait keeps is small, and it keeps its pool. A runtime that is stopped while such waits are left,
as after an endpoint that took no connection for a while, waits for them for as long as the table says.

### A peer that answers twice {#two-responses}

HTTP/1.1 has one response for each request. When a peer sends two, and the second is there before the
CRT has noted that the request was written, the CRT reads the second into the same exchange: the
status of the second, the headers of both, the bodies one after the other. Behind a request with a
large body that is likely, and behind any request it can happen.

The shim hands no such answer over. The call fails as `ConnectionError`, with the message
`the peer answered one request with two responses`, and the connection is closed, because what
comes next on it belongs to nobody.

The CRT does not say where a response begins, so the shim goes by what a second one brings:

- a header after the end of the headers, where the body is not chunked. A chunked body may end in
  trailers, which the CRT hands over like any header, and which are kept among the headers of the
  response;
- among such trailers, a `Content-Length` or a `Transfer-Encoding`, which no trailer may be;
- another status than the one the headers came with;
- more body than `Content-Length` announced, or a body after the trailers of a chunked one.

Three second responses are not seen, each with the status of the first:

- after a chunked response, one that brings a body and no header. It reads as more chunks, and the
  caller gets both bodies as one;
- after a chunked response, one that brings headers that say nothing of a body, and no body. Its
  headers read as trailers;
- a status line and nothing else. The caller gets the first response, which is the right one.

### A response that is there before its request is written {#answered-early}

What the CRT reads behind a response can stay with the connection. After a status line that no header
follows, it waits for a body that ends when the connection does, and it would take the answer to the
next request on that connection for that body. aws-c-http
{{ $facts.crt.find((l) => l.name === 'aws-c-http').tag }} also reads through a null pointer when such
a connection goes down while no request waits on it, which ends the process.

So a connection is used again only if the CRT had noted the request as written before the response
ended. The CRT keeps both times for every exchange, and the shim reads them. In that order the CRT has
read nothing behind the response, and it takes whatever comes while no request waits as the end of the
connection. In the other order the shim closes the connection the moment the exchange is over, on the
connection's own thread. The caller gets its response either way.

How many connections that costs depends on how soon the peer answers. Measured three times with a C
program on Linux x86-64 with four processors, against a server on the same machine, for requests with
a body of 200 bytes, the connections that were opened beyond one for each caller:

- one caller, 400 requests: up to 2 where the server answers at once, none where it takes 0.2 ms;
- 8 callers at once, 1,600 requests: 699 to 1,019 where it answers at once, at most one where it takes
  0.2 ms, none where it takes 1 ms;
- 64 callers at once, 3,840 requests: 2,211 to 2,740 where it answers at once, 1,108 to 1,746 where it
  takes 0.2 ms, 13 to 222 where it takes 1 ms, none where it takes 5 ms.

Over a network, where an answer takes several milliseconds or more, that is next to nothing. Against a
server on the same machine that answers at once, with several callers at once, about half of the
requests or more open a connection of their own.

One way to that null pointer is left, and it is the peer's. It sends a status line behind its response
while the request is still being written, and it ends the connection in the very turn of the event loop
in which the CRT notes the request as written. The CRT then takes the connection down before it gets to
the shim's closing. The check that is missing there is aws-c-http's: that a request waits before the
body it is reading is ended.

[Limits](/project/limits#http) has what else HTTP/1.1 leaves open.

### A failed TLS handshake is reported late {#tls-failure}

When a handshake fails (a certificate the trust store does not know, an expired one, a name that does
not match), s2n holds the connection for a random 10 to 30 seconds before it lets go of it, and the CRT
reports the failure only then. The delay is deliberate: it keeps an attacker from timing where the
handshake stopped.

So a call to such an endpoint fails with `ConnectionError`, and a message that names the TLS error,
only after that long. With a `request_timeout_ms` shorter than the delay it fails with `Timeout`
instead, and the cause is not in the message. A runtime that is stopped inside the delay waits its
{{ $n($facts.shim.stop_wait_seconds) }} seconds and leaves the threads of that connection to finish
alone.

## Starting and stopping

`aws.crt.Live` starts one runtime when its `provide` block begins and frees it when the block ends.

`runtime_free` waits for the CRT's event loops to stop and then, when no other runtime is left in the
process, for the CRT's remaining threads, each for no longer than the table above says. Without that,
a program that exits right after its last call races the CRT's own cleanup at exit. A stop normally
takes milliseconds.

A runtime does not start in three cases, and says which in the message of a `Config` error whose code
is `CrtStartFailed`:

- no `ca_file` is given and the machine has no CA certificates where the CRT looks for them. That holds
  even for a program that only signs, or only talks plain HTTP;
- `proxy_from_env` is on and the variable `AWS_PROXY_NO_VERIFY_PEER` is set at that moment: see
  [Proxies](/guide/configuration#proxies);
- the system's source of random numbers cannot be opened, as in a process that has no descriptor to
  spare. The CRT opens it the first time it needs a random number, which is for the first connection
  pool, and ends the process when it cannot. So the shim opens it while the first runtime starts, where
  a failure is an error.

## What stays in C {#credentials}

When a request is signed with the default chain, the credentials are resolved and used inside C, and
the secret key does not cross into Blood. The access key id and the session token do, as in any signed
request: inside `Authorization` and as `X-Amz-Security-Token`. All three cross when a program asks for
them, through `aws.CredentialsProvider.credentials()`.

What the shim holds of a call is wiped before it is freed, and each time a buffer moves to grow: the
body of a request, and the headers and the body of a result, which is where a session token or an
answer of Secrets Manager passes. The binding wipes the buffers it copies keys through. That covers
what the two of them own: not what the CRT keeps inside its providers and its connections, and not the
values a program holds.

## Threads

One runtime serves every worker of a program: requests can be sent from several threads at once, which
the shim's own checks do under ThreadSanitizer.

In Blood the layers are how several tasks share one. `aws.crt.Runtime`, the value behind them, is
linear: it is closed exactly once, and it stays with the task that opened it.

A call blocks the Blood worker it runs on until the CRT answers. That is the main thing a second
version of this boundary would change: see [Roadmap](/project/roadmap).

## How it is checked {#checked}

<SourceLink path="aws/crt/shim_check.c" /> is a C program of
{{ $n($facts.lines.shim_check) }} lines that drives the shim directly, without Blood, so that it can run
under sanitizers. `scripts/check-shim.sh` runs it three times: plain, under AddressSanitizer with
UndefinedBehaviorSanitizer, and under ThreadSanitizer. The sanitizer runs link copies of the CRT built
with the same sanitizer, so the checks reach into the CRT.

It covers:

- starting and stopping, and what a runtime refuses to start with;
- a runtime that is closed: every function refuses its number, and a number that never named one;
  closing waits for a lookup of credentials that is under way on another thread, and a request that
  is under way gets its response;
- the first request of a process that cannot open one more descriptor: an error, not the end of the
  process;
- signing: AWS's published test vectors and signed examples of the Amazon S3 API reference, bad input,
  signing again, the headers a caller writes by hand, and a host that is an address of IP version 6;
- requests to a local server from many threads at once;
- a server that never answers, which is the deadline path, and a connection that cannot be had in time;
- a refused connection;
- a call the caller abandons, and stopping the runtime right after;
- a pool whose only connection is busy: four thousand callers that leave, on CRT threads with a small
  stack, one that waits longer than the pool lets a wait last, and what all of them cost, which is one
  connection;
- callers that leave while no connection can be had: the pool ends their waits itself, and the
  runtime then stops in time and leaves no thread;
- a body and headers at exactly their limit, and one byte past it;
- URLs: what is sent for each shape, and what is refused;
- a `Content-Length` that is not the body's, and an interim response before the real one;
- a peer that answers a request with a body of megabytes at its head: twice, in ten shapes that are
  refused; with a status line behind its response, or with one response, where the caller gets that
  response and the connection is not used again; and, for a response that comes late, that it is;
- a response in chunks that ends in a trailer, which is one response, however the chunks are announced;
- more endpoints than a runtime keeps pools for, from several threads;
- proxies named by the environment, for requests and for the credential chain, and what a proxy cannot
  be asked for;
- a machine with no local port left, which is not a mistake in a proxy URL. This one is left out, and
  says so, where the program may not open as many sockets as there are local ports;
- the default credential chain: keys in the environment, none anywhere, a container endpoint, and one
  that never answers a signature, which then keeps nothing of the request;
- that a freed runtime leaves no CRT thread behind.

It does not cover TLS: every server in it speaks plain HTTP. `scripts/integration.sh` and
`scripts/check-real-aws.sh` go through TLS, against AWS Emulator and against AWS, and both verify the
certificate they are shown. No check makes a handshake fail, and none goes through a proxy over TLS.

CI runs it on every push. The Blood side has its own tests in the package `aws.crt`: against a local
server, and the CRT's signatures compared with those of the signer written in Blood.

## Two signers

`aws.crt.Live` signs with the CRT. `aws.Signer.SigV4` signs in pure Blood, with the SHA-256 and HMAC of
Blood's standard library. The tests sign the same requests with both and require identical output, so
each checks the other, and both are checked against AWS's published SigV4 test vectors and the signed
examples of the Amazon S3 API reference.

Both treat the headers a caller writes the same way:

- A header that a signature writes (`Authorization`, `X-Amz-Date`, `X-Amz-Security-Token`,
  `X-Amz-Content-Sha256`) is dropped before signing, so a signed request can be signed again, as a
  retry does.
- `Connection` and `Expect` are sent but not signed, because a proxy may rewrite them. So are
  `User-Agent`, `X-Amzn-Trace-Id`, `Upgrade`, `Transfer-Encoding` and the WebSocket headers.
- A `Host` that the caller writes is signed and sent as written. Without one, each signer writes its
  own from the URL: the CRT as the URL spells the host, with the port if the URL names one; the signer
  written in Blood in small letters, and without a port that is the scheme's own. `aws.Call.Live`
  always writes the header, so the two agree on every call of a client.

## What is built underneath

`scripts/build-crt.sh` builds these libraries as static libraries. Each is pinned by its tag and by
the commit that tag named when it was pinned, and a checkout that is another commit is refused:

<table>
  <thead><tr><th>Library</th><th>Tag</th><th>Commit</th></tr></thead>
  <tbody>
    <tr v-for="lib in $facts.crt" :key="lib.name">
      <td><a :href="lib.repository" target="_blank" rel="noreferrer">{{ lib.name }}</a></td>
      <td><code>{{ lib.tag }}</code></td>
      <td><a :href="lib.repository + '/commit/' + lib.commit" target="_blank" rel="noreferrer"><code>{{ lib.commit.slice(0, 12) }}</code></a></td>
    </tr>
  </tbody>
</table>

Nothing in that build is specific to Blood: it is the same chain of dependencies that the CRT bindings
for Python, Java and Swift build before they add their own glue.
