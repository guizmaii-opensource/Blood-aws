---
title: Generating a service
description: Generate the client of any supported AWS service from its Smithy model, with scripts/generate.sh in v0.6.0 and with one command in 0.7.0, and what the generator writes.
---

# Generating a service

AWS publishes a machine-readable model of every service, in
[Smithy](https://smithy.io)'s JSON form, at
[aws/api-models-aws](https://github.com/aws/api-models-aws). The generator of this project, written in
Blood, turns one model into one Blood package.

{{ $facts.clients.length }} packages are checked in (`aws.s3control` is the newest, since 0.6.0). Any other service that speaks
{{ $list($spoken) }} is two commands and one line away.

<Badge type="warning" text="coming in 0.7.0" /> On the `main` branch it is [one command](#add):
`blood run aws.codegen.main -- add kms`. Not in v0.6.0, where the four steps below are the way.

## Add a service to the workspace

These are the steps of v0.6.0. They still work on the `main` branch, and they are still how a client
becomes one of the checked-in ones.

1. **Fetch the models**, at the commit the checked-in packages were generated from:

   ```sh
   scripts/fetch-models.sh api-models-aws           # every service
   scripts/fetch-models.sh api-models-aws kms sqs   # or only some
   ```

   The models land in `api-models-aws/models`, one directory for each service.
   [Coverage](/services/) lists all {{ $n($t.services) }} with the directory's name.

2. **Add a line** to the list near the end of <SourceLink path="scripts/generate.sh" />, before the
   final `blood check`. After `generate`, the first word is the model's directory, the second where
   the package goes:

   ```sh
   generate kms aws/kms
   ```

3. **Generate.** This regenerates every listed package and type-checks the workspace:

   ```sh
   scripts/generate.sh api-models-aws/models
   ```

   `workspace.blood` picks up every package under `aws/` by itself.

4. **Depend on it** in the `package.blood` of the package that calls it, as the examples do:

   <<< @/.vitepress/excerpts/examples-package.blood

The client is then `aws.kms.Kms`, and its layer `aws.kms.Kms.Live`.

::: tip The same model always gives the same bytes
After a model update, `git diff` shows what changed in the API. That is also why the generated
packages are checked in: a program does not need the models or the generator to build.
:::

## Add a service with one command {#add}

<Badge type="warning" text="coming in 0.7.0" /> Not in v0.6.0. On the `main` branch the generator has
a command that does the fetching and the generating. In a clone of the repository:

```sh
blood run aws.codegen.main -- add kms
```

It finds the service in a [catalog](#catalog) of the {{ $n($t.services) }} services, fetches its model
from GitHub with `curl`, at the commit the checked-in packages were generated from, checks the size
and the SHA-256 of what it fetched, writes the package into `aws/kms`, and runs `blood check` on it.
This is what it prints:

```text
aws.kms: service Kms (KMS 2014-11-01), protocol awsJson1_1, 56 operations, 160 structures, 32 enums, 48 errors, 0 skipped, 8 paginated
aws/kms: 7 files written
ok: check
The client is `aws.kms.Kms`, and its layer `aws.kms.Kms.Live`.
A package that calls it names it in its `deps`: Dep { name: "aws.kms", caps: [.Clock, .Env, .Random] }
```

`workspace.blood` picks up every package under `aws/` by itself, so the last line is all that is left
to do. Nothing is added to `scripts/generate.sh`: a client that is to be checked into this repository
still takes its line there, and its directory in `CHECKED_IN` of
<SourceLink path="codegen/catalog.blood" />.

A second run compares what it generates with what is there, and writes only the files that differ.
Its second line says what changed:

```text
aws/kms: up to date, 7 files unchanged
```

After a change it names the files: `changed types.blood; new pages.blood; removed waiters.blood; 5 unchanged`.
A file an earlier run wrote and this one does not write again is removed. Only a file under one of
the [nine names](#what-it-writes) the generator writes can be removed.

Some directories are refused, with status 4, and nothing is written then:

- A directory that holds a `.blood` file the generator did not write. The first line of a generated
  file does not make a file the generator's: a file under another name, such as `helpers.blood`, is
  someone's own whatever it starts with.
- A directory that holds the generated client of another service, or of the same service under
  another namespace. The message names the client that is there and the one this run writes.
- A directory that is not empty and holds none of the generator's files.

[In a project of your own](/guide/your-project#any-service) has the same command for a program
outside this repository, where the client is written as a namespace of the program's own package.

### The services {#list}

```sh
blood run aws.codegen.main -- list        # all of them
blood run aws.codegen.main -- list kin    # those with `kin` in a name
```

One line for each service, with a tab between the fields: the directory of its model, the package the
generator names it, its sdkId and its title. The checked-in ones have a fifth field, `checked in`.
`list TEXT` also looks in three names the line does not show: the endpoint prefix, the signing name
and the ARN namespace of the service. `list monitoring` prints one line, that of Amazon CloudWatch.
Three of the ten lines of `list kin`:

```text
firehose	aws.firehose	Firehose	Amazon Kinesis Firehose
kinesis	aws.kinesis	Kinesis	Amazon Kinesis
kinesis-video	aws.kinesisvideo	Kinesis Video	Amazon Kinesis Video Streams
```

`add` compares a name without case, spaces and punctuation, and with or without a leading `aws` or
`amazon`: `kinesis`, `Kinesis` and `Amazon Kinesis` are one service. The names of a service are
tried in this order, and the first that fits decides:

1. the directory of its model;
2. its sdkId;
3. its title;
4. its endpoint prefix, the first label of its host names;
5. its signing name;
6. its ARN namespace;
7. the abbreviation of an sdkId of several words: the first letter of each, with a version kept
   whole.

| Name | Service | Found by |
|---|---|---|
| `logs` | `cloudwatch-logs` | Its endpoint prefix |
| `monitoring` | `cloudwatch` | Its endpoint prefix |
| `states` | `sfn` | Its endpoint prefix |
| `elb` | `elastic-load-balancing` | The abbreviation of `Elastic Load Balancing` |
| `elbv2` | `elastic-load-balancing-v2` | The abbreviation of `Elastic Load Balancing v2` |

A name written in several words is compared with the directory, the sdkId and the title together.
A name that fits none of the seven is then looked for among the parts of the directories: `cognito`
is a part of `cognito-identity`, `cognito-identity-provider` and `cognito-sync`.

A name that fits several services is refused with their directories, and no service is picked by a
part of its name. `cognito`, `lex`, `events` and `elastic load balancing` are such names:

```text
aws.codegen: `events` is the name of several services: cloudwatch-events, eventbridge. Name one by its directory
```

A name that fits none is refused with the closest ones: `kinesiss` is answered with
`Did you mean kinesis?`. `aws` and `amazon` alone match no service, and nothing is suggested for
them.

### Options {#options}

```text
aws.codegen add SERVICE [--project DIR] [--out DIR] [--namespace NAME]
                [--models-commit COMMIT] [--models-url URL] [--models DIR] [--model FILE]
                [--skip-runtime-check] [--no-check]
aws.codegen list [TEXT]
aws.codegen <model.json> <out-dir>
aws.codegen help
```

The value of an option is the next argument, or what follows `=` in the same one. An option without
a value takes no `=`: `--no-check=1` is refused with status 2.
`blood run aws.codegen.main -- help` prints the usage on standard output and exits with status 0.
So do `-h` and `--help`, after `add` and `list` as well.

| Option | What it does |
|---|---|
| `--project DIR` | The project the client is written into. The default is the current directory. A workspace whose `aws/package.blood` is the runtime gets the package `aws.<name>`. Any other project needs a `package.blood`, and gets a namespace of its own package: see [In a project of your own](/guide/your-project#any-service) |
| `--out DIR` | Where the files go, relative to the project unless the path is absolute. The default is `aws/<name>`. A directory outside the project is written too, but the project does not compile it there: `blood check` is not run, and the closing line says so |
| `--namespace NAME` | The namespace of the client in a project that fetches the runtime. The default is `<package>.aws.<name>`. A name under `aws.` is refused there, and so is the namespace of the package itself: name one below it. The option is refused in a workspace that holds the runtime |
| `--models-commit COMMIT` | Fetches the model at another commit of AWS's models: the full id, forty hexadecimal digits in lower case. The catalog describes the pinned commit only, so the size and the SHA-256 are not checked then, and the model has to be at the same path |
| `--models-url URL` | Another place than GitHub that serves the models repository, as `URL/<commit>/models/...`. It takes an `https://` address with a host, or a `file:///` address of a directory of this machine. An address with a user name or a password, a query, a fragment or a space is refused with status 2. At the pinned commit the size and the SHA-256 are checked all the same |
| `--models DIR` | Reads the model from the `models` directory of a checkout on this machine, the newest version of the service. Nothing is fetched |
| `--model FILE` | Reads one model file of this machine. Nothing is fetched, and the service need not be named |
| `--skip-runtime-check` | Does not look in the project's `package.lock` for the runtime and its version |
| `--no-check` | Does not run `blood check` on what was written |

`--model` and `--models` exclude each other, and neither goes with `--models-commit` or
`--models-url`. With any of them, the model that was read has to be the model of the service that was
named: the id of its service shape is compared with the catalog's.

With `--model`, with `--models` and with a `--models-commit` that is not the pinned one, the size
and the SHA-256 of the model are not checked. A line on standard error says so, before anything is
made of the model:

```text
aws.codegen: kms-2014-11-01.json was not checked against the catalog: the size and the SHA-256 it has are those of the models at commit b62fee37db08daa9e8155b8217b59c755bf40ea0
```

The download is `curl`'s, so the proxy and certificate settings of the environment apply
(`HTTPS_PROXY`, `NO_PROXY`). `curl` is started so that it does not read `~/.curlrc` and does not
expand braces or brackets in the address. Only the scheme of the address is spoken, through
redirects too, and at most five redirects are followed. A download that fails with a
timeout or with an answer such as 503 is tried again, up to three times (`--retry 3`).

### A model that is not checked {#unchecked}

Nothing vouches for a model from a file, or from a mirror at another commit, but where it came
from. The generator writes names of a model into Blood source, so it holds every model to the same
rules, checked or not:

- The id of every shape has to be `namespace#Name`, with a name that is an identifier: an ASCII
  letter or `_`, then ASCII letters, digits and `_`. A model with any other shape id is refused with
  status 3, and nothing is written.
- The names of members, operations, waiters and errors are built again from their ASCII letters and
  digits, and so are the package and the service from the sdkId.
- Every other string of a model goes into a string literal or behind a comment. Control characters
  are replaced with spaces in what goes behind a comment, line breaks among them, so no text of a
  model ends a comment. The same is done to what the command prints of a model.

### Exit statuses {#exit}

| Status | Meaning |
|---|---|
| 0 | The client was written. Standard output says what was generated and what changed |
| 1 | A file could not be read or written, the model could not be fetched, or what was fetched is not the model that was asked for |
| 2 | The arguments were wrong, the service is not in the catalog, or the project is not one the client can be written into |
| 3 | The model is refused, and nothing was written. A model one of whose shape ids is not an identifier is such a model |
| 4 | The directory holds files the generator did not write, or another generated client, and nothing was written |
| 5 | The service is a package of this library already, and nothing was written |
| 6 | The client was written, and `blood check` did not pass on it or could not be run |

Status 5 is for a project that fetches the runtime: it is told the `blood pkg add` line of the
checked-in package. In a clone, `add sqs` writes `aws/sqs` again as it is checked in. The reasons go
to standard error.

### The catalog {#catalog}

<SourceLink path="codegen/index.blood" /> is compiled into the generator. It names one commit of
[aws/api-models-aws](https://github.com/aws/api-models-aws), the `COMMIT` of
`scripts/fetch-models.sh`, and has one line for each service of that commit: its directory, its API
version, its sdkId, its title, the id of its service shape, its endpoint prefix, its signing name
and its ARN namespace, each empty where the model has none, and the size in bytes and the SHA-256 of
its model file. `blood run aws.codegen.main -- pin` prints the commit.

`add` fetches `models/<directory>/service/<version>/<directory>-<version>.json` at that commit from
`raw.githubusercontent.com`. It asks `curl` for no more bytes than the catalog says, and refuses a
file of another size or another SHA-256 with status 1. So the same release of the generator always
generates from the same bytes, whatever the models repository holds by then.

## One model, directly

The generator is an ordinary Blood program:

```sh
blood run aws.codegen.main -- <model.json> <out-dir>
```

It writes the package into `<out-dir>` as it is, without a check, and this is what `scripts/generate.sh`
runs. It prints one line that sums up the package, or the reason it refuses the model. The line also
counts the paginated operations and the waiters, and names those it could not write with the reason.

## What it writes

<span class="capitalize">{{ $word($facts.package_files.length) }}</span> files, up to two more
where the model has paginated operations or waiters, and for Amazon S3 a third. This is the whole
`package.blood` of `aws.sqs`:

<<< @/.vitepress/excerpts/generated-package.blood

| File | Holds |
|---|---|
| `package.blood` | The package's name, its one dependency, `aws`, and the capabilities it hands on to it |
| `service.blood` | The `service`, one function for each operation, with the model's documentation |
| `types.blood` | Every structure and union the operations reach, and the structures of the errors |
| `enums.blood` | Every enum, as a structure with one `value`, a constant for each value, and the traits it travels by |
| `errors.blood` | A constant for each error code the model names, the enum `Modeled` of those errors and `of`, which [reads the members of an error](/guide/errors#members) |
| `endpoint_rules.blood` | The endpoint rule set of the model, which says [where a call goes](/guide/endpoints), and the functions with which operations hand it members of their input |
| `pages.blood` | Only where the model has paginated operations: a function for each, which [gives the next page](/guide/pagination-concurrency#pages) |
| `waiters.blood` | Only where the model has waiters: a function for each, which [calls its operation until the answer is the one waited for](/guide/pagination-concurrency#waiters) |
| `presign.blood` | For Amazon S3 alone: a function for each operation but the one that answers with events, which gives the request as a [presigned URL](/guide/s3#presigned) |

There is no implementation in the first six: nothing that encodes, sends or decodes. That is written
by derivers when the package is compiled. The functions of `pages.blood` and `waiters.blood` are
written out, a few lines each, and call the service. Those of `presign.blood` are one line each,
and call `aws.Call.presign` through the runtime. The service of `aws.sqs` starts like this:

<<< @/.vitepress/excerpts/generated-service-json.blood

[Generated packages](/reference/generated-packages) goes through each file and each protocol's form.

## Names {#names}

| In the model | In Blood | Rule |
|---|---|---|
| The service id `DynamoDB`, `Secrets Manager` | package `aws.dynamodb`, `aws.secretsmanager` | Lower case, without spaces or dashes |
| | service `DynamoDb`, `SecretsManager` | UpperCamel, acronyms folded |
| The operation `SendMessage` | `send_message` | snake_case |
| The operation `GetObject`, whose answer holds a stream of bytes | `get_object`, `get_object_stream` | Two functions: the second hands the body over [as it arrives](/guide/streams) |
| The member `QueueUrl`, `MD5OfMessageBody` | `queue_url`, `md5_of_message_body` | snake_case; an acronym is one word |
| The member `Type` | `r#type` | A keyword of Blood takes the raw form |
| The structure `SendMessageRequest` | `SendMessageRequest` | As it is. A name that would shadow one of Blood's, such as `Option`, gets `Shape` appended |
| The enum value `PAY_PER_REQUEST` | `BillingMode.PAY_PER_REQUEST` | SCREAMING_SNAKE_CASE |
| The error `QueueDoesNotExist` | `error.QUEUE_DOES_NOT_EXIST` | SCREAMING_SNAKE_CASE |

Two members or two operations that would get the same name are told apart with a number: `name`,
`name_2`.

## What the generator does not generate

**Whole services.** It refuses a model it cannot serve whole, and says why. Among its reasons: a
protocol it does not speak, a service that takes neither a SigV4 signature nor a bearer token, a big
number in a CBOR body. On the models of {{ $facts.measured.models.date }} it refuses
{{ $t.refused_services === 0 ? 'none' : $n($t.refused_services) }} of {{ $n($t.services) }}.

**Single operations.** An operation the generator cannot get right is left out, and the rest of the
service is generated. The service file says so in a comment where the operation would be, and the
client's page on this site lists them. {{ $n($t.skipped_operations) }} {{ $t.skipped_operations === 1 ? 'operation' : 'operations' }} in {{ $word($t.services_with_skipped) }} {{ $t.services_with_skipped === 1 ? 'service' : 'services' }}:

<CoverageNumbers show="skips" />

[Limits](/project/limits#streaming) names it, with the other forms of event streams the generator
would skip if a model had them.

## Every service at once

To see how far the generator and the runtime carry, generate everything into a scratch workspace and
type-check the lot:

```sh
scripts/generate.sh --all api-models-aws/models /tmp/all-aws
```

On the models of {{ $facts.measured.models.date }} that is {{ $n($t.generated_services) }} services
and {{ $n($t.generated_lines) }} lines of Blood. Generating takes
{{ $facts.measured.timings.generate_all }}; type-checking all of it is what takes time, and CI spreads
it over {{ $word($facts.ci.shards) }} machines. `/tmp/all-aws/report.tsv` says what became of each model.

<ProtocolBars />

## Very large services

A client is a `service` declaration that `@derive(aws.Client)` implements. Blood bounds the work of one
derive, and that deriver looks at every type its operations reach. For the largest services
({{ $list($facts.coverage.written_out.clients.map((c) => c.title)) }}) the generator writes the
implementation out instead: the same code the deriver would have written. It does the same for the
JSON of a structure too wide for `@derive(std.Json)` and
for the JSON of a structure with a float among its members. Nothing changes for the caller. See
[Generated packages](/reference/generated-packages#written-out).

## Updating the models

`scripts/fetch-models.sh` pins one commit of AWS's models, so that everyone generates the same code.
To try newer models, name another commit, regenerate, and read the diff:

```sh
MODELS_COMMIT=<commit> scripts/fetch-models.sh newer-models
scripts/generate.sh newer-models/models
git diff --stat aws/
```

When it is good, change `COMMIT` in <SourceLink path="scripts/fetch-models.sh" /> in the same change.

<Badge type="warning" text="coming in 0.7.0" /> On the `main` branch the [catalog](#catalog) has to
follow, in the same change. `scripts/index-models.sh` writes it from a whole checkout of the models at
the new commit:

```sh
scripts/fetch-models.sh api-models-aws
scripts/index-models.sh api-models-aws/models
```

It refuses a checkout of another commit, one narrowed to some services and one with changed files. It
says `codegen/index.blood written` or `up to date`, with the number of services.
`scripts/check-add-client.sh` fails while `COMMIT` and the catalog disagree. To try one service at a
newer commit without touching the catalog, `add` takes `--models-commit`.
The coverage numbers of this site come from the same snapshot: see
[This website](/project/website#numbers).
