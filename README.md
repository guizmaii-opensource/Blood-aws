# blood-aws

A proof of concept of a native AWS SDK for [Blood](https://github.com/anomalyco/blood), in the
spirit of [zio-aws](https://github.com/zio/zio-aws): one generated client per AWS service,
provided as a layer, on top of AWS's own C runtime.

```blood
fn run(queue_url: str) needs { aws.sqs.Sqs } fails { aws.Error } {
    aws.sqs.Sqs.send_message(aws.sqs.SendMessageRequest {
        queue_url: queue_url.clone(),
        message_body: "hello from Blood",
    })?

    let received = aws.sqs.Sqs.receive_message(aws.sqs.ReceiveMessageRequest {
        queue_url: queue_url.clone(),
        wait_time_seconds: .Some(2),
    })?
    // ...
}

pub fn main() -> u8 needs { std.sys.Host } {
    try {
        let config = aws.Config.from_env()?
        provide {
            aws.crt.Native,
            aws.crt.Live(aws.crt.Options.from_env()),             // transport, SigV4, credentials: the AWS CRT
            aws.Call.Live(config),                                // endpoint, headers, error decoding
            aws.Call.Retry(aws.RetryPolicy { max_attempts: 3 }),  // an "aspect": wraps every call
            aws.sqs.Sqs.Live,                                     // the client, derived at compile time
        } {
            run("https://sqs.eu-west-1.amazonaws.com/123456789012/my-queue")?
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

It works today for SQS, DynamoDB and a hand-declared slice of KMS. It is a proof of concept:
see [Limits](#limits).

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
        your code            needs { aws.sqs.Sqs }
            |
   aws.sqs.Sqs.Live          derived at compile time from the service declaration
            |
        aws.Call             Call.Live(config), wrapped by Call.Retry(policy), Call.Logged
            |
 aws.Signer + aws.Transport  interfaces, in pure Blood
            |
      aws.crt.Live           one C file (aws/crt/shim.c) over the AWS CRT
```

| Path | Package | What it is |
|---|---|---|
| `aws/` | `aws` | The runtime, in pure Blood: errors, configuration, the awsJson protocol, retries, a SigV4 signer, and the `aws.Client` deriver |
| `aws/crt/` | `aws.crt` | The binding to the CRT: `shim.c` and the layers that provide transport, signing and credentials |
| `aws/sqs/`, `aws/dynamodb/` | `aws.sqs`, `aws.dynamodb` | Generated clients. Do not edit |
| `codegen/` | `aws.codegen` | The generator: Smithy JSON in, a Blood package out |
| `examples/` | `examples` | Four runnable programs |
| `scripts/` | | Building the CRT, generating, and the checks below |

## Try it

Needs Linux (developed and tested on x86-64), `git`, `cmake`, `ninja` or `make`, and Clang 16
or newer. `python3` is needed for the emulator run only.

```sh
# Blood 0.0.19
curl -fsSLO https://github.com/anomalyco/blood/raw/HEAD/tools/install/install.sh
sh install.sh --version 0.0.19
export PATH="$HOME/.blood/bin:$PATH"

# The CRT, built from pinned tags into aws/crt/vendor. About a minute on four cores, once.
scripts/build-crt.sh

# Unit tests of every package
blood test

# The four examples against a local AWS emulator
scripts/integration.sh
```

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

## What is tested

| Check | Command | What it shows |
|---|---|---|
| Runtime | `blood test aws` | Endpoint resolution, headers, error decoding, retry policy and timing, configuration and credentials from the environment, JSON for blobs and timestamps, the client deriver, clients called from parallel tasks. All against a scripted transport, with no network |
| SigV4 test vectors | `blood test aws` | The pure Blood signer and the CRT signer both reproduce AWS's published signatures, and agree with each other on SDK-shaped requests |
| CRT binding | `blood test aws/crt` | Requests over a real socket to an in-test server, error mapping, refusal of malformed input |
| Generator | `blood test codegen` | Reading models, naming, breaking recursive structures, skipping streams, rendering, and the generated SQS and DynamoDB clients called against a fake `aws.Call` |
| C shim under sanitizers | `scripts/check-shim.sh` | `shim.c` driven from C, concurrently, through its timeout and failure paths, under ASan + UBSan and under TSan, linked against CRT builds instrumented the same way. No reports, and no CRT thread left after a runtime is freed |
| End to end | `scripts/integration.sh` | The generated SQS and DynamoDB clients and the hand-declared KMS client against the moto emulator. A proxy in front of moto recomputes every request's signature with botocore and refuses any mismatch |

One thing is **not** verified: a signed request accepted by AWS itself. The environment this
was built in has no AWS credentials. Requests to the real SQS and KMS endpoints were answered
by AWS with `UnrecognizedClientException`, which exercises TLS, proxying, the request format
and error decoding against the real services; the signatures are covered by the published test
vectors and by botocore's independent computation. Running `examples.list.main` with real
credentials would close that gap.

## Adding a service

Any service that speaks awsJson 1.0 or 1.1 can be generated:

```sh
git clone --depth 1 https://github.com/aws/api-models-aws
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

On the models of 2026-12-22 that is 157 services and 7,371 operations in 518,000 lines of
Blood, and 156 of the 157 type-check. `odb` does not: two of its structures have 104 members,
more than Blood's JSON deriver expands within its step budget.

## Limits

- **awsJson 1.0 and 1.1 only.** That is 157 of AWS's 459 services and about 35% of all
  operations. restJson1 (most other services), restXml (S3), awsQuery and ec2Query are not
  implemented.
- No streaming, event streams, pagination helpers or waiters. Operations that stream are
  skipped by the generator: 4 of the 7,375 awsJson operations.
- Idempotency tokens are not filled in when the caller leaves them unset.
- A union is a structure of optional members; nothing checks that exactly one is set.
- Endpoints are `https://{service}.{region}.{partition suffix}` or an override. The endpoint
  rule sets in the models (FIPS, dual stack, per-service rules) are not evaluated.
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
