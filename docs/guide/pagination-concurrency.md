---
title: Pagination and parallel calls
description: Following pages by hand or with the functions generated from the models, the generated waiters, making calls at once with std.tasks, and what blocks.
---

# Pagination and parallel calls

## Pagination

An operation that answers in pages is called once for each page, and the token of one answer goes
into the next request. The loop can be written by hand, as below, or left to the
[functions generated from the model](#pages), which are new in 0.5.0.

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

### Pages from the model {#pages}

*New in 0.5.0.* AWS's models mark
{{ $n($t.paginated_operations) }} operations as paginated, and say which members hold the token.
The generator writes one function for each of them, in the namespace `pages` of the service's
package: {{ $n($t.generated_pages) }} functions in {{ $t.services_with_pages }} packages. A
function takes an `aws.Pages` of the request, and each call gives the next page, or `.None` after
the last:

<<< @/.vitepress/excerpts/pages-example.blood

<SourceLink path="examples/list.blood" /> is the program around these two functions. It runs
against a real account or the emulator, and CI runs it against AWS Emulator.

<<< @/.vitepress/excerpts/pages.blood

- **A page is the answer of the operation**, whole: `ListQueuesResult`, `ScanOutput`. There is no
  variant that gives the items one at a time. The loop over the items of a page is yours.
- **The size of a page** is a member of the request, where the operation has one:
  `max_results`, `limit`, `max_keys`.
- **The pages end** with an answer that has no token, with one whose token is empty, and with one
  that hands back the token it was asked with, which would be the same page for ever.
- **A false `IsTruncated` ends them too.** Where the structure that holds the token also has a
  boolean member `IsTruncated`, an answer in which it is false is the last page, whatever token
  it names. S3 `ListParts` names a marker on every page, the last included, so the token alone
  would never end its pages. 53 operations have the flag: 39 of IAM, 9 of CloudFront, 3 of
  Route 53, and S3 `ListObjectsV2` and `ListParts`. An answer that leaves the flag out ends by
  its token alone. The request is not moved on by such a last page: `pages.input` keeps the
  token it was asked with.
- **No other flag is read.** The member has to be called `IsTruncated`, be a boolean, and stand
  beside the token. KMS says the same in `Truncated` and Data Pipeline in `hasMoreResults`:
  neither is read, and their pages end by the token alone.
- **To stop early, leave the loop.** Nothing is held open, and nothing has to be closed.
- **A call that fails leaves the value as it was.** The next call asks for the same page again.
  `pages.input` is the request of the next page, and can be kept to go on from later.
- **A token is not always a string.** DynamoDB's `LastEvaluatedKey` is a map. Two such tokens are
  the same when their JSON is.
- **The call goes through the service**, so the layers under it apply as they do to any call,
  the retry layer among them, and a [fake of the service](/guide/testing) answers it.

This test follows S3's continuation token through three answers. The second has a token and no
`IsTruncated`, so the token decides and a third page is asked for. The third says `IsTruncated`
is false and hands over a token all the same: it is the last, and the fourth answer of the fake
is never asked for.

::: details The test
<<< @/.vitepress/excerpts/test-pages-s3.blood
:::

No function was called against AWS. The list example calls the functions of SQS `ListQueues` and
DynamoDB `ListTables` against AWS Emulator in CI; whether the emulator answers there in more than
one page was not looked at. The tests call the functions of DynamoDB `ListTables`, `Scan` and
`Query`, S3 `ListObjectsV2` and `ListParts`, IAM `ListUsers` and EC2 `DescribeInstances` against a
fake `aws.Call`. The others are type-checked and nothing more.

## Waiting for a resource

Waiting for a table to become active or a bucket to exist is a loop that asks, looks at the answer,
and sleeps on `std.sys.Clock` before it asks again. Written by hand, give the loop an end: a number
of tries or a deadline. Since 0.5.0 the models' waiters are generated.

### Waiters from the model {#waiters}

*New in 0.5.0.* The models name {{ $n($t.waiters) }} waiters on
{{ $n($t.waitable_operations) }} operations: which operation to call, and what in its answer says
that the wait is over. The generator writes one function for each, in the namespace `waiters` of
the service's package: {{ $n($t.generated_waiters) }} functions in
{{ $t.services_with_waiters }} packages.

```blood
aws.dynamodb.waiters.table_exists(aws.dynamodb.DescribeTableInput { table_name: "jobs" }, max_wait_s: 300)?
```

A waiter takes the request of its operation and an `aws.WaitOptions`, and returns nothing. It
`needs` the service and `std.sys.Clock`, and `fails { aws.Error }`.

<<< @/.vitepress/excerpts/wait-options.blood

`max_wait_s` has no default: the caller says how long the wait may take.

A waiter has a list of acceptors, each with a state: success, failure or retry. After each call
the first acceptor that matches decides.

| What came back | What the waiter does |
|---|---|
| An answer or an error that an acceptor takes for success | Returns |
| An answer that an acceptor takes for failure | Fails with kind `Wait` and code `aws.WAITER_FAILED` (`WaiterFailed`) |
| An error that an acceptor takes for failure | Fails with that error |
| An answer or an error that an acceptor takes for retry | Pauses, and calls again |
| An answer no acceptor matches | Pauses, and calls again |
| An error no acceptor matches | Fails with that error, at once |
| No time left for another try | Fails with kind `Wait` and code `aws.WAITER_TIMEOUT` (`WaiterTimeout`) |

The pause is Smithy's. It starts at the shortest delay of the waiter and doubles with each try, up
to the longest. The waiter then pauses for a time between the shortest delay and that, taken from
the reading of the clock. The delays are the model's, or 2 and 120 seconds where the model gives
none, or those of the options. The last pause is cut so that the last try comes one shortest delay
before `max_wait_s` is over. No call is cut short for the deadline.

A wait or a delay of more than 1,000,000,000 seconds, some thirty years, is taken as that many, so
that no number of seconds is too large to count in milliseconds.

The model's delays are long: 20 seconds at least for DynamoDB `TableExists`, 5 for S3
`BucketExists`. The client pages say them for each waiter. That is why
<SourceLink path="examples/dynamodb.blood" /> and <SourceLink path="examples/eventbridgev2.blood" />
still wait with a loop of their own, which looks twice a second and suits an emulator.

This test has DynamoDB answer that there is no such table, then `CREATING`, then `ACTIVE`, on a
clock that sleeps for no time:

<<< @/.vitepress/excerpts/test-waiter.blood

::: details An error no acceptor names, and a wait that runs out of time
<<< @/.vitepress/excerpts/test-waiter-ends.blood
:::

What an acceptor looks at in an answer is named by a [JMESPath](https://jmespath.org) expression:
`Table.TableStatus`, `Reservations[].Instances[].State.Name`. The runtime has an evaluator for
the forms the waiters of the models use, in <SourceLink path="aws/jmespath.blood" />. The
generator follows each expression through the shapes of the model, and writes no waiter whose
expression the runtime cannot read. On today's models it writes all {{ $n($t.waiters) }}.
[Generated packages](/reference/generated-packages#waiters-blood) shows what a waiter looks like.

No waiter was called against AWS or the emulator. The tests call waiters of DynamoDB, S3, IAM and
EC2 against a fake `aws.Call`. The others are type-checked and nothing more.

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
