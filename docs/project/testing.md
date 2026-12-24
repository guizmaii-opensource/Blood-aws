---
title: What is tested
description: The tests behind blood-aws - unit tests, SigV4 test vectors, the C shim under sanitizers, every generated client, the examples against AWS Emulator - and the one thing that is not verified.
---

# What is tested

`blood test` runs {{ $n($facts.tests.total) }} tests, and none of them touches the network.

| Package | Tests |
|---|---:|
| `aws` (the runtime) | {{ $n($facts.tests.aws) }} |
| `aws.crt` (the binding) | {{ $n($facts.tests['aws.crt']) }} |
| `aws.codegen` (the generator, and the generated clients) | {{ $n($facts.tests['aws.codegen']) }} |
| `examples` (the snippets of this site) | {{ $n($facts.tests.examples) }} |

With the other checks:

| Check | Command | What it shows |
|---|---|---|
| Runtime | `blood test aws` | Headers, error decoding, retry policy and timing, idempotency tokens, configuration and credentials from the environment, the protocols (members in the path, the query, the headers, a JSON or an XML body, payloads, forms), the XML reader and writer, the derivers, clients called from parallel tasks. The awsQuery and ec2Query tests are Smithy's own protocol tests. All against a scripted transport, with no network |
| SigV4 test vectors | `blood test aws` | The signer written in Blood and the CRT's signer both reproduce AWS's published signatures, including the Amazon S3 examples, and agree with each other on SDK-shaped requests |
| CRT binding | `blood test aws/crt` | Requests over a real socket to a server inside the test, error mapping, refusal of malformed input |
| Generator | `blood test codegen` | Reading models, naming, breaking recursive structures, skipping what cannot be generated, rendering; and the generated SQS, DynamoDB, Scheduler, Lambda, S3, STS, SNS, IAM and EC2 clients called against a fake `aws.Call`, with the requests and responses of the API references and with service answers recorded in botocore's test suite |
| C shim under sanitizers | `scripts/check-shim.sh` | `shim.c` driven from C, concurrently, through its timeout and failure paths, under ASan with UBSan and under TSan, linked against CRT builds instrumented the same way. No reports, and no CRT thread left after a runtime is freed |
| Every client | `scripts/generate.sh --all`, `scripts/check-clients.sh` | All {{ $n($t.generated_services) }} generated services type-check together with the runtime |
| End to end | `scripts/integration.sh` | The {{ $facts.examples.length }} examples against AWS Emulator |
| This site's snippets | `blood test examples` | Every snippet of the guide compiles, and the functions they show do what the pages say |

CI runs all of it on every push: see [Contributing and CI](/project/contributing#ci).

## End to end

The examples run against [AWS Emulator](https://github.com/aws/aws-emulator), AWS's own local
emulator. They reach it the way they reach AWS: over TLS, trusting the certificate it publishes
(`AWS_CA_BUNDLE`), with the keys it makes for the run, which the CRT's default chain reads from a
shared credentials file.

It verifies every signature itself, with the signer of the AWS SDK for Rust, and the run ends with a
request signed with another secret, which it has to refuse.

It also enforces what the services enforce, and that found real gaps:

- EventBridge Scheduler there refuses a schedule group without an idempotency token. That was a gap in
  the client, and is why [the client fills tokens in](/guide/idempotency).
- It refuses a schedule whose role does not exist or cannot be assumed by `scheduler.amazonaws.com`.
  That was a gap in the example.
- SNS there delivers to no queue whose policy does not let the topic send.
- STS lets nobody assume a role that does not trust them.

## Not verified {#not-verified}

One thing is still **not** verified: a signed request accepted by AWS itself.

The environment this was built in has no AWS credentials. Requests to the real SQS and KMS endpoints
were answered by AWS with `UnrecognizedClientException`, which exercises TLS, proxying, the request
format and error decoding against the real services. That the signatures are right rests on the
published test vectors, and on AWS Emulator verifying the requests that are actually sent.

Running `examples.list.main` with real credentials would close that gap. It only reads:

```sh
AWS_REGION=eu-west-1 blood run examples.list.main
```

## What "generated" does and does not mean

{{ $n($t.generated_services) }} clients are generated and type-check. {{ $facts.clients.length }} of
them are called by tests with recorded requests and answers, and by the examples against the emulator.
For the others, what is known is that the declarations compile against the runtime, and that the
runtime's handling of each protocol is tested. Whether every member of every operation of every service
travels as that service expects is not something a type checker can show.
