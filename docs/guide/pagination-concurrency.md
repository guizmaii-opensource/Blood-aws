---
title: Pagination and parallel calls
description: Following pages by hand, making calls at once with std.tasks, and what blocks.
---

# Pagination and parallel calls

## Pagination

There are no pagination helpers: an operation that answers in pages is called once for each page, in a
loop that hands the token of one answer to the next request.

<<< @/../examples/guide.blood#paginate{blood}

`loop (token: Option<str> = .None)` is a loop with a variable: `continue(value)` starts the next round
with a new value, `break` ends it.

The names differ from service to service, and the model says which members they are. Amazon S3 answers
with a flag as well as a token:

<<< @/../examples/guide.blood#s3-list{blood}

| Service | Token in the request | Token in the answer | More pages when |
|---|---|---|---|
| SQS `ListQueues` | `next_token` | `next_token` | the answer has a token |
| S3 `ListObjectsV2` | `continuation_token` | `next_continuation_token` | `is_truncated` is true |
| DynamoDB `ListTables` | `exclusive_start_table_name` | `last_evaluated_table_name` | the answer has a name |

<SourceLink path="examples/list.blood" /> follows the first and the third against a real account or the
emulator.

AWS's models mark {{ $n($t.paginated_operations) }} operations as paginated and
{{ $n($t.waitable_operations) }} as something to wait for. Generating helpers from those marks is on
the [roadmap](/project/roadmap).

## Waiting for a resource

There are no waiters either. Waiting for a table to become active or a bucket to exist is a loop that
asks, looks at the answer, and sleeps on `std.sys.Clock` before it asks again. Give the loop an end:
a number of tries or a deadline.

## Calls at once

A call returns when AWS has answered. To make several at once, give them to
`std.tasks.for_n_bounded`, which runs a function for each index up to a count, as many at once as it is
told, and returns the results in the order of the indices:

<<< @/../examples/guide.blood#parallel{blood}

Three things make this work:

- **The client is `shareable`.** Tasks can only reach services declared `shareable`. Every generated
  client is, and so are `aws.Call` and the layers of `aws.crt`.
- **One CRT serves all tasks.** `aws.crt.Live` is safe to use from several tasks at once: they share
  its connection pools, which keep up to `max_connections` connections for each endpoint, 16 by
  default, and as many again for [answers read as they arrive](/guide/streams#connections).
- **The program provides the pool.** `std.tasks.Tasks` is not part of `std.sys.Host`:

<<< @/../examples/guide.blood#wiring-parallel{blood}

Each outcome is a `Result`, because the function given to `for_n_bounded` cannot fail the caller on
its own: `try` turns the call's failure into a value, and the caller decides what one failure among
many means.

<SourceLink path="examples/sqs.blood" /> sends three messages this way.

`std.tasks.par_map` is made for work that keeps a processor busy, not for calls: it cuts a list into
as many runs as the pool is wide, one for each processor unless `BLOOD_THREADS` says otherwise, and
makes the calls of a run one after the other. Two calls of different kinds at once are two `fork`s in a
`scope`.

### Tasks end inside the block of their layer {#tasks-and-layers}

The tasks that make calls end inside the `provide` block of the layer they call through. A `scope`
inside that block sees to it: it waits for its tasks. A task is a value, though, and one that is
handed out of the block is still running when the block ends and its layer closes the CRT.

Such a task is not left with a runtime that is gone. What it then asks of `aws.crt.Live`, a request, a
signature or credentials, fails with a `Config` error, code `RuntimeClosed`. A request it had under way
when the block ended goes on to its own end, and a signature or a lookup of credentials it was in
the middle of is waited for before the CRT stops.

### What blocks, and for how long

A task that makes a call waits until the answer is whole in memory, or, for an answer that is
[read as it arrives](/guide/streams), until its first bytes are there and then in each read. A task
that [writes a body piece by piece](/guide/streams#uploads) waits in each `write` that the
connection is not ready for, and in `finish`; one that [sends events](/guide/streams#duplex) waits
the same way in each `send`. It does not keep a worker of the pool while it waits. The binding starts the request in the CRT, which is asynchronous, and the task
waits for the end on a descriptor, with `std.sys.Poll`. That is a wait Blood's scheduler knows about:
the task's thread is parked, and its place in the pool goes to another task. See
[The C shim](/reference/shim#waiting).

So the width of the pool, one worker for each processor, does not bound how many calls are under way.
Four other numbers do:

- **What the program asks for.** `for_n_bounded` runs 64 at once at most, whatever it is told. `fork`
  has no bound of its own.
- **`max_connections`**, 16 for each endpoint unless [`aws.crt.Options`](/guide/configuration#aws-crt-options)
  says otherwise. A call past that number waits for a connection, inside its own `request_timeout_ms`.
  An answer that is read as it arrives holds its connection until it is read to its end or closed,
  and such calls [have that number to themselves](/guide/streams#connections).
- **The threads of the pool.** A task that waits is a parked thread, and Blood 0.0.23 lets 254 threads
  hold a task at once on a machine of up to 16 processors.
- **The descriptors of the process.** A call that waits holds three besides the socket of its
  connection: the one it is woken on, and a poller of its own with the poller's wake-up. With
  Blood 0.0.23 on Linux, 32 calls that waited held 64 event descriptors and 32 pollers. On macOS the
  three are the two ends of a pipe and a queue, and a shell there usually starts a program with a limit
  of 256 descriptors (`ulimit -n`), which some eighty calls at once use up. A call that finds none left
  for its wait [waits inside C](#in-c) instead, and one that finds none for a connection fails as
  `ConnectionError`.

Measured with Blood 0.0.23 on Linux, on four processors: 48 requests to a local server that answers
none of them before it has read them all were all answered after 0.04 seconds. And without AWS in the
picture, 250 tasks that each waited a second on a descriptor were all back after 1.1 seconds; of 300,
the last was back after 2.

A `with_timeout` around a call ends it when that time is up, and so does the cancellation of the scope
it runs in: the wait ends, the connection of the call is closed, and the call fails with a `Transport`
error, code `Cancelled`, which [`aws.Call.Retry`](/guide/retries-logging) does not send again. A
request that is made in a scope that is cancelled already is not sent at all, and fails the same way.
Left alone, a slow call is bounded by `request_timeout_ms`, one minute by default. For an answer
that is read as it arrives, that bounds each wait and not the whole: see
[Streams](/guide/streams#waiting).

### What still happens inside C {#in-c}

Three things still happen inside a C call, and a C call keeps its worker until it returns:

- **Signing** with `aws.crt.Live`, which is computation and not a wait.
- **Resolving credentials**, which is part of signing with `aws.crt.Live`. It returns at once when
  the CRT has them cached. When the chain has to ask a service for them, on the first call and when
  they expire, it can take up to `credentials_timeout_ms`.
- **The wait for a response on Windows**, where Blood's poller takes sockets only, and anywhere in a
  process that has no descriptor left for the wait. A call there keeps its worker until AWS has
  answered. A `with_timeout` around it and the cancellation of its scope still end it: the wait comes
  back every {{ $n($facts.binding.wait_slice_ms) }} milliseconds to look.

A pool whose workers are all inside C calls is slowed down, not stuck: Blood 0.0.23 starts another
thread for a task that waits to run. Thirty-two tasks that each spent four seconds in a C call, on four
processors: four started at once, the fifth after 0.2 seconds and one more about every 0.4 seconds
after that, and the last was back after 11 seconds.

`BLOOD_THREADS`, a variable Blood itself reads when the program starts, sets the width of the pool:
how many tasks run Blood code at once.

What is left to hand back to Blood's scheduler is on the [roadmap](/project/roadmap).
