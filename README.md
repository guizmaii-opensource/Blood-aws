# blood-aws

A proof of concept of a native AWS SDK for [Blood](https://github.com/anomalyco/blood), in the
spirit of [zio-aws](https://github.com/zio/zio-aws): one generated client per AWS service,
provided as a layer, on top of AWS's own C runtime.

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
            aws.crt.Native,
            aws.crt.Live(aws.crt.Options.from_env()),             // transport, SigV4, credentials: the AWS CRT
            aws.Call.Live(config),                                // endpoint, headers, error decoding
            aws.Call.Retry(aws.RetryPolicy { max_attempts: 3 }),  // an "aspect": wraps every call
            aws.s3.S3.Live,                                       // the clients, derived at compile time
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

Clients for **S3, SQS, DynamoDB, Lambda and EventBridge Scheduler** are checked in, and the
generator writes one for **430 of AWS's 459 services**. It is a proof of concept: see
[Limits](#limits).

## What the research found

The full write-up is in [docs/research.md](docs/research.md). In brief:

- **C is the right target, but there is no AWS SDK for C.** The thing to bind is the **AWS
  Common Runtime (CRT)**: the C libraries under most official AWS SDKs. It provides HTTP, TLS,
  SigV4 signing and the default credential chain.
- **Not the Rust SDK, and not the C++ one.** Neither has a C ABI. Each of their roughly 21,000
  operations would need a C wrapper and then a Blood binding, to reuse code that is itself
  generated from models. Generating Blood from the models directly is less work.
- **Service clients come from AWS's Smithy models**, the way they do in the AWS SDKs for Swift
  and Kotlin. A generator written in Blood turns a model into a Blood package.
- **Blood's derivers do the rest.** A generated package holds only declarations: types, and a
  `service` whose operations carry an `@aws.op` attribute. The `aws.Client` deriver writes the
  client layer from that at compile time. A service declared by hand gets a client the same
  way, with no generator.
- **Blood's services and layers map onto ZIO's almost one to one**: `needs` is `R`, `fails` is
  `E`, a layer is a `ZLayer`, a layer wrapping the service it provides is an aspect.

## How it fits together

```text
        your code            needs { aws.s3.S3 }
            |
     aws.s3.S3.Live          derived at compile time from the service declaration
            |
        aws.Call             Call.Live(config), wrapped by Call.Retry(policy), Call.Logged
            |
 aws.Signer + aws.Transport  interfaces, in pure Blood
            |
      aws.crt.Live           one C file (aws/crt/shim.c) over the AWS CRT
```

| Path | Package | What it is |
|---|---|---|
| `aws/` | `aws` | The runtime, in pure Blood: errors, configuration, the awsJson, restJson1 and restXml protocols, an XML reader and writer, retries, idempotency tokens, a SigV4 signer, and the derivers (`aws.Client`, `aws.RestInput`, `aws.RestOutput`, `aws.Xml`, `aws.HttpValue`) |
| `aws/crt/` | `aws.crt` | The binding to the CRT: `shim.c` and the layers that provide transport, signing and credentials |
| `aws/s3/`, `aws/sqs/`, `aws/dynamodb/`, `aws/lambda/`, `aws/scheduler/` | `aws.s3`, ... | Generated clients. Do not edit |
| `codegen/` | `aws.codegen` | The generator: Smithy JSON in, a Blood package out |
| `examples/` | `examples` | Six runnable programs |
| `scripts/` | | Building the CRT, generating, and the checks below |
| `.github/` | | [CI](#ci) |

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
@aws.api(sdk_id: "Scheduler", endpoint_prefix: "scheduler", signing_name: "scheduler", protocol: "restJson1", version: "2021-06-30")
pub shareable service Scheduler {
    @aws.op(name: "DeleteSchedule", method: "DELETE", uri: "/schedules/{Name}")
    fn delete_schedule(input: DeleteScheduleInput) -> DeleteScheduleOutput fails { aws.Error }
    // ...
}
```

## Try it

Needs Linux (developed and tested on x86-64), `git`, `cmake`, `ninja` or `make`, and Clang 16
or newer.

```sh
# Blood 0.0.19
curl -fsSLO https://github.com/anomalyco/blood/raw/HEAD/tools/install/install.sh
sh install.sh --version 0.0.19
export PATH="$HOME/.blood/bin:$PATH"

# The CRT, built from pinned tags into aws/crt/vendor. About a minute on four cores, once.
scripts/build-crt.sh

# Unit tests of every package
blood test

# The six examples against a local AWS emulator
scripts/integration.sh
```

`scripts/integration.sh` uses [AWS Emulator](https://github.com/aws/aws-emulator) when it is
installed and [moto](https://github.com/getmoto/moto) otherwise; `BLOOD_AWS_EMULATOR=aws-emulator`
or `=moto` picks one. See [Two emulators](#two-emulators).

To run an example against a real account, set a region and have credentials where the CRT's
default chain looks: the `AWS_*` environment variables, a profile in `~/.aws` (static keys,
`role_arn`, `credential_process`), a web identity token, or a container or instance role.

```sh
AWS_REGION=eu-west-1 blood run examples.list.main
```

IAM Identity Center (SSO) profiles are not in that chain as of aws-c-auth 1.2.1. With one, hand
the session's credentials over through the environment:

```sh
eval "$(aws configure export-credentials --profile my-sso-profile --format env)"
```

| Example | What it does | Writes to the account |
|---|---|---|
| `examples.list.main` | Lists SQS queues and DynamoDB tables, following pagination by hand | No |
| `examples.handwritten.main` | KMS `GenerateRandom` and `ListKeys`, from a service declared by hand | No |
| `examples.sqs.main` | Sends, sends three more in parallel, receives, deletes, matches a typed error | Creates and deletes the queue `blood-aws-example` |
| `examples.dynamodb.main` | Puts and reads an item, has a conditional put refused | Creates and deletes the table `blood-aws-example` |
| `examples.scheduler.main` | Creates, reads, updates, lists, tags and deletes a schedule | Creates and deletes the schedule group `blood-aws-example`. Needs an IAM role of that name that EventBridge Scheduler may assume |
| `examples.s3.main` | Puts, heads and reads an object, a range of it, tags, a copy, a two-part multipart upload, a paged listing, a batch delete | Creates and deletes a bucket: name one of your own with `BLOOD_AWS_EXAMPLE_BUCKET` |

## What is tested

`blood test` runs 286 tests. With the other checks:

| Check | Command | What it shows |
|---|---|---|
| Runtime | `blood test aws` | Endpoint resolution, headers, error decoding, retry policy and timing, idempotency tokens, configuration and credentials from the environment, the three protocols (members in the path, the query, the headers, a JSON or an XML body, payloads), the XML reader and writer, the derivers, clients called from parallel tasks. All against a scripted transport, with no network |
| SigV4 test vectors | `blood test aws` | The pure Blood signer and the CRT signer both reproduce AWS's published signatures, including the Amazon S3 examples, and agree with each other on SDK-shaped requests |
| CRT binding | `blood test aws/crt` | Requests over a real socket to an in-test server, error mapping, refusal of malformed input |
| Generator | `blood test codegen` | Reading models, naming, breaking recursive structures, skipping what cannot be generated, rendering, and the generated SQS, DynamoDB, Scheduler, Lambda and S3 clients called against a fake `aws.Call` with the requests and responses of the API references |
| C shim under sanitizers | `scripts/check-shim.sh` | `shim.c` driven from C, concurrently, through its timeout and failure paths, under ASan + UBSan and under TSan, linked against CRT builds instrumented the same way. No reports, and no CRT thread left after a runtime is freed |
| Every client | `scripts/generate.sh --all`, `scripts/check-clients.sh` | All 430 generated services type-check together with the runtime |
| End to end | `scripts/integration.sh` | The six examples against AWS Emulator and against moto: see below |

### Two emulators

The examples run against two local emulators, which check different things.

**[AWS Emulator](https://github.com/aws/aws-emulator)** is AWS's own. It is reached the way AWS
is: over TLS, trusting the certificate it publishes (`AWS_CA_BUNDLE`), with the keys it makes
for the run, which the CRT's default chain reads from a shared credentials file. It verifies
every signature itself, with the signer of the AWS SDK for Rust, and the run ends with a
request signed with another secret, which it has to refuse. It also enforces what the services
enforce: EventBridge Scheduler there refuses a schedule group without an idempotency token, and
a schedule whose role does not exist or cannot be assumed by `scheduler.amazonaws.com`. The
first was a gap in the client and the second in its example; both are closed.

**moto** accepts any signature, so it runs behind `scripts/sigv4_check_proxy.py`, a proxy that
recomputes each request's signature with botocore (the signer of boto3 and the AWS CLI) and
refuses a mismatch. That is a second, independent check of the signatures, S3's rules included.

AWS Emulator is the stricter of the two and would be enough alone. moto stays because it
installs with `pip` anywhere, where AWS Emulator needs AWS's package:

```sh
scripts/install-aws-emulator.sh    # Debian or Ubuntu; checks the package's signature
```

`scripts/integration.sh` needs `python3`, and for AWS Emulator the AWS CLI, with which it
makes the IAM role of `examples.scheduler`.

One thing is still **not** verified: a signed request accepted by AWS itself. The environment
this was built in has no AWS credentials. Requests to the real SQS and KMS endpoints were
answered by AWS with `UnrecognizedClientException`, which exercises TLS, proxying, the request
format and error decoding against the real services. That the signatures are right rests on
the published test vectors, on AWS Emulator's verification and on botocore's. Running
`examples.list.main` with real credentials would close that gap.

## CI

[`.github/workflows/ci.yml`](.github/workflows/ci.yml) runs on every push, modelled on
zio-aws's workflow: the core first, the examples against a local emulator, then every
generated client in parallel shards, and one final job to require.

| Job | What it does |
|---|---|
| Check, test, lint | `blood check`, `blood test`, `blood lint`, and the six examples built against the CRT |
| C shim under sanitizers | `scripts/check-shim.sh` |
| Examples against AWS Emulator, against moto | `scripts/integration.sh`, once for each |
| Generate every client | The checked-in packages are what the generator writes from the pinned models; then all 430 services are generated |
| Type-check all clients (1 to 4) | Four shards that type-check them |
| CI | Succeeds when every job above did: the one check to require on a branch |

Blood's version comes from `workspace.blood`, AWS's models from the commit in
`scripts/fetch-models.sh`, and the actions are pinned by commit, which Dependabot keeps current.

## Adding a service

Any service that speaks awsJson 1.0 or 1.1, restJson1 or restXml can be generated:

```sh
scripts/fetch-models.sh api-models-aws    # AWS's models at the pinned commit
scripts/generate.sh api-models-aws/models
```

`scripts/generate.sh` lists the services to generate: add a line for a new one, and depend on
its package. The same model always gives the same bytes, so after a model update `git diff`
shows what changed in the API. Or declare the operations you need by hand, as
[examples/handwritten.blood](examples/handwritten.blood) does for KMS.

To see how far the generator carries, generate everything it supports into a scratch
workspace and type-check the lot:

```sh
scripts/generate.sh --all api-models-aws/models /tmp/all-aws
```

On the models of 2026-12-22:

| Protocol | Services | Operations | Among them |
|---|---:|---:|---|
| restJson1 | 270 | 10,219 | Lambda, API Gateway, EKS, Bedrock, IoT, EventBridge Scheduler |
| awsJson1_1 | 102 | 5,652 | KMS, ECS, Kinesis, Secrets Manager, SSM, CloudWatch Logs |
| awsJson1_0 | 54 | 1,631 | DynamoDB, SQS, Step Functions |
| restXml | 4 | 460 | S3, S3 Control, CloudFront, Route 53 |
| **Generated** | **430 of 459** | **17,962 of 20,978** | 1.28 million lines of Blood, all of which type-check |

The other 29 services are refused with the reason: 15 speak awsQuery (IAM, STS, SNS, RDS,
CloudFormation), one ec2Query (EC2), 8 only rpcv2Cbor, 2 are not signed with SigV4, and 3 have
a JSON structure wider than Blood's JSON deriver expands within its step budget (QuickSight,
Security Hub, Oracle Database@AWS).

## Limits

- **No awsQuery, ec2Query or rpcv2Cbor.** That leaves out 24 services, among them IAM, STS,
  SNS, RDS, CloudFormation and EC2.
- **Nothing streams.** A request or response body is whole in memory, an S3 object included
  (`aws.Blob`). The generator skips the operations it cannot get right, 36 in 20 services: 31
  with an event stream (S3 `SelectObjectContent`, Lambda `InvokeWithResponseStream`, Bedrock
  Runtime `ConverseStream`), 4 with a JSON document in a header, and S3's
  `WriteGetObjectResponse`, which goes to S3 Object Lambda.
- **S3 is the plain path.** Virtual-hosted or path-style requests to a bucket, signed the way
  S3 wants, with `Content-MD5` where S3 requires a checksum. Not there: presigned URLs, the
  flexible checksums (CRC32, SHA-256), access points, Outposts, S3 Express session
  authentication, multi-region access points (SigV4A), transfer acceleration, dual-stack and
  FIPS endpoints, following a redirect to the bucket's region, and a transfer manager. An
  error S3 sends after answering 200 fails the call, but `Call.Retry` does not send the
  request again: it has seen a 200.
- Endpoints are `https://{service}.{region}.{partition suffix}` or an override. The endpoint
  rule sets in the models are not evaluated, so services with one global endpoint (CloudFront,
  Route 53) need `Config.endpoint_url`.
- No pagination helpers or waiters.
- A union is a structure of optional members; nothing checks that exactly one is set.
- Every operation fails with one `aws.Error`, matched by code. Per-operation error types are
  not generated.
- Calls block: a call holds a Blood worker thread until the CRT answers. Calls made at once
  are spelled out with `std.tasks.par_map` or `fork`, as `examples/sqs.blood` does.
- Credentials come from the CRT's default chain or from static keys. SSO profiles need the
  workaround above.
- Linux only. The CRT is built from source by a script.
- Blood itself is early pre-alpha and makes no compatibility promise. This was written against
  0.0.19.

[docs/research.md](docs/research.md) lists what it would take to turn this into an SDK.

## License

[Apache License 2.0](LICENSE). The generated clients derive from AWS's
[API models](https://github.com/aws/api-models-aws), which are under the same license: see
[NOTICE](NOTICE). Programs built with `aws.crt` link the AWS Common Runtime, s2n-tls and
AWS-LC, which carry their own licenses.
