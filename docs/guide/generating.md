---
title: Generating a service
description: Generate the client of any supported AWS service from its Smithy model with scripts/generate.sh, and what the generator writes.
---

# Generating a service

AWS publishes a machine-readable model of every service, in
[Smithy](https://smithy.io)'s JSON form, at
[aws/api-models-aws](https://github.com/aws/api-models-aws). The generator of this project, written in
Blood, turns one model into one Blood package.

{{ $facts.clients.length }} packages are checked in. Any other service that speaks
{{ $list($spoken) }} is two commands and one line away.

## Add a service to the workspace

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

## One model, directly

The generator is an ordinary Blood program:

```sh
blood run aws.codegen.main -- <model.json> <out-dir>
```

It prints one line that sums up the package, or the reason it refuses the model. On the branch of
0.6.0, in no release, the line also counts the paginated operations and the waiters, and names
those it could not write with the reason.

## What it writes

<span class="capitalize">{{ $word($facts.package_files.length) }}</span> files, and on the branch of
0.6.0, in no release, up to two more, and for Amazon S3 on the branch of 0.7.0 a third. This is the whole `package.blood` of `aws.sqs`:

<<< @/.vitepress/excerpts/generated-package.blood

| File | Holds |
|---|---|
| `package.blood` | The package's name, its one dependency, `aws`, and the capabilities it hands on to it |
| `service.blood` | The `service`, one function for each operation, with the model's documentation |
| `types.blood` | Every structure and union the operations reach. On the branch of 0.5.0, in no release, the structures of the errors too |
| `enums.blood` | Every enum, as a structure with one `value`, a constant for each value, and the traits it travels by |
| `errors.blood` | A constant for each error code the model names. On the branch of 0.5.0, in no release, also the enum `Modeled` of those errors and `of`, which [reads the members of an error](/guide/errors#members) |
| `endpoint_rules.blood` | The endpoint rule set of the model, which says [where a call goes](/guide/endpoints), and the functions with which operations hand it members of their input |
| `pages.blood` | On the branch of 0.6.0, in no release, and only where the model has paginated operations: a function for each, which [gives the next page](/guide/pagination-concurrency#pages) |
| `waiters.blood` | On the branch of 0.6.0, in no release, and only where the model has waiters: a function for each, which [calls its operation until the answer is the one waited for](/guide/pagination-concurrency#waiters) |
| `presign.blood` | On the branch of 0.7.0, in no release, and for Amazon S3 alone: a function for each operation but the one that answers with events, which gives the request as a [presigned URL](/guide/s3#presigned) |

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
JSON of a structure too wide for `@derive(std.Json)` and, on the branch of 0.5.0 and in no release,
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
The coverage numbers of this site come from the same snapshot: see
[This website](/project/website#numbers).
