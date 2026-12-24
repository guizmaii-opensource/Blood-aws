import { h } from 'vue'
import type { Theme } from 'vitepress'
import DefaultTheme from 'vitepress/theme'
import './style.css'
import ArchitectureDiagram from './components/ArchitectureDiagram.vue'
import ClientList from './components/ClientList.vue'
import CoverageNumbers from './components/CoverageNumbers.vue'
import DocNote from './components/DocNote.vue'
import Landing from './components/Landing.vue'
import OperationFilter from './components/OperationFilter.vue'
import ProtocolBars from './components/ProtocolBars.vue'
import SourceLink from './components/SourceLink.vue'

export default {
  extends: DefaultTheme,
  Layout() {
    // The built-in footer only shows on pages without a sidebar: the note that this is an
    // unofficial project goes under every document too.
    return h(DefaultTheme.Layout, null, { 'doc-after': () => h(DocNote) })
  },
  enhanceApp({ app }) {
    app.component('ArchitectureDiagram', ArchitectureDiagram)
    app.component('ClientList', ClientList)
    app.component('CoverageNumbers', CoverageNumbers)
    app.component('Landing', Landing)
    app.component('OperationFilter', OperationFilter)
    app.component('ProtocolBars', ProtocolBars)
    app.component('SourceLink', SourceLink)
  },
} satisfies Theme
