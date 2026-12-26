---
title: Getting started
description: Install Blood, build the AWS Common Runtime, run the tests and the examples, and make a first call.
---

# Getting started

From nothing to a call against AWS Emulator, and then against a real account. Allow ten minutes.

## What you need

- Linux on x86-64 or arm64, or macOS on arm64. CI runs on all three. On Windows, CI takes the steps
  of this page in Git Bash, with Blood's installer for Windows: [Limits](/project/limits#platform)
  says what is different there.
- `git`, `cmake`, `ninja` or `make`, and Clang 16 or newer.
- For the examples against AWS Emulator: Debian or Ubuntu for the install script, `curl`, `gpg`, and
  the AWS CLI.

## 1. Install Blood {{ $facts.blood_version }}

The repository pins the version of Blood it was written against, in `workspace.blood`. Install that
one:

<div class="language-sh"><pre><code>curl -fsSLO https://github.com/anomalyco/blood/raw/HEAD/tools/install/install.sh
sh install.sh --version {{ $facts.blood_version }}
export PATH="$HOME/.blood/bin:$PATH"</code></pre></div>

## 2. Get the repository

<div class="language-sh"><pre><code>git clone {{ $facts.repository }}.git
cd {{ $facts.repository.split('/').pop() }}</code></pre></div>

## 3. Build the AWS Common Runtime

The library binds AWS's C libraries, which are built from source, once:

```sh
scripts/build-crt.sh
```

It fetches {{ $facts.crt.length }} libraries at pinned tags, builds them as static libraries and
installs them into `aws/crt/vendor`, which is not checked in. That takes
{{ $facts.measured.timings.build_crt }}. [Scripts](/reference/scripts#build-crt) lists the versions
and the options.

<Badge type="warning" text="coming in 0.7.0" /> Not in v0.6.0. From v0.7.0 on, a clone at the tag of
a release can take the same libraries from the release's archive in place of this build, with no
CMake and no C build. On Windows it is run in Git Bash:

```sh
scripts/install-crt.sh --prebuilt --version v0.7.0 --vendor
```

It checks the archive and unpacks it into `aws/crt/vendor`. The archive has to be of the libraries
the checkout pins, so a clone of the `main` branch that has moved its pins builds from source.
[In a project of your own](/guide/your-project#crt-archive) says what is checked and for which
systems there is an archive.

## 4. Run the tests

```sh
blood test
```

That runs {{ $n($facts.tests.total) }} tests, none of which touches the network.
[What is tested](/project/testing) says what they cover.

## 5. Run the examples against AWS Emulator

[AWS Emulator](https://github.com/aws/aws-emulator) is AWS's own local emulator. The examples reach it
the way they reach AWS: over TLS, with keys it makes for the run, and it verifies the signature of
every request.

```sh
scripts/install-aws-emulator.sh    # once, on Debian or Ubuntu; checks the package's signature
scripts/integration.sh
```

`scripts/integration.sh` starts the emulator, runs the {{ $facts.examples.length }}
[example programs](/guide/examples) against it and stops it. It needs the `aws-emulator` command,
`curl`, and the AWS CLI, with which it makes the IAM role that one example needs. On another system,
install AWS Emulator the way its guide says. To run only some examples, name them:

```sh
scripts/integration.sh sqs s3
```

## 6. A first program of your own

This is a whole program: it lists the SQS queues of a region.

<<< @/../examples/guide.blood#first{blood}

It is in the repository, in <SourceLink path="examples/guide.blood" />, so it runs as it is:

```sh
AWS_REGION=eu-west-1 blood run examples.guide.first.main
```

Reading it from the bottom:

- `main` needs `std.sys.Host`, which is what the operating system gives a program: the clock, random
  numbers, the environment, standard output.
- `aws.Config.from_env()` reads the region from `AWS_REGION`. Without one the program stops with
  `config error NoRegion: set AWS_REGION or AWS_DEFAULT_REGION`.
- `provide { ... }` lists the layers, innermost first: the C runtime, the one service every client
  calls through, and the client. [Wiring a program](/guide/wiring) explains each.
- `run` knows nothing of that. It needs `aws.sqs.Sqs`, and can fail with `aws.Error`.

`examples.say` is a helper of the examples package that prints one line:

<<< @/.vitepress/excerpts/say.blood

### In a package of your own

The quickest way to try a program of your own is as one more package of this workspace:

1. Make a directory next to `examples`, say `myapp`, with a `package.blood` like the one of the
   examples. Name the package `myapp`, and keep the dependencies you use: `aws`, `aws.crt` with
   `allow_ffi: true`, and one package for each service. Each line hands on the
   [capabilities](/guide/your-project#capabilities) the packages declare.

   <<< @/.vitepress/excerpts/examples-package.blood

2. Add `"myapp"` to the `members` of `workspace.blood`.
3. Put your code in a file of that directory, in the namespace `myapp`, and run its `main` with
   `blood run myapp.main`.

A program in a repository of its own depends on the packages through `blood pkg`, from Git:
[In a project of your own](/guide/your-project) shows how, and what is missing.

## 7. Against a real account

Set a region, and have credentials where the CRT's default chain looks: the `AWS_*` environment
variables, a profile in `~/.aws`, a web identity token, or a container or instance role.

```sh
AWS_REGION=eu-west-1 blood run examples.list.main
```

`examples.list.main` only reads: it lists SQS queues and DynamoDB tables. The other examples create
and delete resources; [The example programs](/guide/examples) says what each one writes.

[Credentials](/guide/credentials) has the details. Since 0.6.0 the chain reads
[IAM Identity Center (SSO) and `aws login` profiles](/guide/credentials#sso).

::: tip If this works for you
A signed request accepted by AWS itself is the one thing this project has not been able to verify: it
was built without AWS credentials. See [What is tested](/project/testing#not-verified).
:::
