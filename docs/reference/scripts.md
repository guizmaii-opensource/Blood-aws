---
title: Scripts
description: The shell scripts of the repository - building the CRT, fetching models, generating clients, checking the shim, running the examples against AWS Emulator.
---

# Scripts

Everything a contributor or CI runs is a POSIX shell script in <SourceLink path="scripts" />. Each one
says what it does and what it needs in the comment at its top. Run them from the root of the
repository.

| Script | What it does |
|---|---|
| [`build-crt.sh`](#build-crt) | Builds the AWS Common Runtime into `aws/crt/vendor` |
| [`install-crt.sh`](#install-crt) | Copies that build to where a program outside the workspace finds it |
| [`check-consumer.sh`](#check-consumer) | Makes such a program, and fetches, checks, builds and runs it |
| [`check-real-aws.sh`](#check-real-aws) | Sends one request to the real Amazon SQS, without an account |
| [`fetch-models.sh`](#fetch-models) | Fetches AWS's Smithy models at the pinned commit |
| [`generate.sh`](#generate) | Generates the checked-in clients, or every client |
| [`check-clients.sh`](#check-clients) | Type-checks a workspace of generated clients, whole or in shards |
| [`check-shim.sh`](#check-shim) | Runs the C shim's own checks, plain and under sanitizers |
| [`install-aws-emulator.sh`](#install-aws-emulator) | Installs AWS Emulator from AWS's Debian package |
| [`integration.sh`](#integration) | Runs the examples end to end against AWS Emulator |
| [`add-client.sh`](#add-client) | <Badge type="warning" text="coming in 0.7.0" /> Generates the client of one service into a project of your own, without a clone |
| [`check-add-client.sh`](#check-add-client) | <Badge type="warning" text="coming in 0.7.0" /> Makes such a project, generates a client into it, and checks, builds and runs it |
| [`index-models.sh`](#index-models) | <Badge type="warning" text="coming in 0.7.0" /> Writes the catalog of the services the generator's `add` reads |

## `build-crt.sh` {#build-crt}

```sh
scripts/build-crt.sh            # fetch the pinned sources, build, install
CRT_JOBS=8 scripts/build-crt.sh # parallelism (default: number of CPUs)
```

Builds the C libraries that the package `aws.crt` binds, as static libraries, into `aws/crt/vendor`:
headers in `include/`, archives in `lib/`. Blood lets a package name directories inside itself and
under a few system trees, and nothing else: this is the one inside. The directory is not checked in.

It needs `git`, `cmake` 3.15 or newer, `ninja` or `make`, and a C compiler. It needs neither Go nor
Perl. It takes {{ $facts.measured.timings.build_crt }}, once.

On Windows it runs in Git Bash and leaves the generator to CMake, which takes Visual Studio's: that
one finds the compiler itself. Seven of the libraries below are built there. The CRT uses Windows's
own TLS and cryptography, so s2n-tls and AWS-LC are left out.

The libraries it builds. Each is pinned by its tag and by the commit that tag named when it was pinned
here:

<table>
  <thead><tr><th>Library</th><th>Tag</th><th>Commit</th></tr></thead>
  <tbody>
    <tr v-for="lib in $facts.crt" :key="lib.name">
      <td><a :href="lib.repository" target="_blank" rel="noreferrer">{{ lib.name }}</a></td>
      <td><code>{{ lib.tag }}</code></td>
      <td><a :href="lib.repository + '/commit/' + lib.commit" target="_blank" rel="noreferrer"><code>{{ lib.commit.slice(0, 12) }}</code></a></td>
    </tr>
  </tbody>
</table>

A tag can be moved, and this is the code that speaks TLS and signs requests. So after it has fetched a
tag, the script compares the commit it got with the pinned one, and builds nothing from a checkout that
differs. To move to another release, change the tag and the commit together; the comment above the
table in the script shows the `git ls-remote` that prints the commit of a tag.

The sources are built as they are released, but for the patches in `aws/crt/patches`. Those in the
directory of a library's name are applied to its sources, in the order of their names, after the
commit was compared; a patch that does not apply stops the build. So does anything in
`aws/crt/patches` that nothing would apply: a directory that is not named like a library of the
table, or a file that is not a `.patch`. Each patch says in its head why it is there and when to drop
it. There is one,
<SourceLink path="aws/crt/patches/aws-c-http/shutdown-without-a-stream.patch" />: a line without
which a peer can end the process, as [The C shim](/reference/shim#answered-early) tells.

A second run builds only what is out of date. A library is built again, from nothing, when its pin,
its patches or its options, those of a library built before it, the compiler `CC` names, `CRT_CFLAGS`
or `CRT_BUILD_TYPE` are no longer what its installed copy was built from.

`CRT_PREFIX` and `CRT_CFLAGS` build a second copy elsewhere, for example one that ThreadSanitizer can
see into:

```sh
CRT_PREFIX=/tmp/crt-tsan CRT_CFLAGS=-fsanitize=thread CC=clang scripts/build-crt.sh
```

Sources and build trees go to `CRT_WORK_DIR`, `~/.cache/blood-aws/crt` by default. One build at a
time uses that directory: a second one that is started meanwhile says so and stops.

## `install-crt.sh` {#install-crt}

```sh
scripts/build-crt.sh && sudo scripts/install-crt.sh
sudo scripts/install-crt.sh --remove
```

Copies the build of `build-crt.sh` to `/usr/local/include/blood-aws-crt` and
`/usr/local/lib/blood-aws-crt`, replacing what is there. A program that
[depends on `aws.crt` from Git](/guide/your-project) needs it: a fetched package holds only what its
repository holds, and these are the two directories outside itself that `aws/crt/package.blood` names.
They are directories of their own because the headers of AWS-LC are named like OpenSSL's.

Work on this workspace does not need it. `aws/crt/vendor` is named first, so the workspace builds
against its own copy even when another one is installed.

The headers and the archives are copied next to their place. Then the install that is there is moved
aside, the copies are moved in, and the old one is deleted last, so a run that is interrupted leaves
the install that was there, both directories of it. They are made readable by everyone, whatever
`umask` root has.

`CRT_PREFIX` names another build to copy. Write it after `sudo`, which does not hand the variables of
your shell to the command it runs:

```sh
sudo CRT_PREFIX=/tmp/crt-debug scripts/install-crt.sh
```

## `check-consumer.sh` {#check-consumer}

```sh
scripts/check-consumer.sh
```

Checks that a program outside this workspace can depend on the packages the way a user would. It
commits the tracked files of the checkout to a repository in a scratch directory, tags it, makes a
program with `blood new`, and adds the runtime, the binding to the CRT and the SQS client with
`blood pkg add`: first without capabilities, which Blood has to refuse while naming them, then with.
The program is checked, built and run with made-up credentials against a local port nothing listens
on, so it gets as far as a signed request and a refused connection.

The scratch repository is made with SHA-1 object ids whatever Git's default is on the machine: Blood
{{ $facts.blood_version }} reads commit ids of forty hexadecimal digits and finds no revision in a
repository with SHA-256 ids.

The program pins the Blood that `workspace.blood` pins, as a project of your own would. Without a pin
it would be checked by whichever Blood is the default on the machine. To check an older release with
the Blood it was written for, say which one: `BLOOD_TOOLCHAIN=0.0.19 scripts/check-consumer.sh ...`.

```sh
scripts/check-consumer.sh github:OWNER/NAME COMMIT
```

With a repository and the full id of one of its commits, the packages are fetched from there instead
of from a scratch copy, which is what a user's `blood pkg add` does. CI runs the script both ways on
every push, the second time with the pushed commit as GitHub serves it.

```sh
scripts/check-consumer.sh github:OWNER/NAME TAG
```

Anything that is not forty hexadecimal digits is taken for a tag. CI runs the script this way when a
tag is pushed, so the command the documentation gives for a release is run against that release.

In every form it needs the CRT that `install-crt.sh` installs.

## `check-real-aws.sh` {#check-real-aws}

```sh
scripts/check-real-aws.sh           # builds examples.list.main, then runs it
scripts/check-real-aws.sh BINARY    # runs one that is already built
```

Sends one `ListQueues` to the real Amazon SQS in `us-east-1`, signed with the example credentials of
AWS's documentation, and expects AWS's own refusal: `UnrecognizedClientException`, with status 403.
That is as far as a machine without an AWS account gets, and it is a real exchange all the same: the
name is resolved, TLS is negotiated and the certificate verified against the trust store of the
machine, the request is in a form the service reads, and its error is decoded. No other check sends
a request of the library off the machine, or verifies a certificate against the system's trust
store: the examples talk to AWS Emulator, which brings a certificate authority of its own.

It depends on the network, so it tries three times before it fails. A proxy and a CA bundle are taken
from the environment, `HTTPS_PROXY` and `AWS_CA_BUNDLE`, as by any program of this library; the
switches for FIPS and dual-stack endpoints are not, so that the host named above is the one that
answers. CI runs it on every platform.

## `fetch-models.sh` {#fetch-models}

```sh
scripts/fetch-models.sh DIR [SERVICE...]
```

Fetches [aws/api-models-aws](https://github.com/aws/api-models-aws) at the commit the checked-in
packages were generated from, into `DIR/models`. With services (directories of `models/`, such as
`sqs` or `dynamodb`) only those are checked out, and without any, all of them, also in a directory
that held only some before. Running it again with the same arguments does nothing.

The pinned commit is <code>{{ $facts.models_commit }}</code>. `MODELS_COMMIT` picks another one, to try
newer models.

## `generate.sh` {#generate}

```sh
scripts/generate.sh MODELS_DIR
scripts/generate.sh --all [--no-check] MODELS_DIR OUT_DIR
```

The first form regenerates the service packages checked into the workspace, then type-checks it. To add
a service, add a `generate` line to the list near the end of the script: see
[Generating a service](/guide/generating). <Badge type="warning" text="coming in 0.7.0" /> On the `main` branch
`blood run aws.codegen.main -- add SERVICE` [does it in one command](/guide/generating#add), and the
line is for a client that is to be checked in.

The second form generates every service the generator supports into a scratch workspace at `OUT_DIR`,
next to a copy of the runtime, and type-checks the lot. With `--no-check` the workspace is only
written, and `check-clients.sh` type-checks it later. `OUT_DIR/report.tsv` says what became of each
model, one line each: `generated` or `refused`, the model's directory, and the generator's summary of
the package or its reason for refusing.

A model the generator refuses is counted, and the run goes on. Anything else that goes wrong with a
model stops the run: the generator tells the two apart by its exit status, 3 for a model it refuses
and 1 for a file it cannot read or write. A directory of `MODELS_DIR` that holds no model where the
script looks for one stops it too. `OUT_DIR` is new, empty, or what an earlier run wrote. The
packages of that run are removed first, so that none stays from a service that is no longer
generated; a directory with anything else in it is refused.

The script builds the generator from a copy of its sources in a workspace of its own, so that it builds
whatever state the generated packages are in. The sources of
the runtime are copied with them, because the generator reads the paths of the waiters with the
runtime's JMESPath. That workspace and the one at `OUT_DIR` pin the Blood that `workspace.blood` pins.

## `check-clients.sh` {#check-clients}

```sh
scripts/check-clients.sh OUT_DIR          # every package
scripts/check-clients.sh OUT_DIR 2/8      # the second of eight shards
```

Type-checks a workspace written by `generate.sh --all`. Shard K/N is every Nth package in name order,
starting at the Kth, type-checked together with the runtime, by the Blood the workspace was generated
with. CI checks the shards in parallel jobs. A workspace or a shard without a package is an error,
because nothing would have been checked.

## `check-shim.sh` {#check-shim}

```sh
scripts/check-shim.sh
```

Runs <SourceLink path="aws/crt/shim_check.c" />, a C program that drives the shim directly, four
times: plain, plain again with the end of every exchange held up for 30 ms on its event loop thread
(which shows what otherwise depends on which thread is first), under AddressSanitizer with
UndefinedBehaviorSanitizer, and under ThreadSanitizer.
Before each, <SourceLink path="aws/crt/crt_check.c" /> drives that copy of the CRT alone through what
the patches in `aws/crt/patches` are there for: a CRT built without them ends it in a crash, and a run
that did not get as far as the patched code fails and says that nothing was checked. The script keeps
its two sanitizer copies up to date and not the copy in `aws/crt/vendor`: after a patch was added or
changed, `build-crt.sh` builds that one again, and the script says so when the check ends badly.

The sanitizer runs link their own copies of the CRT, built with the same sanitizer, so that the checks
reach into the CRT. Those copies are built on first use, a minute or two each, into `SHIM_CHECK_CACHE`,
and `build-crt.sh` builds them again whenever it finds them out of date.

The shim and the program are compiled with five of the shim's [limits](/reference/shim#limits) made
small: a response body, its headers, the pools a runtime keeps, how long a pool lets a call wait for a
connection, and how much of a streamed body waits to be taken. The program can then go past each of
them with kilobytes, six servers and a second.

One check needs every local port of the machine to be in use, and uses them up itself. Where the
limit on open files does not allow that many sockets, the program says that it left the check out.

It needs clang with its sanitizer runtimes (on Debian and Ubuntu, `libclang-rt-dev`) and what
`build-crt.sh` needs. See [The C shim](/reference/shim#checked).

## `install-aws-emulator.sh` {#install-aws-emulator}

```sh
scripts/install-aws-emulator.sh
```

Installs [AWS Emulator](https://github.com/aws/aws-emulator) from AWS's Debian package, for Debian and
Ubuntu on x86-64 and arm64. It takes the current long-term-support release.

Before anything is installed, the package's signature is checked against the key AWS publishes beside
it, and that key against the fingerprint the AWS Emulator User Guide gives:

<p><code>{{ $facts.emulator_key }}</code></p>

A signature of that key which GnuPG does not call good, because the key has expired or was revoked,
is refused like one of another key.

It needs `curl`, `gpg` and root, through `sudo` when it is not run as root. `apt-get remove
aws-emulator` takes it away again.

## `integration.sh` {#integration}

```sh
scripts/integration.sh [EXAMPLE...]
```

Runs the examples end to end against AWS Emulator on localhost. Without arguments it runs all of them:
{{ $facts.examples.map((e) => e.name).join(', ') }}.

The examples reach the emulator the way they reach AWS: over TLS, trusting the certificate it
publishes, with the access key it makes for the run. The emulator verifies the Signature Version 4 of
every request with the signer of the AWS SDK for Rust. To show that it looks, the script ends with a
request signed with another secret, which has to be refused.

It also enforces what the services enforce: a schedule needs an IAM role that exists, and the script
makes that role with the AWS CLI.

It needs the `aws-emulator` command, `curl`, the AWS CLI for the scheduler example, `blood` on `PATH`
or in `~/.blood/bin`, and the CRT built by `build-crt.sh`: what is missing is said before anything
starts. The emulator runs for the duration of the script, on `AWS_EMULATOR_PORT`, with its telemetry
off, and is stopped however the script ends.

Nothing of the caller's own AWS configuration reaches the examples. The script unsets the keys, the
profile and the switches for FIPS and dual-stack endpoints, and adds `127.0.0.1` to `NO_PROXY`, so
that a proxy of the environment is not asked for the emulator.

What it sets for each example is what a program of your own needs to reach an emulator:

| Variable | Value |
|---|---|
| `AWS_REGION` | `us-east-1` |
| `AWS_ENDPOINT_URL` | the emulator's address on localhost |
| `AWS_CA_BUNDLE` | the certificate the emulator publishes |
| `AWS_SHARED_CREDENTIALS_FILE`, `AWS_CONFIG_FILE` | the files with the keys the emulator made |

## `add-client.sh` {#add-client}

<Badge type="warning" text="coming in 0.7.0" /> On the `main` branch, not in v0.6.0.

```sh
sh add-client.sh SERVICE [OPTIONS]
sh add-client.sh list [TEXT]
```

Generates the client of one service into a project that already depends on the runtime from Git. It
is the one script meant to be run outside this repository, from a copy of the file alone:
[In a project of your own](/guide/your-project#any-service) says how.

It looks for `package.lock` in the project, which is `--project DIR` or the current directory, and in
the directories above it. There it reads the address and the commit of the package `aws`. In a
scratch directory it makes a project with `blood new`, gives it the Blood the project pins, adds
`aws` and `aws.codegen` at that commit with `blood pkg add --rev`, writes a `main` that calls
`aws.codegen.run`, and builds it. Then it runs the program: with `list` as it is, and with `add`
before the arguments otherwise. `list` is built the same way, and so needs the `package.lock` too.
[Generating a service](/guide/generating#options) has the options and the exit statuses, which are
the generator's.

What the lock file says goes to commands, so the script checks it before it builds anything. The
address has to be an `https://`, `ssh://`, `git@host:path` or `file:///` address, as Blood writes
them, and the commit forty hexadecimal digits in lower case.

What the build prints is shown only when it fails: Blood's own output, then one line of the script,
which exits with status 1. It exits with status 2 when there is no `blood`, no project, no
`package.lock`, no `aws` with an address and a commit in it, or an address or a commit that fails
the check above. It also does so when there is no `curl` and the model would be downloaded: `list`,
`--model` and `--models` download nothing. `help`, `-h` and `--help` print its usage and exit with
status 0.

The whole script is one function, called on its last line: a copy that was cut short on its way, as
`curl ... | sh` can cut one, runs nothing. The scratch directory is removed at the end. Blood keeps
what it fetched in its package cache.

## `check-add-client.sh` {#check-add-client}

<Badge type="warning" text="coming in 0.7.0" /> On the `main` branch, not in v0.6.0.

```sh
scripts/check-add-client.sh MODELS_DIR    # the models from a checkout
scripts/check-add-client.sh               # the models from GitHub
```

Checks that the client of a service that is not checked in can be generated into a project outside
this workspace, and that the project then builds and runs. As in `check-consumer.sh`, the repository
the project depends on is a copy of the checkout, committed and tagged in a scratch directory. The
project adds the runtime and the binding from there. Then:

- `add-client.sh kinesis` generates Amazon Kinesis into it, and the script checks the seven files,
  the namespace `app.aws.kinesis`, and that `package.blood` and `package.lock` did not change;
- a second run changes nothing, a run over an older client says what changed, and a directory with
  someone else's file in it is left alone, with status 4. So is one with a file that starts with the
  generator's line under a name the generator does not write, one with the client of another
  service, and one with the same client under another namespace;
- an unknown service and a project without the runtime are refused with status 2, a checked-in
  service with status 5;
- the names: `list monitoring` prints the one service with that endpoint prefix, a name of several
  services picks none, and `aws` alone is no service and gets no suggestion;
- the options: the usage with status 0, and with status 2 a value glued to `--no-check`, a
  `--models-url` without a host or with a user name, and the package's own namespace;
- the refusals come through `add-client.sh` with the generator's statuses, 2, 5 and 4. The script's
  own are checked too, both with status 2: no `package.lock`, and a lock file whose address would be
  read as an option;
- a program that calls the client is checked, built and run with made-up credentials against a local
  port nothing listens on. It has to end with a `ConnectionError`: no request is sent;
- `blood run aws.codegen.main -- add kms` in the copy of the checkout writes the package `aws.kms`.

It also compares the commit of the catalog with `COMMIT` of `fetch-models.sh`, and the checked-in
services of the catalog with the list of `generate.sh`.

With `MODELS_DIR`, a whole checkout from `fetch-models.sh`, nothing is fetched from GitHub: the
models are served from the checkout through a `file://` address, which goes through the same download
and the same SHA-256 check. `codegen/index.blood` is compared with what the checkout gives. Three
more refusals are checked, each with status 1: a download with one byte changed, the model of another
service, and a file that is not JSON. A hostile model is refused with status 3: a copy of the
Kinesis model in which the name of a shape holds a carriage return and a function. A model read with
`--models` or `--model` has to be said to be unchecked, and the one fetched at the pinned commit
must not be. A directory outside the project has to be written and said not to be checked. Without
`MODELS_DIR` the model comes from `raw.githubusercontent.com` at the pinned commit, and all of these
are left out.

It needs the CRT that `install-crt.sh` installs. With `MODELS_DIR` it took 48 seconds on a Linux
machine with 4 CPUs.

## `index-models.sh` {#index-models}

<Badge type="warning" text="coming in 0.7.0" /> On the `main` branch, not in v0.6.0.

```sh
scripts/fetch-models.sh DIR
scripts/index-models.sh DIR/models
```

Writes <SourceLink path="codegen/index.blood" />, the [catalog](/guide/generating#catalog) the
generator's `add` and `list` read: the pinned commit, and for each service its directory, API
version, sdkId, title, service shape, endpoint prefix, signing name, ARN namespace, and the size and
SHA-256 of its model file. Run it when
`COMMIT` changes in `fetch-models.sh`, in the same change.

`MODELS_DIR` has to be a whole checkout at that commit. The script asks Git, and refuses a checkout
of another commit, one narrowed to some services, and one with changed files. `MODELS_COMMIT` names
another commit, as it does for `fetch-models.sh`. It builds the generator from a copy of its sources,
as `generate.sh` does, and says whether the file was written or was up to date.

## The website's scripts

The scripts that build this site are in <SourceLink path="docs/scripts" /> and run on Node:
[This website](/project/website).
