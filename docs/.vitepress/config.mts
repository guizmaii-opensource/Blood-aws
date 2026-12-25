import { defineConfig } from 'vitepress'
import { readFileSync } from 'node:fs'
import { createRequire } from 'node:module'
import { fileURLToPath } from 'node:url'
// @ts-ignore: a plain JavaScript module, shared with the page generator.
import { clients, runtimeSources } from '../scripts/lib/repo.mjs'
import factsLoader from './theme/data/facts.data'
import { QUOTES, QUOTE_NAMES, quotes } from './theme/quotes'

// Where the site is served from. GitHub Pages serves a project's site under its repository's
// name, so the workflow passes `/<repository>/`; a site at the root of a domain passes `/`.
const base = normalizeBase(process.env.DOCS_BASE ?? '/blood-aws/')
const repository = (process.env.DOCS_REPOSITORY_URL || 'https://github.com/guizmaii-opensource/blood-aws').replace(/\/+$/, '')
// The address the site is published at, for what has to name it whole: the picture and the
// address a link to a page is shown with elsewhere.
const origin = (process.env.DOCS_ORIGIN || 'https://guizmaii-opensource.github.io').replace(/\/+$/, '')
const socialTitle = 'blood-aws: AWS, native in Blood'
const socialDescription =
  "An unofficial AWS SDK for the Blood language: a client for every AWS service, generated from AWS's Smithy models, on top of the AWS Common Runtime."
const socialImage = `${origin}${base}social.png`

function normalizeBase(value: string): string {
  const trimmed = value.trim().replace(/^\/+|\/+$/g, '')
  return trimmed === '' ? '/' : `/${trimmed}/`
}

// Blood's TextMate grammar, from the Blood repository (MIT, see languages/LICENSE).
const bloodGrammar = JSON.parse(readFileSync(fileURLToPath(new URL('./languages/blood.tmLanguage.json', import.meta.url)), 'utf8'))

// A page that quotes a fact (`{{ $n($t.services) }}`, see theme/quotes.ts) or links to a source
// file imports what it uses, in its own `<script setup>` or in one that is added for it. With
// that a page renders anywhere, also in the application the search box mounts to show an
// excerpt, which knows nothing of what the theme registers.
const here = (path: string) => fileURLToPath(new URL(path, import.meta.url))
const quoteImport = `import { ${QUOTE_NAMES.join(', ')} } from '${here('./theme/quote.ts')}'`
const sourceLinkImport = `import SourceLink from '${here('./theme/components/SourceLink.vue')}'`

function pageImports(src: string): string {
  const imports: string[] = []
  if (QUOTES.test(src)) imports.push(quoteImport)
  if (/<SourceLink\b/.test(src)) imports.push(sourceLinkImport)
  if (imports.length === 0) return src
  const lines = src.split('\n')
  let fence = ''
  for (let at = 0; at < lines.length; at++) {
    const mark = /^\s*(```+|~~~+)/.exec(lines[at])
    if (mark && fence === '') fence = mark[1]
    else if (mark && mark[1].startsWith(fence)) fence = ''
    else if (fence === '' && lines[at].startsWith('<script setup>')) {
      lines.splice(at + 1, 0, ...imports)
      return lines.join('\n')
    }
  }
  return `<script setup>\n${imports.join('\n')}\n</script>\n\n${src}`
}

// The search index is made from the markdown, where a quoted fact is still an expression: it
// is given its value first, so that "20,028" finds the pages that say it.
const quoted: Record<string, unknown> = quotes(factsLoader.load())

function quoteForIndex(src: string): string {
  return src.replace(/\{\{([^{}]+)\}\}/g, (whole, expression) => {
    if (!QUOTES.test(expression)) return whole
    try {
      const value = new Function(...QUOTE_NAMES, `return (${expression})`)(...QUOTE_NAMES.map((name) => quoted[name]))
      return typeof value === 'string' || typeof value === 'number' ? String(value) : whole
    } catch {
      // It also names something of the page's own script.
      return whole
    }
  })
}

// The icon of the link to the repository, drawn in the page. Given by name, the theme styles
// it from a stylesheet and, where that stylesheet is missing, fetches it from api.iconify.design:
// this site asks no other host for anything. The drawing is the one the theme would use, from
// the icon set that comes with VitePress (Simple Icons, CC0).
const simpleIcons = createRequire(import.meta.url)('@iconify-json/simple-icons/icons.json')
const githubIcon = {
  svg: `<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 ${simpleIcons.width ?? 24} ${simpleIcons.height ?? 24}" aria-hidden="true">${simpleIcons.icons.github.body}</svg>`,
}

const description =
  'A native AWS SDK for the Blood language: one client per AWS service, generated from the Smithy models, provided as a layer, on top of the AWS Common Runtime.'

// The pages that docs/scripts/pages.mjs writes: one for each checked-in client, one for
// each source file of the runtime.
const clientPages = clients().map((c: any) => ({ text: c.title, link: `/services/${c.dir}` }))
const apiPages = runtimeSources().map((path: string) => ({
  text: path,
  link: `/reference/api/${path.slice(path.lastIndexOf('/') + 1, -'.blood'.length)}`,
}))

const guide = [
  {
    text: 'Start here',
    items: [
      { text: 'Introduction', link: '/guide/introduction' },
      { text: 'Getting started', link: '/guide/getting-started' },
      { text: 'In a project of your own', link: '/guide/your-project' },
      { text: 'Blood in ten minutes', link: '/guide/blood-concepts' },
    ],
  },
  {
    text: 'Using the library',
    items: [
      { text: 'Wiring a program', link: '/guide/wiring' },
      { text: 'Configuration', link: '/guide/configuration' },
      { text: 'Where a call goes', link: '/guide/endpoints' },
      { text: 'Credentials', link: '/guide/credentials' },
      { text: 'Calling services', link: '/guide/calling-services' },
      { text: 'Errors', link: '/guide/errors' },
      { text: 'Retries, logging, your own layer', link: '/guide/retries-logging' },
      { text: 'Pagination and parallel calls', link: '/guide/pagination-concurrency' },
      { text: 'Idempotency tokens', link: '/guide/idempotency' },
      { text: 'Amazon S3', link: '/guide/s3' },
      { text: 'Streams', link: '/guide/streams' },
      { text: 'Testing your code', link: '/guide/testing' },
    ],
  },
  {
    text: 'More services',
    items: [
      { text: 'A service by hand', link: '/guide/handwritten-service' },
      { text: 'Generating a service', link: '/guide/generating' },
    ],
  },
  {
    text: 'Examples',
    items: [{ text: 'The example programs', link: '/guide/examples' }],
  },
]

const services = [
  {
    text: 'Services',
    items: [
      { text: 'Coverage', link: '/services/' },
      { text: 'Protocols', link: '/services/protocols' },
    ],
  },
  { text: 'Checked-in clients', items: clientPages },
]

const reference = [
  {
    text: 'Reference',
    items: [
      { text: 'Attributes and derivers', link: '/reference/attributes' },
      { text: 'Generated packages', link: '/reference/generated-packages' },
      { text: 'Environment variables', link: '/reference/environment' },
      { text: 'Scripts', link: '/reference/scripts' },
      { text: 'The C shim', link: '/reference/shim' },
    ],
  },
  {
    text: 'Runtime API',
    items: [{ text: 'Overview', link: '/reference/api/' }, ...apiPages],
  },
]

const project = [
  {
    text: 'Project',
    items: [
      { text: 'Architecture', link: '/project/architecture' },
      { text: 'Coming from zio-aws', link: '/project/zio-aws' },
      { text: 'Research', link: '/research' },
      { text: 'What is tested', link: '/project/testing' },
      { text: 'Limits', link: '/project/limits' },
      { text: 'Roadmap', link: '/project/roadmap' },
      { text: 'Contributing and CI', link: '/project/contributing' },
      { text: 'FAQ', link: '/project/faq' },
      { text: 'This website', link: '/project/website' },
    ],
  },
]

export default defineConfig({
  base,
  lang: 'en-GB',
  title: 'blood-aws',
  titleTemplate: ':title | blood-aws',
  description,
  cleanUrls: true,
  appearance: 'dark',
  srcExclude: ['README.md'],
  head: [
    ['link', { rel: 'icon', type: 'image/svg+xml', href: `${base}favicon.svg` }],
    ['meta', { name: 'theme-color', content: '#232f3e' }],
    ['meta', { property: 'og:type', content: 'website' }],
    ['meta', { property: 'og:site_name', content: 'blood-aws' }],
    ['meta', { property: 'og:title', content: socialTitle }],
    ['meta', { property: 'og:description', content: socialDescription }],
    // docs/public/social.png, drawn from docs/assets/social-card.html by docs/scripts/card.mjs.
    ['meta', { property: 'og:image', content: socialImage }],
    ['meta', { property: 'og:image:type', content: 'image/png' }],
    ['meta', { property: 'og:image:width', content: '1200' }],
    ['meta', { property: 'og:image:height', content: '630' }],
    ['meta', { property: 'og:image:alt', content: 'AWS, native in Blood. An unofficial AWS SDK for the Blood language.' }],
    ['meta', { name: 'twitter:card', content: 'summary_large_image' }],
    ['meta', { name: 'twitter:title', content: socialTitle }],
    ['meta', { name: 'twitter:description', content: socialDescription }],
    ['meta', { name: 'twitter:image', content: socialImage }],
  ],
  // The address of each page, for whoever shows a link to it.
  transformHead({ pageData }) {
    const path = pageData.relativePath.replace(/(^|\/)index\.md$/, '$1').replace(/\.md$/, '')
    const url = `${origin}${base}${path}`
    return [
      ['link', { rel: 'canonical', href: url }],
      ['meta', { property: 'og:url', content: url }],
    ]
  },
  markdown: {
    languages: [{ ...bloodGrammar, name: 'blood' }],
    theme: { light: 'github-light', dark: 'github-dark-dimmed' },
    // A link to a source file is part of its sentence, also when it starts a line of it.
    component: { inlineTags: ['SourceLink'] },
    config(md) {
      md.core.ruler.before('normalize', 'page-imports', (state) => {
        state.src = pageImports(state.src)
      })
    },
  },
  themeConfig: {
    logo: { src: '/logo.svg', alt: '' },
    siteTitle: 'blood-aws',
    nav: [
      { text: 'Guide', link: '/guide/introduction', activeMatch: '^/guide/' },
      { text: 'Services', link: '/services/', activeMatch: '^/services/' },
      { text: 'Reference', link: '/reference/attributes', activeMatch: '^/reference/' },
      {
        text: 'Project',
        activeMatch: '^/(project/|research)',
        items: project[0].items,
      },
    ],
    sidebar: {
      '/guide/': guide,
      '/services/': services,
      '/reference/': reference,
      '/project/': project,
      '/research': project,
    },
    socialLinks: [{ icon: githubIcon, link: repository, ariaLabel: 'The repository on GitHub' }],
    search: {
      provider: 'local',
      options: {
        detailedView: true,
        _render(src, env, md) {
          const html = md.render(quoteForIndex(src), env)
          return env.frontmatter?.search === false ? '' : html
        },
      },
    },
    outline: { level: [2, 3], label: 'On this page' },
    externalLinkIcon: true,
    footer: {
      message:
        'An unofficial project. Not affiliated with, endorsed by or sponsored by Amazon Web Services or Anomaly. AWS and Amazon service names are trademarks of Amazon.com, Inc. or its affiliates.',
      // The footer only shows on pages without a sidebar, which is the landing page alone.
      copyright:
        'Released under the Apache License 2.0.' +
        '<span class="made-with">Made with 🩸 by <a href="https://github.com/guizmaii" target="_blank" rel="noreferrer">Jules Ivanic</a></span>',
    },
  },
})
