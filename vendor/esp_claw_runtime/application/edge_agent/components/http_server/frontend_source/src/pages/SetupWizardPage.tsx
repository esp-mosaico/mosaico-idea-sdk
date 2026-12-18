import {
  For,
  Show,
  batch,
  createMemo,
  createSignal,
  Match,
  onMount,
  Switch,
  type Component,
} from 'solid-js';
import { createStore } from 'solid-js/store';
import type { AppConfig } from '../api/client';
import { saveConfigPatch } from '../api/client';
import { ImPage } from './ImPage';
import { LanguageSwitcher } from '../components/layout/LanguageSwitcher';
import { Banner } from '../components/ui/Banner';
import { Button } from '../components/ui/Button';
import { TextInput } from '../components/ui/FormField';
import { LabelLink } from '../components/ui/LabelLink';
import { getProviderLinks, TAVILY_API_KEY_URL } from '../constants/externalLinks';
import { t, currentLocale } from '../i18n';
import { appConfig, ensureConfigGroups, patchConfigLocal } from '../state/config';
import { pushToast } from '../state/toast';

type TabId =
  | 'status'
  | 'basic'
  | 'llm'
  | 'im'
  | 'webreq'
  | 'memory'
  | 'webim'
  | 'capabilities'
  | 'skills'
  | 'files';

type SetupWizardPageProps = {
  onRestartRequest: (targetTab: TabId) => void;
};

type ProviderKey =
  | 'openai'
  | 'bailian'
  | 'deepseek'
  | 'anthropic'
  | 'kimi_global'
  | 'kimi_cn'
  | 'minimax_global'
  | 'minimax_cn'
  | 'openai_compatible'
  | 'anthropic_compatible';

type LlmForm = {
  llm_api_key: string;
  llm_model: string;
  llm_timeout_ms: string;
  llm_max_tokens: string;
  llm_backend_type: string;
  llm_base_url: string;
  llm_auth_type: string;
  llm_default_image_max_bytes: string;
  llm_max_tokens_field: string;
  llm_reasoning_effort: string;
  llm_supports_tools: string;
  llm_supports_vision: string;
  llm_image_remote_url_only: string;
};

type SearchForm = {
  search_brave_key: string;
  search_tavily_key: string;
  search_http_allowlist: string;
};

type ProviderPreset = {
  llm_backend_type: string;
  llm_base_url: string;
  llm_auth_type: string;
  llm_default_image_max_bytes: string;
  llm_max_tokens_field: string;
  llm_reasoning_effort?: string;
  llm_supports_tools: string;
  llm_supports_vision: string;
  llm_image_remote_url_only: string;
  llm_model: string;
};

const PROVIDER_PRESETS: Record<ProviderKey, ProviderPreset> = {
  openai: {
    llm_backend_type: 'openai_responses',
    llm_base_url: 'https://api.openai.com/v1',
    llm_auth_type: 'bearer',
    llm_default_image_max_bytes: '524288',
    llm_max_tokens_field: 'max_output_tokens',
    llm_reasoning_effort: 'medium',
    llm_supports_tools: 'true',
    llm_supports_vision: 'true',
    llm_image_remote_url_only: 'false',
    llm_model: 'gpt-5.6-sol',
  },
  bailian: {
    llm_backend_type: 'openai_compatible',
    llm_base_url: 'https://dashscope.aliyuncs.com/compatible-mode/v1',
    llm_auth_type: 'bearer',
    llm_default_image_max_bytes: '524288',
    llm_max_tokens_field: 'max_tokens',
    llm_supports_tools: 'true',
    llm_supports_vision: 'true',
    llm_image_remote_url_only: 'false',
    llm_model: 'qwen3.6-plus',
  },
  deepseek: {
    llm_backend_type: 'openai_compatible',
    llm_base_url: 'https://api.deepseek.com',
    llm_auth_type: 'bearer',
    llm_default_image_max_bytes: '524288',
    llm_max_tokens_field: 'max_completion_tokens',
    llm_supports_tools: 'true',
    llm_supports_vision: 'false',
    llm_image_remote_url_only: 'false',
    llm_model: 'deepseek-v4-pro',
  },
  anthropic: {
    llm_backend_type: 'anthropic_compatible',
    llm_base_url: 'https://api.anthropic.com/v1',
    llm_auth_type: 'none',
    llm_default_image_max_bytes: '524288',
    llm_max_tokens_field: 'max_tokens',
    llm_supports_tools: 'true',
    llm_supports_vision: 'true',
    llm_image_remote_url_only: 'false',
    llm_model: 'claude-sonnet-4-6',
  },
  kimi_global: {
    llm_backend_type: 'openai_compatible',
    llm_base_url: 'https://api.moonshot.ai/v1',
    llm_auth_type: 'bearer',
    llm_default_image_max_bytes: '524288',
    llm_max_tokens_field: 'max_completion_tokens',
    llm_supports_tools: 'true',
    llm_supports_vision: 'true',
    llm_image_remote_url_only: 'false',
    llm_model: 'kimi-k2.6',
  },
  kimi_cn: {
    llm_backend_type: 'openai_compatible',
    llm_base_url: 'https://api.moonshot.cn/v1',
    llm_auth_type: 'bearer',
    llm_default_image_max_bytes: '524288',
    llm_max_tokens_field: 'max_completion_tokens',
    llm_supports_tools: 'true',
    llm_supports_vision: 'true',
    llm_image_remote_url_only: 'false',
    llm_model: 'kimi-k2.6',
  },
  minimax_global: {
    llm_backend_type: 'anthropic_compatible',
    llm_base_url: 'https://api.minimaxi.io/anthropic',
    llm_auth_type: 'none',
    llm_default_image_max_bytes: '524288',
    llm_max_tokens_field: 'max_tokens',
    llm_supports_tools: 'true',
    llm_supports_vision: 'true',
    llm_image_remote_url_only: 'false',
    llm_model: 'MiniMax-M3',
  },
  minimax_cn: {
    llm_backend_type: 'anthropic_compatible',
    llm_base_url: 'https://api.minimaxi.com/anthropic',
    llm_auth_type: 'none',
    llm_default_image_max_bytes: '524288',
    llm_max_tokens_field: 'max_tokens',
    llm_supports_tools: 'true',
    llm_supports_vision: 'true',
    llm_image_remote_url_only: 'false',
    llm_model: 'MiniMax-M3',
  },
  openai_compatible: {
    llm_backend_type: 'openai_compatible',
    llm_base_url: 'https://api.openai.com/v1',
    llm_auth_type: 'bearer',
    llm_default_image_max_bytes: '524288',
    llm_max_tokens_field: 'max_completion_tokens',
    llm_supports_tools: 'true',
    llm_supports_vision: 'true',
    llm_image_remote_url_only: 'false',
    llm_model: 'gpt-5.4',
  },
  anthropic_compatible: {
    llm_backend_type: 'anthropic_compatible',
    llm_base_url: 'https://api.anthropic.com/v1',
    llm_auth_type: 'none',
    llm_default_image_max_bytes: '524288',
    llm_max_tokens_field: 'max_tokens',
    llm_supports_tools: 'true',
    llm_supports_vision: 'true',
    llm_image_remote_url_only: 'false',
    llm_model: 'claude-sonnet-4-6',
  },
};

const PRESET_BUTTONS: ProviderKey[] = [
  'openai',
  'bailian',
  'deepseek',
  'anthropic',
  'kimi_global',
  'kimi_cn',
  'minimax_global',
  'minimax_cn',
  'openai_compatible',
  'anthropic_compatible',
];


function llmFromConfig(config: Partial<AppConfig>): LlmForm {
  return {
    llm_api_key: config.llm_api_key ?? '',
    llm_model: config.llm_model ?? '',
    llm_timeout_ms: config.llm_timeout_ms ?? '',
    llm_max_tokens: config.llm_max_tokens ?? '',
    llm_backend_type: config.llm_backend_type ?? '',
    llm_base_url: config.llm_base_url ?? '',
    llm_auth_type: config.llm_auth_type ?? '',
    llm_default_image_max_bytes: config.llm_default_image_max_bytes ?? '',
    llm_max_tokens_field: config.llm_max_tokens_field ?? '',
    llm_reasoning_effort: config.llm_reasoning_effort ?? 'medium',
    llm_supports_tools: config.llm_supports_tools ?? 'false',
    llm_supports_vision: config.llm_supports_vision ?? 'false',
    llm_image_remote_url_only: config.llm_image_remote_url_only ?? 'false',
  };
}

function searchFromConfig(config: Partial<AppConfig>): SearchForm {
  return {
    search_brave_key: config.search_brave_key ?? '',
    search_tavily_key: config.search_tavily_key ?? '',
    search_http_allowlist: config.search_http_allowlist ?? '',
  };
}

function isAdvancedProvider(key: ProviderKey): boolean {
  return key === 'openai_compatible' || key === 'anthropic_compatible';
}

function providerLabel(key: ProviderKey): string {
  switch (key) {
    case 'openai':
      return t('llmProviderOpenai') as string;
    case 'bailian':
      return t('setupLlmProviderBailian') as string;
    case 'deepseek':
      return t('llmProviderDeepSeek') as string;
    case 'anthropic':
      return t('llmProviderAnthropic') as string;
    case 'kimi_global':
      return t('llmProviderKimiGlobal') as string;
    case 'kimi_cn':
      return t('llmProviderKimiCn') as string;
    case 'minimax_global':
      return t('llmProviderMinimaxGlobal') as string;
    case 'minimax_cn':
      return t('llmProviderMinimaxCn') as string;
    case 'openai_compatible':
      return t('llmProviderOpenaiCompatible') as string;
    case 'anthropic_compatible':
      return t('llmProviderAnthropicCompatible') as string;
  }
}

export const SetupWizardPage: Component<SetupWizardPageProps> = (props) => {
  const [step, setStep] = createSignal(0);
  const [loading, setLoading] = createSignal(true);
  const [saving, setSaving] = createSignal(false);
  const [error, setError] = createSignal<string | null>(null);
  const [llmForm, setLlmForm] = createStore<LlmForm>(llmFromConfig({}));
  const [searchForm, setSearchForm] = createStore<SearchForm>(searchFromConfig({}));
  const [provider, setProvider] = createSignal<ProviderKey>('openai');

  onMount(async () => {
    setLoading(true);
    setError(null);

    {
      const offsetMin = new Date().getTimezoneOffset();
      const absH = Math.floor(Math.abs(offsetMin) / 60);
      const absM = Math.abs(offsetMin) % 60;
      const sign = offsetMin >= 0 ? '' : '-';
      const tz = `UTC${sign}${absH}${absM ? ':' + String(absM).padStart(2, '0') : ''}`;
      saveConfigPatch({ time_timezone: tz })
        .then(() => patchConfigLocal({ time_timezone: tz }))
        .catch(() => {
          console.error('Failed to save time_timezone to config');
        });
    }

    try {
      await ensureConfigGroups(['llm', 'search']);
      batch(() => {
        const config = appConfig();
        const nextLlm = llmFromConfig(config);
        const hasAnyLlmConfig = [
          nextLlm.llm_api_key,
          nextLlm.llm_model,
          nextLlm.llm_backend_type,
          nextLlm.llm_base_url,
        ].some((value) => value.trim().length > 0);
        setLlmForm(nextLlm);
        setSearchForm(searchFromConfig(config));
        if (!hasAnyLlmConfig) {
          applyPreset('openai');
        }
      });
    } catch (err) {
      setError((err as Error).message);
    } finally {
      setLoading(false);
    }
  });

  const steps = createMemo(() => [
    { title: t('setupStepLlm') as string, description: t('setupStepLlmDesc') as string },
    { title: t('setupStepIm') as string, description: t('setupStepImDesc') as string },
    { title: t('setupStepSearch') as string, description: t('setupStepSearchDesc') as string },
    { title: t('setupStepDone') as string, description: t('setupStepDoneDesc') as string },
  ]);

  const providerLinks = createMemo(() => getProviderLinks(provider()));

  const applyPreset = (key: ProviderKey) => {
    const preset = PROVIDER_PRESETS[key];
    setProvider(key);
    setLlmForm('llm_backend_type', preset.llm_backend_type);
    setLlmForm('llm_base_url', preset.llm_base_url);
    setLlmForm('llm_auth_type', preset.llm_auth_type);
    setLlmForm('llm_default_image_max_bytes', preset.llm_default_image_max_bytes);
    setLlmForm('llm_max_tokens_field', preset.llm_max_tokens_field);
    setLlmForm('llm_reasoning_effort', preset.llm_reasoning_effort ?? 'medium');
    setLlmForm('llm_supports_tools', preset.llm_supports_tools);
    setLlmForm('llm_supports_vision', preset.llm_supports_vision);
    setLlmForm('llm_image_remote_url_only', preset.llm_image_remote_url_only);
    setLlmForm('llm_model', preset.llm_model);
  };

  const next = () => setStep((value) => Math.min(value + 1, steps().length - 1));
  const prev = () => setStep((value) => Math.max(value - 1, 0));

  const savePatch = async (patch: Partial<AppConfig>) => {
    setSaving(true);
    setError(null);
    try {
      await saveConfigPatch(patch);
      patchConfigLocal(patch);
      pushToast(t('setupSavedStep') as string, 'success');
      next();
    } catch (err) {
      const message = (err as Error).message;
      setError(message);
      pushToast(message, 'error', 5000);
    } finally {
      setSaving(false);
    }
  };

  const saveLlm = async () => {
    const requiredFields: Array<[string, string]> = [
      [llmForm.llm_api_key, t('llmApiKey') as string],
      [llmForm.llm_model, t('llmModel') as string],
      [llmForm.llm_base_url, t('llmBaseUrl') as string],
    ];

    if (isAdvancedProvider(provider())) {
      requiredFields.push([llmForm.llm_backend_type, t('llmBackend') as string]);
      requiredFields.push([llmForm.llm_max_tokens_field, t('llmMaxTokensField') as string]);
    }

    const missing = requiredFields.filter(([value]) => !value.trim()).map(([, label]) => label);

    if (missing.length > 0) {
      const message = (t('llmValidationRequiredFields') as string).replace(
        '{fields}',
        missing.join(' / '),
      );
      setError(message);
      pushToast(message, 'error', 5000);
      return;
    }

    await savePatch({
      llm_api_key: llmForm.llm_api_key.trim(),
      llm_model: llmForm.llm_model.trim(),
      llm_timeout_ms: llmForm.llm_timeout_ms.trim(),
      llm_max_tokens: llmForm.llm_max_tokens.trim(),
      llm_backend_type: llmForm.llm_backend_type.trim(),
      llm_base_url: llmForm.llm_base_url.trim(),
      llm_auth_type: llmForm.llm_auth_type.trim(),
      llm_default_image_max_bytes: llmForm.llm_default_image_max_bytes.trim(),
      llm_max_tokens_field: llmForm.llm_max_tokens_field.trim(),
      llm_reasoning_effort: llmForm.llm_reasoning_effort.trim(),
      llm_supports_tools: llmForm.llm_supports_tools,
      llm_supports_vision: llmForm.llm_supports_vision,
      llm_image_remote_url_only: llmForm.llm_image_remote_url_only,
    });
  };

  const saveSearch = async () => {
    await savePatch({
      search_tavily_key: searchForm.search_tavily_key.trim(),
      search_http_allowlist: searchForm.search_http_allowlist.trim(),
    });
  };

  return (
    <div class="min-h-screen bg-[radial-gradient(circle_at_top,rgba(232,54,45,0.12),transparent_36%),linear-gradient(180deg,#16161b_0%,#0e1014_100%)]">
      <div class="max-w-4xl mx-auto px-4 py-8 sm:px-6 sm:py-10">
        <div class="rounded-[var(--radius-lg)] border border-[var(--color-border-subtle)] bg-[var(--color-bg-card)] overflow-hidden shadow-[0_24px_80px_rgba(0,0,0,0.28)]">
          <div class="px-6 py-6 border-b border-[var(--color-border-subtle)]">
            <div class="flex items-start justify-between gap-4">
              <div>
                <p class="m-0 text-[0.78rem] uppercase tracking-[0.18em] text-[var(--color-accent-soft)]">
                  {t('setupEyebrow')}
                </p>
                <h1 class="m-0 mt-2 text-2xl font-semibold text-[var(--color-text-primary)]">
                  {t('setupTitle')}
                </h1>
                <p class="m-0 mt-2 text-[0.92rem] text-[var(--color-text-muted)] max-w-2xl">
                  {t('setupIntro')}
                </p>
              </div>
              <div class="shrink-0">
                <LanguageSwitcher />
              </div>
            </div>
            <div class="grid gap-2 sm:grid-cols-4 mt-5">
              <For each={steps()}>
                {(item, index) => (
                  <div
                    class={[
                      'rounded-[var(--radius-sm)] border px-3 py-3',
                      index() === step()
                        ? 'border-[var(--color-border-accent)] bg-[var(--color-accent)]/10'
                        : index() < step()
                          ? 'border-[rgba(104,211,145,0.22)] bg-[rgba(104,211,145,0.08)]'
                          : 'border-[var(--color-border-subtle)] bg-white/[0.02]',
                    ].join(' ')}
                  >
                    <div class="text-[0.74rem] text-[var(--color-text-muted)]">
                      {(t('setupStepLabel') as string).replace('{index}', String(index() + 1))}
                    </div>
                    <div class="mt-1 text-[0.88rem] font-medium text-[var(--color-text-primary)]">
                      {item.title}
                    </div>
                  </div>
                )}
              </For>
            </div>
          </div>

          <div class="p-6 sm:p-8">
            <Show when={loading()}>
              <Banner kind="info" message={t('statusLoading') as string} />
            </Show>
            <Show when={!loading() && error()}>
              <div class="mb-4">
                <Banner kind="error" message={error() ?? undefined} />
              </div>
            </Show>
            <Show when={!loading()}>
              <div class="mb-6">
                <h2 class="m-0 text-xl font-semibold text-[var(--color-text-primary)]">
                  {steps()[step()]?.title}
                </h2>
                <p class="m-0 mt-2 text-[0.9rem] text-[var(--color-text-muted)]">
                  {steps()[step()]?.description}
                </p>
              </div>

              <Switch>
                <Match when={step() === 0}>
                  <div class="grid gap-4 sm:grid-cols-2">
                    <div class="sm:col-span-2 flex flex-col gap-2">
                      <div class="text-[0.8rem] text-[var(--color-text-secondary)] font-medium">
                        {t('llmFillDefaults') as string}
                      </div>
                      <div class="flex flex-wrap gap-2">
                        <For each={PRESET_BUTTONS}>
                          {(key) => (
                            <Button
                              size="sm"
                              variant="secondary"
                              active={provider() === key}
                              onClick={() => applyPreset(key)}
                            >
                              {providerLabel(key)}
                            </Button>
                          )}
                        </For>
                      </div>
                    </div>
                    <TextInput
                      label={
                        <>
                          {t('llmModel')}
                          <Show when={providerLinks()}>
                            {(links) => (
                              <LabelLink href={links().docsUrl}>
                                {t('llmProviderDocs') as string} ↗
                              </LabelLink>
                            )}
                          </Show>
                        </>
                      }
                      value={llmForm.llm_model}
                      onInput={(event) => setLlmForm('llm_model', event.currentTarget.value)}
                    />
                    <TextInput
                      type="password"
                      label={
                        <>
                          {t('llmApiKey')}
                          <Show when={providerLinks()}>
                            {(links) => (
                              <LabelLink href={links().consoleUrl}>
                                {t('llmProviderConsole') as string} ↗
                              </LabelLink>
                            )}
                          </Show>
                        </>
                      }
                      value={llmForm.llm_api_key}
                      onInput={(event) => setLlmForm('llm_api_key', event.currentTarget.value)}
                    />

                    <Show when={provider() === 'openai'}>
                      <TextInput
                        label={t('llmReasoningEffort')}
                        placeholder={t('llmReasoningEffortPlaceholder') as string}
                        value={llmForm.llm_reasoning_effort}
                        onInput={(event) =>
                          setLlmForm('llm_reasoning_effort', event.currentTarget.value)
                        }
                      />
                    </Show>

                    <Show when={isAdvancedProvider(provider())}>
                      <>
                        <TextInput
                          label={t('llmBackend')}
                          placeholder={t('llmBackendPlaceholder') as string}
                          value={llmForm.llm_backend_type}
                          onInput={(event) =>
                            setLlmForm('llm_backend_type', event.currentTarget.value)
                          }
                        />
                        <TextInput
                          type="url"
                          label={t('llmBaseUrl')}
                          placeholder={t('llmBaseUrlPlaceholder') as string}
                          value={llmForm.llm_base_url}
                          onInput={(event) => setLlmForm('llm_base_url', event.currentTarget.value)}
                        />
                        <TextInput
                          label={t('llmMaxTokensField')}
                          placeholder={t('llmMaxTokensFieldPlaceholder') as string}
                          value={llmForm.llm_max_tokens_field}
                          onInput={(event) =>
                            setLlmForm('llm_max_tokens_field', event.currentTarget.value)
                          }
                        />
                      </>
                    </Show>
                  </div>
                </Match>

                <Match when={step() === 1}>
                  <ImPage />
                </Match>

                <Match when={step() === 2}>
                  <div class="grid gap-4 sm:grid-cols-2">
                    <TextInput
                      type="password"
                      label={
                        <>
                          {t('webreqTavilyKey')}
                          <LabelLink href={TAVILY_API_KEY_URL}>
                            {t('llmProviderConsole') as string} ↗
                          </LabelLink>
                        </>
                      }
                      value={searchForm.search_tavily_key}
                      onInput={(event) =>
                        setSearchForm('search_tavily_key', event.currentTarget.value)
                      }
                    />
                    <TextInput
                      label={t('webreqHttpAllowlist')}
                      placeholder={t('webreqHttpAllowlistPlaceholder') as string}
                      value={searchForm.search_http_allowlist}
                      onInput={(event) =>
                        setSearchForm('search_http_allowlist', event.currentTarget.value)
                      }
                    />
                  </div>
                </Match>

                <Match when={step() === 3}>
                  <div class="space-y-4">
                    <Banner kind="success" message={t('setupRestartBanner') as string} />
                  </div>
                </Match>
              </Switch>
            </Show>
          </div>

          <div class="px-6 py-5 border-t border-[var(--color-border-subtle)] flex flex-wrap items-center justify-between gap-3">
            <div>
              <Show when={step() > 0 && step() < 3}>
                <Button variant="ghost" onClick={prev} disabled={saving()}>
                  {t('setupBack')}
                </Button>
              </Show>
            </div>
            <div class="flex flex-wrap items-center justify-end gap-2">
              <Show when={step() < 3}>
                <span class="text-[0.82rem] text-[var(--color-text-muted)]">
                  {t('setupSkipHint')}
                </span>
              </Show>
              <Show when={step() < 3}>
                <Button variant="secondary" onClick={next} disabled={saving()}>
                  {t('setupSkip')}
                </Button>
              </Show>
              <Show when={step() === 0}>
                <Button variant="primary" onClick={() => void saveLlm()} disabled={saving()}>
                  {t('setupSaveAndNext')}
                </Button>
              </Show>
              <Show when={step() === 1}>
                <Button variant="primary" onClick={next}>
                  {currentLocale() === 'zh-cn' ? '下一步' : 'Next'}
                </Button>
              </Show>
              <Show when={step() === 2}>
                <Button variant="primary" onClick={() => void saveSearch()} disabled={saving()}>
                  {t('setupFinish')}
                </Button>
              </Show>
              <Show when={step() === 3}>
                <Button variant="primary" onClick={() => props.onRestartRequest('webim')}>
                  {t('setupRestartNow')}
                </Button>
              </Show>
            </div>
          </div>
        </div>
      </div>
    </div>
  );
};
