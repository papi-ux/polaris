import './app.css'
import { createApp } from 'vue'
import App from './App.vue'
import DashboardView from './views/DashboardView.vue'
import ReconnectingView from './views/ReconnectingView.vue'
import { createRouter, createWebHashHistory } from 'vue-router'
import i18n from './locale'
import {
  isDynamicImportError,
  redirectToIpv4Loopback,
  wrapFetchWithCsrfToken,
} from './router-helpers.js'
import { initializeWebUiAuthState } from './auth-state.js'
import { createWebUiAuthGuard } from './router-auth.js'
import { embeddedClient, initClientEmbed } from './client-embed.js'
import { artworkKeyReturn, artworkKeyRoute, libraryArtworkSource } from './artwork-key-route.js'
import { THEMES } from './theme.js'
import { installRouteMotion } from './route-motion.js'

// What an app that opened the console inside itself said (Nova's Host Console), read before the
// shell asks for its theme or a view decides where Play goes.
initClientEmbed({ themes: THEMES.map(theme => theme.id) })

// CSRF token from server-injected meta tag
const csrfToken = document.querySelector('meta[name="csrf-token"]')?.content || ''

// Wrap global fetch to include CSRF token on mutating requests
window.fetch = wrapFetchWithCsrfToken(window.fetch, csrfToken)

function normalizeLegacyPairingRoute() {
  const legacyPairing = window.location.hash.match(/^#\/pin#(PIN|OTP|TOFU)$/i)
  if (!legacyPairing) {
    return
  }

  const method = legacyPairing[1].toUpperCase()
  const nextUrl = `${window.location.pathname}${window.location.search}#/pin?method=${method}`
  window.history.replaceState(null, '', nextUrl)
}

normalizeLegacyPairingRoute()

const routes = [
  { path: '/', component: DashboardView },
  { path: '/info', component: () => import(/* webpackChunkName: "home" */ './views/HomeView.vue') },
  { path: '/apps', props: route => ({
    emulatorManagement: route.query.view === 'emulators',
    setupIntent: ['manual', 'review', 'desktop'].includes(route.query.setup) ? route.query.setup : undefined,
    libraryImport: route.query.import === 'review' ? 'review' : undefined,
    libraryGroup: route.query.group === 'source' ? 'source' : undefined,
    setupSource: typeof route.query.source === 'string' ? route.query.source : undefined,
    artworkSource: libraryArtworkSource(route.query),
    setupTarget: typeof route.query.target === 'string' ? route.query.target : undefined,
    gameTarget: typeof route.query.game === 'string' ? route.query.game : undefined,
    mediaTarget: typeof route.query.media === 'string' ? route.query.media : undefined,
    mediaRole: typeof route.query.role === 'string' ? route.query.role : undefined,
    libraryView: route.query.view === 'sources' ? 'sources' : undefined,
    findSource: route.query.view === 'sources' && typeof route.query.find === 'string' ? route.query.find : undefined,
  }), component: () => import(/* webpackChunkName: "apps" */ './views/AppsView.vue') },
  { path: '/plugins', props: route => ({
    sourceSetup: route.query.setup === 'source', libraryFlow: route.query.from === 'library', artworkFlow: route.query.from === 'artwork',
    initialFilter: typeof route.query.filter === 'string' ? route.query.filter : '',
    focusPlugin: typeof route.query.focus === 'string' ? route.query.focus : '',
    setupKey: route.query.key === 'setup' && route.query.focus === 'steamgriddb',
    keyReturn: artworkKeyReturn(route.query),
  }), component: () => import('./components/LibraryCatalog.vue') },
  { path: '/browser-stream', component: () => import(/* webpackChunkName: "browser-stream" */ './views/BrowserStreamView.vue') },
  { path: '/webrtc', redirect: '/browser-stream' },
  { path: '/config', component: () => import(/* webpackChunkName: "config" */ './views/ConfigView.vue') },
  { path: '/pin', component: () => import(/* webpackChunkName: "pin" */ './views/PinView.vue') },
  { path: '/spaces', component: () => import(/* webpackChunkName: "spaces" */ './views/SpacesView.vue') },
  { path: '/password', component: () => import(/* webpackChunkName: "password" */ './views/PasswordView.vue') },
  { path: '/troubleshooting', component: () => import(/* webpackChunkName: "troubleshooting" */ './views/TroubleshootingView.vue') },
  { path: '/setup', props: { secured: true }, component: () => import('./views/WelcomeView.vue') },
  { path: '/welcome', component: () => import(/* webpackChunkName: "welcome" */ './views/WelcomeView.vue') },
  { path: '/login', component: () => import(/* webpackChunkName: "login" */ './views/LoginView.vue') },
  { path: '/recover', component: () => import(/* webpackChunkName: "recover" */ './views/RecoveryView.vue') },
  { path: '/reconnecting', component: ReconnectingView },
]

const router = createRouter({
  history: createWebHashHistory(),
  routes,
  scrollBehavior(to) {
    if (to.hash) {
      return { el: to.hash, behavior: 'smooth' }
    }
    return { top: 0 }
  },
})

// Auth guard - distinguish confirmed logout from temporary host unavailability.
// Shared state lets the reconnect view hand a successful probe back to the guard
// without issuing a second request during route recovery.
initializeWebUiAuthState()

function dynamicImportReloadKey(to) {
  return `polaris:dynamic-import-reload:${to.fullPath || to.path || '/'}`
}

function reloadDynamicImportTarget(to) {
  const target = to.fullPath || to.path || '/'
  const key = dynamicImportReloadKey(to)
  if (sessionStorage.getItem(key)) {
    return false
  }

  sessionStorage.setItem(key, '1')
  const url = new URL(window.location.href)
  url.hash = target
  url.searchParams.set('polarisReload', String(Date.now()))
  window.location.replace(url.toString())
  return true
}

router.beforeEach(createWebUiAuthGuard())
router.beforeEach(to => {
  if (to.path === '/config' && to.hash === '#steamgriddb_api_key' && embeddedClient() !== 'nova') {
    return { ...artworkKeyRoute(to.query), replace: true }
  }
})

router.afterEach((to) => {
  sessionStorage.removeItem(dynamicImportReloadKey(to))
})
// Registered after the guards: a page left for good keeps its place for Back, and a new page opens at its top.
installRouteMotion(router)

router.onError((error, to) => {
  if (isDynamicImportError(error) && redirectToIpv4Loopback(window.location, window.location.replace.bind(window.location), `#${to.fullPath}`)) {
    return
  }

  if (isDynamicImportError(error) && reloadDynamicImportTarget(to)) {
    return
  }

  console.error('[Polaris] router', error)
})

const app = createApp(App)

app.config.errorHandler = (err, instance, info) => {
  console.error('[Polaris]', info, err)
}

i18n().then(i18nInstance => {
  app.use(i18nInstance)
  app.provide('i18n', i18nInstance.global)
  app.use(router)
  app.mount('#app')
})
