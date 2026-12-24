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

A call blocks the thread it runs on until AWS has answered. To make several at once, give them to
`std.tasks.par_map`, which runs a function for each item of a list on a pool of workers and returns
the results in the order of the items:

<<< @/../examples/guide.blood#parallel{blood}

Three things make this work:

- **The client is `shareable`.** Workers can only reach services declared `shareable`. Every generated
  client is, and so are `aws.Call` and the layers of `aws.crt`.
- **One CRT serves all workers.** `aws.crt.Live` is safe to use from several workers at once: they
  share its connection pool, which keeps up to `max_connections` connections for each endpoint, 16 by
  default.
- **The program provides the pool.** `std.tasks.Tasks` is not part of `std.sys.Host`:

<<< @/../examples/guide.blood#wiring-parallel{blood}

Each outcome is a `Result`, because the function given to `par_map` cannot fail the caller on its own:
`try` turns the call's failure into a value, and the caller decides what one failure among many means.

<SourceLink path="examples/sqs.blood" /> sends three messages this way.

### What blocks, and for how long

A call holds one worker from the moment it is made until the answer is whole in memory. Under it, the
CRT is asynchronous, but the binding waits for it: see [The C shim](/reference/shim). So about as many
calls are in flight as the pool has workers, and a slow call is bounded by `request_timeout_ms`, one
minute by default.

The pool has a worker for each CPU of the machine. `BLOOD_THREADS`, a variable Blood itself reads when
the program starts, sets another number, and that is how a program keeps more calls in flight than it
has CPUs. Eight calls that each take a second, made at once on four CPUs: four are answered after one
second and the last after two. With `BLOOD_THREADS=8`, all eight are answered after one.

Making the binding hand the wait back to Blood's scheduler is on the [roadmap](/project/roadmap).
