#!/usr/bin/env python3
"""Interact with the actual firmware gzip using isolated browser fixtures."""
import gzip
import os
from pathlib import Path
from urllib.parse import urlsplit

from playwright.sync_api import expect, sync_playwright

ROOT = Path(__file__).resolve().parents[1]
HTML = gzip.decompress((ROOT / 'vendor/esp_claw_runtime/application/edge_agent/components/'
                        'http_server/frontend_source/dist/index.html.gz').read_bytes())


def exercise(browser, width):
    page = browser.new_page(viewport={'width': width, 'height': 667}, locale='zh-CN')
    errors, writes, cancellations = [], [], []
    rows = {name: dict(id='', configured=False, state='unconfigured')
            for name in ('wechat', 'qq', 'feishu', 'telegram')}
    rows['feishu'].update(id='old', configured=True, state='auth_error')
    page.on('pageerror', lambda error: errors.append(str(error)))
    page.on('dialog', lambda dialog: dialog.accept())
    page.set_default_timeout(4000)
    page.add_init_script("sessionStorage.setItem('mosaico.claw.pairing-token','fixture')")

    def serve(route):
        req = route.request
        addr = urlsplit(req.url)
        path = addr.path
        if addr.hostname != 'mosaico.test':
            return route.abort()
        if path == '/':
            return route.fulfill(body=HTML, content_type='text/html')
        if path.endswith('/pairing/start'):
            return route.fulfill(json=dict(session='test', expires_in=60))
        if path.endswith('/pairing/cancel'):
            cancellations.append(req.post_data_json)
        if path == '/api/esp-claw/provider':
            return route.fulfill(json=dict(provider='claw', active_provider='xiaozhi', restart_required=True))
        if path == '/api/status':
            return route.fulfill(json=dict(wifi_connected=True, ip='127.0.0.1', ap_active=False))
        if path.endswith('/login/start'):
            return route.fulfill(json=dict(session_key='qr1', qr_data_url='fixture', active=True))
        if path.endswith('/login/status'):
            return route.fulfill(json=dict(session_key='qr1', completed=True))
        if path == '/api/channels':
            assert req.headers.get('authorization') == 'Bearer fixture'
            if req.method == 'POST':
                body = req.post_data_json
                writes.append(body)
                rows[body['channel']].update(id=body.get('id', ''), configured=body['action'] == 'save',
                                             state='restart_required')
            return route.fulfill(json=dict(agent='inactive', channels=rows, restart_required=bool(writes)))
        if path == '/api/config':
            assert req.method == 'GET'
        route.fulfill(json=dict(ok=True, modules=[], groups=[], capabilities=[]))

    page.route('**/*', serve)
    page.goto('http://mosaico.test/#im')
    provider = page.locator('#mosaico-provider')
    expect(provider).to_contain_text('重启后生效')
    assert provider.evaluate("e => getComputedStyle(e).position") != 'fixed'
    assert page.evaluate("document.documentElement.scrollWidth <= innerWidth")
    assert page.locator('header').first.evaluate("""header => {
        const [brand, actions] = header.children
        const logo = brand.querySelector('a').getBoundingClientRect()
        return logo.right <= actions.getBoundingClientRect().left
            && actions.getBoundingClientRect().right <= innerWidth
    }""")
    provider.locator('[data-pair]').click()
    page.get_by_role('button', name='取消', exact=True).click()
    expect(page.locator('dialog')).to_have_count(0)
    assert cancellations == [{'session': 'test'}]
    expect(provider).to_contain_text('当前运行 AI 小智')
    feishu = page.locator('[data-channel=feishu]')
    feishu.locator('button').first.click()
    expect(feishu).to_contain_text('凭据验证失败')
    feishu.locator('input').last.fill('previous')
    feishu.locator('input').first.fill('replacement')
    expect(feishu.locator('input').last).to_have_value('')
    expect(feishu.get_by_role('button', name='保存')).to_be_disabled()
    wx = page.locator('[data-channel=wechat]')
    wx.locator('button').first.click()
    wx.get_by_role('button', name='生成二维码').click()
    wx.get_by_role('button', name='确认绑定').click()
    expect(wx).to_contain_text('已保存')
    assert writes == [dict(action='save', channel='wechat', session_key='qr1')]
    wx.get_by_role('button', name='解绑').click()
    expect(wx.get_by_role('button', name='解绑')).to_have_count(0)
    wx.locator('button').first.click()
    wx.locator('button').first.click()
    expect(wx.get_by_role('button', name='生成二维码')).to_be_visible()
    expect(wx.get_by_role('button', name='确认绑定')).to_have_count(0)
    feishu.locator('button').first.click()
    feishu.locator('input').first.fill('replacement')
    feishu.locator('input').last.fill('replacement-secret')
    feishu.get_by_role('button', name='保存').click()
    expect(feishu).to_contain_text('已保存')
    assert [item['channel'] for item in writes] == ['wechat', 'wechat', 'feishu']
    assert writes[-1]['id'] == 'replacement' and writes[-1]['secret'] == 'replacement-secret'
    assert not errors, errors
    print('PASS', width, 'px')
    page.close()


if __name__ == '__main__':
    with sync_playwright() as playwright:
        browser = playwright.chromium.launch(headless=True, executable_path=os.getenv('CHROMIUM_PATH'))
        for width in (320, 375, 390, 430, 768):
            exercise(browser, width)
        browser.close()
