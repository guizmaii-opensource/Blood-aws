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
            aws.Call.Live(config),                                // endpoint rules, headers, error decoding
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

Clients for **S3, EC2, IAM, STS, SQS, SNS, DynamoDB, Lambda, EventBridge Scheduler and
EventBridgeV2** are checked in, and the generator writes one for **every one of AWS's 459
services**. It is a proof of concept: see [Limits](#limits).

The guide and the reference are a website, in [`docs/`](docs/): see [Documentation](#documentation).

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
| `aws/` | `aws` | The runtime, in pure Blood: errors, configuration, the awsJson, restJson1, restXml, awsQuery, ec2Query and rpcv2Cbor protocols, an XML and a CBOR reader and writer, the endpoint rules engine (`aws.rules`), retries, idempotency tokens, a SigV4 signer, bearer tokens, and the derivers (`aws.Client`, `aws.RestInput`, `aws.RestOutput`, `aws.Xml`, `aws.Query`, `aws.Cbor`, `aws.HttpValue`) |
| `aws/crt/` | `aws.crt` | The binding to the CRT: `shim.c` and the layers that provide transport, signing and credentials |
| `aws/s3/`, `aws/ec2/`, `aws/iam/`, `aws/sts/`, `aws/sqs/`, `aws/sns/`, `aws/dynamodb/`, `aws/lambda/`, `aws/scheduler/`, `aws/eventbridgev2/` | `aws.s3`, ... | Generated clients. Do not edit |
| `codegen/` | `aws.codegen` | The generator: Smithy JSON in, a Blood package out |
| `conformance/` | `aws.conformance` | Runs the endpoint tests the AWS models carry: see [What is tested](#what-is-tested) |
| `examples/` | `examples` | Nine runnable programs, and the snippets the website shows |
| `docs/` | | The research write-up, and the [documentation website](#documentation) |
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
the region and `AWS_ENDPOINT_URL`. A service declared by hand may leave the rules out and
gets the regional pattern.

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

# The nine examples against AWS Emulator, AWS's own local emulator
scripts/install-aws-emulator.sh    # once, on Debian or Ubuntu; checks the package's signature
scripts/integration.sh
```

`scripts/integration.sh` needs the `aws-emulator` command, `curl`, and the AWS CLI, with which
it makes the IAM role of `examples.scheduler`. On another system, install
[AWS Emulator](https://github.com/aws/aws-emulator) the way its guide says. See
[End to end](#end-to-end).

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
| `examples.iam.main` | Asks STS who is calling; creates, reads, tags, lists and assumes a role, gives it an inline policy, has a second role of that name refused | Creates and deletes the role `/blood-aws/blood-aws-example-role` |
| `examples.sns.main` | Subscribes a queue to a topic, publishes with message attributes, receives the message from the queue, lists the subscription | Creates and deletes a topic and a queue named `blood-aws-example-fanout` |
| `examples.ec2.main` | Lists regions and zones; creates a VPC, a subnet and a security group with two ingress rules, finds them by tag and filter | Creates and deletes them. Starts no instance |

## In a project of your own

Blood has no registry. A package is a folder of a Git repository, `blood pkg add` fetches it
as source at a tag or a commit, `package.lock` pins the commit and a hash of the files, and
nothing is distributed compiled. A fetched package also gets no capability it was not handed:
every package here declares `.Clock`, `.Env` and `.Random`, and `aws.crt` needs `allow_ffi`.

```sh
scripts/build-crt.sh && sudo scripts/install-crt.sh   # the CRT, where a fetched package finds it

blood pkg add REPO --tag TAG --path aws     --caps Clock,Env,Random
blood pkg add REPO --tag TAG --path aws/crt --name aws.crt --caps Clock,Env,Random --allow-ffi
blood pkg add REPO --tag TAG --path aws/sqs --name aws.sqs --caps Clock,Env,Random
```

`scripts/check-consumer.sh` does this on every push, with a program of its own. Three things
are missing for `REPO` to be this repository on GitHub:

- Blood 0.0.19 does not fetch it: its commits have SHA-256 ids, and Blood reads SHA-1 ids only
  (`Git revision ... not found`). A copy with SHA-1 ids works, and the history converts with
  `git fast-export --all | git fast-import`.
- There is no release tag yet.
- Only the ten checked-in clients can be named; another service is generated into the
  repository first.

## What is tested

`blood test` runs 455 tests. With the other checks:

| Check | Command | What it shows |
|---|---|---|
| Runtime | `blood test aws` | Endpoint rules (Smithy's own tests of the rules language's functions among them), headers, error decoding, retry policy and timing, idempotency tokens, configuration and credentials from the environment, the protocols (members in the path, the query, the headers, a JSON, an XML or a CBOR body, payloads, forms), the XML and the CBOR reader and writer, the derivers, clients called from parallel tasks. The awsQuery, ec2Query and rpcv2Cbor tests are Smithy's own protocol tests, and the CBOR reader also reads the examples of RFC 8949. All against a scripted transport, with no network |
| SigV4 test vectors | `blood test aws` | The pure Blood signer and the CRT signer both reproduce AWS's published signatures, including the Amazon S3 examples, and agree with each other on SDK-shaped requests |
| CRT binding | `blood test aws/crt` | Requests over a real socket to an in-test server, error mapping, refusal of malformed input |
| Generator | `blood test codegen` | Reading models, naming, breaking recursive structures, skipping what cannot be generated, rendering, and the generated SQS, DynamoDB, Scheduler, Lambda, S3, STS, SNS, IAM, EC2 and EventBridgeV2 clients called against a fake `aws.Call` with the requests and responses of the API references, with service answers recorded in botocore's test suite and, for EventBridgeV2, with answers written from its model; and where the ten clients send their calls and what they sign for, through the real `aws.Call.Live` |
| C shim under sanitizers | `scripts/check-shim.sh` | `shim.c` driven from C, concurrently, through its timeout and failure paths, under ASan + UBSan and under TSan, linked against CRT builds instrumented the same way. No reports, and no CRT thread left after a runtime is freed |
| Every client | `scripts/generate.sh --all`, `scripts/check-clients.sh` | All 459 generated services type-check together with the runtime |
| Endpoint rules | `blood run aws.conformance.main -- MODELS GENERATED` | The 14,917 endpoint tests the AWS models carry pass on the rule set of each of the 459 models, and pass again on the rule set each of the 459 generated packages carries. Every generated operation is then asked where it goes, the way `aws.Call.Live` asks: 458 of the 459 services reach an endpoint for every operation (see [Limits](#limits) for the one that does not) |
| End to end | `scripts/integration.sh` | The nine examples against AWS Emulator: see below |
| From another project | `scripts/check-consumer.sh` | A program outside the workspace adds the runtime, the binding and a client with `blood pkg add` from a Git tag, is refused until it grants their capabilities, then type-checks, builds against an installed CRT and sends a signed request |
| The website's snippets | `blood test examples` | Every snippet of the guide compiles, and the functions it shows do what the pages say |

### End to end

The examples run against [AWS Emulator](https://github.com/aws/aws-emulator), AWS's own local
emulator. They reach it the way they reach AWS: over TLS, trusting the certificate it
publishes (`AWS_CA_BUNDLE`), with the keys it makes for the run, which the CRT's default chain
reads from a shared credentials file.

It verifies every signature itself, with the signer of the AWS SDK for Rust, and the run ends
with a request signed with another secret, which it has to refuse. It also enforces what the
services enforce: EventBridge Scheduler there refuses a schedule group without an idempotency
token, and a schedule whose role does not exist or cannot be assumed by
`scheduler.amazonaws.com`. The first was a gap in the client and the second in its example;
both are closed. In the same way SNS there delivers to no queue whose policy does not let the
topic send, and STS lets nobody assume a role that does not trust them.

One thing is still **not** verified: a signed request accepted by AWS itself. The environment
this was built in has no AWS credentials. Requests to the real SQS and KMS endpoints were
answered by AWS with `UnrecognizedClientException`, which exercises TLS, proxying, the request
format and error decoding against the real services. That the signatures are right rests on
the published test vectors and on AWS Emulator verifying the requests actually sent. Running
`examples.list.main` with real credentials would close that gap.

## CI

[`.github/workflows/ci.yml`](.github/workflows/ci.yml) runs on every push, modelled on
zio-aws's workflow: the core first, the examples against a local AWS emulator, then every
generated client in parallel shards, and one final job to require.

| Job | What it does |
|---|---|
| Check, test, lint | `blood check`, `blood test`, `blood lint`, the nine examples built against the CRT, and `scripts/check-consumer.sh` |
| C shim under sanitizers | `scripts/check-shim.sh` |
| Examples against AWS Emulator | `scripts/install-aws-emulator.sh`, then `scripts/integration.sh` |
| Generate every client | The checked-in packages are what the generator writes from the pinned models; then all 459 services are generated, and the models' endpoint tests are run on the models and on the generated packages |
| Type-check all clients (1 to 4) | Four shards that type-check them |
| CI | Succeeds when every job above did: the one check to require on a branch |

Blood's version comes from `workspace.blood`, AWS's models from the commit in
`scripts/fetch-models.sh`, and the actions are pinned by commit, which Dependabot keeps current.

A second workflow, [`.github/workflows/website.yml`](.github/workflows/website.yml), builds the
[documentation website](#documentation) on every push.

## Adding a service

Every service can be generated: the runtime speaks awsJson 1.0 and 1.1, restJson1, restXml,
awsQuery, ec2Query and rpcv2Cbor, which are all the protocols of AWS's models.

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
| restJson1 | 274 | 10,729 | Lambda, API Gateway, EKS, Bedrock, IoT, EventBridge Scheduler |
| awsJson1_1 | 102 | 5,652 | KMS, ECS, Kinesis, Secrets Manager, SSM, CloudWatch Logs |
| awsJson1_0 | 55 | 1,719 | DynamoDB, SQS, Step Functions |
| awsQuery | 15 | 1,197 | IAM, STS, SNS, RDS, CloudFormation, Auto Scaling, ELB, SES, Redshift, ElastiCache |
| ec2Query | 1 | 869 | EC2 |
| restXml | 4 | 461 | S3, S3 Control, CloudFront, Route 53 |
| rpcv2Cbor | 8 | 318 | EventBridgeV2, CloudWatch Omni, AWS Context, AWS Assurance |
| **Generated** | **459 of 459** | **20,945 of 20,978** | 1.54 million lines of Blood, all of which type-check |

No service is refused. A service that offers several protocols is generated with the one the
generator prefers, and rpcv2Cbor is its last choice: the 41 services that offer it next to
awsJson speak awsJson. The 33 operations that are left out all have an event stream: see
[Limits](#limits).

A client is a `service` declaration that `@derive(aws.Client)` implements. Blood bounds the
work of one derive, and that deriver looks at every type its operations reach, so for the
largest services (EC2 with its 869 operations, SageMaker, Connect, QuickSight) the generator
writes the implementation out instead. The two forms are the same code. Blood's own JSON
deriver has such a bound too, which a structure of about a hundred members exhausts: for the
five such structures, in QuickSight, Security Hub and Oracle Database@AWS, the generator
writes `impl std.Json` out the same way.

How a call is authenticated comes from the model as well. Nearly all are signed with SigV4.
The 49 operations a caller makes before having credentials, STS `AssumeRoleWithWebIdentity`
and the sign-in operations of Cognito and IAM Identity Center among them, are sent without a
signature. The two services that take a bearer token and nothing else, CodeCatalyst among
them, get it from the layer `aws.Call.Bearer(signing_name, token)`, which can also hand a
token to a service that takes either, as Amazon Bedrock does with its API keys.

## Limits

- **rpcv2Cbor has met no service.** Its CBOR reader and writer pass the examples of RFC 8949
  and the cases of Smithy's protocol tests, and the EventBridgeV2 client is called against a
  scripted transport. But no request of this protocol has been sent to AWS, and AWS Emulator
  has none of the 8 services that speak nothing else (the models `assurance`,
  `cloudwatchomni`, `context`, `elb-proxy`, `eventbridgev2`, `partnercentral-marketing`,
  `partnercentral-revenue-measurement` and `startups`). A model with a `bigInteger` or a
  `bigDecimal` in a CBOR body would be refused; none has one.
- **Bearer tokens are brought, not found.** `aws.Call.Bearer` sends the token the program
  gives it and never refreshes it. Nothing reads one from an IAM Identity Center session.
- **Nothing streams.** A request or response body is whole in memory, an S3 object included
  (`aws.Blob`). The generator skips the operations it cannot get right, 33 in 20 services, all
  with an event stream: S3 `SelectObjectContent`, Lambda `InvokeWithResponseStream`, Kinesis
  `SubscribeToShard`, Bedrock Runtime `ConverseStream`, the operations of Transcribe Streaming.
- **S3 is the plain path.** Requests to a bucket or an access point, addressed the way S3's
  endpoint rules say (virtual-hosted, path-style, FIPS, dual stack), signed the way S3 wants,
  with `Content-MD5` where S3 requires a checksum. Not there: presigned URLs, the flexible
  checksums (CRC32, SHA-256), directory buckets (S3 Express signs with a session) and
  Multi-Region Access Points (SigV4A), which are refused before anything is sent, transfer
  acceleration, following a redirect to the bucket's region, and a transfer manager. Access
  points on Outposts are untested, and S3 Control does not take an Outposts ARN apart the
  way the SDKs do. An error S3 sends after answering 200 fails the call, but `Call.Retry`
  does not send the request again: it has seen a 200. `WriteGetObjectResponse`, the answer
  of an S3 Object Lambda function, goes to the host S3's rules name for it, with a signed
  hash of its body where the model would let the body travel unsigned; it is tested against a
  scripted transport only.
- **Only SigV4.** An endpoint that can be signed with nothing else is refused with
  `UnsupportedAuth`: the six operations of CloudFront KeyValueStore, the global endpoints of
  EventBridge (`PutEvents` with an `EndpointId`) and the multi-region ones of SES, all SigV4A.
- **Endpoints follow the rule sets, with three gaps.** The rules never learn the account of
  the credentials, so DynamoDB and EventBridgeV2 stay on their regional endpoints and never
  use the ones per account. DynamoDB's batch and transaction operations do not hand the rules
  their table ARNs (`smithy.rules#operationContextParams`). And the rule set is parsed again
  for every call, which costs 7 microseconds for SQS and 150 for S3, whose rules are 120 KB:
  there is no cache.
- With `Config.endpoint_url` an S3 bucket always goes in the path, the way emulators and most
  proxies want it, where the SDKs would put it in the host name unless told otherwise.
- No pagination helpers or waiters.
- A union is a structure of optional members; nothing checks that exactly one is set.
- Every operation fails with one `aws.Error`, matched by code. Per-operation error types are
  not generated.
- Calls block: a call holds a Blood worker thread until the CRT answers. Calls made at once
  are spelled out with `std.tasks.par_map` or `fork`, as `examples/sqs.blood` does.
- Credentials come from the CRT's default chain or from static keys. SSO profiles need the
  workaround above.
- Linux only. The CRT is built from source by a script.
- Blood cannot fetch this repository from GitHub yet, and there is no release: see
  [In a project of your own](#in-a-project-of-your-own).
- Blood itself is early pre-alpha and makes no compatibility promise. This was written against
  0.0.19.

[docs/research.md](docs/research.md) lists what it would take to turn this into an SDK.

## Documentation

[`docs/`](docs/) is a website, built with VitePress: a guide, a page for each checked-in
client and for each file of the runtime, a searchable table of all 459 services, and the
research write-up. Its numbers are computed from the sources and from the generator's report,
and its code is quoted from files the Blood compiler checks.

```sh
cd docs
npm ci
npm run dev      # or: npm run build && npm run preview
```

[`.github/workflows/website.yml`](.github/workflows/website.yml) builds it on every push,
which checks its links, and publishes it from the default branch to GitHub Pages, at
<https://guizmaii-opensource.github.io/Blood-aws/>, once Pages is switched on for the
repository (Settings, Pages, Source: GitHub Actions).

## License

[Apache License 2.0](LICENSE). The generated clients derive from AWS's
[API models](https://github.com/aws/api-models-aws), which are under the same license: see
[NOTICE](NOTICE). Programs built with `aws.crt` link the AWS Common Runtime, s2n-tls and
AWS-LC, which carry their own licenses.
