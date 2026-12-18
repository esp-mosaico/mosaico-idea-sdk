"""Regression tests on the built GSP runtime's interactive command FIFO.

Build sim/gsp first (tools/gsp_runtime_preview.py uses the same build).
Assertions observe files only: they never send a capture or wait command to
wake the backend whose idle event dispatch is being tested.
"""
import shutil
import time
import unittest

from serve import GspSession, PROJECT_ROOT


class RuntimeInputTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.session = GspSession(PROJECT_ROOT)

    @classmethod
    def tearDownClass(cls):
        work = cls.session.work
        cls.session.stop()
        shutil.rmtree(work)

    def events(self):
        return (self.session.output / "events.log").read_text()

    def wait_for(self, predicate, message):
        deadline = time.monotonic() + 2
        while time.monotonic() < deadline:
            if predicate():
                return
            self.assertIsNone(self.session.driver.poll(), "runtime exited")
            time.sleep(0.01)
        self.fail(message)

    def test_idle_single_tap_opens_settings(self):
        self.session.navigate("control")
        offset = len(self.events())
        self.session.send("down 396 426")
        time.sleep(0.08)
        self.session.send("up 396 426")
        self.wait_for(lambda: "panel view: page 2 1" in self.events()[offset:],
                      "single tap did not open Settings while the FIFO was idle")

    def test_partial_line_keeps_timers_running_and_batch_order(self):
        # Film is timer-driven. Its captures must continue even when a writer
        # has sent only part of its next command, without a newline yet.
        self.session.send("film fifo_idle 50")
        self.wait_for(lambda: len(list(self.session.output.glob("fifo_idle_*.rgb565"))) >= 2,
                      "idle backend did not advance the recording timer")
        with self.session.lock:
            self.session.command_pipe.write("mark frag")
            self.session.command_pipe.flush()
        count = len(list(self.session.output.glob("fifo_idle_*.rgb565")))
        self.wait_for(lambda: len(list(self.session.output.glob("fifo_idle_*.rgb565"))) >= count + 2,
                      "a partial command blocked the runtime timer")
        offset = len(self.events())
        with self.session.lock:
            self.session.command_pipe.write("mented\ncut\nmark batch-a\nmark batch-b\n")
            self.session.command_pipe.flush()
        self.wait_for(lambda: "---- batch-b" in self.events()[offset:],
                      "buffered commands were not drained")
        log = self.events()[offset:]
        self.assertLess(log.index("---- fragmented"), log.index("---- batch-a"))
        self.assertLess(log.index("---- batch-a"), log.index("---- batch-b"))

    def test_z_eof_executes_final_line_and_exits(self):
        with self.session.lock:
            self.session.command_pipe.write("mark eof-tail")
            self.session.command_pipe.close()
            self.session.command_pipe = None
        self.assertEqual(self.session.driver.wait(timeout=5), 0)
        self.assertIn("---- eof-tail", self.events())


if __name__ == "__main__":
    unittest.main()
