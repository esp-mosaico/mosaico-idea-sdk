#!/usr/bin/env python3
"""Focused regression tests for same-lease realtime follow-up replacement."""

from __future__ import annotations

import unittest

from source_text import definition


class RealtimeFollowupFixture:
    """Executable model of the board-owned token and conversation fences."""

    def __init__(self) -> None:
        self.state = "response"
        self.generation = 7
        self.spoken_response = True
        self.hard_deadline_us = 180_000_001
        self.token = 0
        self.expired_tokens: list[int] = []
        self.cancelled_wake_generations: list[int] = []
        self.expiry_pending = False
        self.cancel_turn_calls = 0
        self.local_detector_cancel_calls = 0
        self.tts_playback_prepare_calls = 0

    def arm(self, token: int) -> str:
        if token == 0:
            return "superseded"
        if self.state != "response" or not self.spoken_response:
            return "local-failure"
        self.token = token
        self.generation += 1
        self.state = "followup"
        self.spoken_response = False
        return "armed"

    def response_phase(self, phase: str) -> None:
        if phase not in ("processing", "speaking"):
            raise ValueError(phase)
        if self.expiry_pending:
            self.expiry_pending = False
            self.cancel_turn_calls += 1
            return
        if self.token:
            token = self.token
            self.token = 0
            self.expired_tokens.append(token)
            if self.state == "followup":
                self.cancelled_wake_generations.append(self.generation)
                self.state = "response"
                self.spoken_response = False
        if self.state == "capture":
            self.state = "response"
            self.spoken_response = False
        if phase == "speaking" and self.state == "response":
            self.spoken_response = True
        if phase == "speaking":
            self.tts_playback_prepare_calls += 1

    def followup_speech(
        self, generation: int, *, core_begin_wins: bool = True
    ) -> bool:
        if self.state != "followup" or generation != self.generation:
            return False
        if not core_begin_wins:
            self.local_detector_cancel_calls += 1
            return False
        self.token = 0
        self.state = "capture"
        self.spoken_response = False
        return True

    def fresh_turn(self, origin: str) -> None:
        if origin not in ("wake", "ptt"):
            raise ValueError(origin)
        self.expiry_pending = False
        self.token = 0
        self.generation += 1
        self.state = "capture" if origin == "wake" else "idle"
        self.spoken_response = False
        self.hard_deadline_us = (
            self.hard_deadline_us + 180_000_000
            if origin == "wake"
            else 0
        )

    def followup_timeout(
        self, generation: int, *, core_expire_wins: bool = True
    ) -> bool:
        if self.state != "followup" or generation != self.generation:
            return False
        if not core_expire_wins:
            return False
        if self.token:
            self.expired_tokens.append(self.token)
            self.token = 0
        self.expiry_pending = True
        self.generation += 1
        self.state = "idle"
        self.spoken_response = False
        self.hard_deadline_us = 0
        return True


class RealtimeFollowupStateTests(unittest.TestCase):
    def test_superseded_before_arm_preserves_response(self) -> None:
        fixture = RealtimeFollowupFixture()
        original = (
            fixture.state,
            fixture.generation,
            fixture.spoken_response,
            fixture.hard_deadline_us,
        )

        self.assertEqual("superseded", fixture.arm(0))
        self.assertEqual(
            original,
            (
                fixture.state,
                fixture.generation,
                fixture.spoken_response,
                fixture.hard_deadline_us,
            ),
        )
        self.assertEqual([], fixture.expired_tokens)
        self.assertEqual([], fixture.cancelled_wake_generations)

        fixture.response_phase("speaking")
        self.assertEqual("response", fixture.state)
        self.assertTrue(fixture.spoken_response)
        self.assertEqual(1, fixture.tts_playback_prepare_calls)
        self.assertEqual("armed", fixture.arm(41))
        self.assertEqual(original[3], fixture.hard_deadline_us)

    def test_armed_replacement_rearms_and_rejects_old_callbacks(self) -> None:
        for first_phase in ("processing", "speaking"):
            with self.subTest(first_phase=first_phase):
                fixture = RealtimeFollowupFixture()
                deadline = fixture.hard_deadline_us
                self.assertEqual("armed", fixture.arm(51))
                old_generation = fixture.generation

                fixture.response_phase(first_phase)

                self.assertEqual([51], fixture.expired_tokens)
                self.assertEqual(
                    [old_generation], fixture.cancelled_wake_generations
                )
                self.assertEqual("response", fixture.state)
                self.assertEqual(old_generation, fixture.generation)
                self.assertEqual(deadline, fixture.hard_deadline_us)
                self.assertFalse(fixture.followup_speech(old_generation))
                self.assertFalse(fixture.followup_timeout(old_generation))

                if first_phase == "processing":
                    self.assertFalse(fixture.spoken_response)
                    fixture.response_phase("speaking")
                self.assertTrue(fixture.spoken_response)
                self.assertEqual(1, fixture.tts_playback_prepare_calls)

                self.assertEqual("armed", fixture.arm(52))
                self.assertEqual(old_generation + 1, fixture.generation)
                self.assertEqual(deadline, fixture.hard_deadline_us)
                self.assertFalse(fixture.followup_speech(old_generation))
                self.assertFalse(fixture.followup_timeout(old_generation))

    def test_timeout_and_start_have_deterministic_winners(self) -> None:
        timeout_first = RealtimeFollowupFixture()
        self.assertEqual("armed", timeout_first.arm(61))
        timed_out_generation = timeout_first.generation
        self.assertTrue(timeout_first.followup_timeout(timed_out_generation))
        self.assertTrue(timeout_first.expiry_pending)

        timeout_first.response_phase("speaking")

        self.assertEqual("idle", timeout_first.state)
        self.assertEqual(0, timeout_first.hard_deadline_us)
        self.assertEqual(1, timeout_first.cancel_turn_calls)
        self.assertEqual(0, timeout_first.tts_playback_prepare_calls)

        start_first = RealtimeFollowupFixture()
        self.assertEqual("armed", start_first.arm(71))
        start_generation = start_first.generation
        self.assertFalse(
            start_first.followup_timeout(
                start_generation, core_expire_wins=False
            )
        )
        self.assertEqual(71, start_first.token)
        self.assertEqual("followup", start_first.state)

        start_first.response_phase("speaking")

        self.assertEqual("response", start_first.state)
        self.assertTrue(start_first.spoken_response)
        self.assertEqual(0, start_first.cancel_turn_calls)
        self.assertEqual(1, start_first.tts_playback_prepare_calls)

    def test_speech_callback_loses_to_start_then_replacement_rearms(self) -> None:
        for first_phase in ("processing", "speaking"):
            with self.subTest(first_phase=first_phase):
                fixture = RealtimeFollowupFixture()
                deadline = fixture.hard_deadline_us
                self.assertEqual("armed", fixture.arm(81))
                generation = fixture.generation

                self.assertFalse(
                    fixture.followup_speech(
                        generation, core_begin_wins=False
                    )
                )
                self.assertEqual(81, fixture.token)
                self.assertEqual("followup", fixture.state)
                self.assertEqual(generation, fixture.generation)
                self.assertEqual(deadline, fixture.hard_deadline_us)
                self.assertEqual(1, fixture.local_detector_cancel_calls)

                fixture.response_phase(first_phase)
                self.assertEqual([81], fixture.expired_tokens)
                self.assertEqual(
                    [generation], fixture.cancelled_wake_generations
                )
                self.assertEqual("response", fixture.state)
                self.assertEqual(generation, fixture.generation)
                self.assertEqual(deadline, fixture.hard_deadline_us)

                if first_phase == "processing":
                    self.assertFalse(fixture.spoken_response)
                    fixture.response_phase("speaking")
                self.assertTrue(fixture.spoken_response)
                self.assertEqual(1, fixture.tts_playback_prepare_calls)
                self.assertEqual("armed", fixture.arm(82))
                self.assertEqual(generation + 1, fixture.generation)
                self.assertEqual(deadline, fixture.hard_deadline_us)

    def test_fresh_turn_clears_old_expiry_fence(self) -> None:
        for origin in ("wake", "ptt"):
            with self.subTest(origin=origin):
                fixture = RealtimeFollowupFixture()
                self.assertEqual("armed", fixture.arm(91))
                generation = fixture.generation
                self.assertTrue(fixture.followup_timeout(generation))
                self.assertTrue(fixture.expiry_pending)

                fixture.fresh_turn(origin)
                self.assertFalse(fixture.expiry_pending)
                fixture.response_phase("speaking")

                self.assertEqual(0, fixture.cancel_turn_calls)
                self.assertEqual(1, fixture.tts_playback_prepare_calls)

    def test_production_source_binds_the_board_contracts(self) -> None:
        try_expiry = definition("try_expire_realtime_followup_locked", "mosaico_board")
        core_accept = try_expiry.index(
            "mosaico_voice_realtime_followup_expire(token)"
        )
        clear_token = try_expiry.index(
            "s_realtime_followup_token = 0;", core_accept
        )
        self.assertLess(core_accept, clear_token)

        replacement = definition("replace_armed_realtime_followup_locked", "mosaico_board")
        expire_token = replacement.index(
            "expire_realtime_followup_locked(token);"
        )
        cancel_wake = replacement.index(
            "mosaico_wake_followup_cancel(generation);", expire_token
        )
        restore_response = replacement.index(
            "s_conversation.state = BOARD_VOICE_CONVERSATION_RESPONSE;",
            cancel_wake,
        )
        clear_spoken = replacement.index(
            "s_conversation.spoken_response = false;", restore_response
        )
        self.assertTrue(
            expire_token < cancel_wake < restore_response < clear_spoken
        )
        self.assertNotIn("s_conversation.generation =", replacement)
        self.assertNotIn("s_conversation.hard_deadline_us =", replacement)
        self.assertNotIn("cancel_conversation_locked", replacement)

        status = definition("status_changed", "mosaico_board")
        replacement_call = status.index(
            "(void)replace_armed_realtime_followup_locked();"
        )
        expiry_condition = status.index(
            "&&\n            s_realtime_followup_expiry_pending)"
        )
        expiry_fence = status[
            status.rindex("if (", 0, expiry_condition):replacement_call
        ]
        cancel_response = expiry_fence.index("mosaico_voice_cancel_turn();")
        invalidate_generation = expiry_fence.index(
            "&s_voice_playback_tts_generation, 0", cancel_response
        )
        reject_return = expiry_fence.index(
            "return;", expiry_fence.index("turn_lock_give();")
        )
        self.assertTrue(cancel_response < invalidate_generation < reject_return)
        self.assertNotIn("board_audio_prepare_response", expiry_fence)

        phase_switch = status.index("switch (status)", replacement_call)
        mark_spoken = status.index(
            "board_voice_conversation_mark_spoken(&s_conversation);",
            phase_switch,
        )
        self.assertTrue(replacement_call < phase_switch < mark_spoken)

        listening = status.index("status == MOSAICO_VOICE_STATUS_LISTENING &&")
        same_lease_arm = status.index(
            "arm_realtime_followup_locked()", listening
        )
        superseded = status.index(
            "arm_result == BOARD_VOICE_REALTIME_FOLLOWUP_ARM_SUPERSEDED",
            same_lease_arm,
        )
        local_failure = status.index(
            "arm_result != BOARD_VOICE_REALTIME_FOLLOWUP_ARMED", superseded
        )
        superseded_branch = status[superseded:local_failure]
        self.assertNotIn("mosaico_voice_cancel_turn();", superseded_branch)
        self.assertNotIn("cancel_conversation_locked();", superseded_branch)

        timeout = definition("board_voice_followup_timeout", "mosaico_board")
        validate_state = timeout.index(
            "s_conversation.state == BOARD_VOICE_CONVERSATION_FOLLOWUP"
        )
        validate_generation = timeout.index(
            "s_conversation.generation == generation", validate_state
        )
        claim_expiry = timeout.index(
            "try_expire_realtime_followup_locked(", validate_generation
        )
        publish_fence = timeout.index(
            "s_realtime_followup_expiry_pending = true;", claim_expiry
        )
        finish_conversation = timeout.index(
            "board_voice_conversation_followup_timeout(", publish_fence
        )
        self.assertTrue(
            validate_state < validate_generation < claim_expiry <
            publish_fence < finish_conversation
        )

        speech = definition("board_voice_followup_speech", "mosaico_board")
        begin_call = speech.index("mosaico_voice_realtime_followup_begin(")
        begin_lost = speech.index("if (request_id == 0)", begin_call)
        begin_success = speech.index(
            "s_realtime_followup_token = 0;", begin_lost
        )
        superseded_branch = speech[begin_lost:begin_success]
        self.assertIn("mosaico_wake_cancel_turn();", superseded_branch)
        self.assertNotIn(
            "expire_realtime_followup_locked", superseded_branch
        )
        self.assertNotIn("cancel_conversation_locked", superseded_branch)
        self.assertNotIn("settle_local_voice_locked", superseded_branch)
        self.assertNotIn("board_post_voice", superseded_branch)

        physical = definition("arm_physical_turn_locked", "mosaico_board")
        self.assertLess(
            physical.index("mosaico_voice_ptt_arm();"),
            physical.index("s_realtime_followup_expiry_pending = false;"),
        )

        wake = definition("board_voice_wake_start", "mosaico_board")
        fresh_clear = wake.index(
            "s_realtime_followup_expiry_pending = false;"
        )
        self.assertLess(wake.index("mosaico_voice_wake_arm();"), fresh_clear)
        self.assertLess(fresh_clear, wake.index("board_audio_ptt_start()"))


if __name__ == "__main__":
    unittest.main()
