import { createEffect, createSignal, For, onCleanup, onMount, Show, type Component } from 'solid-js';
import { generate } from 'lean-qr';
import type { WechatLoginStatus } from '../api/client';
import { Button } from '../components/ui/Button';
import { currentLocale } from '../i18n';

const channels = ['wechat', 'feishu', 'qq', 'telegram'] as const;
type Channel = typeof channels[number];
type Row = { configured: boolean; id: string; state: string; type?: string };
type Snapshot = { channels: Record<Channel, Row>; agent: string; restart_required: boolean };
const tr = (cn: string, en: string) => currentLocale() === 'zh-cn' ? cn : en;
const labels: Record<string, [string, string]> = {
  unconfigured: ['未配置', 'Not configured'], starting: ['连接中', 'Connecting'],
  connected: ['已连接', 'Connected'], inactive: ['服务未启动', 'Service inactive'],
  network_error: ['网络异常', 'Network error'], auth_error: ['凭据验证失败', 'Authentication failed'],
  service_error: ['服务响应异常', 'Service error'], restart_required: ['已保存，等待重启', 'Saved, restart pending'],
  running: ['运行中', 'Running'], start_error: ['启动失败', 'Startup failed'],
  storage_error: ['存储不可用', 'Storage unavailable'], webim_error: ['网页聊天启动失败', 'WebIM failed'],
};
function label(key: string) {
  return labels[key] ? tr(...labels[key]) : tr('正在读取', 'Checking');
}

async function api<T>(path: string, body?: object): Promise<T> {
  const response = await fetch('/api/' + path, body ? {
    method: 'POST', headers: { 'Content-Type': 'application/json' }, body: JSON.stringify(body),
  } : { cache: 'no-store' });
  if (!response.ok) throw new Error(response.status === 400 ?
    tr('凭据无效、过长或二维码已失效，请重新输入或扫码。', 'Invalid credentials or expired code. Try again.') :
    tr('请求失败，请检查连接后重试。', 'Request failed. Check your connection and retry.'));
  return response.json();
}

const ChannelForm: Component<{ channel: Channel; row: Row; saved: (s: Snapshot) => void }> = props => {
  const name = props.channel;
  const wechat = name === 'wechat';
  const app = name === 'feishu' || name === 'qq';
  const [id, setId] = createSignal(props.row.id);
  const [type, setType] = createSignal(props.row.type || '0');
  const [secret, setSecret] = createSignal('');
  const [busy, setBusy] = createSignal(false);
  const [error, setError] = createSignal('');
  const [qr, setQr] = createSignal<WechatLoginStatus>();
  let generation = 0;
  let timer: number | undefined;
  const cancel = async () => {
    ++generation;
    clearTimeout(timer);
    const session = qr()?.session_key;
    setQr(undefined);
    if (session) {
      try { await api('wechat/login/cancel', { session_key: session }); }
      catch { setError(tr('取消未确认，请重新生成二维码。', 'Could not confirm cancellation. Start again.')); }
    }
  };
  onCleanup(() => { void cancel(); });
  const scan = async () => {
    const current = ++generation;
    setBusy(true);
    setError('');
    try {
      const started = await api<WechatLoginStatus>('wechat/login/start', { force: true });
      const session = started.session_key;
      if (!session) throw new Error(tr('未取得扫码会话', 'No QR session'));
      if (current !== generation) {
        await api('wechat/login/cancel', { session_key: session });
        return;
      }
      setQr(started);
      const poll = async () => {
        try {
          const status = await api<WechatLoginStatus>('wechat/login/status');
          if (current !== generation) return;
          if (status.session_key !== session || (!status.active && !status.completed)) {
            setQr(undefined);
            setError(tr('二维码已失效，请重试。', 'QR session expired. Try again.'));
            return;
          }
          setQr(status);
          if (!status.completed) timer = window.setTimeout(poll, 1500);
        } catch (e) {
          if (current !== generation) return;
          setError((e as Error).message);
          void cancel();
        }
      };
      timer = window.setTimeout(poll, 700);
    } catch (e) { if (current === generation) setError((e as Error).message); }
    finally { if (current === generation) setBusy(false); }
  };

  const valid = () => wechat ? !!qr()?.completed : (!app || !!id().trim()) &&
    !!secret().trim() && secret().trim() !== '********' && (app || secret().includes(':'));
  const save = async (action: 'save' | 'unbind') => {
    if (busy() || (action === 'save' && !valid())) return;
    if (action === 'unbind' && !window.confirm(tr('确认解绑？重启后停止此渠道。', 'Unbind this channel? Stops after restart.'))) return;
    setBusy(true);
    setError('');
    try {
      const fields = action === 'unbind' ? {} : wechat ? { session_key: qr()?.session_key } :
        { id: id().trim(), secret: secret().trim(), type: type() };
      const snapshot = await api<Snapshot>('channels', { channel: name, action, ...fields });
      ++generation;
      clearTimeout(timer);
      setSecret('');
      setId(snapshot.channels[name].id);
      setQr(undefined);
      props.saved(snapshot);
    } catch (e) { setError((e as Error).message); }
    finally { setBusy(false); }
  };

  let canvas!: HTMLCanvasElement;
  createEffect(() => {
    const data = qr()?.qr_data_url;
    if (data && canvas && !qr()?.completed) generate(data).toCanvas(canvas);
  });
  const input = 'block w-full min-w-0 rounded-md border border-white/20 bg-transparent p-2 mt-1';
  return <div class="space-y-3 p-4 pt-0">
    <Show when={wechat}>
      <Show when={!qr()}><Button disabled={busy()} onClick={scan}>{tr('生成二维码', 'Generate QR code')}</Button></Show>
      <canvas ref={canvas} hidden={!qr()?.qr_data_url || qr()?.completed} class="max-w-full w-48 bg-white p-2" style={{ 'image-rendering': 'pixelated' }} />
      <Show when={qr()}>
        <p role="status">{qr()?.completed ? tr('扫码成功，请确认绑定。', 'Scan successful. Confirm to bind.') :
          qr()?.status === 'scanned' ? tr('请在微信确认登录。', 'Confirm in WeChat.') :
          qr()?.qr_data_url ? tr('使用微信扫码', 'Scan with WeChat') : tr('正在获取二维码…', 'Preparing QR code…')}</p>
      </Show>
    </Show>
    <Show when={app}>
      <label class="block">App ID<input class={input} value={id()} autocomplete="off" disabled={busy()}
        onInput={e => { setId(e.currentTarget.value); setSecret(''); }} /></label>
    </Show>
    <Show when={!wechat}>
      <label class="block">{app ? 'App Secret' : 'Bot Token'}
        <input class={input} type="password" autocomplete="new-password" value={secret()} disabled={busy()}
          onInput={e => setSecret(e.currentTarget.value)} /></label>
      <Show when={app && props.row.configured}>
        <p class="text-sm">{tr('修改应用时请重新输入对应密钥。', 'Enter the matching secret to update the app.')}</p>
      </Show>
      <Show when={name === 'qq'}>
        <select aria-label="QQ" class={input} value={type()} onChange={e => setType(e.currentTarget.value)}>
          <option value="0">{tr('纯文本', 'Plain text')}</option><option value="2">Markdown</option>
        </select>
      </Show>
    </Show>
    <Show when={error()}><p role="alert" class="text-red-400">{error()}</p></Show>
    <div class="flex flex-wrap gap-2">
      <Show when={!wechat || qr()?.completed}>
        <Button variant="primary" disabled={busy() || !valid()} onClick={() => save('save')}>
          {wechat ? tr('确认绑定', 'Confirm binding') : tr('保存', 'Save')}
        </Button>
      </Show>
      <Show when={qr()}><Button disabled={busy()} onClick={cancel}>{tr('取消', 'Cancel')}</Button></Show>
      <Show when={props.row.configured}>
        <Button variant="danger-ghost" disabled={busy()} onClick={() => save('unbind')}>{tr('解绑', 'Unbind')}</Button>
      </Show>
    </div>
  </div>;
};

export const ImPage: Component = () => {
  const [snapshot, setSnapshot] = createSignal<Snapshot>();
  const [open, setOpen] = createSignal<Channel>();
  const [error, setError] = createSignal('');
  let revision = 0;
  let reading = false;
  const refresh = async () => {
    if (reading || document.hidden) return;
    reading = true;
    const current = revision;
    try {
      const next = await api<Snapshot>('channels');
      if (current === revision) { setSnapshot(next); setError(''); }
    } catch (e) { setError((e as Error).message); }
    finally { reading = false; }
  };
  onMount(() => {
    void refresh();
    const timer = window.setInterval(() => { if (!error()) void refresh(); }, 5000);
    onCleanup(() => clearInterval(timer));
  });
  const saved = (next: Snapshot) => {
    ++revision;
    setSnapshot(next);
    setError('');
    window.dispatchEvent(new Event('mosaico-channels'));
  };
  const names = () => ({ wechat: tr('微信', 'WeChat'), feishu: tr('飞书', 'Feishu'), qq: 'QQ', telegram: 'Telegram' });
  return <section class="space-y-3 min-w-0">
    <h2 class="font-semibold text-lg">{tr('消息渠道', 'Messaging channels')}</h2>
    <Show when={error()}><p role="alert">{error()} <Button onClick={refresh}>{tr('重试', 'Retry')}</Button></p></Show>
    <Show when={snapshot()}>
      <p role="status" class="text-sm">Agent · {label(snapshot()!.agent)}</p>
      <Show when={snapshot()!.agent === 'inactive'}>
        <p>{tr('启用聊天需要选择 Claw 并重启设备。', 'Select Claw and restart to enable chat.')}</p>
      </Show>
      <Show when={snapshot()!.restart_required}>
        <p>{tr('重启后应用更改，当前连接在重启前继续运行。', 'Changes apply on restart. Existing connections stay active until then.')}</p>
      </Show>
      <For each={channels}>{name => {
        const row = () => snapshot()!.channels[name];
        return <article data-channel={name} class="rounded-lg border border-white/15">
          <button class="w-full p-4 text-left flex flex-wrap justify-between items-center gap-2" aria-expanded={open() === name}
            onClick={() => setOpen(open() === name ? undefined : name)}>
            <strong>{names()[name]}</strong>
            <span class="text-sm" classList={{ 'text-green-400': row().state === 'connected' }}>{label(row().state)}</span>
          </button>
          <Show when={open() === name}><ChannelForm channel={name} row={row()} saved={saved} /></Show>
        </article>;
      }}</For>
    </Show>
  </section>;
};
