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
| [`install-crt.sh`](#install-crt) | Copies that build to where a program outside the workspace finds it. <Badge type="warning" text="coming in 0.7.0" /> Or installs the archive of a release |
| [`package-crt.sh`](#package-crt) | <Badge type="warning" text="coming in 0.7.0" /> Packs a built CRT into the archive a release carries |
| [`check-prebuilt.sh`](#check-prebuilt) | <Badge type="warning" text="coming in 0.7.0" /> Checks such an archive and the installer that takes it |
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

<Badge type="warning" text="coming in 0.7.0" /> On the `main` branch, not in v0.6.0:

```sh
scripts/build-crt.sh --pins     # print the table of what is built, and build nothing
```

`--pins` prints one line for each library, `name|repository|tag|commit`, in the order they are
built. `package-crt.sh` writes those lines into the manifest of an archive, and
`install-crt.sh --vendor` compares an archive with them.

The build also copies the licence and notice files of each library into `licenses/NAME`, beside
`include/` and `lib/`, with those of the code a library bundles and compiles in. When the directory
holds a `MANIFEST.txt` whose first line is `blood-aws-crt-manifest: 1`, and no `.built-NAME` file,
it was filled from an archive by `install-crt.sh --vendor`: the script then clears it and builds
all of it. Any other `MANIFEST.txt`, or one beside a build, stops it with status 1 and nothing is
deleted.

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

### From the archive of a release {#install-crt-prebuilt}

<Badge type="warning" text="coming in 0.7.0" /> On the `main` branch, not in v0.6.0. Everything from
here to the end of this section is new there. Copying a build of this machine, above, stays the
default and works as before.

```sh
scripts/install-crt.sh --prebuilt --version vX.Y.Z [--vendor] [--from DIR] [--sha256 HEX]
                       [--attestation auto|require|skip] [--source-digest COMMIT]
scripts/install-crt.sh --provenance FILE --version vX.Y.Z [--source-digest COMMIT]
scripts/install-crt.sh --remove
```

`--prebuilt` fetches `blood-aws-crt-VERSION-PLATFORM.tar.gz` from the release `VERSION` of this
repository, checks it, and installs it in the same two directories. `PLATFORM` is `linux-x86_64`,
`linux-arm64`, `macos-arm64` or `windows-x86_64`. [`package-crt.sh`](#package-crt) makes the archive
and the workflow [`release-crt.yml`](/project/contributing#release-crt) attaches it.
[In a project of your own](/guide/your-project#crt-archive) is the page for a user. This one lists
every option.

The mode reads no other file of the repository. The script alone is enough, as a file or on the
standard input of `sh`:

```sh
sh install-crt.sh --prebuilt --version v0.7.0
sh -s -- --prebuilt --version v0.7.0 < install-crt.sh
```

| Option | What it does |
|---|---|
| `--version TAG` | The tag of the release, `v0.7.0` or `v0.7.0-rc.1`. Required, and not guessed |
| `--attestation auto` | The default. The build provenance is checked when `gh` is installed and `gh auth status` succeeds. Otherwise the install goes ahead on the SHA-256 alone |
| `--attestation require` | Stops when the provenance cannot be checked |
| `--attestation skip` | Never asks GitHub |
| `--source-digest COMMIT` | Also asks that the tag was this commit, 40 hexadecimal digits, when the archive was built. Makes the provenance check required. Refused together with `--attestation skip` |
| `--sha256 HEX` | The SHA-256 the archive has to have, 64 hexadecimal digits. `SHA256SUMS` is then not read |
| `--from DIR` | Takes the archive and `SHA256SUMS` from a directory of this machine in place of the release: for a machine without a network, and for the checks of this repository |
| `--vendor` | Unpacks into `aws/crt/vendor` of the clone in place of `/usr/local`: see [below](#install-crt-vendor) |

The checks, in order. Each one that fails stops the script, and nothing is installed. The status is
1, except where no archive fits: a release without `SHA256SUMS` or without an archive for this
system, and the system check (5), end with status 3:

1. **The SHA-256.** The archive has the sum that `SHA256SUMS` of the release gives it, or the one
   given with `--sha256`. The download is HTTPS only, with a bound on its size, and `curl` does not
   read `~/.curlrc`.
2. **The build provenance.** `gh attestation verify` is run with `--repo`, with `--signer-workflow`
   naming `.github/workflows/release-crt.yml` of this repository, with
   `--source-ref refs/tags/VERSION` and with `--deny-self-hosted-runners`, and with
   `--source-digest` when one was given. When GitHub has no such proof the script stops.
3. **The shape of the archive.** At most 64 MiB, at most 200 MiB unpacked, at most 2,000 entries.
   Only plain files, under the archive's own directory, with names of letters, digits, `.`, `_`,
   `+`, `-` and `/`. No link, no device, no name through `..`, no name twice.
4. **The manifest.** `MANIFEST.txt` names this version and this platform. Every unpacked file is a
   header, a library or a licence file, is listed in the manifest with its SHA-256, and has that
   sum. The manifest lists no other file.
5. **The system.** On Linux the libc is glibc, and not older than `glibc-min` of the manifest. On
   macOS the system is not older than `macos-min`.

When the provenance was not checked, the script says so on standard error, and the last line it
prints starts with `BUILD PROVENANCE: NOT CHECKED`, followed by the reason and by what to do to
check it.

**How root comes into it.** Run it without `sudo` in front. Everything above happens as you, in a
temporary directory of mode `0700`. Then one command is run through `sudo`: `/bin/sh`, with an empty
environment, a fixed `PATH` and a text that is written in the script. It takes the prepared
directory and the two places as arguments, copies, sets owner and modes, and moves into place. The
script itself is never run again as root. That command copies into directories it has just made
itself (`mktemp -d`), never into a name that could be told beforehand. `sudo` is not used when you
are root, or where both places are yours to replace: the directory each is in is yours to write,
and so is the place itself if it is there. `--remove` goes the same way.

What is installed is root's when it was installed through `sudo` or as root; otherwise it is yours.
Directories are `0755` and files `0644`, whatever the `umask` and whatever modes the archive gives.
The line that ends an install says whose the two directories are. A warning follows when
`/usr/local/include` or `/usr/local/lib` does not belong to root or can be written by its group or
by everybody, as with Homebrew on an Intel Mac or Debian's `root:staff` `/usr/local`: whoever can
write there can replace what every build on the machine links, whoever owns the files. Beside the libraries, `/usr/local/lib/blood-aws-crt` now also
holds `licenses/`, the licence and notice files of each library, and, after an install from an
archive, `MANIFEST.txt`. A copy of a build of this machine carries `licenses/` too, and no manifest.

`--provenance FILE` does check 2 alone, on any archive of that release whatever system it is for,
and installs nothing. It needs `gh`. The release workflow asks it about each archive before it
attaches them.

`CRT_REPOSITORY` names another repository than `guizmaii-opensource/blood-aws` to take the release
and the provenance from. `CRT_INSTALL_ROOT` is a directory to install under, as `DESTDIR` is, for a
look at what would be installed: Blood finds nothing there.

| Status | Meaning |
|---|---|
| 0 | Installed, removed or verified |
| 1 | Refused or failed. Nothing was installed |
| 2 | Called wrongly: an unknown option, no `--version`, a version that is none, a digest of the wrong length |
| 3 | No archive fits: another system or processor, a libc that is not glibc, a glibc or a macOS that is too old, a release without archives. Build from source |

Run against `v0.6.0`, which carries no archive, it ends with status 3:

```text
install-crt.sh: the release v0.6.0 of guizmaii-opensource/blood-aws has no SHA256SUMS: it carries no archives of the CRT.
install-crt.sh: nothing was installed. Build the CRT from source instead, in a clone of the release:
    scripts/build-crt.sh && sudo scripts/install-crt.sh
```

### Into a clone, with `--vendor` {#install-crt-vendor}

```sh
scripts/install-crt.sh --prebuilt --version v0.7.0 --vendor
```

The archive, checked as above, is unpacked into `aws/crt/vendor` of the checkout the script is in,
in place of `scripts/build-crt.sh`. Nothing leaves the clone, and nothing needs `sudo`, CMake or a
C build. It works on Linux, macOS and Windows, and on Windows it is the only form of `--prebuilt`.
It is run as the file of that clone, not from the standard input of `sh`.

It refuses, with status 1:

- **An archive of other libraries than the checkout pins.** Every library the manifest names has to
  be, at that tag and that commit, a line of `scripts/build-crt.sh --pins`, and the patches the
  manifest names have to be the files of `aws/crt/patches`, byte for byte. Otherwise `aws/crt/shim.c`
  of the checkout would be compiled against the headers of other versions. Check out the tag of the
  archive, or build.
- **A vendor directory that holds a build of this machine.** Remove it first:
  `rm -rf aws/crt/vendor`.
- **A vendor directory that is a symbolic link.** The script would replace the link, not fill what
  it points to, and does not look behind it for a build. Remove the link first.

That `shim.c` of the checkout is not the one of the tag is not refused: it is the usual state of a
clone between two releases, and the script says it in one line.

`aws/crt/vendor` is replaced whole, by `include/`, `lib/`, `licenses/` and `MANIFEST.txt` of the
archive. A later `scripts/build-crt.sh` finds the manifest, clears the directory and builds all of
it.

### On Windows {#install-crt-windows}

In Git Bash, two forms exist: `--prebuilt` with `--vendor`, and `--provenance`. Every other form,
the copy of a build and `--remove` included, is refused with status 1. Nothing is installed outside
a clone there, because a program that depends on `aws.crt` from Git cannot link on Windows wherever
the libraries are put. Blood 0.0.23 resolves `/usr/local/include/blood-aws-crt` to the drive, no
longer counts it among the system directories a package may name, and stops with
`include directory C:/usr/local/include/blood-aws-crt resolves outside package root`.

## `package-crt.sh` {#package-crt}

<Badge type="warning" text="coming in 0.7.0" /> On the `main` branch, not in v0.6.0.

```sh
scripts/package-crt.sh v0.7.0 OUT            # pack aws/crt/vendor (or $CRT_PREFIX) as it is
scripts/package-crt.sh --build v0.7.0 OUT    # build the way a release does, then pack
```

Packs a built CRT into the archive that `install-crt.sh --prebuilt` installs. It writes
`OUT/blood-aws-crt-VERSION-PLATFORM.tar.gz` for the machine it runs on and, over every archive `OUT`
then holds, `OUT/SHA256SUMS`. One archive holds, in a directory of its name:

| Entry | What it is |
|---|---|
| `include/` | The headers, as `build-crt.sh` installed them |
| `lib/` | The static libraries: `lib*.a`, on Windows `*.lib` |
| `licenses/NAME/` | The licence and notice files of each library, and under their own paths those of the code it bundles. A licence that refers to a file that is not packed stops the script |
| `MANIFEST.txt` | What the archive was built from |

The manifest records the version and the platform, the commit of this repository, how it was
packed, and in CI the workflow and the runner's image. It records the SHA-256 of
`scripts/build-crt.sh` and of `aws/crt/shim.c`, each library with its tag, commit and repository,
the SHA-256 of each patch, and the compiler and flags each library was built with. On Linux it
records the glibc it was built on and `glibc-min`, the oldest glibc that has every function the
libraries call, with the function that sets it. On macOS it records `macos-min`. Last comes the
SHA-256 of every file.

`--build` builds in a place of its own, `CRT_ARCHIVE_DIR`, `~/.cache/blood-aws/crt-archive` by
default. It takes the directory of the build out of the file names the compiler writes into the
objects, and on macOS it builds for macOS 15.0 unless `MACOSX_DEPLOYMENT_TARGET` says otherwise.

What is the same from one run to the next:

- The archive of a given build is: names in order, one date, that of the commit, and no owner.
- Two `--build` runs on Linux with the same compiler give the same bytes. That was checked.
- Another compiler, or another version of it or of the system's headers, gives other objects. The
  manifest says which were used.
- On macOS the same is meant and was not checked.
- On Windows nothing is done for it: MSVC writes the paths and times of the build into the objects.

It needs `git`, `tar`, `gzip`, and `sha256sum` or `shasum`. On Linux it needs `nm` and `objdump`
too. `--build` needs what `build-crt.sh` needs.

## `check-prebuilt.sh` {#check-prebuilt}

<Badge type="warning" text="coming in 0.7.0" /> On the `main` branch, not in v0.6.0.

```sh
scripts/package-crt.sh v0.7.0 OUT
scripts/check-prebuilt.sh OUT v0.7.0                # the installer, into scratch directories
scripts/check-prebuilt.sh --install OUT v0.7.0      # and the archive under /usr/local, for real
scripts/check-prebuilt.sh --install OUT v0.7.0 github:OWNER/NAME COMMIT
```

Checks the archive that `package-crt.sh` made for this machine, and the installer that takes it.
Without `--install` nothing outside a temporary directory is touched: every install goes into a
directory of its own, or with `--vendor` into a scratch copy of what the installer reads of the
checkout.

- **What the installer has to refuse**, and that it then leaves nothing: an archive or sums that
  were changed, another sum given with `--sha256`, a file outside the archive's directory, an
  absolute name, a name through `..`, a symbolic link, a hard link, a pipe, too many bytes or too
  many files, a manifest that does not list a file or lists another sum, another version, a newer
  system than this one, a directory without an archive, a version that is none.
- **Provenance.** `gh` is played by a script. What is checked is what the installer asks it and
  does with its answer, not GitHub: a `gh` that is not there, one that is not logged in, one that
  finds nothing, one that verifies, and the last line in capitals when nothing was checked.
- **`--vendor`.** The directory becomes what the archive holds and nothing else. A directory with a
  build of the machine, an archive of other pins or other patches, and the script on the standard
  input of `sh` are refused.
- **What a good install leaves.** The bytes of the archive, file for file, as `0755` directories and
  `0644` files. Nothing of an interrupted install beside it. `--remove` takes it all away.

On Windows the installer has `--vendor` and nothing else, so every attempt is made with it.

With `--install`, which is not for Windows, the archive is then installed for real under
`/usr/local`, through `sudo` where needed. The CRT that is installed there is replaced for the time
of the check. [`check-consumer.sh`](#check-consumer), with the arguments that follow the version,
builds and runs a program outside the workspace on the archive. Afterwards what was installed
before is put back, or the archive is removed again. CI passes `--install`.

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
