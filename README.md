<div align="center">

<a href="https://guizmaii-opensource.github.io/blood-aws/">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="docs/assets/banner-dark.svg">
    <img src="docs/assets/banner-light.svg" alt="blood-aws: AWS, native in Blood." width="440">
  </picture>
</a>

<p>
  <b>blood-aws</b> is an unofficial AWS SDK for the <a href="https://github.com/anomalyco/blood">Blood</a> language:<br>
  one client for each AWS service, generated from AWS's Smithy models and provided as a layer,<br>
  on top of the AWS Common Runtime.
</p>

<p>
  <a href="https://github.com/guizmaii-opensource/blood-aws/actions/workflows/ci.yml"><img src="https://github.com/guizmaii-opensource/blood-aws/actions/workflows/ci.yml/badge.svg?branch=main" alt="CI"></a>
  <a href="https://github.com/guizmaii-opensource/blood-aws/actions/workflows/website.yml"><img src="https://github.com/guizmaii-opensource/blood-aws/actions/workflows/website.yml/badge.svg?branch=main" alt="Website"></a>
  <a href="https://github.com/guizmaii-opensource/blood-aws/releases/latest"><img src="https://img.shields.io/github/v/release/guizmaii-opensource/blood-aws?color=dc1f3a" alt="Latest release"></a>
  <a href="https://github.com/anomalyco/blood"><img src="https://img.shields.io/badge/Blood-0.0.23-dc1f3a" alt="Blood 0.0.23"></a>
  <a href="LICENSE"><img src="https://img.shields.io/badge/license-Apache_2.0-blue" alt="License: Apache 2.0"></a>
</p>

<p>
  <a href="https://guizmaii-opensource.github.io/blood-aws/"><b>Documentation</b></a> ·
  <a href="https://guizmaii-opensource.github.io/blood-aws/guide/getting-started">Getting started</a> ·
  <a href="https://guizmaii-opensource.github.io/blood-aws/services/">All 459 services</a> ·
  <a href="https://guizmaii-opensource.github.io/blood-aws/guide/your-project">In your project</a> ·
  <a href="https://guizmaii-opensource.github.io/blood-aws/project/limits">Limits</a>
</p>

</div>

> [!WARNING]
> **Early days, on a pre-alpha language.** Blood makes no compatibility promise, and this is
> written against 0.0.23. No request has been accepted by AWS itself yet: the project has no
> AWS credentials, so the signatures rest on AWS's published test vectors and on AWS Emulator
> checking every request. Linux and macOS, and Windows inside a clone only. [Limits](#limits)
> has the rest.

## What it looks like

A function says which services it needs and how it fails. What stands behind them is decided
once, in `main`.

```blood
fn run(bucket: str, queue_url: str) needs { aws.s3.S3, aws.sqs.Sqs } fails { aws.Error } {
    let put = aws.s3.S3.put_object(aws.s3.PutObjectRequest {
        bucket: bucket.clone(),
        key: "notes/hello.txt",
        body: .Some(aws.Blob.from_text("hello from Blood")),
        content_type: .Some("text/plain"),
    })?

    let _ = aws.sqs.Sqs.send_message(aws.sqs.SendMessageRequest {
        queue_url: queue_url.clone(),
        message_body: "notes/hello.txt is there, ETag ${put.e_tag ?? "?"}",
    })?
}

pub fn main() -> u8 needs { std.sys.Host } {
    try {
        let config = aws.Config.from_env()?
        provide {
            // Transport, SigV4 and credentials: the AWS Common Runtime.
            aws.crt.Native,
            aws.crt.Live(aws.crt.Options.from_env()),
            // Endpoint rules, headers, error decoding. The retry wraps every call.
            aws.Call.Live(config),
            aws.Call.Retry(aws.RetryPolicy { max_attempts: 3 }),
            // The clients, derived at compile time.
            aws.s3.S3.Live,
            aws.sqs.Sqs.Live,
        } {
            run("my-bucket", "https://sqs.eu-west-1.amazonaws.com/123456789012/my-queue")?
        }
        0
    } catch {
        e => {
            std.sys.Stdio.eprintln(e.describe())
            1
        },
    }
}
```

An answer does not have to be whole before it is read. A model on Amazon Bedrock answers a
few words at a time, and an S3 object of any size comes piece by piece, the same way:

```blood
fn ask(request: aws.bedrockruntime.ConverseStreamRequest) needs { aws.bedrockruntime.BedrockRuntime, aws.Call, std.sys.Stdio } fails { aws.Error } {
    let answer = aws.bedrockruntime.BedrockRuntime.converse_stream(request)?
    defer answer.close()
    loop {
        let .Some(event) = answer.next()? else { break }
        if event is .ContentBlockDelta(block) {
            if block.delta is .Text(piece) {
                std.sys.Stdio.write_out(piece) ?? ()
            }
        }
    }
}
```

A union of a model, such as the events here and the text inside one, is an `enum` since 0.5.0.
In 0.4.0 it was a structure of optional members: see [Limits](#limits).

A listing comes a page at a time, from a function generated for each paginated operation:

```blood
fn queue_urls() -> Vec<str> needs { aws.sqs.Sqs } fails { aws.Error } {
    let all: Vec<str> = []
    let pages = aws.Pages.of(aws.sqs.ListQueuesRequest { max_results: .Some(100) })
    while aws.sqs.pages.list_queues(mut pages)? is .Some(page) {
        for url in page.queue_urls ?? [] {
            all.push(url.clone())
        }
    }
    all
}
```

A request body does not have to be whole before it is sent either. This copies an object of
any size from one bucket to another, with a piece of it in memory at a time:

```blood
fn copy(from: str, to: str, key: str) needs { aws.s3.S3, aws.Call } fails { aws.Error } {
    let object = aws.s3.S3.get_object_stream(aws.s3.GetObjectRequest { bucket: from.clone(), key: key.clone() })?
    defer object.close()
    let size = (object.output.content_length ?? 0).to_u64()
    let upload = aws.s3.S3.put_object_upload(
        aws.s3.PutObjectRequest { bucket: to.clone(), key: key.clone() },
        aws.UploadOptions { length: .Some(size) },
    )?
    defer upload.close()
    loop {
        let .Some(piece) = object.next()? else { break }
        upload.write(piece)?
    }
    let _ = upload.finish()?
}
```

## What you get

- **Every AWS service.** A generator written in Blood turns
  [AWS's Smithy models](https://github.com/aws/api-models-aws) into Blood packages: 459 of 459
  services and 20,977 of 20,978 operations. Clients for S3, EC2, IAM,
  STS, SQS, SNS, DynamoDB, Lambda, Bedrock Runtime, EventBridge Scheduler and EventBridgeV2 are
  checked in, and the others are [one command away](#every-service).
- **All seven protocols, in pure Blood.** awsJson 1.0 and 1.1, restJson1, restXml, awsQuery,
  ec2Query and rpcv2Cbor, with an XML and a CBOR reader and writer of their own.
- **Response streaming.** An S3 object of any size is read piece by piece, and a stream of
  events one event at a time: Bedrock `ConverseStream`, Lambda `InvokeWithResponseStream`,
  CloudWatch Logs `StartLiveTail`. A slow reader slows the server down instead of filling
  memory.
- **Request streaming.** A request body that is a stream of bytes is written piece by piece:
  an upload to S3 of any size with `put_object_upload`, and the same for 14 operations in 10
  services. A slow service slows the writer down. Such an upload is sent once, and never
  retried.
- **Calls that go both ways, over HTTP/2.** An operation that is sent events while it answers
  with events returns an `aws.Duplex`: `send`, `end`, `answer`, `close`. Each event is signed
  after the one before it. Generated for 9 operations in 6 services, Amazon Transcribe's
  `StartStreamTranscription` among them. Not yet tried against any
  service: see [Limits](#limits).
- **Pagination and waiters, generated.** A function that gives the next page for each of the
  4,088 paginated operations of AWS's models, and one for each of their 443 waiters.
- **Typed errors.** Every operation fails with one `aws.Error`, and `error.of(e)` of each
  generated package tells which error of the model it is, with its members: 6,051 errors in
  456 services. A union of a model is an `enum`.
- **Retries like the SDKs'.** `aws.Call.Retry.Standard` and `aws.Call.Retry.Adaptive`: full
  jitter, `Retry-After`, a retry quota, and a rate limit for a service that throttles. An
  error a model marks retryable is retried, and so is one Amazon S3 sends after a 200.
- **Flexible checksums and presigned URLs for Amazon S3.** A request whose body is at hand
  carries a CRC32, or the checksum of the algorithm it names, and an answer that states a
  checksum is checked. `aws.s3.presign` has a function for each of 114 operations.
- **AWS's C runtime underneath.** HTTP, TLS, Signature Version 4 and the default credential
  chain are the AWS Common Runtime, the code under most official AWS SDKs. The whole boundary
  is one C file, with 35 functions for Blood to call.
- **Clients made of declarations.** A generated package holds types and a `service`. The
  `aws.Client` deriver writes the client from them at compile time, and does the same for a
  service you declare by hand.
- **Layers all the way.** Retries, logging and endpoint discovery are layers that wrap every call of every service
  at once. To test, swap one: a fake `aws.Call`, a virtual clock, fixed randomness. No mocking
  library, no network.
- **Endpoints from the models.** Each client carries the endpoint rule set of its service, and
  an interpreter of Smithy's rules language resolves every call: global services, FIPS, dual
  stack, the ways S3 addresses a bucket, the endpoints of an account for DynamoDB and three
  other services.
- **New in 0.6.0: the rest of S3 and of signing.** Signature Version 4A through the CRT, for S3
  Multi-Region Access Points and the few other endpoints that take nothing else. S3 directory
  buckets, with a layer that asks for their sessions. A checksum in a trailer behind a body
  that is written piece by piece to S3. A transfer manager for S3, `aws.s3transfer`. A layer
  that follows an S3 bucket to the region it is in, `aws.Call.S3Redirect`. The presigned URL
  that EC2 `CopySnapshot` and nine operations of RDS, Neptune and DocumentDB take for a copy
  from another region.
- **New in 0.6.0: the rest of credentials and of endpoints.** Profiles that sign in through IAM
  Identity Center (SSO) or `aws login`, and a bearer token from an IAM Identity Center
  session. The S3 and STS endpoint settings of the AWS SDKs: acceleration, addressing style,
  `use_arn_region`, regional endpoints. Endpoint discovery for the operations of DynamoDB that
  allow it, when `endpoint_discovery` asks for it. A twelfth checked-in client,
  `aws.s3control`, with the Outposts ARNs of S3 Control.
- **New in 0.7.0: distribution.** The client of any of the 459 services in one command:
  `blood run aws.codegen.main -- add <service>` in a clone, `scripts/add-client.sh` in a project
  of your own. The model is fetched at a pinned commit and checked by size and SHA-256 against
  a catalog. The AWS Common Runtime built with each release, for Linux x86-64 and arm64, macOS
  arm64 and Windows x86-64: `scripts/install-crt.sh --prebuilt --version v0.7.0` checks an
  archive and installs it. One rule for versions. No change of 0.7.0 breaks source code.
- **Tested.** 1,133 tests, AWS's SigV4 test vectors, Smithy's protocol tests, the 14,917 endpoint
  tests of AWS's models, the C code under sanitizers, and eleven example programs against
  AWS Emulator on every push.

## Quick start

You need Linux (x86-64 or arm64) or macOS (arm64), `git`, `cmake`, `ninja` or `make`, and
Clang 16 or newer.

```sh
# Blood 0.0.23
curl -fsSLO https://github.com/anomalyco/blood/raw/HEAD/tools/install/install.sh
sh install.sh --version 0.0.23
export PATH="$HOME/.blood/bin:$PATH"

git clone https://github.com/guizmaii-opensource/blood-aws.git
cd blood-aws

# The AWS Common Runtime, built from pinned tags into aws/crt/vendor.
# About a minute on four cores, once.
scripts/build-crt.sh

# The tests of every package
blood test

# The eleven examples against AWS Emulator, AWS's own local emulator.
# The installer is for Debian and Ubuntu, and checks the package's signature.
scripts/install-aws-emulator.sh
scripts/integration.sh
```

`scripts/integration.sh` needs the `aws-emulator` command, `curl` and the AWS CLI. On another
system, install [AWS Emulator](https://github.com/aws/aws-emulator) the way its guide says.

To run an example against a real account, set a region and have credentials where the CRT's
default chain looks: the `AWS_*` environment variables, a profile in `~/.aws` (static keys,
`role_arn`, `credential_process`), a web identity token, or a container or instance role.

```sh
AWS_REGION=eu-west-1 blood run examples.list.main
```

Since 0.6.0 the chain reads a profile that signs in through IAM Identity Center (SSO) or
`aws login`, and renews the token of an `sso-session`. No such profile has been answered with
credentials in a test. A role assumed over such a profile (`role_arn` with a `source_profile`
that signs in through IAM Identity Center) is not resolved. For that one, hand the credentials
over through the environment:

```sh
eval "$(aws configure export-credentials --profile my-profile --format env)"
```

<details>
<summary><b>The eleven examples, and what each one writes to an account</b></summary>

<br>

| Example | What it does | Writes to the account |
|---|---|---|
| `examples.list.main` | Lists SQS queues and DynamoDB tables, a page at a time, with the generated `pages` functions | No |
| `examples.handwritten.main` | KMS `GenerateRandom` and `ListKeys`, from a service declared by hand | No |
| `examples.sqs.main` | Sends, sends three more in parallel, receives, deletes, matches an error by its code | Creates and deletes the queue `blood-aws-example` |
| `examples.dynamodb.main` | Puts and reads an item, has a conditional put refused and reads the item that was there from the error, with `error.of` | Creates and deletes the table `blood-aws-example` |
| `examples.scheduler.main` | Creates, reads, updates, lists, tags and deletes a schedule | Creates and deletes the schedule group `blood-aws-example`. Needs an IAM role of that name that EventBridge Scheduler may assume |
| `examples.s3.main` | Puts, heads and reads an object, a range of it, the object once more through a presigned URL, tags, a copy, a two-part multipart upload read back as it arrives, an object written as it comes and read back, a paged listing, a batch delete, and an object of 5 MiB moved up and down with the transfer manager | Creates and deletes a bucket: name one of your own with `BLOOD_AWS_EXAMPLE_BUCKET` |
| `examples.iam.main` | Asks STS who is calling; creates, reads, tags, lists and assumes a role, gives it an inline policy, has a second role of that name refused | Creates and deletes the role `/blood-aws/blood-aws-example-role` |
| `examples.sns.main` | Subscribes a queue to a topic, publishes with message attributes, receives the message from the queue, lists the subscription | Creates and deletes a topic and a queue named `blood-aws-example-fanout` |
| `examples.ec2.main` | Lists regions and zones; creates a VPC, a subnet and a security group with two ingress rules, finds them by tag and filter | Creates and deletes them. Starts no instance |
| `examples.bedrock.main` | Asks a model on Amazon Bedrock a question with `ConverseStream` and with `InvokeModelWithResponseStream`, and reads both answers event by event; has a model that does not exist refused | No. Against AWS itself the two calls are paid for: name a model the account may use with `BLOOD_AWS_EXAMPLE_MODEL` |
| `examples.eventbridgev2.main` | Creates an event bus with EventBridgeV2, an rpcv2Cbor service; waits for it, reads it back, lists it, tags it, puts an event on it, has a second bus of that name refused | Creates and deletes the event bus `blood-aws-example` |

</details>

## In a project of your own

Blood has no registry. A package is a folder of a Git repository, `blood pkg add` fetches it
as source at a tag, and `package.lock` pins the commit and a hash of the files. A fetched
package gets no capability it was not handed: every package here asks for `.Clock`, `.Env` and
`.Random`, and `aws.crt`, which compiles C, for `allow_ffi`.

```sh
# The CRT, where a fetched package finds it: /usr/local/{include,lib}/blood-aws-crt
git clone --depth 1 --branch v0.7.0 https://github.com/guizmaii-opensource/blood-aws.git
(cd blood-aws && scripts/build-crt.sh && sudo scripts/install-crt.sh)

# In your project: the runtime, the binding to the CRT, and one line for each service
REPO=github:guizmaii-opensource/blood-aws@v0.7.0
blood pkg add $REPO --path aws     --caps Clock,Env,Random
blood pkg add $REPO --path aws/crt --name aws.crt --caps Clock,Env,Random --allow-ffi
blood pkg add $REPO --path aws/sqs --name aws.sqs --caps Clock,Env,Random
```

Since 0.7.0 each release carries the CRT built, as an
archive for Linux x86-64 and arm64 (glibc), macOS arm64 (macOS 15 or newer) and Windows x86-64,
with a `SHA256SUMS` file and a GitHub attestation of where it was built. The same script fetches
the archive of your system, checks it and installs it, with no CMake and no C build:

```sh
# Linux, macOS. No sudo in front: the script asks for it once, for the copy.
scripts/install-crt.sh --prebuilt --version v0.7.0
scripts/install-crt.sh --prebuilt --version v0.7.0 --attestation require   # stop if the provenance cannot be checked
sudo scripts/install-crt.sh --remove

# Linux, macOS, Windows (Git Bash): into aws/crt/vendor of a clone, in place of scripts/build-crt.sh
scripts/install-crt.sh --prebuilt --version v0.7.0 --vendor
```

The archive's SHA-256 has to be the one in the release's `SHA256SUMS`, and every file inside has
to match the archive's manifest. When GitHub's CLI `gh` is installed and logged in, GitHub also
has to confirm that the file was built by this repository's release workflow, on GitHub's
runners, from that tag. Without `gh` the install goes ahead on the SHA-256 alone, which says the
file is the release's and not who built it, and the last line says
`BUILD PROVENANCE: NOT CHECKED`. `--source-digest COMMIT` also pins the commit of the tag, and
`--sha256 HEX` a sum you recorded. When no archive fits the system (musl, an older glibc, another
processor, macOS on x86-64) the script installs nothing and exits with status 3. Building from
source stays the default and trusts only the pinned sources. On Windows the archive has one use,
`--vendor` in a clone: a program outside the clone that depends on `aws.crt` from Git does not
link there, because Blood 0.0.23 refuses a directory outside the package on Windows.
[In a project of your own](https://guizmaii-opensource.github.io/blood-aws/guide/your-project)
has the details.

`scripts/check-consumer.sh` does this on every push with a program of its own, which it then
checks, builds and runs. Only the twelve checked-in clients can be named this way.
Since 0.7.0 one command generates the client of any other of the 459 services into
your project, as the namespace `<package>.aws.<name>` of your own package. From a clone it is
`blood run aws.codegen.main -- add kinesis --project DIR`, and without one
`sh add-client.sh kinesis` with [scripts/add-client.sh](scripts/add-client.sh). The clients are
not published generated.
[In a project of your own][site-your-project] explains each step.

## Every service

The runtime speaks all the protocols of AWS's models, so every service can be generated. On
the models of 2026-12-22:

| Protocol | Services | Operations | Among them |
|---|---:|---:|---|
| restJson1 | 274 | 10,754 | Lambda, API Gateway, EKS, Bedrock, IoT, EventBridge Scheduler |
| awsJson1_1 | 102 | 5,655 | KMS, ECS, Kinesis, Secrets Manager, SSM, CloudWatch Logs |
| awsJson1_0 | 55 | 1,720 | DynamoDB, SQS, Step Functions |
| awsQuery | 15 | 1,197 | IAM, STS, SNS, RDS, CloudFormation, Auto Scaling, ELB, SES, Redshift, ElastiCache |
| ec2Query | 1 | 869 | EC2 |
| restXml | 4 | 462 | S3, S3 Control, CloudFront, Route 53 |
| rpcv2Cbor | 8 | 320 | EventBridgeV2, CloudWatch Omni, AWS Context, AWS Assurance |
| **Generated** | **459 of 459** | **20,977 of 20,978** | 1.88 million lines of Blood |

One operation is left out: SageMaker Runtime HTTP/2 `InvokeEndpointWithBidirectionalStream`,
whose events carry a member in the headers of their message. The 23 operations that only
receive a stream of events are generated, Kinesis `SubscribeToShard` over HTTP/2 among them,
and so are the 9 that send events while they receive them, and a second function for each of
the 29 whose answer is a stream of bytes and each of the 14 whose request body is one: see
[Streams][site-streams]. CI type-checks every generated client on every push; generated does
not mean called. [The website][site-services] has a searchable table of every
service.

```sh
# AWS's models, at the pinned commit
scripts/fetch-models.sh api-models-aws

# The checked-in clients, in place
scripts/generate.sh api-models-aws/models

# All 459, into a workspace of their own
scripts/generate.sh --all api-models-aws/models /tmp/all-aws
```

`scripts/generate.sh` lists the services to check in: add a line for a new one, and depend on
its package. Since 0.7.0 `blood run aws.codegen.main -- add kms` fetches the
model of one service at the pinned commit, checks its size and its SHA-256, writes `aws/kms`
and type-checks it, and `blood run aws.codegen.main -- list` prints the 459 services. The
line in `scripts/generate.sh` is then for a client that is to be checked in.
The same model always gives the same bytes, so after a model update `git diff`
shows what changed in the API. Or declare the operations you need by hand, as
[examples/handwritten.blood](examples/handwritten.blood) does for KMS.

## How it fits together

```text
        your code            needs { aws.s3.S3 }
            |
     aws.s3.S3.Live          derived at compile time from the service declaration
            |
        aws.Call             Call.Live(config), wrapped by a retry layer, Call.Logged
            |
 aws.Signer + aws.Transport  interfaces, in pure Blood
            |
      aws.crt.Live           one C file (aws/crt/shim.c) over the AWS CRT
```

Each protocol is one module of the runtime, and the generated code only says where things go:

```blood
@derive(aws.RestInput, Default)
pub struct DeleteScheduleInput {
    @aws.Http(label: "Name")                        // a segment of the path
    pub name: str
    @aws.Http(query: "groupName")                   // a query parameter
    pub group_name: Option<str> = .None
    @aws.Http(query: "clientToken", token: true)    // made by the client when left unset
    pub client_token: Option<str> = .None
}

@derive(aws.Client)
@aws.api(
    sdk_id: "Scheduler", endpoint_prefix: "scheduler", signing_name: "scheduler",
    protocol: "restJson1", version: "2021-06-30", endpoint_rules: aws.scheduler.endpoint_rules,
)
pub shareable service Scheduler {
    @aws.op(name: "DeleteSchedule", method: "DELETE", uri: "/schedules/{Name}")
    fn delete_schedule(input: DeleteScheduleInput) -> DeleteScheduleOutput fails { aws.Error }
    // ...
}
```

| Path | Package | What it is |
|---|---|---|
| `aws/` | `aws` | The runtime, in pure Blood: the protocols, the endpoint rules engine, retries, pagination and waiters, checksums, idempotency tokens, a SigV4 signer that also presigns, bearer tokens, answers read as they arrive, request bodies written piece by piece, the event-stream codec, errors, configuration, and the derivers |
| `aws/crt/` | `aws.crt` | The binding to the CRT: `shim.c`, and the layers that provide transport, signing and credentials |
| `aws/s3transfer/` | `aws.s3transfer` | A transfer manager for Amazon S3, written by hand over the generated client. New in 0.6.0 |
| `aws/s3/`, `aws/sqs/`, ... | `aws.s3`, `aws.sqs`, ... | The twelve checked-in clients. Generated: do not edit. `aws/s3control/` is new in 0.6.0 |
| `codegen/` | `aws.codegen` | The generator: Smithy JSON in, a Blood package out |
| `conformance/` | `aws.conformance` | Runs the endpoint tests AWS's models carry |
| `examples/` | `examples` | Eleven runnable programs, and the snippets the website shows |
| `scripts/` | | Building the CRT, generating, and the checks below |
| `docs/` | | The [website][site], and the [research write-up](docs/research.md) that started this |

### Where a call goes

The model of a service says where it lives, as an endpoint rule set: a small decision tree
over the region, FIPS, dual stack, a custom endpoint and, for a few services, members of the
request. The generator writes it next to the client (`aws/iam/endpoint_rules.blood`), and
`aws.Call.Live` evaluates it for every call with `aws.rules`, an interpreter of the rules
language in pure Blood. The answer is the URL and what to sign for:

| Call | Goes to | Signed for |
|---|---|---|
| IAM, from any commercial region | `iam.amazonaws.com` | `us-east-1` |
| IAM, from `cn-northwest-1` | `iam.cn-north-1.amazonaws.com.cn` | `cn-north-1` |
| SQS in `us-east-1` with `use_fips` | `sqs-fips.us-east-1.amazonaws.com` | `us-east-1` |
| Lambda in `eu-west-1` with `use_dual_stack` | `lambda.eu-west-1.api.aws` | `eu-west-1` |
| S3, bucket `my-bucket` | `my-bucket.s3.eu-west-1.amazonaws.com` | `eu-west-1` |
| S3, bucket `my.bucket` | `s3.eu-west-1.amazonaws.com/my.bucket` | `eu-west-1` |
| S3, an access point ARN in `us-west-2` as the bucket | `name-123456789012.s3-accesspoint.us-west-2.amazonaws.com` | `us-west-2` |
| S3 Control, account `123456789012` | `123456789012.s3-control.eu-west-1.amazonaws.com` | `eu-west-1` |
| Kinesis `PutRecord` with a stream ARN | `123456789012.data-kinesis.eu-west-1.amazonaws.com` | `eu-west-1` |
| Anything, with `endpoint_url` | that URL, an S3 bucket in its path | the client's region |

The regional pattern `https://{service}.{region}.amazonaws.com` is wrong for 102 of the 459
services in some partition, and for 95 of them in the commercial one, so this is what makes
IAM, Route 53, CloudFront, WAF and the newer `api.aws` services reachable without an override.
`aws.Config.from_env` reads `AWS_USE_FIPS_ENDPOINT` and `AWS_USE_DUALSTACK_ENDPOINT` next to
the region and `AWS_ENDPOINT_URL`, and since 0.5.0 `AWS_ACCOUNT_ID_ENDPOINT_MODE`,
`AWS_REQUEST_CHECKSUM_CALCULATION` and `AWS_RESPONSE_CHECKSUM_VALIDATION`.

A call to DynamoDB, DynamoDB Streams, EventBridgeV2 or Kinesis goes to the endpoint of the
account of the credentials, `{account}.ddb.{region}.amazonaws.com` for DynamoDB, when the
credentials name one: `account_id_endpoint_mode: .Disabled` keeps it on the regional
endpoint. The 32 operations of Amazon Timestream that go to a discovered endpoint need the
layer `aws.Call.Discovery`.

Since 0.6.0 `endpoint_discovery: .Enabled`, or
`AWS_ENDPOINT_DISCOVERY_ENABLED=true`, has that layer discover an endpoint for the 46
operations of DynamoDB that allow it too, and a discovered address then stands in for the
endpoint of the account. It is off by default, as in the AWS SDKs. The layer
`aws.Call.S3Redirect` sends a call that S3 refuses because its bucket is in another region
once more, to that region when it is in the partition of the settings, and remembers the
region once S3 has answered there. Nothing is followed without it. `aws.s3control` sends the ARN
of an access point or a bucket on an outpost to `s3-outposts.{region}.amazonaws.com`.

## What is tested

| What | How | What it shows |
|---|---|---|
| The runtime | `blood test aws` | The protocols, against Smithy's own protocol tests for awsQuery, ec2Query and rpcv2Cbor; the CBOR reader on the examples of RFC 8949; the event-stream codec on the test vectors the AWS SDKs share; the rules engine on Smithy's tests of its functions; retries, tokens, errors, configuration, answers read as they arrive, bodies written piece by piece, calls that send events while they are answered. All against a scripted transport, with no network |
| SigV4 | `blood test aws`, `blood test aws/crt` | The signer in Blood and the CRT's both reproduce AWS's published signatures, the Amazon S3 examples included, and agree with each other. The signatures of the events of a stream, computed in Blood, are those of the test vector of the CRT's signer. A presigned URL has the signature of the example in the Amazon S3 API reference and of eleven `query-*` vectors of aws-c-auth |
| The binding | `blood test aws/crt` | Requests over a real socket to a server inside the test, error mapping, refusal of malformed input, responses read while the server is still sending, and HTTP/2 without TLS against a peer the test plays |
| The generator | `blood test codegen` | Reading models, naming, rendering, and the twelve generated clients called against a fake `aws.Call`, most of them with the requests and responses of their API references |
| The C shim | `scripts/check-shim.sh` | `shim.c` driven from C, concurrently, through its timeout and failure paths, through responses read as they arrive and through HTTP/2 without TLS, under ASan + UBSan and under TSan. No reports |
| Every client | `scripts/generate.sh --all`, `scripts/check-clients.sh` | All 459 generated services type-check together with the runtime |
| Endpoints | `blood run aws.conformance.main` | The 14,917 endpoint tests AWS's models carry pass on the models, and again on the rule sets the generated packages carry |
| End to end | `scripts/integration.sh` | The eleven examples against [AWS Emulator](https://github.com/aws/aws-emulator), over TLS. It verifies every signature itself, and has to refuse a request signed with another secret |
| AWS itself, without an account | `scripts/check-real-aws.sh` | One request to the real Amazon SQS, signed with credentials AWS does not know. AWS answers over TLS, verified against the system's trust store, and refuses them |
| From another project | `scripts/check-consumer.sh` | A program outside the workspace fetches the packages with `blood pkg add`, is refused until it grants their capabilities, then builds and sends a signed request |
| The client of any service | `scripts/check-add-client.sh` | New in 0.7.0. The client of Amazon Kinesis is generated into a program outside the workspace, which then builds and runs as far as the connection, to a port nothing listens on. The refusals come with their exit statuses |
| The CRT archives | `scripts/package-crt.sh --build`, `scripts/check-prebuilt.sh --install` | New in 0.7.0. The CRT is built and packed as a release does it, for Linux x86-64 and arm64, macOS arm64 and Windows x86-64. The installer refuses what it must, installs the archive, and a program outside the workspace links against it. With `--vendor` the archive is unpacked into the clone, and an example built on it sends one request to the real Amazon SQS. On Windows only the refusals and the `--vendor` steps run |
| The website | `blood test examples` | Every snippet of the guide compiles and does what its page says |

[`.github/workflows/ci.yml`](.github/workflows/ci.yml) runs all of it on every push, on Linux
x86-64, in about five minutes once its caches are warm. The type check, the tests, the build of
the examples, the request to AWS itself and the program outside the workspace run again on
Linux arm64 and on macOS arm64, and all of those but the last on Windows x86-64. A whole run
is over after about ten minutes.
[What is tested][site-testing] and
[Contributing and CI][site-contributing] have the details.

One thing is **not** verified: a signed request accepted by AWS itself. The project has no AWS
credentials. The request CI sends to the real Amazon SQS is answered by AWS with
`UnrecognizedClientException`, which exercises TLS, the request format and error decoding
against the real service. That the signatures are right rests on the published test vectors
and on AWS Emulator verifying the requests actually sent. Running `examples.list.main`, which
only reads, with real credentials would close that gap.

## Limits

- **Not verified against AWS itself**, as said above.
- **Blood is early pre-alpha** and makes no compatibility promise. A later Blood may not
  compile this.
- **Calls that go both ways, and HTTP/2, have met no service.** The 9 operations that send
  events while they are answered, and Kinesis `SubscribeToShard`, go over HTTP/2. No such call
  has been sent to AWS or to AWS Emulator. HTTP/2 has run against scripted peers on the
  loopback address, without TLS; over TLS it is asked for in the handshake (ALPN `h2`), and
  that has not been run. A connection of HTTP/2 carries one exchange at a time: nothing is
  multiplexed. The events are signed in Blood, not by the CRT, and checked against the CRT's
  test vector. An event with a member in the headers of its message cannot be sent, which
  leaves one operation out. Such a call is never retried.
- **Events that are only read** have met AWS Emulator for one service, Amazon Bedrock
  Runtime; for the others they have met scripted servers.
- **A body written piece by piece gets a checksum from the client in one case**: in a
  trailer, for S3 over HTTPS, since 0.6.0. It is never retried. Amazon S3 wants its length first; a service that signs the
  body, as Glacier and Lambda do, wants its SHA-256 first.
- **SigV4A needs the CRT.** Since 0.6.0 the layers of `aws.crt` sign SigV4A, for S3
  Multi-Region Access Points and the few other endpoints that take nothing else. The signer
  written in Blood refuses such a call. A bearer token is one you bring, or one read from an
  IAM Identity Center session.
- **Presigned URLs for Amazon S3 only**, new in 0.5.0. `aws.s3.presign` has a function for
  each of 114 operations, and `aws.Call.presign` takes a request written by hand. The
  signatures are those of the example in the Amazon S3 API reference, of eleven vectors of
  aws-c-auth and of URLs signed by botocore. One presigned `GET` has met AWS Emulator; none
  has met AWS. Ten operations of EC2, RDS, Neptune and DocumentDB that take a presigned URL of
  themselves, EC2 `CopySnapshot` among them, are given one since 0.6.0.
- **S3 has layers you add.** Directory buckets need the layer `aws.Call.S3Express`. A
  redirect to the region of a bucket is followed with the layer `aws.Call.S3Redirect` and
  not without it, to a region of the same partition alone, and never for a body written
  piece by piece. The transfer manager, `aws.s3transfer`, resumes nothing, copies no
  directory and reports no progress. All of these are new in 0.6.0.
  Since 0.5.0 a request
  whose body is at hand carries a CRC32, or the checksum of the algorithm it names, and an
  answer that states a checksum is checked against its body. That puts new headers on
  `PutObject`, `UploadPart` and `GetObject` by default: a store that speaks S3's protocol and
  refuses them needs `request_checksums: .WhenRequired` and
  `response_checksums: .WhenRequired` in `aws.Config`. An operation that requires a checksum
  is sent a CRC32 either way, where 0.4.0 sent `Content-MD5`.
- **Pagination and waiters are generated, and mostly only type-checked.** 4,088 page
  functions and 443 waiters on today's models. Ten waiters and the pages of seven operations
  are called by tests, against a fake, and two page functions by an example against AWS
  Emulator. None has met AWS.
- **The SDK retry strategies have met no service.** They run against scripted answers, and
  the constants of the adaptive rate limiter were written from memory of how the SDKs behave.
- **The endpoints of an account and endpoint discovery have met no service**, AWS or
  emulator. Timestream needs the layer `aws.Call.Discovery`, and without it its 32 discovered
  operations are refused. Since 0.6.0 there is discovery for the 46 operations of DynamoDB that
  allow it, off unless `endpoint_discovery` is `.Enabled`. It needs the permission
  `dynamodb:DescribeEndpoints`.
- **Nothing of what 0.6.0 added has met AWS.** The trailer and the transfer manager have met AWS Emulator,
  through the S3 example in CI. SigV4A, directory buckets, the SSO and login profiles where
  they are answered with credentials, the presigned URL of a copy, the redirect to the
  region of a bucket, optional endpoint discovery and `aws.s3control` have met nothing but
  scripted peers.
- **Unions are `enum`s since 0.5.0**, which breaks code written for 0.4.0, where a union was
  a structure of optional members. A member this client does not know is read as `Unknown`,
  without its content.
- **One error type.** Every operation fails with one `aws.Error`, and no signature says which
  errors an operation has. `error.of(e)` of each generated package gives the structure of
  the error, with its members.
- **No futures.** A call returns when AWS has answered. The wait keeps no worker of Blood's
  pool, but signing and resolving credentials do.
- **rpcv2Cbor has met AWS Emulator, and not AWS**: EventBridgeV2 answers the example there, for
  seven operations. No request of this protocol has been sent to AWS itself.
- **Windows only inside a clone**: the workspace builds there and its tests pass, but a program
  of your own cannot depend on the packages yet: Blood 0.0.23 refuses the directory the CRT is
  installed in. The CRT is built from source by a script, or since 0.7.0 taken from the archive
  of a release. No install from an archive has been run on macOS or Windows outside CI.

[Limits][site-limits] has every one of them in detail, and the [roadmap][site-roadmap] says
what comes next.

## Documentation

The [website][site] has a guide, a page for each checked-in client and each file of the
runtime, a searchable table of all 459 services, and the research write-up. Its numbers are
computed from the sources, and its code is quoted from files the Blood compiler checks.

- **[Getting started][site-getting-started]**: from nothing to a first program.
- **[Blood in ten minutes][site-blood-concepts]**: services, layers, failures and derivers, for
  readers new to Blood.
- **Using the library**: [wiring a program][site-wiring], [credentials][site-credentials],
  [calling services][site-calling-services], [errors][site-errors], [Amazon S3][site-s3],
  [streams][site-streams], [testing your code][site-guide-testing].
- **More services**: [generating one][site-generating] of the 459, or
  [declaring one by hand][site-handwritten].
- **The project**: [architecture][site-architecture], [what is tested][site-testing],
  [limits][site-limits], [roadmap][site-roadmap], and the [research][site-research] that
  started it: why the CRT, why Smithy, and what was learnt on the way.
- **[Coming from zio-aws][site-zio-aws]**: the two side by side, for Scala developers.

The site is [`docs/`](docs/), built with VitePress:

```sh
cd docs
npm ci
npm run dev      # or: npm run build && npm run preview
```

## License

[Apache License 2.0](LICENSE). The generated clients derive from AWS's
[API models](https://github.com/aws/api-models-aws), which are under the same license: see
[NOTICE](NOTICE). Programs built with `aws.crt` link the AWS Common Runtime, s2n-tls and
AWS-LC, which carry their own licenses.

<div align="center">
<br>
<sub>
An unofficial project. Not affiliated with, endorsed by or sponsored by Amazon Web Services or Anomaly.<br>
Made with 🩸 by <a href="https://github.com/guizmaii">Jules Ivanic</a>
</sub>
</div>

[site]: https://guizmaii-opensource.github.io/blood-aws/
[site-getting-started]: https://guizmaii-opensource.github.io/blood-aws/guide/getting-started
[site-blood-concepts]: https://guizmaii-opensource.github.io/blood-aws/guide/blood-concepts
[site-calling-services]: https://guizmaii-opensource.github.io/blood-aws/guide/calling-services
[site-wiring]: https://guizmaii-opensource.github.io/blood-aws/guide/wiring
[site-credentials]: https://guizmaii-opensource.github.io/blood-aws/guide/credentials
[site-errors]: https://guizmaii-opensource.github.io/blood-aws/guide/errors
[site-s3]: https://guizmaii-opensource.github.io/blood-aws/guide/s3
[site-streams]: https://guizmaii-opensource.github.io/blood-aws/guide/streams
[site-guide-testing]: https://guizmaii-opensource.github.io/blood-aws/guide/testing
[site-generating]: https://guizmaii-opensource.github.io/blood-aws/guide/generating
[site-handwritten]: https://guizmaii-opensource.github.io/blood-aws/guide/handwritten-service
[site-your-project]: https://guizmaii-opensource.github.io/blood-aws/guide/your-project
[site-services]: https://guizmaii-opensource.github.io/blood-aws/services/
[site-architecture]: https://guizmaii-opensource.github.io/blood-aws/project/architecture
[site-testing]: https://guizmaii-opensource.github.io/blood-aws/project/testing
[site-contributing]: https://guizmaii-opensource.github.io/blood-aws/project/contributing
[site-limits]: https://guizmaii-opensource.github.io/blood-aws/project/limits
[site-roadmap]: https://guizmaii-opensource.github.io/blood-aws/project/roadmap
[site-zio-aws]: https://guizmaii-opensource.github.io/blood-aws/project/zio-aws
[site-research]: https://guizmaii-opensource.github.io/blood-aws/research
