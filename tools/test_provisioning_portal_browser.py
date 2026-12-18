#!/usr/bin/env python3
"""Exercise the shipped captive portal with isolated HTTP fixtures.

Run with a Python interpreter that provides Playwright and Chromium:
  python3 tools/test_provisioning_portal_browser.py --output /tmp/portal-review
No Wi-Fi credentials or requests are sent to a real device.
"""
import argparse
import os
from pathlib import Path
from urllib.parse import parse_qs, urlparse
from playwright.sync_api import sync_playwright, expect

ROOT = Path(__file__).resolve().parents[1]
HTML = ROOT / 'components/mosaico_board/assets/provisioning/portal.html'


class PortalFixture:
    def __init__(self, page):
        self.page = page
        self.status = {'portal': {'state': 'waiting'}, 'network': {'online': False}}
        self.posts = []
        self.finish_headers = []
        self.scan_generation = 1
        self.status_failure = False
        self.status_reads = 0
        self.errors = []
        page.on('pageerror', lambda error: self.errors.append(str(error)))
        page.route('http://mosaico.test/**', self.handle)

    def handle(self, route):
        request = route.request
        path = urlparse(request.url).path
        if path == '/api/setup/status':
            self.status_reads += 1
            if self.status_failure:
                route.fulfill(status=503, json={'error': 'unavailable'})
            else:
                route.fulfill(json=self.status)
        elif path == '/scan':
            if 'refresh=1' in request.url:
                self.scan_generation += 1
            route.fulfill(json={'generation': self.scan_generation, 'scanning': False, 'aps': [
                {'ssid': 'Mosaico Home', 'rssi': -42, 'auth': 3},
                {'ssid': 'Studio & Friends <Wi-Fi>', 'rssi': -67, 'auth': 3},
                {'ssid': 'Guest', 'rssi': -51, 'auth': 0},
            ]})
        elif path == '/configure':
            self.posts.append(parse_qs(request.post_data or '', keep_blank_values=True))
            route.fulfill(status=202, json={'accepted': True})
        elif path == '/api/setup/finish':
            self.finish_headers.append(request.all_headers())
            route.fulfill(json={'ok': True})
        else:
            route.fulfill(body=HTML.read_text(), content_type='text/html')

    def open(self):
        self.page.goto('http://mosaico.test/')
        self.page.wait_for_load_state('networkidle')

    def online(self, state='activation_required'):
        self.status = {'portal': {'state': 'connected'}, 'network': {'online': True},
                       'xiaozhi': {'state': state, 'code': '123456'}}


def check_layout(page):
    assert page.evaluate('document.documentElement.scrollWidth <= innerWidth'), 'horizontal overflow'
    for button in page.locator('button:visible, summary:visible').all():
        assert button.bounding_box()['height'] >= 44, 'touch target below 44 px'


def run(output):
    output.mkdir(parents=True, exist_ok=True)
    with sync_playwright() as p:
        browser = p.chromium.launch(headless=True, executable_path=os.getenv('CHROMIUM_PATH'))
        # The layout and long network names must survive narrow phones and English.
        for locale, width in [('zh-CN', 320), ('zh-CN', 375), ('zh-CN', 390), ('en-US', 320), ('en-US', 430), ('zh-CN', 768)]:
            page = browser.new_page(viewport={'width': width, 'height': 844}, locale=locale)
            fixture = PortalFixture(page)
            fixture.open()
            expect(page.locator('#wifi-stage')).to_be_visible()
            check_layout(page)
            page.screenshot(path=str(output / f'phone-{locale}-{width}.png'), full_page=True)
            page.locator('#ssid-toggle').click()
            expect(page.get_by_role('option')).to_have_count(3)
            check_layout(page)
            page.screenshot(path=str(output / f'networks-{locale}-{width}.png'), full_page=True)
            page.get_by_role('option', name='Studio & Friends <Wi-Fi>').click()
            expect(page.locator('#ssid')).to_have_value('Studio & Friends <Wi-Fi>')
            expect(page.locator('#password')).to_be_focused()
            assert not fixture.errors, fixture.errors
            page.close()

        page = browser.new_page(viewport={'width': 390, 'height': 844}, locale='zh-CN')
        fixture = PortalFixture(page)
        page.add_init_script('''
Object.defineProperty(navigator, 'clipboard', {configurable: true, value: {
  writeText: async () => { throw new Error('clipboard requires a user gesture'); }
}});
document.execCommand = () => false;
''')
        fixture.open()
        page.locator('#submit').click()
        expect(page.locator('#form-error')).not_to_be_empty()
        assert not fixture.posts
        page.locator('#ssid-toggle').click()
        page.get_by_role('option', name='Mosaico Home').click()
        page.locator('#password').fill('short')
        page.locator('#submit').click()
        assert not fixture.posts
        page.locator('#password').fill('test-password')
        page.locator('#toggle-password').click()
        expect(page.locator('#password')).to_have_attribute('type', 'text')
        page.locator('#toggle-password').click()
        fixture.status = {'portal': {'state': 'failed', 'detail': 'wifi_rejected'}, 'network': {'online': False}}
        page.locator('#submit').click()
        expect(page.locator('#wifi-retry')).to_be_visible()
        assert len(fixture.posts) == 1
        page.screenshot(path=str(output / 'phone-failure.png'), full_page=True)
        page.locator('#wifi-retry').click()
        expect(page.locator('#ssid')).to_have_value('Mosaico Home')
        page.locator('#ssid-toggle').click()
        page.get_by_role('option', name='Guest').click()
        expect(page.locator('#password')).to_have_value('')
        fixture.online()
        page.locator('#submit').click()
        expect(page.locator('#status-title')).to_have_text('Wi-Fi 已连接并保存')
        assert fixture.posts[-1]['password'] == ['']
        assert len(fixture.finish_headers) == 1
        assert page.url == 'http://mosaico.test/'
        assert not fixture.errors, fixture.errors
        page.screenshot(path=str(output / 'phone-finished.png'), full_page=True)
        page.close()

        # An unreachable device must expose recovery instead of spinning forever.
        page = browser.new_page(viewport={'width': 320, 'height': 640}, locale='zh-CN')
        fixture = PortalFixture(page)
        fixture.status_failure = True
        fixture.open()
        expect(page.locator('#startup-retry')).to_be_visible()
        page.wait_for_timeout(3000)
        assert fixture.status_reads == 3, 'startup retries must be bounded'
        check_layout(page)
        page.screenshot(path=str(output / 'phone-unreachable.png'), full_page=True)
        fixture.status_failure = False
        page.locator('#startup-retry').click()
        expect(page.locator('#wifi-stage')).to_be_visible()
        assert not fixture.errors, fixture.errors
        page.close()

        # Neither a stale activation hint nor a provider switch changes the flow.
        for state in ['ready', 'unavailable', 'checking']:
            page = browser.new_page(viewport={'width': 320, 'height': 844}, locale='en-US')
            fixture = PortalFixture(page)
            fixture.online(state)
            fixture.open()
            expect(page.locator('#status-title')).to_have_text('Wi-Fi connected and saved')
            check_layout(page)
            assert page.url == 'http://mosaico.test/'
            assert len(fixture.finish_headers) == 1
            assert not fixture.errors, fixture.errors
            page.close()
        page = browser.new_page(locale='en-US')
        fixture = PortalFixture(page)
        fixture.status = {'portal': {'state': 'failed', 'detail': 'storage_error'},
                          'network': {'online': True}}
        fixture.open()
        expect(page.locator('#wifi-retry')).to_be_visible()
        assert not fixture.finish_headers
        page.close()
        browser.close()
    print(f'PASS: responsive layouts, network selection, validation, failure/retry, storage errors and independent finish; screenshots: {output}')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--output', type=Path, default=ROOT / '.cache/setup-ui-review/browser')
    run(parser.parse_args().output.resolve())
