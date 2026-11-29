import { readFileSync } from 'node:fs'
import { join } from 'node:path'
import { enableAutoUnmount, mount } from '@vue/test-utils'
import { afterEach, beforeEach, describe, expect, it, vi } from 'vitest'
import { nextTick, ref } from 'vue'

enableAutoUnmount(afterEach)

// The tab renders through the injected translator; resolve the real English
// locale here so the assertions below keep reading the shipped copy.
const locale = JSON.parse(readFileSync(join(process.cwd(), 'src_assets/common/assets/web/public/assets/locale/en.json'), 'utf8'))
function translate(key, params = {}) {
  const value = key.split('.').reduce((node, part) => (node && typeof node === 'object' ? node[part] : undefined), locale)
  if (typeof value !== 'string') return key
  return value.replace(/\{(\w+)\}/g, (match, name) => (name in params ? String(params[name]) : match))
}

import AiOptimizer from './configs/tabs/AiOptimizer.vue'

const mockState = {
  status: ref(null),
  cache: ref([]),
  history: ref([]),
  devices: ref([]),
  loading: ref(false),
  modelCatalog: ref(null),
  modelsLoading: ref(false),
}

const mockAiOptimizer = {
  fetchStatus: vi.fn(() => Promise.resolve(mockState.status.value)),
  fetchCache: vi.fn(() => Promise.resolve(mockState.cache.value)),
  fetchHistory: vi.fn(() => Promise.resolve(mockState.history.value)),
  fetchDevices: vi.fn(() => Promise.resolve(mockState.devices.value)),
  fetchModels: vi.fn(() => Promise.resolve(mockState.modelCatalog.value)),
  clearCache: vi.fn(() => Promise.resolve(true)),
  testConnection: vi.fn(() => Promise.resolve({ status: true })),
}

const mockToast = vi.fn()

vi.mock('./composables/useAiOptimizer', () => ({
  useAiOptimizer: () => ({
    ...mockState,
    ...mockAiOptimizer,
  }),
}))

vi.mock('./composables/useToast', () => ({
  useToast: () => ({ toast: mockToast }),
}))

function defaultConfig(overrides = {}) {
  return {
    ai_enabled: 'disabled',
    adaptive_bitrate_enabled: 'disabled',
    ai_provider: 'anthropic',
    ai_model: 'claude-haiku-4-5-20251001',
    ai_auth_mode: 'subscription',
    ai_api_key: '',
    clear_ai_api_key: false,
    has_ai_api_key: false,
    ai_base_url: 'https://api.anthropic.com',
    ai_use_subscription: 'enabled',
    ai_codex_home: '',
    ai_timeout_ms: 5000,
    ai_cache_ttl_hours: 168,
    ...overrides,
  }
}

async function flushMounted() {
  await Promise.resolve()
  await Promise.resolve()
  await nextTick()
}

function mountOptimizer(config = defaultConfig()) {
  return mount(AiOptimizer, {
    props: { config },
    attachTo: document.body,
    global: { provide: { i18n: { t: translate } } },
  })
}

describe('AI optimizer guided setup', () => {
  beforeEach(() => {
    document.body.innerHTML = ''
    vi.clearAllMocks()
    mockState.status.value = {
      enabled: false,
      provider: 'anthropic',
      model: 'claude-haiku-4-5-20251001',
      auth_mode: 'subscription',
      base_url: 'https://api.anthropic.com',
      cli_available: true,
      cli_authenticated: false,
      cli_login_command: 'claude auth login',
      subscription_cli: 'Claude CLI',
      cache_count: 0,
      in_flight_requests: 0,
    }
    mockState.cache.value = []
    mockState.history.value = []
    mockState.devices.value = [{ name: 'Steam Deck OLED', type: 'handheld' }]
    mockState.loading.value = false
    mockState.modelCatalog.value = null
    mockState.modelsLoading.value = false
    mockAiOptimizer.testConnection.mockResolvedValue({ status: true })
  })

  it('distinguishes a selected model from the other guided settings choices', async () => {
    const config = defaultConfig({ ai_model: 'previous-model' })
    const wrapper = mountOptimizer(config)
    try {
      await flushMounted()
      const choices = wrapper.findAll('datalist + div button')
      expect(choices.length).toBeGreaterThan(1)
      const next = choices.find(choice => choice.text() !== config.ai_model)
      expect(next.attributes('aria-pressed')).toBe('false')
      await next.trigger('click')
      expect(config.ai_model).toBe(next.text())
      const selected = wrapper.findAll('datalist + div button[aria-pressed="true"]')
      expect(selected.map(choice => choice.text())).toEqual([config.ai_model])
    } finally {
      wrapper.unmount()
    }
  })

  it('surfaces a recommended setup checklist and provider cards with auth plus runtime state', async () => {
    const config = defaultConfig()
    const wrapper = mountOptimizer(config)
    await flushMounted()

    const text = wrapper.text()
    expect(text).toContain('Recommended Setup')
    expect(text).toContain('1. Choose provider')
    expect(text).toContain('2. Verify auth')
    expect(text).toContain('3. Test draft')
    expect(text).toContain('4. Enable explanations')
    expect(text).not.toContain('Build first stream profile')
    expect(text).toContain('Auth: Subscription, API Key')
    expect(text).toContain('Saved runtime')
    expect(text).toContain('Run claude auth login')
  })

  it('shows Claude sign-in instructions even before runtime status is available', async () => {
    mockState.status.value = null
    const config = defaultConfig()
    const wrapper = mountOptimizer(config)
    await flushMounted()
    expect(wrapper.text()).toContain('claude auth login')
    expect(wrapper.text()).toContain('same user running Polaris')
    expect(wrapper.text()).toContain('no separate subscription sign-in')
    expect(wrapper.text()).toContain('Polaris does not collect subscription credentials')
    expect(wrapper.text()).toContain('Administrator-managed hooks and policy can still run')
    expect(wrapper.text()).toContain('Polaris does not apply settings or run recovery actions from AI responses')
    const profile = wrapper.findAll('button').find(button => button.text().includes('Use the local Claude subscription session.'))
    await profile.trigger('click')
    expect(config.ai_timeout_ms).toBe(30000)
    wrapper.unmount()
  })

  it('distinguishes an unverified Claude login from a signed-in CLI', async () => {
    mockState.status.value.cli_auth_verified = false
    const wrapper = mountOptimizer()
    await flushMounted()
    expect(wrapper.text()).toContain('sign-in could not be verified')
    mockState.status.value.cli_auth_verified = true
    mockState.status.value.cli_authenticated = true
    await nextTick()
    expect(wrapper.text()).not.toContain('sign-in could not be verified')
    expect(wrapper.text()).toContain('Signed in')
    wrapper.unmount()
  })

  it('replaces the inherited five-second Claude timeout before testing a draft', async () => {
    const config = defaultConfig()
    const wrapper = mountOptimizer(config)
    await flushMounted()
    expect(config.ai_timeout_ms).toBe(30000)
    const testButton = wrapper.findAll('button').find(button => button.text().includes('Test Explanation'))
    await testButton.trigger('click')
    await flushMounted()
    expect(mockAiOptimizer.testConnection.mock.calls[0][0]).toMatchObject({ ai_timeout_ms: 30000 })
    wrapper.unmount()
  })

  it('uses the Claude timeout when selecting its provider card or subscription auth', async () => {
    const config = defaultConfig({ ai_provider: 'gemini', ai_auth_mode: 'api_key', ai_use_subscription: 'disabled' })
    const wrapper = mountOptimizer(config)
    await flushMounted()
    const claudeCard = wrapper.findAll('button').find(button => button.text().includes('Claude') && !button.text().includes('Claude CLI'))
    await claudeCard.trigger('click')
    await flushMounted()
    expect(config.ai_timeout_ms).toBe(5000)
    const subscriptionCard = wrapper.findAll('button').find(button => button.text().startsWith('Subscription'))
    await subscriptionCard.trigger('click')
    await flushMounted()
    expect(config.ai_timeout_ms).toBe(30000)
    const openAiCard = wrapper.findAll('button').find(button => button.text().includes('OpenAI'))
    await openAiCard.trigger('click')
    await flushMounted()
    expect(config.ai_timeout_ms).toBe(5000)
    await claudeCard.trigger('click')
    await flushMounted()
    expect(config.ai_timeout_ms).toBe(30000)
    wrapper.unmount()
  })

  it('preserves a longer custom Claude timeout through mounting and provider changes', async () => {
    const config = defaultConfig({ ai_timeout_ms: 90000 })
    const wrapper = mountOptimizer(config)
    await flushMounted()
    expect(config.ai_timeout_ms).toBe(90000)
    const openAiCard = wrapper.findAll('button').find(button => button.text().includes('OpenAI'))
    await openAiCard.trigger('click')
    await flushMounted()
    const claudeCard = wrapper.findAll('button').find(button => button.text().includes('Claude') && !button.text().includes('Claude CLI'))
    await claudeCard.trigger('click')
    await flushMounted()
    expect(config.ai_timeout_ms).toBe(90000)
    wrapper.unmount()
  })

  it('applies provider-card selection as the first guided setup step', async () => {
    const config = defaultConfig()
    const wrapper = mountOptimizer(config)
    await flushMounted()

    const openAiCard = wrapper.findAll('button').find(button => button.text().includes('OpenAI'))
    expect(openAiCard).toBeTruthy()

    await openAiCard.trigger('click')
    await nextTick()

    expect(config.ai_provider).toBe('openai')
    expect(config.ai_model).toBe('gpt-5.4-mini')
    expect(config.ai_base_url).toBe('https://api.openai.com/v1')
    expect(config.ai_auth_mode).toBe('subscription')
    expect(wrapper.text()).toContain('Guided step: choose the OpenAI setup that matches your auth')
  })

  it('uses a realistic bounded timeout when selecting a local provider profile', async () => {
    const config = defaultConfig()
    const wrapper = mountOptimizer(config)
    await flushMounted()

    const localCard = wrapper.findAll('button').find(button => button.text().includes('Local'))
    expect(localCard).toBeTruthy()
    await localCard.trigger('click')
    await nextTick()

    const ollamaProfile = wrapper.findAll('button').find(button => button.text().includes('Ollama'))
    expect(ollamaProfile).toBeTruthy()
    await ollamaProfile.trigger('click')
    await nextTick()

    expect(config.ai_provider).toBe('local')
    expect(config.ai_auth_mode).toBe('none')
    expect(config.ai_timeout_ms).toBe(60000)
    expect(wrapper.find('input[type="number"][max="120000"]').exists()).toBe(true)
  })

  it('selects DeepSeek API settings without reusing another provider key', async () => {
    vi.useFakeTimers()
    const config = defaultConfig({ ai_api_key: 'previous-provider-key', has_ai_api_key: true })
    const wrapper = mountOptimizer(config)
    try {
      await flushMounted()
      const card = wrapper.findAll('button').find(button => button.text().includes('DeepSeek'))
      await card.trigger('click')
      await nextTick()
      expect(config.ai_provider).toBe('deepseek')
      expect(config.ai_model).toBe('deepseek-v4-flash')
      expect(config.ai_base_url).toBe('https://api.deepseek.com')
      expect(config.ai_auth_mode).toBe('api_key')
      expect(config.ai_use_subscription).toBe('disabled')
      expect(config.ai_timeout_ms).toBe(30000)
      expect(config.ai_api_key).toBe('')
      expect(config.clear_ai_api_key).toBe(true)
      await vi.advanceTimersByTimeAsync(400)
      expect(mockAiOptimizer.fetchModels).toHaveBeenLastCalledWith(expect.objectContaining({
        ai_provider: 'deepseek', ai_api_key: '', clear_ai_api_key: true,
      }))
      await wrapper.find('input[placeholder="sk-..."]').setValue('new-deepseek-fixture-key')
      await nextTick()
      await vi.advanceTimersByTimeAsync(400)
      expect(mockAiOptimizer.fetchModels).toHaveBeenLastCalledWith(expect.objectContaining({
        ai_provider: 'deepseek', ai_api_key: 'new-deepseek-fixture-key', clear_ai_api_key: false,
      }))
    } finally {
      wrapper.unmount()
      vi.useRealTimers()
    }
  })

  it('preserves a saved DeepSeek configuration and custom timeout when opening the tab', async () => {
    const config = defaultConfig({
      ai_provider: 'deepseek', ai_model: 'deepseek-v4-pro', ai_auth_mode: 'api_key',
      ai_base_url: 'https://api.deepseek.com/v1', ai_timeout_ms: 45000, has_ai_api_key: true,
    })
    const wrapper = mountOptimizer(config)
    await flushMounted()
    expect(config.ai_model).toBe('deepseek-v4-pro')
    expect(config.ai_base_url).toBe('https://api.deepseek.com/v1')
    expect(config.ai_timeout_ms).toBe(45000)
    expect(config.clear_ai_api_key).toBe(false)
    wrapper.unmount()
  })

  it('adopts the Codex CLI model when the tab pre-filled the hosted default', async () => {
    const config = defaultConfig({
      ai_provider: 'openai',
      ai_model: 'gpt-5.4-mini',
      ai_base_url: 'https://api.openai.com/v1',
      ai_auth_mode: 'subscription',
      ai_use_subscription: 'enabled',
    })
    const catalog = {
      status: true,
      provider: 'openai',
      model: 'gpt-5.4-mini',
      auth_mode: 'subscription',
      base_url: 'https://api.openai.com/v1',
      discovered: true,
      source: 'codex_cli',
      cli_default_model: 'gpt-5.6-sol',
      model_count: 2,
      models: [{ id: 'gpt-6-astra', label: 'GPT-6-Astra' }, { id: 'gpt-5.6-sol', label: 'GPT-5.6-Sol' }],
      fallback_models: [],
    }
    mockState.modelCatalog.value = catalog
    mockAiOptimizer.fetchModels.mockResolvedValue(catalog)
    try {
      const wrapper = mountOptimizer(config)
      await flushMounted()

      const refreshButton = wrapper.findAll('button').find(button => button.text().includes('Refresh List'))
      expect(refreshButton).toBeTruthy()
      expect(refreshButton.attributes('disabled')).toBeUndefined()

      await refreshButton.trigger('click')
      await flushMounted()

      expect(config.ai_model).toBe('gpt-5.6-sol')
      expect(wrapper.text()).toContain('Models your Codex CLI can use')
    } finally {
      mockState.modelCatalog.value = null
      mockAiOptimizer.fetchModels.mockImplementation(() => Promise.resolve(mockState.modelCatalog.value))
    }
  })

  it('keeps a model the user chose when the Codex CLI list arrives', async () => {
    const config = defaultConfig({
      ai_provider: 'openai',
      ai_model: 'gpt-5.6-luna',
      ai_base_url: 'https://api.openai.com/v1',
      ai_auth_mode: 'subscription',
      ai_use_subscription: 'enabled',
    })
    const catalog = {
      status: true,
      provider: 'openai',
      model: 'gpt-5.6-luna',
      auth_mode: 'subscription',
      base_url: 'https://api.openai.com/v1',
      discovered: true,
      source: 'codex_cli',
      cli_default_model: 'gpt-5.6-sol',
      model_count: 1,
      models: [{ id: 'gpt-5.6-sol', label: 'GPT-5.6-Sol' }],
      fallback_models: [],
    }
    mockState.modelCatalog.value = catalog
    mockAiOptimizer.fetchModels.mockResolvedValue(catalog)
    try {
      const wrapper = mountOptimizer(config)
      await flushMounted()
      const refreshButton = wrapper.findAll('button').find(button => button.text().includes('Refresh List'))
      await refreshButton.trigger('click')
      await flushMounted()
      expect(config.ai_model).toBe('gpt-5.6-luna')
    } finally {
      mockState.modelCatalog.value = null
      mockAiOptimizer.fetchModels.mockImplementation(() => Promise.resolve(mockState.modelCatalog.value))
    }
  })

  it('renders failed draft tests as structured actionable feedback', async () => {
    const config = defaultConfig({
      ai_provider: 'openai',
      ai_model: 'gpt-5.4-mini',
      ai_base_url: 'https://api.openai.com/v1',
      ai_auth_mode: 'subscription',
      ai_use_subscription: 'enabled',
    })
    mockAiOptimizer.testConnection.mockResolvedValue({
      status: false,
      error: 'codex CLI is not authorized for this runtime HOME',
      action: 'Run codex login or set CODEX_HOME to the signed-in account home.',
      retryable: true,
    })

    const wrapper = mountOptimizer(config)
    await flushMounted()

    const testButton = wrapper.findAll('button').find(button => button.text().includes('Test Explanation'))
    expect(testButton).toBeTruthy()

    await testButton.trigger('click')
    await flushMounted()

    const text = wrapper.text()
    expect(text).toContain('Action needed')
    expect(text).toContain('codex CLI is not authorized for this runtime HOME')
    expect(text).toContain('Run codex login or set CODEX_HOME to the signed-in account home.')
    expect(text).toContain('Retry after Fixing Auth')
  })

  it('explains a local inference timeout without blaming authentication', async () => {
    const config = defaultConfig({
      ai_provider: 'local',
      ai_model: 'qwen3.8:27b',
      ai_base_url: 'http://127.0.0.1:11434/v1',
      ai_auth_mode: 'none',
      ai_use_subscription: 'disabled',
      ai_timeout_ms: 5000,
    })
    mockAiOptimizer.testConnection.mockResolvedValue({
      status: false,
      code: 'inference_timeout',
      error: 'Model inference timed out after 60 seconds',
      detail: 'Large local models may still be loading.',
      action: 'Warm the model once, or raise Provider timeout to 60000 ms, then retry.',
      retryable: true,
    })

    const wrapper = mountOptimizer(config)
    await flushMounted()

    const testButton = wrapper.findAll('button').find(button => button.text().includes('Test Explanation'))
    expect(testButton).toBeTruthy()
    await testButton.trigger('click')
    await flushMounted()

    const text = wrapper.text()
    expect(config.ai_timeout_ms).toBe(60000)
    expect(text).toContain('Model inference timed out after 60 seconds')
    expect(text).toContain('Large local models may still be loading.')
    expect(text).toContain('raise Provider timeout to 60000 ms')
    expect(text).toContain('Retry Test')
    expect(text).not.toContain('Retry after Fixing Auth')
  })
})
