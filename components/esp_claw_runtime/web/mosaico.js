(() => {
  'use strict';
  const key = 'mosaico.claw.pairing-token';
  const originalFetch = window.fetch.bind(window);
  let token = sessionStorage.getItem(key) || '';
  let pairing = null;
  let dismissed = false;
  const json = body => ({method:'POST', headers:{'Content-Type':'application/json'}, body:JSON.stringify(body)});
  const ready = new Promise(resolve => document.readyState === 'loading'
    ? document.addEventListener('DOMContentLoaded', resolve, {once:true}) : resolve());
  async function pair() {
    if (pairing) return pairing;
    pairing = (async () => {
      await ready;
      const start = await originalFetch('/api/esp-claw/pairing/start', json({}));
      if (!start.ok) throw new Error(start.status === 429 ? '请稍后再请求配对码' : '设备暂时无法显示配对码');
      const {session, expires_in} = await start.json();
      let expiry;
      const cancel = () => originalFetch('/api/esp-claw/pairing/cancel',
          {...json({session}), keepalive:true}).catch(() => {});
      window.addEventListener('pagehide', cancel, {once:true});
      const dialog = document.createElement('dialog');
      dialog.style.cssText = 'border:1px solid #475569;border-radius:16px;padding:24px;width:min(360px,90vw);box-sizing:border-box;background:#111827;color:white;font:16px system-ui';
      dialog.innerHTML = '<form><h2>连接设备</h2><p>输入设备屏幕上的 6 位配对码</p><input aria-label="配对码" inputmode="numeric" pattern="[0-9]{6}" maxlength="6" required autocomplete="one-time-code" style="padding:10px;width:100%;box-sizing:border-box;color:#111;font-size:24px;letter-spacing:8px"><p role="alert"></p><button type="submit">配对</button> <button type="button">取消</button></form>';
      document.body.append(dialog);
      dialog.showModal();
      try {
        token = await new Promise((resolve, reject) => {
          expiry = setTimeout(() => reject(new Error('配对码已过期，请重新申请')), expires_in * 1000);
          dialog.querySelector('button[type=button]').onclick = () => reject(new Error('已取消配对'));
          dialog.addEventListener('cancel', event => {event.preventDefault(); reject(new Error('已取消配对'));});
          dialog.querySelector('form').onsubmit = async event => {
            event.preventDefault();
            const button = dialog.querySelector('button');
            button.disabled = true;
            try {
              const response = await originalFetch('/api/esp-claw/pairing/confirm', json({code:dialog.querySelector('input').value.trim()}));
              const result = await response.json();
              if (response.status === 409) return reject(new Error('配对已结束，请重新申请'));
              if (!response.ok || !result.token) throw new Error(result.error || '配对失败');
              resolve(result.token);
            } catch(error) { dialog.querySelector('[role=alert]').textContent = error.message; }
            finally { button.disabled = false; }
          };
        });
        sessionStorage.setItem(key, token);
        dismissed = false;
        window.dispatchEvent(new Event('mosaico-paired'));
      } catch (error) {
        dismissed = true;
        await cancel();
        throw error;
      } finally {
        clearTimeout(expiry);
        window.removeEventListener('pagehide', cancel);
        dialog.close();
        dialog.remove();
      }
    })();
    try { return await pairing; } finally { pairing = null; }
  }
  window.fetch = async (input, init = {}) => {
    const url = new URL(input instanceof Request ? input.url : input, location.href);
    if (url.origin !== location.origin || !/^\/(api|files)\//.test(url.pathname)) return originalFetch(input, init);
    const send = () => {
      const options = {...init, headers:new Headers(init.headers || (input instanceof Request ? input.headers : undefined))};
      if (token) options.headers.set('Authorization', 'Bearer ' + token);
      // The framework's existing bounded pairing/provider API uses a JSON token.
      if (url.pathname.startsWith('/api/esp-claw/') && typeof options.body === 'string') {
        try { options.body = JSON.stringify({...JSON.parse(options.body), token}); } catch (_) { /* Preserve opaque bodies. */ }
      }
      return originalFetch(input, options);
    };
    const before = token;
    let response = await send();
    if (response.status === 401 && !dismissed && !url.pathname.startsWith('/api/esp-claw/pairing/')) {
      if (before === token) await pair();
      response = await send();
    }
    return response;
  };
  const NativeWebSocket = window.WebSocket;
  window.WebSocket = class extends NativeWebSocket {
    constructor(address, protocols) {
      const url = new URL(address, location.href);
      if (url.host === location.host && url.pathname === '/ws/webim' && token) url.searchParams.set('pairing_token', token);
      super(url.href, protocols);
    }
  };
  ready.then(() => {
    function attach(panel) {
      panel.style.cssText = 'margin-bottom:16px;display:flex;align-items:center;gap:10px;flex-wrap:wrap;font:14px system-ui;border-bottom:1px solid #64748b55;padding-bottom:12px';
      panel.innerHTML = '<label style="display:flex;align-items:center;gap:6px;white-space:nowrap">AI 服务 <select aria-label="AI 服务" style="border-radius:6px;background:#202631;color:white;padding:8px"><option value="xiaozhi">AI 小智</option><option value="claw">Claw</option></select></label> <button style="min-height:40px" data-pair>设备授权</button> <button style="min-height:40px" data-restart hidden>重启生效</button><div role="status" style="flex-basis:100%;font-size:13px;overflow-wrap:anywhere"></div><div role="alert" hidden></div>';
      const select = panel.querySelector('select'), status = panel.querySelector('[role=status]'), restart = panel.querySelector('[data-restart]');
      async function load() {
        const response = await window.fetch('/api/esp-claw/provider');
        if (!response.ok) throw new Error('无法读取服务选择');
        const data = await response.json();
        select.value = data.provider;
        select.disabled = data.claw_only === true;
        const active = data.active_provider === 'claw' ? 'Claw' : 'AI 小智';
        const details = token ? await window.fetch('/api/channels') : null;
        const health = details?.ok ? await details.json() : {};
        const labels = {inactive:'未启动', running:'运行中', storage_error:'存储不可用', start_error:'启动失败', webim_error:'网页聊天启动失败'};
        const pending = data.restart_required || health.restart_required;
        restart.hidden = !pending && !health.agent?.endsWith('_error');
        panel.querySelector('[data-pair]').textContent = token ? '重新授权' : '设备授权';
        status.textContent = '当前运行 ' + active + (health.agent ? ' · Agent ' + labels[health.agent] : '') +
          (pending ? ' · 已保存，重启后生效' : '');
      }
      panel.querySelector('[data-pair]').onclick = async () => {
        const alert = panel.querySelector('[role=alert]');
        alert.hidden = true;
        try { await pair(); location.reload(); } catch (error) {
          if (error.message !== '已取消配对') {
            alert.textContent = error.message;
            alert.hidden = false;
          }
        }
      };
      select.onchange = async () => {
        select.disabled = true;
        try {
          const response = await window.fetch('/api/esp-claw/provider', json({provider:select.value}));
          const result = await response.json();
          if (!response.ok) throw new Error(result.error || '保存失败');
          await load();
        } catch(error) { status.textContent = error.message; } finally { select.disabled = false; }
      };
      restart.onclick = async () => {
        restart.disabled = true;
        try {
          const response = await window.fetch('/api/restart', json({}));
          if (!response.ok) throw new Error('重启失败');
          status.textContent = '设备正在重启，请稍后刷新网页';
          token = ''; sessionStorage.removeItem(key);
        } catch(error) { status.textContent = error.message; restart.disabled = false; }
      };
      panel.refresh = () => load().catch(error => {status.textContent = error.message;});
      panel.refresh();
    }
    const refresh = () => document.getElementById('mosaico-provider')?.refresh?.();
    window.addEventListener('mosaico-channels', refresh);
    window.addEventListener('mosaico-paired', refresh);
    // The upstream UI also uses ordinary links/images for file downloads.
    const decorate = () => {
      const panel = document.getElementById('mosaico-provider');
      if (panel && !panel.refresh) attach(panel);
      if (!token) return;
      document.querySelectorAll('a[href^="/files/"],img[src^="/files/"]').forEach(element => {
        const attribute = element.tagName === 'A' ? 'href' : 'src';
        const url = new URL(element.getAttribute(attribute), location.href);
        if (url.searchParams.get('pairing_token') !== token) {
          url.searchParams.set('pairing_token', token);
          element.setAttribute(attribute, url.pathname + url.search);
        }
      });
    };
    new MutationObserver(decorate).observe(document.body, {subtree:true,childList:true,attributes:true,attributeFilter:['src','href']});
    decorate();
  });
})();
