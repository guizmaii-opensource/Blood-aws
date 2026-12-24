---
title: Credentials
description: The default credential chain, static keys, a provider of your own, and the workaround for SSO profiles.
---

# Credentials

Every request is signed with Signature Version 4, so every stack needs something that provides
`aws.CredentialsProvider`. There are two ready-made answers, and the service is small enough to write
a third.

<<< @/.vitepress/excerpts/credentials.blood

## The default chain

`aws.crt.Live(options)` provides credentials from the default provider chain of the AWS Common
Runtime. It looks at:

- the environment: `AWS_ACCESS_KEY_ID`, `AWS_SECRET_ACCESS_KEY` and, for temporary credentials,
  `AWS_SESSION_TOKEN`;
- a profile in `~/.aws`: static keys, `role_arn`, `credential_process`;
- a web identity token;
- a container role, or the role of the instance.

Nothing in the program names a source. The same binary runs on a laptop with a profile and in a
container with a role.

Resolution is bounded by `credentials_timeout_ms` of [`aws.crt.Options`](/guide/configuration#aws-crt-options),
30 seconds by default, because it may have to ask a metadata service or STS. When the chain finds
nothing, a call fails with a `Credentials` error, code `NoCredentials`.

### IAM Identity Center (SSO) profiles {#sso}

SSO profiles are not in that chain as of aws-c-auth {{ $facts.crt.find((l) => l.name === 'aws-c-auth').tag }},
the version this project builds. With one, let the AWS CLI resolve the session and hand its
credentials over through the environment:

```sh
eval "$(aws configure export-credentials --profile my-sso-profile --format env)"
```

The credentials are temporary: run it again when they expire.

## Keys the program holds

To decide the keys yourself, provide `aws.CredentialsProvider.Static` and use
`aws.crt.Live.WithProvider`, which provides the transport and the signer and takes credentials from
the layer before it:

<<< @/../examples/guide.blood#wiring-static{blood}

`aws.Credentials` is a plain structure:

<!--@include: @/.vitepress/excerpts/credentials.md-->

`aws.Credentials.from_env()` reads the three environment variables above itself, and fails with
`NoCredentials` when the first two are not both set:

<<< @/../examples/guide.blood#creds-env{blood}

::: warning Keep keys out of the source
A literal key in a program ends up in its repository and in its binary. Read keys from the
environment or from a file the program is given, and prefer temporary credentials.
:::

## A provider of your own

`aws.CredentialsProvider` has one operation, `credentials()`. A layer that provides it can read a
vault, call a company's token service, or cache: `aws.CredentialsProvider.Static` above is the whole
pattern, in three lines. Put your layer where `Static` stands in the stack, followed by
`aws.crt.Live.WithProvider`.

The signer asks the provider every time it signs, so a provider that fetches temporary credentials
should keep them until they are about to expire.

## Asking who signs

Whatever provides the service can be asked for the credentials it resolves:

<<< @/../examples/guide.blood#creds-ask{blood}

To ask AWS who the credentials belong to, call STS `GetCallerIdentity`, as
<SourceLink path="examples/iam.blood" /> does.

## Against an emulator

AWS Emulator makes an access key for each run and writes it to a shared credentials file. The examples
read it through the default chain, with `AWS_SHARED_CREDENTIALS_FILE` and `AWS_CONFIG_FILE` pointing at
the emulator's files: see <SourceLink path="scripts/integration.sh" />.

## What is not there

- **Unsigned operations.** A few operations are meant to be called without credentials, such as STS
  `AssumeRoleWithWebIdentity`. Every request is signed here, so they need credentials all the same.
- **SSO and login profiles** in the default chain: see the workaround above.
- **SigV4A**, the signature for more than one region. An endpoint that accepts nothing else is
  refused before anything is sent: see [Limits: only SigV4](/project/limits#sigv4).

See [Limits](/project/limits).
