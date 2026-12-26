---
title: Contributing and CI
description: How to work on blood-aws - the checks to run, where each kind of change goes, and what CI does on every push.
---

# Contributing and CI

## Set up

[Getting started](/guide/getting-started) covers it: Blood {{ $facts.blood_version }}, a clone, and
`scripts/build-crt.sh` once. After that, everything is a command from the root of the repository.

## The checks

Run these before you push. CI runs the same ones.

```sh
blood check     # type-checks the whole workspace: this is the gate
blood test      # every test of every package
blood lint      # must print: ok: 0 lint findings
```

`blood test` type-checks only what its tests reach, so `blood check` is not optional.

Depending on what you touched:

| You changed | Also run |
|---|---|
| The C shim, `aws/crt/shim.c` | `scripts/check-shim.sh` |
| The generator, `codegen/` | `scripts/generate.sh MODELS_DIR`, and commit what it writes |
| The runtime's protocols | `scripts/generate.sh --all MODELS_DIR OUT_DIR`, which type-checks every client |
| An example, or anything they exercise | `scripts/integration.sh` |
| A `package.blood`, or the C flags of `aws.crt` | `scripts/check-consumer.sh` |
| <Badge type="warning" text="coming in 0.7.0" /> The generator's `add` or `list`, the catalog, or `COMMIT` of `scripts/fetch-models.sh` | `scripts/check-add-client.sh MODELS_DIR` |
| This website, `docs/` | `cd docs && npm ci && npm run build` |

[Scripts](/reference/scripts) describes each of them.

## Where a change goes

**A new service.** Add a `generate` line to `scripts/generate.sh`, run it, and commit the new package:
[Generating a service](/guide/generating). Do not edit a generated file. To change what is generated,
change the generator and regenerate.

**The runtime** (`aws/`). Protocol logic lives here, in one place, and is tested here against a scripted
transport. A change to how something travels needs a test that asserts the bytes.

**The generator** (`codegen/`). The same model must always give the same bytes. CI regenerates the
checked-in packages and fails when the result differs from what is committed.

**The C shim.** Keep it small: plain calls that take slices and return numbers or handles, no CRT type
across the boundary, and no wait for the network inside a call that Blood makes on a path it uses for
every request. `aws/crt/shim_check.c` drives it from C under sanitizers; a new path through the shim
needs a case there. A change to the CRT's own sources is a patch in `aws/crt/patches`, with its reason
in its head and a case in `aws/crt/crt_check.c` that fails without it. See
[The C shim](/reference/shim).

**The guide's snippets.** Every Blood snippet on this site is a region of
<SourceLink path="examples/guide.blood" /> or <SourceLink path="examples/guide_tests.blood" />, or an
excerpt of the sources. To change a snippet, change the code. See
[This website](/project/website#snippets).

## Conventions

- Blood's version is pinned in `workspace.blood`. CI installs the version it names, and so should you.
- AWS's models are pinned by commit in `scripts/fetch-models.sh`, and the CRT's libraries by tag in
  `scripts/build-crt.sh`.
- `blood lint` stays at zero findings.
- Generated packages are checked in, so that a program builds without the models or the generator.
- The numbers in the documentation are computed from the sources or read from
  `docs/data/coverage.json` and `docs/data/conformance.json`. The few that no program settles are in
  `docs/data/facts.json`, each with where it was measured; the research write-up carries its own.
- The picture a link to the website is shown with, `docs/public/social.png`, shows three of those
  numbers. `node docs/scripts/card.mjs` draws it, and the site does not build with a picture that
  was drawn from other numbers.

## CI {#ci}

<SourceLink path=".github/workflows/ci.yml" /> runs on every push, and on pull requests from forks. It
is modelled on zio-aws's workflow: the core first, the examples against a local AWS emulator, then
every generated client in parallel shards, and one final job to require.

| Job | What it does |
|---|---|
| Check, test, lint | `blood check`, `blood test`, `blood lint`, the {{ $facts.examples.length }} examples built against the CRT, `scripts/check-real-aws.sh`, which sends one request to the real Amazon SQS, and `scripts/check-consumer.sh`, twice: a program outside the workspace that depends on the packages from a repository made out of the checkout, then from the pushed commit as GitHub serves it. For a pushed tag, a third time, by the tag's name. <Badge type="warning" text="coming in 0.7.0" /> On the `main` branch also `scripts/check-add-client.sh`, with the models fetched by `scripts/fetch-models.sh`: the client of a service that is not checked in, generated into such a program |
| macOS (arm64), Linux (arm64), Windows (x86-64) | The same, without the lint, on the other platforms Blood publishes a toolchain for. On Windows also without `scripts/check-consumer.sh`: a fetched package [finds no CRT there](/project/limits#platform). The jobs of the other rows run on Linux x86-64. <Badge type="warning" text="coming in 0.7.0" /> On the `main` branch macOS and Linux also run `scripts/check-add-client.sh`, with the model fetched from GitHub, and Windows runs `blood run aws.codegen.main -- add kms` in the checkout |
| CRT archives / Build and pack (<Badge type="warning" text="coming in 0.7.0" /> on the `main` branch) | For Linux x86-64, Linux arm64 and Windows x86-64: `scripts/package-crt.sh --build`, the CRT built the way a release builds it and packed. The job runs nothing else, hands the archive over as an artifact and gives its SHA-256. The Linux archives are built on Ubuntu 22.04, the oldest system GitHub runs. The archive for macOS is built and checked by steps of the macOS job above |
| CRT archives / Install and link (<Badge type="warning" text="coming in 0.7.0" /> on the `main` branch) | On another machine, the artifact is compared with that SHA-256. Then `scripts/check-prebuilt.sh --install`: the installer refuses what it must, installs the archive under `/usr/local`, and `scripts/check-consumer.sh` links a program outside the workspace against it. Then `scripts/install-crt.sh --prebuilt --vendor` unpacks the archive into the clone, an example is built on it and `scripts/check-real-aws.sh` runs it. On Windows `check-prebuilt.sh` runs without `--install`, and the `--vendor` steps are the whole use of the archive. |
| C shim under sanitizers | `scripts/check-shim.sh` |
| Examples against AWS Emulator | `scripts/install-aws-emulator.sh`, then `scripts/integration.sh` |
| Generate every client | The checked-in packages are what the generator writes from the pinned models; then all {{ $n($t.generated_services) }} services are generated, and [the models' endpoint tests](/project/testing#endpoints) are run on the models and on the generated packages |
| Type-check all clients (1 to {{ $facts.ci.shards }}) | <span class="capitalize">{{ $word($facts.ci.shards) }}</span> shards that type-check them |
| CI | Succeeds when every job above did: the one check to require on a branch |

A run takes {{ $facts.measured.timings.ci }}.

### The release workflow {#release-crt}

<Badge type="warning" text="coming in 0.7.0" /> On the `main` branch, not in v0.6.0. No release has run it yet: v0.7.0 will be the first.

<SourceLink path=".github/workflows/release-crt.yml" /> runs when a release is published, a
pre-release too, and for its tag. It can be started again by hand for a tag that has a release:
`gh workflow run release-crt.yml --ref v0.7.0`. A run started on a branch stops at its first job.

| Job | What it does |
|---|---|
| The run is for a tag | The ref is a version tag, and the tag has a release |
| Archives | The two jobs of <SourceLink path=".github/workflows/crt-archives.yml" /> above, for the four systems, macOS included, without any cache |
| Sign where the archives were built | Compares each archive with the SHA-256 its build job gave, writes `SHA256SUMS`, and stores a GitHub artifact attestation for each archive. It runs no code of the repository |
| Attach the archives to the release | Asks about each archive what an install asks, with `scripts/install-crt.sh --provenance` and the commit of the tag, and makes one whole `--prebuilt` install into a scratch directory with `--attestation require`. Then it attaches the four archives and `SHA256SUMS`. An asset that is already attached is left alone when it is the same file, and stops the run when it is another |

The workflow, the scripts and the pins are those of the tag, never those of a branch. So a mistake
found in them after a tag cannot be corrected for that tag: the way out is the next version. The
comment at the top of the workflow says to rehearse on a pre-release such as `v0.7.0-rc.1` first.

How it is put together:

- One composite action, <SourceLink path=".github/actions/setup/action.yml" />, installs the Blood
  version that `workspace.blood` pins and puts the CRT into `aws/crt/vendor`. Both are cached: the
  toolchain by version, the CRT by the hash of `scripts/build-crt.sh`.
- The sanitized copies of the CRT are cached too, by the hash of the two scripts that build them.
- The generated workspace is built once, packed, and handed to the {{ $word($facts.ci.shards) }} type-checking jobs as an
  artifact. The same job builds `aws.conformance.main` and runs it on the models and on that
  workspace; what it prints is in the job's summary.
- The workflow's token can only read the repository.
- Actions are pinned by commit, which Dependabot keeps current.
- A newer push to the same branch cancels the run of the older one.

### The website's workflow

<SourceLink path=".github/workflows/website.yml" /> builds this site on every push. The build fails on
a dead link, and on an excerpt whose declaration was renamed or removed, so documentation that quotes
code cannot fall behind it silently. On the default branch it also publishes the site to GitHub Pages.
See [This website](/project/website#publishing).

## Releasing {#releasing}

Blood has no registry, so a release is a tag of this repository: `v` and the version every
`package.blood` and `aws.VERSION` carry. All the packages are released together, at one commit.

1. Set the new version: in `aws.VERSION` (<SourceLink path="aws/aws.blood" />), in the hand-written
   `package.blood` files, in the generator (`render_package` in
   <SourceLink path="codegen/render.blood" />, and the two packages its tests expect), and in the
   tests that expect it in the `user-agent` header (`aws/call_tests.blood`,
   `examples/guide_tests.blood`). Then run `scripts/generate.sh`, so that the generated packages carry
   it, and bring the README up to date where it names the tag: the two commands that fetch a release.
   `git grep -F` on the old version finds all of these. The pages of this site follow `aws.VERSION`,
   except the line of [In a project of your own](/guide/your-project#missing) that says which Blood
   each release was written against: add the new release to it.

   <Badge type="warning" text="coming in 0.7.0" /> On the `main` branch `render_package` writes `aws.VERSION` and holds the version no more. What
   is left of the generator in this step is the two packages its tests expect, in
   <SourceLink path="codegen/render_tests.blood" />.
2. Push, and wait for CI to pass on that commit.
3. Publish a release on GitHub at that commit, with what it holds and what changed since the one
   before. This creates the tag:

   ```sh
   gh release create vX.Y.Z --target COMMIT --title "blood-aws X.Y.Z" --notes-file NOTES.md
   ```

4. CI runs once more for the tag, and this time `scripts/check-consumer.sh` also fetches the packages
   by the tag's name, which is the command [In a project of your own](/guide/your-project#from-git)
   gives.

A tag is never moved: `package.lock` pins the commit a tag named when it was fetched, and a program
that fetches it later has to get the same one.

## Licence

Apache License 2.0. By contributing you agree that your contribution is licensed under it.

The project is not affiliated with Amazon Web Services or Anomaly. Please do not add their logos, or
anything that suggests an endorsement.
