---
title: This website
description: How this documentation site is built - VitePress, pages generated from the sources, numbers computed from data, snippets the compiler checks - and how to build, preview and publish it.
---

# This website

The site is in <SourceLink path="docs" />, built with [VitePress](https://vitepress.dev). It is static:
what GitHub Pages serves is plain files, and a page makes no request to any other site. There are no
analytics, no fonts or scripts from a CDN, and search runs in the browser on an index built with the
site.

## Build and preview

It needs Node 20 or newer. It does not need Blood, the CRT or the models.

```sh
cd docs
npm ci
npm run dev        # a local server that reloads as you edit
npm run build      # the site, in docs/.vitepress/dist
npm run preview    # serves what was built
```

The site is served under a path, `/blood-aws/` by default, which is where GitHub Pages puts a project's
site. `DOCS_BASE` changes it:

```sh
DOCS_BASE=/ npm run build
```

## Three rules it is built on

### Snippets are code the compiler checks {#snippets}

No Blood snippet on this site was typed into a page. Each is one of:

- **A region of the examples package.** <SourceLink path="examples/guide.blood" /> and
  <SourceLink path="examples/guide_tests.blood" /> mark regions with `// #region name` and
  `// #endregion name`, and a page includes one by name. `blood check` compiles them, `blood test` runs
  the tests among them, and `blood lint` keeps them clean.
- **An excerpt of the sources.** <SourceLink path="docs/scripts/excerpts.mjs" /> names declarations of
  the runtime, of the generated packages and of the tests, and they are cut out when the site is built.
  A declaration that was renamed or removed fails the build, with its name.
- **A whole file**: the example programs.

The tables of fields and of attribute keys are cut from the doc comments of the structures they
describe, the same way.

### Numbers are computed {#numbers}

A count that the sources, the models or a program settle is not typed into a page.

- **Coverage.** `scripts/generate.sh --all` writes a package for each model it can serve, and a report
  with one line for each model. <SourceLink path="docs/scripts/coverage.mjs" /> joins the report with
  the models and with the packages next to it, and writes
  <SourceLink path="docs/data/coverage.json" />: every service, its protocol, its operations, what the
  generator made of it, the functions whose answer is read as it arrives, those whose body is written
  piece by piece, those that are sent events while they answer, those that ask for HTTP/2, and how
  much it wrote. That
  file is checked in, so the site builds without the models.

  ```sh
  scripts/fetch-models.sh api-models-aws
  scripts/generate.sh --all --no-check api-models-aws/models /tmp/all-aws
  (cd docs && npm run coverage -- ../api-models-aws/models /tmp/all-aws/report.tsv)
  ```

- **Endpoint tests.** <SourceLink path="docs/scripts/conformance.mjs" /> reads what
  [`aws.conformance.main`](/project/testing#endpoints) prints about the same models and packages, and
  writes <SourceLink path="docs/data/conformance.json" />, checked in as well:

  ```sh
  blood build aws.conformance.main --release -o /tmp/conformance
  /tmp/conformance api-models-aws/models /tmp/all-aws > /tmp/conformance.txt
  (cd docs && npm run conformance -- /tmp/conformance.txt)
  ```

- **The repository.** The number of tests, of lines, of clients and of operations, the pinned versions,
  the commit of the models, the limits the C shim is built with and the shards of CI are read from the
  sources each time the site is built (<SourceLink path="docs/scripts/lib/repo.mjs" />).
- **What no file settles**, such as how long a build takes, is in
  <SourceLink path="docs/data/facts.json" />, each with where it was measured.

Two texts are shown as the repository has them, numbers included: the
[research write-up](/research), and the table of the README's section "Where a call goes", which
[the page of that name](/guide/endpoints) quotes.

A page quotes a computed number as an expression: this sentence's source says
<code v-pre>{{ $n($t.generated_services) }}</code> where you read {{ $n($t.generated_services) }}.
The names a page may use are in <SourceLink path="docs/.vitepress/theme/quotes.ts" />.

The coverage data on this site is that of AWS's models of {{ $facts.measured.models.date }}, at commit
<code>{{ $facts.models_commit.slice(0, 12) }}</code>.

### Reference pages are generated {#generated}

<SourceLink path="docs/scripts/pages.mjs" /> writes two sets of pages before each build, from the
sources and nothing else:

- **One page for each checked-in client**, found by scanning `aws/*/service.blood`: its operations
  with both names, how each travels, its idempotency token, the errors its model names, and the
  operations the generator left out. A client that is added to the repository gets its page, and its
  place in the navigation, without a change here.
- **The runtime API**, one page for each source file of the runtime, from its `///` comments.

Those pages are not checked in.

## Layout

| Path | What it is |
|---|---|
| `docs/index.md` | The landing page |
| `docs/guide/`, `docs/services/`, `docs/reference/`, `docs/project/` | The hand-written pages |
| `docs/research.md` | The research write-up, as it is in the repository |
| `docs/data/` | `coverage.json`, `conformance.json` and `facts.json` |
| `docs/scripts/` | `pages.mjs`, `excerpts.mjs`, `coverage.mjs`, `conformance.mjs`, `card.mjs`, and what they share |
| `docs/.vitepress/config.mts` | Navigation, search, highlighting, and the imports every page gets |
| `docs/.vitepress/theme/` | The theme: colours, the landing page, the components the pages use |
| `docs/.vitepress/languages/` | Blood's grammar for the highlighter |
| `docs/public/` | The logo, the icon and the preview picture |
| `docs/assets/` | The banners the README shows, and the page the preview picture is drawn from, by `card.mjs` |

## Publishing {#publishing}

<SourceLink path=".github/workflows/website.yml" /> builds the site on every push and on pull requests
from forks. On the default branch it also publishes it to GitHub Pages.

Publishing has to be switched on once, by someone who administers the repository: **Settings, Pages,
Source: GitHub Actions**. Until then the workflow builds and checks the site and says in a notice that
it published nothing.

If the default branch is renamed after that, check that the `github-pages` environment (Settings,
Environments) still allows deployments from it.

## Highlighting

Blood is highlighted with the TextMate grammar from the
[Blood repository](https://github.com/anomalyco/blood), which is MIT licensed. The copy and its
licence are in <SourceLink path="docs/.vitepress/languages" />.

## Look

The colours mix the two things the project joins: the dark blue-grey and the orange long associated
with AWS, and a blood red. The mark, a cloud with a drop cut into it, was drawn for this site. It is
not AWS's logo or Anomaly's, and neither appears anywhere on the site.

## Unofficial

This is an independent project. It is not affiliated with, endorsed by or sponsored by Amazon
Web Services or Anomaly. AWS and the names of its services are trademarks of Amazon.com, Inc. or its
affiliates. The site's own content is released under the Apache License 2.0, like the code.
