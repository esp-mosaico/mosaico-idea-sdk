"""PC-only fixtures for the original Claw UI; never contact AI services or hardware."""
from __future__ import annotations

import gzip
import json
import secrets
import threading
import time
from pathlib import PurePosixPath
from urllib.parse import parse_qs, unquote, urlsplit


class ClawPreview:
    def __init__(self, root, session):
        self.root, self.session = root, session
        self.lock = threading.RLock()
        self.provider = self.active_provider = 'xiaozhi'
        self.token = self.code = self.pairing_session = ''
        self.channels = {key: dict(id='', configured=False, state='unconfigured')
                         for key in ('wechat', 'feishu', 'qq', 'telegram')}
        self.expires = 0.0
        self.config = dict(wifi_ssid='Mosaico Simulator', wifi_password='', ap_ssid='Mosaico Setup',
                           ap_password='', ap_behavior='auto', time_timezone='CST-8',
                           llm_backend_type='openai', llm_model='', llm_api_key='',
                           llm_base_url='', llm_auth_type='bearer', llm_timeout_ms='30000',
                           llm_max_tokens='1024', llm_max_tokens_field='max_tokens',
                           llm_default_image_max_bytes='262144', llm_supports_tools='1',
                           llm_supports_vision='0', llm_image_remote_url_only='0',
                           enabled_cap_groups='', llm_visible_cap_groups='', enabled_lua_modules='',
                           search_http_allowlist='*')
        self.dirs = {'/', '/memory', '/skills', '/uploads'}
        self.files = {'/memory/user.md': b'# Simulator user\n\nLocal test data only.\n'}

    @staticmethod
    def path(value):
        value = unquote(value)
        if not value.startswith('/') or '..' in value.split('/') or '\\' in value or '\0' in value:
            raise ValueError('Invalid file path')
        return str(PurePosixPath(value))

    def handle(self, handler):
        parsed = urlsplit(handler.path)
        path, method = parsed.path, handler.command
        routes = {'/api/channels', '/api/status', '/api/config', '/api/capabilities', '/api/lua-modules',
                  '/api/files', '/api/files/upload', '/api/files/mkdir', '/api/restart',
                  '/api/webim/status', '/api/webim/send', '/ws/webim'}
        if not (path in routes or path.startswith(('/api/esp-claw/', '/api/wechat/', '/files/')) or path in ('/claw', '/claw/')):
            return False
        with self.lock:
            try:
                self._handle(handler, parsed, method)
            except (ValueError, TypeError, KeyError, json.JSONDecodeError) as error:
                handler._json(400, {'error': str(error), 'simulated': True})
        return True

    def _handle(self, h, parsed, method):
        path = parsed.path
        query = parse_qs(parsed.query)
        if path in ('/claw', '/claw/') and method == 'GET':
            asset = self.root / 'vendor/esp_claw_runtime/application/edge_agent/components/http_server/frontend_source/dist/index.html.gz'
            html = gzip.decompress(asset.read_bytes()).decode()
            notice = '<div style="position:sticky;top:0;z-index:10000;padding:10px;background:#fff3cd;color:#493600;font:14px system-ui;text-align:center">模拟器 · 配置和文件仅保存在本次模拟会话，不连接真实 AI 或消息渠道 · <a href="/">返回设备模拟器</a></div>'
            html = html.replace('<body>', '<body>' + notice)
            h._send(200, 'text/html; charset=utf-8', html.encode())
            return
        raw = b''
        if method in ('POST', 'DELETE'):
            size = int(h.headers.get('Content-Length', '0'))
            if not 0 <= size <= 1024 * 1024:
                raise ValueError('Preview request exceeds 1 MiB')
            raw = h.rfile.read(size)
        body = json.loads(raw or b'{}') if path != '/api/files/upload' else {}
        if not isinstance(body, dict):
            raise ValueError('Expected a JSON object')
        if path == '/api/esp-claw/pairing/start' and method == 'POST':
            self.code = f'{secrets.randbelow(1000000):06d}'
            self.expires = time.monotonic() + 120
            self.pairing_session = secrets.token_hex(16)
            self.session.send(f'pairing {self.code} 120000')
            h._json(200, {'ok': True, 'simulated': True, 'session': self.pairing_session, 'expires_in': 120})
            return
        if path == '/api/esp-claw/pairing/cancel' and method == 'POST':
            if not self.code or body.get('session') != self.pairing_session:
                h._json(409, {'error': 'No matching pairing request'})
                return
            self.code = self.pairing_session = ''
            self.session.send('pairing_hide')
            h._json(200, {'ok': True, 'simulated': True})
            return
        if path == '/api/esp-claw/pairing/confirm' and method == 'POST':
            if not self.code or time.monotonic() > self.expires or body.get('code') != self.code:
                h._json(400, {'error': '配对码无效或已过期'})
                return
            self.token = secrets.token_hex(24)
            self.code = ''
            self.session.send('pairing_hide')
            h._json(200, {'ok': True, 'token': self.token})
            return
        if path == '/api/esp-claw/provider' and method == 'GET':
            h._json(200, {'provider': self.provider, 'active_provider': self.active_provider,
                         'restart_required': self.provider != self.active_provider, 'simulated': True})
            return
        supplied = h.headers.get('Authorization', '').removeprefix('Bearer ') or body.get('token') or query.get('pairing_token', [''])[0]
        if not self.token or supplied != self.token:
            h._json(401, {'error': 'Pair with the simulator first'})
            return
        if path == '/api/esp-claw/provider' and method == 'POST':
            if body.get('provider') not in ('xiaozhi', 'claw'):
                raise ValueError('Unknown provider')
            self.provider = body['provider']
            h._json(200, {'ok': True})
        elif path == '/api/channels' and method in ('GET', 'POST'):
            if method == 'POST':
                channel = body.get('channel')
                if channel not in self.channels or body.get('action') not in ('save', 'unbind'):
                    raise ValueError('Invalid channel or action')
                save = body['action'] == 'save'
                app = body.get('id', '') if save else ''
                secret = body.get('secret', '')
                if save and (channel == 'wechat' or not secret or secret == '********'
                             or (channel != 'telegram' and not app)):
                    raise ValueError('Invalid preview credentials')
                self.channels[channel] = dict(id=app, configured=save, state='restart_required')
            pending = any(row['state'] == 'restart_required' for row in self.channels.values())
            h._json(200, dict(channels=self.channels, restart_required=pending, agent='inactive', simulated=True))
        elif path == '/api/status' and method == 'GET':
            h._json(200, dict(wifi_connected=True, ip='127.0.0.1', ap_active=False,
                             ap_ssid='Mosaico Setup', ap_ip='', wifi_mode='STA', storage_base_path='PC preview (memory only)', simulated=True))
        elif path == '/api/config' and method == 'GET':
            h._json(200, self.config)
        elif path == '/api/config' and method == 'POST':
            if any(not isinstance(v, str) for v in body.values()):
                raise ValueError('Configuration fields must be strings')
            self.config.update(body)
            h._json(200, {'ok': True, 'applied': len(body), 'simulated': True})
        elif path in ('/api/capabilities', '/api/lua-modules') and method == 'GET':
            # Capabilities come from device registrations; do not invent runtime support.
            h._json(200, {'items': [], 'simulated': True})
        elif path == '/api/restart' and method == 'POST':
            for row in self.channels.values():
                row['state'] = 'inactive' if row['configured'] else 'unconfigured'
            self.active_provider = self.provider
            self.token = ''
            h._json(200, {'ok': True, 'simulated': True})
        elif path == '/api/webim/status' and method == 'GET':
            h._json(200, {'ok': True, 'bound': False, 'simulated': True})
        elif path.startswith(('/api/webim/', '/ws/', '/api/wechat/')):
            h._json(501, {'error': '模拟器不运行 AI 推理或真实消息渠道；需要设备联调', 'simulated': True})
        elif path == '/api/files' and method == 'GET':
            folder = self.path(query.get('path', ['/'])[0])
            if folder not in self.dirs:
                h._json(404, {'error': 'Directory not found'})
                return
            entries = [dict(name=PurePosixPath(p).name, path=p, is_dir=p in self.dirs,
                            size=len(self.files.get(p, b''))) for p in sorted(self.dirs | self.files.keys())
                       if p != '/' and str(PurePosixPath(p).parent) == folder]
            h._json(200, {'path': folder, 'entries': entries})
        elif path.startswith('/files/') and method == 'GET':
            name = self.path(path[len('/files'):])
            h._send(200 if name in self.files else 404, 'text/plain; charset=utf-8', self.files.get(name, b'File not found'))
        elif path == '/api/files/upload' and method == 'POST':
            name = self.path(query.get('path', [''])[0])
            if str(PurePosixPath(name).parent) not in self.dirs or name in self.dirs:
                raise ValueError('Invalid destination')
            if sum(map(len, self.files.values())) + len(raw) > 4 * 1024 * 1024:
                raise ValueError('Preview storage exceeds 4 MiB')
            self.files[name] = raw
            h._json(200, {'ok': True, 'simulated': True})
        elif path == '/api/files/mkdir' and method == 'POST':
            name = self.path(body['path'])
            if name in self.files:
                raise ValueError('File already exists')
            if not body.get('recursive') and str(PurePosixPath(name).parent) not in self.dirs:
                raise ValueError('Parent directory not found')
            self.dirs.add(name)
            if body.get('recursive'):
                self.dirs.update(str(p) for p in PurePosixPath(name).parents)
            h._json(200, {'ok': True, 'simulated': True})
        elif path == '/api/files' and method == 'DELETE':
            name = self.path(query.get('path', [''])[0])
            if name == '/':
                raise ValueError('Cannot delete root')
            children = {p for p in self.dirs | self.files.keys() if p.startswith(name + '/')}
            if children and query.get('recursive') != ['1']:
                raise ValueError('Directory is not empty')
            for p in children | {name}:
                self.dirs.discard(p)
                self.files.pop(p, None)
            h._json(200, {'ok': True, 'simulated': True})
        else:
            h._json(405, {'error': 'Unsupported preview operation'})
