---
title: The example programs
description: The programs that run end to end against AWS Emulator in CI - what each one shows and what it creates.
---

# The example programs

The `examples` package holds {{ $facts.examples.length }} programs, each a whole `main` with its
wiring. CI builds all of them and runs them against AWS Emulator on every push.

| Program | What it shows | Does it write? |
|---|---|---|
| [`examples.list.main`](#list) | Two services behind one runtime, pagination | No |
| [`examples.handwritten.main`](#handwritten) | A service declared by hand: KMS | No |
| [`examples.sqs.main`](#sqs) | A queue's life, parallel sends, an error matched by its code | Creates and deletes the queue `blood-aws-example` |
| [`examples.dynamodb.main`](#dynamodb) | A table's life, a conditional put that is refused | Creates and deletes the table `blood-aws-example` |
| [`examples.scheduler.main`](#scheduler) | A restJson1 service: path, query and body | Creates and deletes the schedule group `blood-aws-example` |
| [`examples.s3.main`](#s3) | A restXml service: objects, tags, multipart, listing | Creates and deletes a bucket, and refuses one that exists |
| [`examples.iam.main`](#iam) | Two awsQuery services: STS and IAM | Creates and deletes the role `/blood-aws/blood-aws-example-role` |
| [`examples.sns.main`](#sns) | An awsQuery service next to an awsJson one | Creates and deletes a topic and a queue named `blood-aws-example-fanout` |
| [`examples.ec2.main`](#ec2) | The ec2Query service | Creates and deletes a VPC, a subnet and a security group. Starts no instance |
| [`examples.bedrock.main`](#bedrock) | Answers read as a stream of events: a model on Amazon Bedrock | No. Against AWS itself its two calls to a model are paid for |
| [`examples.eventbridgev2.main`](#eventbridgev2) | An rpcv2Cbor service: the operation in the path, CBOR in the body | Creates and deletes the event bus `blood-aws-example` |

::: warning The sources are those of the branch of 0.5.0
The sources quoted on this page are the files of the repository as they are on the branch of 0.5.0,
which is in no release. There a union is an `enum`: `.S(value)` in the DynamoDB program, and
`match event { .ContentBlockDelta(block) => ... }` in the Bedrock one. In 0.4.0 a union is a
structure of optional members: `AttributeValue { s: .Some(value) }` and
`if event.content_block_delta is .Some(block)`. See
[From 0.4.0 to the branch](/project/limits#unions-upgrading).
:::

## Running them

Against AWS Emulator, all of them or some:

```sh
scripts/integration.sh
scripts/integration.sh sqs s3
```

Against a real account, one at a time, with credentials where
[the default chain](/guide/credentials) looks:

```sh
AWS_REGION=eu-west-1 blood run examples.list.main
```

::: warning They create and delete resources
Only `list`, `handwritten` and `bedrock` create nothing, and `bedrock` asks a model, which is paid
for. Run the others against an emulator, or in an account where the names above are free and
creating them is fine.
:::

Every program ends the same way: `main` provides the stack, runs, and prints `e.describe()` and
returns 1 when anything failed. A program that makes something deletes it whether or not its middle
part worked, and a call that had to be refused and went through fails the run: the exit status is the
check that CI makes. Three helpers do that for all of them:

<<< @/.vitepress/excerpts/examples-helpers.blood

### Against AWS itself {#real-aws}

These programs have only ever run to their end against AWS Emulator. Against a real account, expect
what an emulator does not do:

- **Names stay taken for a while.** SQS refuses a queue's name for 60 seconds after the queue was
  deleted, and a deleted table, schedule group or event bus is still being deleted for a moment.
  Running `sqs`, `sns`, `dynamodb`, `scheduler` or `eventbridgev2` twice in a row can fail at the
  first call.
- **What a run leaves behind stops the next one.** The names are fixed, so a run that is interrupted
  between creating and deleting leaves a table, a role, a group, a bus or a bucket that the next run
  finds in its way: it fails at creation and deletes nothing. Delete the leftover by its name from
  the table above. `s3` refuses a bucket that already exists for the same reason: it would empty it.
- **AWS is eventually consistent.** A VPC, a security group, a role or a queue policy may not be
  visible to the very next call. `iam` waits for its role to be assumable, `dynamodb` for its table
  and `eventbridgev2` for its bus; `ec2` and `sns` do not wait, and may fail on a slow day.

## list

Lists the SQS queues and the DynamoDB tables of a region, a page at a time. It only reads, so it is
the one to try first against a real account. <SourceLink path="examples/list.blood" />

The source below is that of the branch of 0.6.0, which is in no release: it asks for each page with
[`aws.sqs.pages.list_queues` and `aws.dynamodb.pages.list_tables`](/guide/pagination-concurrency#pages).
In 0.4.0 the same two functions hand the token on [by hand](/guide/pagination-concurrency#pagination).

::: details Source
<<< @/../examples/list.blood{blood}
:::

## handwritten

KMS `GenerateRandom` and `ListKeys`, from a service declared in the example itself, with no generated
package. [A service by hand](/guide/handwritten-service) walks through it.
<SourceLink path="examples/handwritten.blood" />

::: details Source
<<< @/../examples/handwritten.blood{blood}
:::

## sqs

Creates a queue, sends a message, sends three more in parallel with `std.tasks.for_n_bounded`, receives,
deletes, and matches the error of a queue that does not exist. <SourceLink path="examples/sqs.blood" />

::: details Source
<<< @/../examples/sqs.blood{blood}
:::

## dynamodb

Creates a table, puts and reads an item, and has a conditional put refused. The put asks DynamoDB
to send the item that is there with the refusal, and the example reads it from the error with
`aws.dynamodb.error.of(e)`: see [the members of an error](/guide/errors#members). That is the
example of the branch of 0.5.0, which is in no release. In 0.4.0 it matches the refusal by its
generated constant, `e.is(aws.dynamodb.error.CONDITIONAL_CHECK_FAILED_EXCEPTION)`, and reads
nothing more. <SourceLink path="examples/dynamodb.blood" />

::: details Source
<<< @/../examples/dynamodb.blood{blood}
:::

## scheduler

Creates, reads, updates, lists, tags and deletes a schedule with EventBridge Scheduler: a restJson1
service, where the members of a request go to the path, the query string and a JSON body.

It needs an IAM role named `blood-aws-example` that EventBridge Scheduler may assume. AWS refuses a
schedule whose role does not exist, and so does AWS Emulator: `scripts/integration.sh` makes the role
there with the AWS CLI. <SourceLink path="examples/scheduler.blood" />

::: details Source
<<< @/../examples/scheduler.blood{blood}
:::

## s3

Puts, heads and reads an object and a range of it, reads it once more through a
[presigned URL](/guide/s3#presigned), tags it, copies it, uploads another in two parts,
reads that one back [as it arrives](/guide/streams) and compares its SHA-256 with what was sent,
writes a third of 3 MiB [as it comes](/guide/streams#uploads), a piece of 64 KiB at a time, and
reads it back the same way, lists with pagination and deletes in a batch.

The bucket is deleted at the end with everything in it, so the program refuses a bucket that already
exists. Bucket names are shared by all of AWS: against the real service, give it a name that no
bucket has with `BLOOD_AWS_EXAMPLE_BUCKET`. Against the emulator the default will do.
[Amazon S3](/guide/s3) explains the calls. <SourceLink path="examples/s3.blood" />

::: details Source
<<< @/../examples/s3.blood{blood}
:::

## iam

Asks STS who is calling. Then creates, reads, tags, lists and assumes a role, gives it an inline
policy, and has a second role of that name refused. STS and IAM are awsQuery services: a request is a
form and an answer is XML. <SourceLink path="examples/iam.blood" />

::: details Source
<<< @/../examples/iam.blood{blood}
:::

## sns

Subscribes a queue to a topic, publishes with message attributes, receives the message from the
queue and lists the subscription: an awsQuery client and an awsJson client behind the same `aws.Call`.
<SourceLink path="examples/sns.blood" />

::: details Source
<<< @/../examples/sns.blood{blood}
:::

## ec2

Lists regions and zones, then creates a VPC, a subnet and a security group with two ingress rules, and
finds them again by tag and filter. EC2 is the one ec2Query service: a form whose lists are numbered,
and XML whose lists are sets of `<item>`. Nothing in it costs money: it starts no instance.
<SourceLink path="examples/ec2.blood" />

::: details Source
<<< @/../examples/ec2.blood{blood}
:::

## bedrock

Asks a model on Amazon Bedrock one question twice and reads both answers
[as they arrive](/guide/streams#events). `ConverseStream` answers with an event for each thing that
happens: the text in pieces, why the answer stopped, what it cost. `InvokeModelWithResponseStream`
answers with chunks of the model's own answer, as bytes. Then it asks a model that does not exist,
which has to be refused before a stream begins.

It creates nothing. Against AWS itself the two calls are paid for, and the account needs access to
the model: `amazon.nova-lite-v1:0`, or the one `BLOOD_AWS_EXAMPLE_MODEL` names. The request of the
second call is the model's own, and the one here is Amazon Nova's: for any other model that call is
left out. AWS Emulator runs no model, and answers with a text of its own in the same events.
<SourceLink path="examples/bedrock.blood" />

::: details Source
<<< @/../examples/bedrock.blood{blood}
:::

## eventbridgev2

Creates an event bus with EventBridgeV2 and waits for it to take events. Then reads it back, lists
it, tags it, puts an event on it, has a second bus of that name refused, and deletes it.
EventBridgeV2 is an [rpcv2Cbor](/services/protocols#rpcv2cbor) service: the path of a request names
the operation, and the request and its answer are one CBOR map each. It is the one program here
that speaks that protocol. <SourceLink path="examples/eventbridgev2.blood" />

::: details Source
<<< @/../examples/eventbridgev2.blood{blood}
:::

## The snippets of this guide

The code on the other pages of this guide lives in the same package, in
<SourceLink path="examples/guide.blood" /> and <SourceLink path="examples/guide_tests.blood" />, so
`blood check` compiles it and `blood test` runs it. [This website](/project/website#snippets) says how
the pages include it.
