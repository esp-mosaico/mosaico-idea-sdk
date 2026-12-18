"""Replay pointer/v1 input across GUI ticks through an explicitly selected Gateway.

The SDK bulk endpoint can send a whole gesture in one frame. Keep a down edge
observable by the GUI and by products that poll the pointer at 10 ms intervals.
"""
import base64
import json
import struct
import time
import urllib.request
import uuid


def send_gesture(url, device_id, gesture, *, width=480, height=480,
                 interval_ms=25, hold_ms=80):
    """Send normalized 0..10000 points; the caller owns device identity checks."""
    if not (1 <= width <= 32768 and 1 <= height <= 32768):
        raise ValueError('pointer geometry is outside pointer/v1 bounds')
    if interval_ms < 16 or hold_ms < 40:
        raise ValueError('pointer phases must span GUI ticks')
    begin, end = gesture['begin'], gesture['end']
    moves = gesture.get('moves', [])
    if not isinstance(moves, list) or len(moves) > 2048:
        raise ValueError('gesture requires at most 2048 move points')
    if begin == end and all(point == begin for point in moves):
        moves = []
    points = [(0, begin), *[(1, p) for p in moves], (2, end)]
    sequence = time.monotonic_ns() & 0xffffffff

    def emit(phase, point, index):
        x = min(width-1, max(0, round(int(point['x'])*(width-1)/10000)))
        y = min(height-1, max(0, round(int(point['y'])*(height-1)/10000)))
        payload = struct.pack('<BBhhHI', phase, 0, x, y, 0, (sequence+index)&0xffffffff)
        body = json.dumps({'service_id': 0x1001, 'method_id': 1,
                           'payload_hex': payload.hex(), 'deadline_ms': 1000}).encode()
        request = urllib.request.Request(
            f'{url.rstrip("/")}/v2/devices/{device_id}/rpc/raw', data=body,
            headers={'Content-Type': 'application/json','X-Operation-ID': str(uuid.uuid4())})
        with urllib.request.urlopen(request, timeout=10) as response:
            result = json.load(response)
        if result['operation']['status'] != 'succeeded':
            raise RuntimeError(f'pointer RPC failed: {result["operation"].get("error")}')
        if len(base64.b64decode(result.get('payload_base64') or '')) != 12:
            raise RuntimeError('pointer RPC returned an invalid acknowledgement')

    pressed = False
    try:
        for index, (phase, point) in enumerate(points):
            emit(phase, point, index)
            pressed = phase != 2
            if pressed:
                time.sleep((hold_ms if phase == 0 else interval_ms)/1000)
    except Exception:
        if pressed:
            try:
                emit(2, end, len(points))
            except Exception:
                pass
        raise
    return {'accepted': True, 'points': len(points), 'sequence_begin': sequence,
            'sequence_end': (sequence+len(points)-1)&0xffffffff}
