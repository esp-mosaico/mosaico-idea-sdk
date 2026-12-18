import base64
import io
import json
import struct
import unittest
from unittest.mock import patch
import mosaico_iris_input as pointer


class PointerTimingTests(unittest.TestCase):
    def setUp(self):
        self.points=[]
        self.fail_at=-1

    def reply(self,request,timeout):
        data=json.loads(request.data)
        self.points.append(struct.unpack('<BBhhHI',bytes.fromhex(data['payload_hex'])))
        payload=bytes(12) if len(self.points)!=self.fail_at else b''
        return io.BytesIO(json.dumps({'operation':{'status':'succeeded'},
            'payload_base64':base64.b64encode(payload).decode()}).encode())

    def run_gesture(self,gesture):
        with patch.object(pointer.urllib.request,'urlopen',side_effect=self.reply), \
             patch.object(pointer.time,'sleep') as sleep:
            result=pointer.send_gesture('http://localhost:1','selected',gesture)
            return result,[call.args[0] for call in sleep.call_args_list]

    def test_tap_spans_poll_ticks_and_has_a_release(self):
        p={'x':5000,'y':5000}
        result,waits=self.run_gesture({'begin':p,'moves':[p]*9,'end':p})
        self.assertEqual([p[0] for p in self.points],[0,2])
        self.assertEqual(waits,[.08]);self.assertEqual(result['points'],2)

    def test_swipe_retains_extents_order_and_timing(self):
        _,waits=self.run_gesture({'begin':{'x':0,'y':10000},
            'moves':[{'x':5000,'y':5000}],'end':{'x':10000,'y':0}})
        self.assertEqual([p[0] for p in self.points],[0,1,2])
        self.assertEqual(self.points[0][2:4],(0,479))
        self.assertEqual(self.points[-1][2:4],(479,0))
        self.assertEqual(waits,[.08,.025])

    def test_failed_move_releases_the_pointer(self):
        self.fail_at=2
        with self.assertRaisesRegex(RuntimeError,'acknowledgement'):
            self.run_gesture({'begin':{'x':0,'y':0},'moves':[{'x':1,'y':1}],
                'end':{'x':2,'y':2}})
        self.assertEqual([p[0] for p in self.points],[0,1,2])

    def test_rejects_a_burst_configuration(self):
        with self.assertRaises(ValueError):
            pointer.send_gesture('http://localhost:1','selected',{},interval_ms=0)


if __name__=='__main__':unittest.main()
