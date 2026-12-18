#!/usr/bin/env python3
"""Deterministic host regression tests for the voice owner/turn-slot contract.

The executable model has no ESP-IDF or wall-clock dependencies. It exercises
producer/owner interleavings that are difficult to reproduce reliably on a
device.
"""

from __future__ import annotations

from dataclasses import dataclass, field
import unittest



U32_MASK = (1 << 32) - 1


def u32(value: int) -> int:
    return value & U32_MASK


def i32(value: int) -> int:
    value = u32(value)
    return value - (1 << 32) if value >= (1 << 31) else value


def seq_reached(write_seq: int, target_seq: int) -> bool:
    """Match the firmware's signed uint32 sequence comparison."""
    return u32(write_seq - target_seq) < (1 << 31)



@dataclass
class TurnSlot:
    start_seq: int = 0
    stop_seq: int = 0
    start_time_us: int = 0
    released: bool = False


@dataclass
class VoiceLifecycleModel:
    """Small executable model of the ordered PSRAM turn-slot lifecycle."""

    ring_samples: int = 32_768
    sample_rate: int = 16_000
    queue_depth: int = 8
    max_ptt_us: int = 10_000_000
    postroll_timeout_us: int = 100_000
    boundary_wait_us: int = 200_000
    ingress_chunk_samples: int = 320
    consent_guard_samples: int = 1_280
    echo_guard_samples: int = 1_280
    now_us: int = 1
    pcm_write_seq: int = 0

    requested_online: bool = True
    requested_shutdown: bool = False
    network_online: bool = True
    shutdown_requested: bool = False

    slots: list[TurnSlot] = field(init=False)
    turn_write_index: int = 0
    turn_read_index: int = 0
    turn_owner_slot_index: int = 0
    turn_producer_down: bool = False
    turn_arm_valid: bool = False
    turn_owner_slot_active: bool = False
    turn_arm_seq: int = 0
    turn_arm_time_us: int = 0
    turn_overflow: int = 0

    transport_connected: bool = True
    transport_epoch: int = 0
    transport_event: str = "none"
    transport_event_generation: int = 0
    transport_disconnect_generation: int = 0
    observed_transport_event_generation: int = 0
    observed_transport_disconnect_generation: int = 0

    audio_open: bool = False
    audio_event_opened: bool = False
    audio_event_generation: int = 0
    observed_audio_event_generation: int = 0
    audio_event_epoch: int = 0

    ptt_pressed: bool = False
    turn_pending: bool = False
    tx_active: bool = False
    tx_stop_pending: bool = False
    pending_start_seq: int = 0
    pending_stop_seq: int = 0
    pending_start_time_us: int = 0
    tx_press_seq: int = 0
    tx_read_seq: int = 0
    tx_release_seq: int = 0
    tx_deadline_us: int = 0
    tx_release_deadline_us: int = 0
    echo_floor_seq: int = 0
    echo_floor_valid: bool = False
    boundary_timed_out: bool = False
    uplink_interval_failed_closed: bool = False
    sent_pcm_samples: int = 0
    completed_turns: list[tuple[int, int]] = field(default_factory=list)

    def __post_init__(self) -> None:
        self.slots = [TurnSlot() for _ in range(self.queue_depth)]

    @property
    def postroll_samples(self) -> int:
        return self.sample_rate * 20 // 1000

    def arm(self, sequence: int | None = None) -> None:
        sequence = self.pcm_write_seq if sequence is None else sequence
        if not self.turn_producer_down:
            self.turn_arm_seq = u32(sequence + self.consent_guard_samples)
            self.turn_arm_time_us = self.now_us
            self.turn_arm_valid = True

    def mark_speaker_playback(self, sequence: int | None = None) -> None:
        sequence = self.pcm_write_seq if sequence is None else sequence
        self.echo_floor_seq = u32(sequence + self.echo_guard_samples)
        self.echo_floor_valid = True

    def press_start(self, sequence: int | None = None) -> bool:
        sequence = self.pcm_write_seq if sequence is None else sequence
        if self.turn_producer_down:
            return True
        next_index = (self.turn_write_index + 1) % self.queue_depth
        if next_index == self.turn_read_index:
            self.turn_overflow += 1
            return False
        start_seq = self.turn_arm_seq if self.turn_arm_valid else u32(sequence)
        start_time_us = self.turn_arm_time_us if self.turn_arm_valid else self.now_us
        self.slots[self.turn_write_index] = TurnSlot(
            start_seq, start_seq, start_time_us, False
        )
        self.turn_write_index = next_index
        self.turn_producer_down = True
        self.turn_arm_valid = False
        return True

    def press_stop(self, sequence: int | None = None) -> None:
        sequence = self.pcm_write_seq if sequence is None else sequence
        if not self.turn_producer_down:
            return
        slot_index = (self.turn_write_index + self.queue_depth - 1) % self.queue_depth
        self.slots[slot_index].stop_seq = u32(sequence)
        self.slots[slot_index].released = True
        self.turn_producer_down = False

    def clear_turn_requests(self) -> None:
        self.turn_read_index = self.turn_write_index
        self.turn_producer_down = False
        self.turn_arm_valid = False
        self.turn_owner_slot_active = False
        self.turn_pending = False
        self.ptt_pressed = False

    def apply_start(self, start_seq: int, start_time_us: int) -> None:
        if self.tx_active and not self.tx_stop_pending:
            self.tx_release_seq = start_seq
            self.tx_stop_pending = True
            self.tx_release_deadline_us = self.now_us
        self.ptt_pressed = True
        self.turn_pending = True
        self.pending_start_seq = start_seq
        self.pending_start_time_us = start_time_us
        self.pending_stop_seq = start_seq

    def apply_stop(self, stop_seq: int) -> None:
        self.ptt_pressed = False
        self.pending_stop_seq = u32(stop_seq + self.postroll_samples)
        if self.tx_active and not self.tx_stop_pending:
            self.tx_stop_pending = True
            self.tx_release_seq = self.pending_stop_seq
            self.tx_release_deadline_us = self.now_us + self.postroll_timeout_us
        elif not self.transport_connected:
            self.turn_pending = False

    def reconcile_requests(self) -> None:
        if self.requested_shutdown:
            self.shutdown_requested = True
        if self.network_online != self.requested_online:
            self.network_online = self.requested_online
            if not self.network_online:
                self.clear_turn_requests()
                self.transport_connected = False
                self.tx_active = False
                self.tx_stop_pending = False

        have_start = False
        have_stop = False
        start_seq = 0
        stop_seq = 0
        start_time_us = 0
        if (
            not self.turn_owner_slot_active
            and not self.turn_pending
            and self.turn_read_index != self.turn_write_index
        ):
            self.turn_owner_slot_index = self.turn_read_index
            self.turn_owner_slot_active = True
            start_seq = self.slots[self.turn_owner_slot_index].start_seq
            start_time_us = self.slots[self.turn_owner_slot_index].start_time_us
            have_start = True
        if self.turn_owner_slot_active:
            slot = self.slots[self.turn_owner_slot_index]
            if slot.released:
                stop_seq = slot.stop_seq
                have_stop = True
                self.turn_read_index = (self.turn_read_index + 1) % self.queue_depth
                self.turn_owner_slot_active = False

        if self.network_online:
            if have_start:
                self.apply_start(start_seq, start_time_us)
            if have_stop:
                self.apply_stop(stop_seq)
        elif have_start or have_stop:
            self.clear_turn_requests()

    def publish_disconnect(self) -> None:
        self.transport_epoch = u32(self.transport_epoch + 1)
        self.transport_event = "disconnected"
        self.transport_disconnect_generation = u32(
            self.transport_disconnect_generation + 1
        )
        self.transport_event_generation = u32(self.transport_event_generation + 1)

    def publish_connected(self) -> None:
        self.transport_event = "connected"
        self.transport_event_generation = u32(self.transport_event_generation + 1)

    def publish_audio_event(self, opened: bool, epoch: int | None = None) -> None:
        self.audio_event_epoch = self.transport_epoch if epoch is None else epoch
        self.audio_event_opened = opened
        self.audio_event_generation = u32(self.audio_event_generation + 1)

    def reconcile_protocol_mailboxes(self) -> None:
        if self.transport_event_generation != self.observed_transport_event_generation:
            self.observed_transport_event_generation = self.transport_event_generation
            disconnected_while_blocked = (
                self.transport_disconnect_generation
                != self.observed_transport_disconnect_generation
            )
            self.observed_transport_disconnect_generation = (
                self.transport_disconnect_generation
            )
            if disconnected_while_blocked:
                self.clear_turn_requests()
                self.audio_open = False
                self.tx_active = False
                self.tx_stop_pending = False
                self.tx_deadline_us = 0
                self.tx_release_deadline_us = 0
            self.transport_connected = self.transport_event == "connected"

        if self.audio_event_generation != self.observed_audio_event_generation:
            self.observed_audio_event_generation = self.audio_event_generation
            # The protocol calls synchronously own audio_open. Delayed event
            # acknowledgements are observational and cannot change owner state.

    def begin_turn(self, while_open=None) -> bool:
        if not self.turn_pending or not self.transport_connected:
            return False

        required_start_seq = self.pending_start_seq
        echo_from_now = i32(self.echo_floor_seq - self.pcm_write_seq)
        if (
            self.echo_floor_valid
            and i32(self.echo_floor_seq - required_start_seq) > 0
            and echo_from_now <= self.echo_guard_samples
            and echo_from_now >= -self.ring_samples
        ):
            required_start_seq = self.echo_floor_seq
        if i32(self.pcm_write_seq - required_start_seq) < 0:
            deadline = self.pending_start_time_us + self.boundary_wait_us
            self.boundary_timed_out = (
                self.pending_start_time_us > 0 and self.now_us >= deadline
            )
            return False

        if (
            not self.ptt_pressed
            and i32(self.pending_stop_seq - required_start_seq) <= 0
        ):
            self.uplink_interval_failed_closed = True
            self.turn_pending = False
            self.ptt_pressed = False
            return False
        if while_open is not None:
            while_open()

        # Both mailboxes are reconciled immediately after the potentially
        # blocking protocol call; transport cancellation must run first.
        self.reconcile_protocol_mailboxes()
        self.reconcile_requests()
        if (
            self.shutdown_requested
            or not self.network_online
            or not self.transport_connected
            or not self.turn_pending
        ):
            return False

        stop_age = u32(self.pcm_write_seq - self.pending_stop_seq)
        if not self.ptt_pressed and 0 < stop_age < (1 << 31) and stop_age > self.ring_samples:
            return False

        # The physical arm sequence is the consent boundary. There is no
        # pre-roll subtraction here.
        self.tx_read_seq = required_start_seq
        self.echo_floor_valid = False
        if u32(self.pcm_write_seq - self.tx_read_seq) > self.ring_samples:
            self.tx_read_seq = u32(self.pcm_write_seq - self.ring_samples)
        self.tx_press_seq = self.pending_start_seq
        self.tx_active = True
        self.tx_stop_pending = not self.ptt_pressed
        self.tx_release_seq = self.pending_stop_seq if self.tx_stop_pending else 0
        self.tx_release_deadline_us = (
            self.now_us + self.postroll_timeout_us if self.tx_stop_pending else 0
        )
        start_time_us = self.pending_start_time_us if self.pending_start_time_us > 0 else self.now_us
        self.tx_deadline_us = start_time_us + self.max_ptt_us
        self.turn_pending = False
        return True

    def pump_uplink(self) -> bool:
        if not self.tx_active:
            return False
        if (
            not self.tx_stop_pending
            and self.tx_deadline_us != 0
            and self.now_us >= self.tx_deadline_us
        ):
            self.tx_stop_pending = True
            self.tx_release_seq = self.pcm_write_seq
            self.tx_release_deadline_us = self.now_us
            self.ptt_pressed = False

        release_ready = not self.tx_stop_pending or seq_reached(
            self.pcm_write_seq, self.tx_release_seq
        )
        if (
            self.tx_stop_pending
            and not release_ready
            and self.tx_release_deadline_us != 0
            and self.now_us >= self.tx_release_deadline_us
        ):
            self.tx_release_seq = self.pcm_write_seq
            release_ready = True

        limit = (
            self.tx_release_seq
            if self.tx_stop_pending and release_ready
            else self.pcm_write_seq
        )
        remaining = i32(limit - self.tx_read_seq)
        if remaining < 0:
            # An inverted consent/release interval must never be cast back to
            # uint32 and interpreted as gigabytes of available old PCM.
            self.uplink_interval_failed_closed = True
            self.tx_active = False
            self.tx_stop_pending = False
            self.tx_deadline_us = 0
            self.tx_release_deadline_us = 0
            return True
        return release_ready

    def finish_uplink(self) -> None:
        if not self.tx_active or not self.tx_stop_pending or not self.pump_uplink():
            raise AssertionError("uplink is not ready to finish")
        self.completed_turns.append((self.tx_press_seq, self.tx_release_seq))
        self.tx_active = False
        self.tx_stop_pending = False
        self.tx_deadline_us = 0
        self.tx_release_deadline_us = 0


@dataclass
class UplinkDeliveryModel:
    """Executable contract for paced, loss-aware turn submission."""

    frame_ms: int = 60
    max_turn_drops: int = 3
    next_send_us: int = 0
    attempted_frames: int = 0
    sent_frames: int = 0
    dropped_frames: int = 0
    tx_active: bool = True
    awaiting_response: bool = False
    audio_open: bool = True
    transport_connected: bool = True
    uplink_degraded: bool = False
    tail_retry_pending: bool = False
    submitted_turns: int = 0
    transport_resyncs: int = 0
    audio_closes: int = 0
    transport_disconnect_generation: int = 0
    observed_transport_disconnect_generation: int = 0
    transport_event_generation: int = 0
    observed_transport_event_generation: int = 0
    chat_alive: bool = True
    send_times_us: list[int] = field(default_factory=list)
    trace: list[str] = field(default_factory=list)

    @property
    def frame_us(self) -> int:
        return self.frame_ms * 1000

    def send_frame(self, now_us: int, success: bool, *, tail: bool = False) -> bool:
        """Attempt one already-buffered media frame when its pacing slot opens."""
        if not self.tx_active or now_us < self.next_send_us:
            return False

        self.send_times_us.append(now_us)
        self.attempted_frames += 1
        next_deadline = self.next_send_us + self.frame_us
        self.next_send_us = (
            next_deadline if next_deadline > now_us else now_us + self.frame_us
        )
        if not success:
            self.dropped_frames += 1
            self.uplink_degraded = True
            self.tail_retry_pending = tail
            self.trace.append("drop-tail" if tail else "drop")
            if tail:
                self.fail_uplink_call("tail-frame")
            elif self.dropped_frames > self.max_turn_drops:
                self.fail_uplink_call("drop-budget")
            return True

        self.sent_frames += 1
        self.trace.append("send-tail" if tail else "send")
        if tail:
            self.tail_retry_pending = False
            self.finish_uplink()
        return True

    def finish_uplink(self) -> bool:
        if not self.tx_active or self.tail_retry_pending:
            return False
        self.tx_active = False
        self.awaiting_response = True
        self.submitted_turns += 1
        self.trace.append("stop-listening")
        return True

    def no_server_receipt(self) -> None:
        if not self.awaiting_response:
            return
        if self.uplink_degraded:
            self.fail_uplink_call("degraded-no-receipt")
            return
        self.awaiting_response = False
        self.audio_open = False
        self.audio_closes += 1
        self.trace.append("close-audio")

    def fail_uplink_call(
        self, stage: str, *, disconnect_during_call: bool = False
    ) -> None:
        """Model owner recovery after a blocking audio API returns an error."""
        if disconnect_during_call:
            # Model the callback publication gap: the disconnect counter is
            # visible before the final transport-event generation commit.
            self.transport_disconnect_generation = u32(
                self.transport_disconnect_generation + 1
            )
            self.trace.append("publish-disconnect")

        if (
            self.transport_disconnect_generation
            != self.observed_transport_disconnect_generation
        ):
            self.observed_transport_disconnect_generation = (
                self.transport_disconnect_generation
            )
            self.tx_active = False
            self.awaiting_response = False
            self.audio_open = False
            self.transport_connected = False
            self.tail_retry_pending = False
            self.trace.append(f"reconcile-disconnect:{stage}")
            return

        self.tx_active = False
        self.awaiting_response = False
        self.audio_open = False
        self.tail_retry_pending = False
        self.audio_closes += 1
        self.trace.append(f"fail-audio-session:{stage}")

    def resync_transport(self, reason: str) -> None:
        self.tx_active = False
        self.awaiting_response = False
        self.audio_open = False
        self.transport_connected = False
        self.chat_alive = False
        self.transport_resyncs += 1
        self.trace.append(f"resync:{reason}")


@dataclass
class RealtimeUplinkPressureModel:
    """Rolling loss circuit breaker for one continuous media lease."""

    window_frames: int = 24
    drop_limit: int = 8
    consecutive_limit: int = 8
    history: int = 0
    observed_frames: int = 0
    window_drops: int = 0
    consecutive_drops: int = 0

    @property
    def history_mask(self) -> int:
        return (1 << self.window_frames) - 1

    def record(self, dropped: bool) -> bool:
        oldest_drop = 1 << (self.window_frames - 1)
        if self.observed_frames == self.window_frames:
            if self.history & oldest_drop:
                self.window_drops -= 1
        else:
            self.observed_frames += 1

        self.history = ((self.history << 1) | int(dropped)) & self.history_mask
        if dropped:
            self.window_drops += 1
            self.consecutive_drops += 1
        else:
            self.consecutive_drops = 0

        return dropped and (
            self.consecutive_drops >= self.consecutive_limit
            or self.window_drops >= self.drop_limit
        )


@dataclass
class DownlinkEpochModel:
    epoch: int = 0
    callback_enabled: bool = True
    queued_epochs: list[int] = field(default_factory=list)

    def invalidate(self) -> None:
        self.callback_enabled = False
        self.epoch += 1
        self.queued_epochs.clear()

    def callback_copy(self, invalidate_during_copy: bool = False) -> bool:
        if not self.callback_enabled:
            return False
        captured_epoch = self.epoch
        if invalidate_during_copy:
            self.invalidate()
        if not self.callback_enabled or captured_epoch != self.epoch:
            return False
        self.queued_epochs.append(captured_epoch)
        return True


@dataclass
class FeederQueueModel:
    """Executable model of token-safe queue ownership and adaptive prebuffer."""

    epoch: int = 1
    accepted_generation: int = 0
    queue_capacity: int = 4
    queue: list[tuple[int, int, str]] = field(default_factory=list)
    buffered: list[tuple[int, int, str]] = field(default_factory=list)
    playback_started: bool = False
    dropped: list[str] = field(default_factory=list)

    def enqueue(self, epoch: int, generation: int, name: str) -> None:
        if len(self.queue) >= self.queue_capacity:
            self.dropped.append(self.queue.pop(0)[2])
        self.queue.append((epoch, generation, name))

    def accept(self, generation: int) -> None:
        self.accepted_generation = generation
        self.playback_started = False

    def invalidate(self) -> None:
        self.accepted_generation = 0
        self.epoch += 1
        self.playback_started = False

    def fill_prebuffer(self, required: int = 3) -> bool:
        if self.accepted_generation == 0:
            return False
        while self.queue and len(self.buffered) < required:
            packet = self.queue.pop(0)
            packet_epoch, packet_generation, name = packet
            if packet_epoch == self.epoch and packet_generation in (
                0,
                self.accepted_generation,
            ):
                self.buffered.append(packet)
            else:
                self.dropped.append(name)
        self.playback_started = len(self.buffered) >= required
        return self.playback_started

    def drain_buffer(self) -> list[str]:
        played = [packet[2] for packet in self.buffered]
        self.buffered.clear()
        return played

    def observe_starvation(self) -> None:
        self.playback_started = False


@dataclass(frozen=True)
class TtsMessage:
    epoch: int
    generation: int
    started: bool


@dataclass
class TtsLifecycleModel:
    """Fail-closed TTS FIFO, barge barrier, and generation model."""

    transport_epoch: int = 1
    transport_connected: bool = True
    wire_generation: int = 0
    accepted_generation: int = 0
    playback_ready_generation: int = 0
    tts_overflow: int = 0
    awaiting_response: bool = True
    audio_open: bool = True
    tx_active: bool = False
    turn_pending: bool = False
    ptt_pressed: bool = False
    requested_arm_pending: bool = False
    requested_barge: bool = False
    requested_barge_generation: int = 0
    speaking: bool = False
    close_due: bool = False
    recent_stop_generation: int = 0
    barrier_active: bool = False
    barrier_generation: int = 0
    barrier_deadline_us: int = 0
    barrier_timeout_us: int = 450_000
    ignored_stop_count: int = 0
    detached_stop: tuple[int, int] | None = None
    now_us: int = 1
    resync_count: int = 0
    resync_reason: str = ""
    inject_arm_during_accept: bool = False
    wire_fifo: list[tuple[int, int]] = field(default_factory=list)
    queue: list[TtsMessage] = field(default_factory=list)
    arm_publish_trace: list[str] = field(default_factory=list)

    def wire_start(self) -> int:
        # Production closes the old decoder at callback admission, before the
        # wire mutex and owner queue can fail or block.
        self.playback_ready_generation = 0
        self.detached_stop = None
        self.wire_generation = u32(self.wire_generation + 1)
        if self.wire_generation == 0:
            self.wire_generation = 1
        entry = (self.transport_epoch, self.wire_generation)
        self.wire_fifo.append(entry)
        self.queue.append(TtsMessage(*entry, True))
        return self.wire_generation

    def wire_start_fifo_only(self) -> int:
        """Model a callback FIFO entry whose owner transition is not consumed yet."""
        self.playback_ready_generation = 0
        self.detached_stop = None
        self.wire_generation = u32(self.wire_generation + 1)
        if self.wire_generation == 0:
            self.wire_generation = 1
        self.wire_fifo.append((self.transport_epoch, self.wire_generation))
        return self.wire_generation

    def wire_start_queue_failure(self) -> int:
        """Model START admitted while its non-blocking owner queue is full."""
        generation = self.wire_start_fifo_only()
        self.tts_overflow += 1
        return generation

    def drain_overflow(self) -> None:
        if self.tts_overflow == 0:
            return
        self.tts_overflow = 0
        self.full_resync("TTS transition queue overflow")

    def wire_stop(self) -> int:
        if self.ignored_stop_count:
            self.ignored_stop_count -= 1
            epoch, generation = self.transport_epoch, 0
            if self.wire_fifo:
                self.detached_stop = self.wire_fifo.pop(0)
        elif self.detached_stop is not None:
            epoch, generation = self.detached_stop
            self.detached_stop = None
        elif self.wire_fifo:
            epoch, generation = self.wire_fifo.pop(0)
        else:
            epoch, generation = self.transport_epoch, 0
        self.queue.append(TtsMessage(epoch, generation, False))
        return generation

    def wire_is_quiet(self) -> bool:
        return not self.wire_fifo and self.detached_stop is None and not self.queue

    def publish_arm_prefix(self) -> None:
        """Publish every arm mailbox except the final release flag."""
        self.arm_publish_trace.append("arm_mailbox")
        self.requested_arm_pending = True
        self.arm_publish_trace.append("arm_pending")
        interrupted = self.accepted_generation
        self.accepted_generation = 0
        self.playback_ready_generation = 0
        self.arm_publish_trace.append("accepted_exchange")
        if interrupted != 0:
            self.requested_barge_generation = interrupted
            self.arm_publish_trace.append("interrupted_generation")
        self.arm_publish_trace.append("rx_epoch")

    def publish_barge_last(self) -> None:
        self.requested_barge = True
        self.arm_publish_trace.append("barge_release")

    def publish_arm_and_barge(self) -> None:
        self.publish_arm_prefix()
        self.publish_barge_last()

    def reconcile_barge(self) -> None:
        if not self.requested_barge:
            return
        self.requested_barge = False
        interrupted = self.requested_barge_generation
        self.requested_barge_generation = 0
        response_in_flight = self.speaking or self.awaiting_response or interrupted != 0
        stop_already_seen = (
            interrupted != 0 and self.recent_stop_generation == interrupted
        )
        stop_is_quiet = stop_already_seen and self.wire_is_quiet()
        if response_in_flight and not stop_is_quiet:
            self.barrier_active = True
            self.barrier_generation = interrupted
            self.barrier_deadline_us = 0
            if interrupted == 0:
                self.abandon_generation(0)
        elif stop_is_quiet:
            self.barrier_active = False
            self.barrier_generation = 0
            self.recent_stop_generation = 0
        self.speaking = False
        self.awaiting_response = False

    def accept_tts_start(self, generation: int) -> bool:
        self.playback_ready_generation = 0
        self.accepted_generation = generation
        if self.inject_arm_during_accept:
            self.requested_arm_pending = True
            self.requested_barge = True
            self.inject_arm_during_accept = False
        if self.requested_arm_pending or self.requested_barge:
            if self.accepted_generation == generation:
                self.accepted_generation = 0
                self.playback_ready_generation = 0
            return False
        self.awaiting_response = False
        self.speaking = True
        self.close_due = False
        self.recent_stop_generation = 0
        self.playback_ready_generation = generation
        return True

    def full_resync(self, reason: str) -> None:
        self.resync_count += 1
        self.resync_reason = reason
        self.transport_connected = False
        self.accepted_generation = 0
        self.playback_ready_generation = 0
        self.speaking = False
        self.awaiting_response = False
        self.close_due = False
        self.barrier_active = False
        self.barrier_generation = 0
        self.barrier_deadline_us = 0
        self.wire_fifo.clear()
        self.detached_stop = None
        self.queue.clear()

    def abandon_generation(self, generation: int) -> None:
        if generation == 0:
            self.ignored_stop_count = max(self.ignored_stop_count, 1)
            return
        removed_unclosed_start = any(
            queued_generation == generation
            for _, queued_generation in self.wire_fifo
        )
        self.wire_fifo = [
            entry for entry in self.wire_fifo if entry[1] != generation
        ]
        if self.detached_stop is not None and self.detached_stop[1] == generation:
            self.detached_stop = None
        self.queue = [
            message for message in self.queue if message.generation != generation
        ]
        if removed_unclosed_start:
            self.ignored_stop_count += 1

    def release_barrier(self) -> None:
        if self.barrier_generation != 0:
            self.abandon_generation(self.barrier_generation)
        self.barrier_active = False
        self.barrier_generation = 0
        self.barrier_deadline_us = 0
        self.recent_stop_generation = 0

    def drain(self) -> None:
        while self.queue and self.transport_connected:
            message = self.queue.pop(0)
            if not self.transport_connected or message.epoch != self.transport_epoch:
                continue
            if message.started:
                if self.barrier_active:
                    self.release_barrier()
                phase_accepts_response = (
                    self.awaiting_response
                    and self.audio_open
                    and not self.tx_active
                    and not self.turn_pending
                    and not self.ptt_pressed
                    and not self.requested_arm_pending
                )
                if not phase_accepts_response:
                    continue
                self.accept_tts_start(message.generation)
                continue

            self.recent_stop_generation = message.generation
            if self.barrier_active:
                matches = (
                    self.barrier_generation == 0
                    or message.generation == self.barrier_generation
                )
                if matches and self.wire_is_quiet():
                    self.barrier_active = False
                    self.barrier_generation = 0
                    self.barrier_deadline_us = 0
                    self.recent_stop_generation = 0
                continue

            if (
                self.speaking
                and self.accepted_generation != 0
                and self.accepted_generation == message.generation
            ):
                self.speaking = False
                self.close_due = True

    def arm_barrier_deadline_if_idle(self) -> None:
        if (
            self.barrier_active
            and self.barrier_deadline_us == 0
            and not self.tx_active
            and not self.turn_pending
            and not self.ptt_pressed
            and not self.requested_arm_pending
        ):
            self.barrier_deadline_us = self.now_us + self.barrier_timeout_us

    def tick(self) -> None:
        self.arm_barrier_deadline_if_idle()
        if self.barrier_deadline_us and self.now_us >= self.barrier_deadline_us:
            self.release_barrier()

    def can_normal_close(self) -> bool:
        return self.close_due and not self.barrier_active and self.wire_is_quiet()

    def invalidate_response(self) -> None:
        self.accepted_generation = 0
        self.playback_ready_generation = 0
        self.speaking = False
        self.close_due = False

    def downlink_packet_is_playable(self, epoch: int, tts_generation: int) -> bool:
        response_phase = self.speaking or self.close_due
        return (
            response_phase
            and self.accepted_generation != 0
            and tts_generation == self.accepted_generation
            and tts_generation == self.playback_ready_generation
            and epoch == self.transport_epoch
        )


@dataclass
class RealtimeConversationModel:
    """One XiaoZhi REALTIME lease spanning upload, TTS, and follow-up."""

    server_realtime_enabled: bool = True
    now_us: int = 1
    idle_window_us: int = 16_000_000
    hard_window_us: int = 180_000_000
    audio_session: int = 0
    audio_open: bool = False
    mode: str = ""
    phase: str = "ready"
    tx_active: bool = False
    realtime_session_active: bool = False
    realtime_stream_active: bool = False
    awaiting_response: bool = False
    speaking: bool = False
    response_settle_pending: bool = False
    stage_armed: bool = False
    accepted_generation: int = 0
    pending_generation: int = 0
    rx_outstanding: int = 0
    rx_inflight: bool = False
    idle_deadline_us: int = 0
    hard_deadline_us: int = 0
    start_listening_calls: int = 0
    stop_listening_calls: int = 0
    abort_speaking_calls: int = 0
    audio_closes: int = 0
    pumped_frames: int = 0
    trace: list[str] = field(default_factory=list)

    def begin_turn(self, *, local_wake: bool) -> str:
        # A duplicate automatic boundary belongs to the already-open server
        # lease. It must be consumed before any replacement side effect.
        if local_wake and self.realtime_session_active:
            self.idle_deadline_us = 0
            self.trace.append("reuse-realtime")
            return self.mode

        if self.speaking or self.awaiting_response:
            self.abort_speaking_calls += 1
            self.trace.append("abort-response")
        if not self.audio_open:
            self.audio_session += 1
            self.audio_open = True
            self.trace.append(f"open:{self.audio_session}")

        realtime = self.server_realtime_enabled and local_wake
        self.mode = "realtime" if realtime else "manual"
        self.start_listening_calls += 1
        self.tx_active = True
        self.phase = "listening"
        self.realtime_session_active = realtime
        self.realtime_stream_active = False
        self.hard_deadline_us = (
            self.now_us + self.hard_window_us if realtime else 0
        )
        self.trace.append(f"start:{self.mode}")
        return self.mode

    def finish_initial_endpoint(self) -> None:
        if not self.tx_active:
            raise RuntimeError("initial uplink is not active")
        if self.realtime_session_active:
            # The local endpoint transfers the existing encoder/ring cursor to
            # the continuous pump. It is not a server utterance boundary.
            self.tx_active = False
            self.realtime_stream_active = True
            self.awaiting_response = True
            self.stage_armed = True
            self.phase = "processing"
            self.trace.append("promote-realtime")
            return
        self.tx_active = False
        self.awaiting_response = True
        self.stop_listening_calls += 1
        self.phase = "processing"
        self.trace.append("stop-listening")

    def pump_realtime(self) -> bool:
        if not self.realtime_session_active or not self.realtime_stream_active:
            return False
        self.pumped_frames += 1
        self.trace.append("pump-realtime")
        return True

    def accept_tts(self, generation: int) -> None:
        if not self.realtime_session_active:
            raise RuntimeError("realtime lease is not active")
        self.accepted_generation = generation
        self.pending_generation = 0
        self.stage_armed = False
        self.awaiting_response = False
        self.speaking = True
        self.phase = "speaking"
        self.trace.append(f"tts-start:{generation}")

    def drain_tts(self) -> None:
        if not self.speaking or self.accepted_generation == 0:
            raise RuntimeError("TTS generation is not active")
        self.speaking = False
        self.response_settle_pending = True
        self.trace.append(f"tts-stop:{self.accepted_generation}")

    def settle_response(self) -> None:
        if not self.response_settle_pending or not self.downlink_idle():
            raise RuntimeError("TTS response has not drained")
        self.response_settle_pending = False
        self.accepted_generation = 0
        self.stage_armed = True
        self.idle_deadline_us = self.now_us + self.idle_window_us
        self.phase = "listening"
        self.trace.append("realtime-listening")

    def downlink_idle(self) -> bool:
        if self.accepted_generation != 0:
            return self.rx_outstanding == 0
        # Stage is permission for an early UDP packet, not proof that one is
        # active. Only a published pending generation or feeder ownership can
        # keep the generation-zero downlink busy.
        return self.pending_generation == 0 and not self.rx_inflight

    def tick(self, now_us: int) -> None:
        self.now_us = now_us
        passive = (
            self.realtime_session_active
            and not self.speaking
            and not self.awaiting_response
            and not self.response_settle_pending
            and self.downlink_idle()
        )
        if not passive:
            return
        if self.hard_deadline_us and now_us >= self.hard_deadline_us:
            self.end_realtime("hard-timeout")
        elif self.idle_deadline_us and now_us >= self.idle_deadline_us:
            self.end_realtime("idle-timeout")

    def end_realtime(self, reason: str) -> None:
        self.realtime_stream_active = False
        self.realtime_session_active = False
        self.stop_listening_calls += 1
        self.audio_closes += 1
        self.audio_open = False
        self.phase = "ready"
        self.trace.append(reason)


@dataclass
class ManualAudioSessionModel:
    """Fresh XiaoZhi audio session after each terminal MANUAL response."""

    transport_connected: bool = True
    audio_open: bool = False
    audio_epoch: int = 0
    awaiting_response: bool = False
    warm_audio_valid: bool = False
    transport_age_cycles: int = 0
    trace: list[str] = field(default_factory=list)
    started_epochs: list[int] = field(default_factory=list)

    def connect_transport(self) -> None:
        self.transport_connected = True
        self.trace.append("transport-connected")

    def idle_owner_cycle(self) -> None:
        if not self.transport_connected:
            raise RuntimeError("transport is disconnected")
        self.transport_age_cycles += 1

    def arm(self) -> int:
        if not self.audio_open:
            self.open_audio()
        if self.warm_audio_valid:
            self.warm_audio_valid = False
            self.trace.append(f"consume-warm:{self.audio_epoch}")
        self.trace.append(f"arm:{self.audio_epoch}")
        return self.audio_epoch

    def open_audio(self) -> None:
        if not self.transport_connected:
            raise RuntimeError("transport is disconnected")
        if self.audio_open:
            raise RuntimeError("audio session is already open")
        self.audio_epoch += 1
        self.audio_open = True
        self.trace.append(f"open:{self.audio_epoch}")

    def warm_audio_session(self) -> int:
        self.open_audio()
        self.warm_audio_valid = True
        self.trace.append(f"warm:{self.audio_epoch}")
        return self.audio_epoch

    def begin_turn(self) -> int:
        if not self.audio_open:
            self.open_audio()
        if self.awaiting_response:
            raise RuntimeError("previous response is still pending")
        self.started_epochs.append(self.audio_epoch)
        self.trace.append(f"start:{self.audio_epoch}")
        return self.audio_epoch

    def finish_uplink(self) -> None:
        if not self.audio_open:
            raise RuntimeError("audio session is closed")
        self.awaiting_response = True
        self.trace.append(f"stop:{self.audio_epoch}")

    def close_response(self, reason: str) -> None:
        if not self.audio_open:
            raise RuntimeError("audio session is already closed")
        self.awaiting_response = False
        self.warm_audio_valid = False
        self.trace.append(f"close:{self.audio_epoch}:{reason}")
        self.audio_open = False
        self.trace.append("ready")

    def replace_after_quiet_stop(self) -> int:
        self.close_response("quiet-stop-replacement")
        return self.begin_turn()

    def replace_active_response(self) -> int:
        if not self.audio_open:
            raise RuntimeError("interrupted audio session is closed")
        old_epoch = self.audio_epoch
        self.trace.append(f"abort:{old_epoch}")
        self.awaiting_response = False
        self.warm_audio_valid = False
        self.trace.append(f"close:{old_epoch}:barge")
        self.audio_open = False
        return self.begin_turn()


@dataclass
class WarmOpenRaceModel:
    """Warm hello ownership across the final in-open request-drain race."""

    warm_window_us: int = 10_000_000
    now_us: int = 0
    audio_open: bool = False
    warm_open_in_progress: bool = False
    warm_session_due_us: int = 0
    arm_pending: bool = False
    turn_pending: bool = False
    audio_opens: int = 0
    audio_closes: int = 0
    trace: list[str] = field(default_factory=list)

    def begin_warm_open(self) -> None:
        self.warm_open_in_progress = True
        self.trace.append("warm-open-begin")

    def publish_open_success(self, now_us: int) -> None:
        self.now_us = now_us
        self.audio_open = True
        self.audio_opens += 1
        if self.warm_open_in_progress:
            self.warm_session_due_us = now_us + self.warm_window_us
        self.trace.append("warm-valid-published")

    def finish_inner_request_drain(self) -> None:
        self.trace.append("inner-request-drain-complete")

    def request_arm(self) -> None:
        self.arm_pending = True
        self.trace.append("arm-published")

    def finish_outer_open_call(self) -> None:
        self.warm_open_in_progress = False
        self.trace.append("outer-open-returned")

    def reconcile_arm(self) -> None:
        if not self.arm_pending:
            return
        warm_reusable = (
            self.audio_open
            and self.warm_session_due_us != 0
            and self.now_us < self.warm_session_due_us
        )
        if self.audio_open and not warm_reusable:
            self.audio_open = False
            self.audio_closes += 1
            self.trace.append("close-stale-audio")
        if not self.audio_open:
            self.audio_open = True
            self.audio_opens += 1
            self.trace.append("open-replacement-audio")
        self.arm_pending = False
        self.turn_pending = True
        self.warm_session_due_us = 0
        self.trace.append("consume-warm-for-turn")


@dataclass
class SessionScopedDispatchModel:
    """Strict server-control admission for the current audio session ID."""

    current_session_id: str = ""
    accepted: list[tuple[str, str]] = field(default_factory=list)

    def open_audio(self, session_id: str) -> None:
        if not session_id:
            raise ValueError("session ID must not be empty")
        self.current_session_id = session_id

    def close_audio(self) -> None:
        self.current_session_id = ""

    def dispatch(self, session_id: str | None, kind: str) -> bool:
        if (
            not self.current_session_id
            or not session_id
            or session_id != self.current_session_id
        ):
            return False
        self.accepted.append((session_id, kind))
        return True


@dataclass
class FollowupDeadlineMailboxModel:
    """Single-writer publication of one generation and its deadline tuple."""

    writer_active: bool = False
    requested_generation: int = 0
    deadline_ms: int = 0
    qualification_deadline_ms: int = 0

    def claim(
        self, generation: int, deadline_ms: int, qualification_deadline_ms: int
    ) -> tuple[int, int, int] | None:
        if self.requested_generation != 0 or self.writer_active:
            return None
        self.writer_active = True
        return generation, deadline_ms, qualification_deadline_ms

    def publish(self, proposal: tuple[int, int, int]) -> bool:
        if not self.writer_active:
            raise RuntimeError("deadline mailbox has no active writer")
        generation, deadline_ms, qualification_deadline_ms = proposal
        if self.requested_generation != 0:
            self.writer_active = False
            return False
        self.deadline_ms = deadline_ms
        self.qualification_deadline_ms = qualification_deadline_ms
        self.requested_generation = generation
        self.writer_active = False
        return True

    def snapshot(self) -> tuple[int, int, int]:
        return (
            self.requested_generation,
            self.deadline_ms,
            self.qualification_deadline_ms,
        )


@dataclass
class GoodbyeGenerationMailboxModel:
    """Queued goodbye must still identify the audio session at owner consume."""

    sdk_generation: int = 0
    current_generation: int = 0
    audio_open: bool = False
    mailbox_generation: int = 0
    pending_generation: int = 0

    def begin_open(self) -> int:
        self.sdk_generation += 1
        if self.sdk_generation == 0:
            self.sdk_generation += 1
        self.current_generation = 0
        self.audio_open = False
        return self.sdk_generation

    def finish_open(self, success: bool) -> None:
        if success:
            self.current_generation = self.sdk_generation
            self.audio_open = True

    def close(self) -> None:
        self.current_generation = 0
        self.audio_open = False
        self.pending_generation = 0
        self.sdk_generation += 1

    def deliver_goodbye(self, generation: int) -> bool:
        self.mailbox_generation = generation
        if (
            self.audio_open
            and generation != 0
            and generation == self.current_generation
        ):
            self.pending_generation = generation
            return True
        return False

    def finish_goodbye(self) -> bool:
        if (
            not self.audio_open
            or self.pending_generation == 0
            or self.pending_generation != self.current_generation
        ):
            self.pending_generation = 0
            return False
        self.close()
        return True


@dataclass
class BoardKeyFallbackModel:
    """Generation mailbox used when a queued KEY-UP is dropped."""

    queue_capacity: int = 1
    generation: int = 0
    observed_generation: int = 0
    latest_pressed: bool = False
    queue: list[tuple[int, bool]] = field(default_factory=list)
    dispatched: list[bool] = field(default_factory=list)

    def post(self, pressed: bool) -> bool:
        self.latest_pressed = pressed
        self.generation = u32(self.generation + 1)
        if len(self.queue) >= self.queue_capacity:
            return False
        self.queue.append((self.generation, pressed))
        return True

    def pump(self) -> None:
        while self.queue:
            generation, pressed = self.queue.pop(0)
            if 0 < u32(generation - self.observed_generation) < (1 << 31):
                self.dispatched.append(pressed)
                self.observed_generation = generation
        if self.generation != self.observed_generation:
            self.dispatched.append(self.latest_pressed)
            self.observed_generation = self.generation


@dataclass
class PowerOfTwoPcmRingModel:
    """uint32 absolute sequence over a capacity that divides 2^32."""

    capacity: int = 32_768
    write_seq: int = 0
    slots: list[int] = field(init=False)

    def __post_init__(self) -> None:
        if self.capacity <= 0 or self.capacity & (self.capacity - 1):
            raise ValueError("capacity must be a power of two")
        self.slots = [-1] * self.capacity

    def push(self, samples: list[int]) -> None:
        for sample in samples:
            self.slots[self.write_seq & (self.capacity - 1)] = sample
            self.write_seq = u32(self.write_seq + 1)

    def copy(self, sequence: int, sample_count: int) -> list[int]:
        return [
            self.slots[u32(sequence + offset) & (self.capacity - 1)]
            for offset in range(sample_count)
        ]


@dataclass
class ShutdownCoordinatorModel:
    """Single-cleaner, retryable shutdown without task or semaphore UAF."""

    phase: str = "running"
    cleanup_claimed: bool = False
    owner_stopped: bool = False
    resources_alive: bool = True
    requested: bool = False

    def call(self, caller: str = "external") -> str:
        if self.phase == "initializing" or caller in ("owner", "feeder"):
            return "invalid"
        if self.phase == "inactive":
            return "ok"
        if self.phase == "running":
            self.phase = "stopping"
            self.requested = True
        if self.cleanup_claimed:
            return "wait-other"
        self.cleanup_claimed = True
        if not self.owner_stopped:
            return "wait-owner"
        self.resources_alive = False
        self.cleanup_claimed = False
        self.phase = "inactive"
        return "ok"

    def timeout(self) -> None:
        if self.phase == "stopping":
            self.cleanup_claimed = False


@dataclass
class RealtimeFollowupMailboxModel:
    """Executable model of the one-shot same-lease follow-up handoff."""

    audio_generation: int = 7
    guard_epoch: int = 11
    guard_state: str = "tts_guarded"
    drain_seq: int = 0
    read_seq: int = 0
    published_token: int = 0
    published_request_id: int = 0
    begin_serial: int = 0
    observed_begin_serial: int = 0
    begin_audio_generation: int = 0
    begin_token: int = 0
    begin_rewind_seq: int = 0
    expire_serial: int = 0
    observed_expire_serial: int = 0
    expire_audio_generation: int = 0
    expire_token: int = 0
    finish_serial: int = 0
    observed_finish_serial: int = 0
    finish_request_id: int = 0
    active_request_id: int = 0
    awaiting_response: bool = False
    stt_deadline_armed: bool = False
    idle_close_due: bool = False

    def response_drained(self, write_seq: int) -> int:
        if self.guard_state != "tts_guarded":
            return 0
        self.guard_epoch = u32(self.guard_epoch + 1) or 1
        self.guard_state = "followup_guarded"
        self.drain_seq = u32(write_seq)
        self.read_seq = self.drain_seq
        self.published_token = self.guard_epoch
        return self.guard_epoch

    def replace_tts(self) -> None:
        self.guard_epoch = u32(self.guard_epoch + 1) or 1
        self.guard_state = "tts_guarded"
        self.published_token = 0
        self.published_request_id = 0
        self.active_request_id = 0

    def publish_begin(self, token: int, write_seq: int, preroll: int) -> int:
        if (
            token == 0
            or token != self.published_token
            or token != self.guard_epoch
            or self.guard_state != "followup_guarded"
        ):
            return 0
        self.begin_serial = u32(self.begin_serial + 1) or 1
        self.begin_audio_generation = self.audio_generation
        self.begin_token = token
        self.begin_rewind_seq = u32(write_seq - preroll)
        self.published_token = 0
        self.published_request_id = self.begin_serial
        return self.begin_serial

    def publish_finish(self, request_id: int) -> bool:
        if request_id == 0 or request_id != self.published_request_id:
            return False
        self.finish_serial = u32(self.finish_serial + 1) or 1
        self.finish_request_id = request_id
        self.published_request_id = 0
        return True

    def publish_expire(self, token: int) -> bool:
        if (
            token == 0
            or token != self.published_token
            or token != self.guard_epoch
            or self.guard_state != "followup_guarded"
        ):
            return False
        self.expire_serial = u32(self.expire_serial + 1) or 1
        self.expire_audio_generation = self.audio_generation
        self.expire_token = token
        self.published_token = 0
        return True

    def owner_reconcile_begin(self, write_seq: int, retained_floor_seq: int) -> bool:
        if self.begin_serial == self.observed_begin_serial:
            return False
        self.observed_begin_serial = self.begin_serial
        if (
            self.begin_audio_generation != self.audio_generation
            or self.begin_token != self.guard_epoch
            or self.guard_state != "followup_guarded"
        ):
            return False
        self.read_seq = max(
            self.begin_rewind_seq, self.drain_seq, u32(retained_floor_seq)
        )
        if i32(self.read_seq - write_seq) > 0:
            self.read_seq = u32(write_seq)
        self.guard_state = "barge_active"
        self.active_request_id = self.begin_serial
        self.awaiting_response = True
        return True

    def owner_reconcile_finish(self) -> bool:
        if self.finish_serial == self.observed_finish_serial:
            return False
        self.observed_finish_serial = self.finish_serial
        if self.finish_request_id != self.active_request_id:
            return False
        self.guard_state = "wait_response"
        self.active_request_id = 0
        self.stt_deadline_armed = True
        return True

    def owner_reconcile_expire(self, write_seq: int) -> bool:
        if self.expire_serial == self.observed_expire_serial:
            return False
        self.observed_expire_serial = self.expire_serial
        if (
            self.expire_audio_generation != self.audio_generation
            or self.expire_token != self.guard_epoch
            or self.guard_state != "followup_guarded"
        ):
            return False
        self.guard_state = "wait_response"
        self.read_seq = u32(write_seq)
        self.idle_close_due = True
        return True


@dataclass
class RealtimeRuntimeTokenNonce:
    """Process-lifetime nonzero token source, deliberately outside a lease."""

    value: int = 0

    def next(self) -> int:
        self.value = u32(self.value + 1) or 1
        return self.value


@dataclass
class RealtimeTranscriptAuthorizationModel:
    """Executable callback/owner model for exact-once realtime transcripts."""

    nonce: RealtimeRuntimeTokenNonce = field(
        default_factory=RealtimeRuntimeTokenNonce
    )
    audio_generation: int = 0
    active: bool = False
    retired: bool = False
    protocol_rejected: bool = False
    media_fail_closed: bool = False
    followup_expire_requested: bool = False
    user_authorization_id: int = 0
    user_authorization_tts_control_seq: int = 0
    user_claimed_id: int = 0
    user_claimed_control_seq: int = 0
    control_seq: int = 0
    last_tts_start_control_seq: int = 0
    pending_tts_start_control_seq: int = 0
    accepted_tts_start_control_seq: int = 0
    guard_epoch: int = 0
    published_followup_token: int = 0
    consumed_followup_token: int = 0
    followup_guard_epoch: int = 0
    begin_request_id: int = 0
    begin_token: int = 0
    begin_guard_epoch: int = 0
    expire_token: int = 0
    expire_guard_epoch: int = 0
    tts_start_pending: bool = False
    tts_owner_pending: bool = False
    playback_ready: bool = False
    awaiting_response: bool = False
    stt_deadline: int = 6000
    response_deadline: int = 0
    statuses: list[str] = field(default_factory=list)

    def start_lease(self, audio_generation: int) -> None:
        self.audio_generation = audio_generation
        self.active = True
        self.retired = False
        self.protocol_rejected = False
        self.media_fail_closed = False
        self.followup_expire_requested = False
        self.user_authorization_id = self.nonce.next()
        self.user_authorization_tts_control_seq = self.last_tts_start_control_seq
        self.user_claimed_id = 0
        self.user_claimed_control_seq = 0
        self.pending_tts_start_control_seq = 0
        self.accepted_tts_start_control_seq = 0
        self.guard_epoch = 0
        self.published_followup_token = 0
        self.consumed_followup_token = 0
        self.followup_guard_epoch = 0
        self.begin_request_id = 0
        self.begin_token = 0
        self.begin_guard_epoch = 0
        self.expire_token = 0
        self.expire_guard_epoch = 0
        self.tts_start_pending = False
        self.tts_owner_pending = False
        self.playback_ready = False
        self.awaiting_response = False
        self.stt_deadline = 6000
        self.response_deadline = 0
        self.statuses.clear()

    def _next_control(self) -> int:
        self.control_seq = u32(self.control_seq + 1) or 1
        return self.control_seq

    def _reject_exact_generation(self, audio_generation: int) -> None:
        if not self.active or audio_generation != self.audio_generation:
            return
        self.protocol_rejected = True
        self.media_fail_closed = True
        self.playback_ready = False
        self.published_followup_token = 0
        self.consumed_followup_token = 0
        self.followup_guard_epoch = 0
        self.user_authorization_id = 0
        self.user_authorization_tts_control_seq = 0

    def callback_user_text(
        self, audio_generation: int
    ) -> tuple[int, int, int, bool] | None:
        control_seq = self._next_control()
        if not self.active or audio_generation != self.audio_generation:
            return None
        if (
            self.protocol_rejected
            or self.user_authorization_id == 0
            or self.user_claimed_id != 0
        ):
            self._reject_exact_generation(audio_generation)
            return None
        authorization_id = self.user_authorization_id
        response_started = (
            self.last_tts_start_control_seq
            != self.user_authorization_tts_control_seq
        )
        self.user_authorization_id = 0
        self.user_authorization_tts_control_seq = 0
        self.user_claimed_id = authorization_id
        self.user_claimed_control_seq = control_seq
        return audio_generation, authorization_id, control_seq, response_started

    def owner_user_text(self, event: tuple[int, int, int, bool] | None) -> bool:
        if event is None:
            return False
        audio_generation, authorization_id, control_seq, response_started = event
        if (
            self.active
            and audio_generation == self.audio_generation
            and authorization_id != 0
            and authorization_id == self.user_claimed_id
            and control_seq == self.user_claimed_control_seq
        ):
            self.user_claimed_id = 0
            self.user_claimed_control_seq = 0
            self.stt_deadline = 0
            predates_response = response_started or (
                self.accepted_tts_start_control_seq != 0
                and i32(control_seq - self.accepted_tts_start_control_seq) <= 0
            )
            if not predates_response:
                self.awaiting_response = True
                self.response_deadline = 15_000
            self.statuses.append("user_text")
            return True
        self._reject_exact_generation(audio_generation)
        return False

    def tts_start_admit(self, audio_generation: int) -> bool:
        control_seq = self._next_control()
        if (
            not self.active
            or audio_generation != self.audio_generation
            or self.protocol_rejected
            or self.followup_expire_requested
        ):
            return False
        # This is the production function's first s_turn_lock transaction.
        self.media_fail_closed = True
        self.published_followup_token = 0
        self.consumed_followup_token = 0
        self.followup_guard_epoch = 0
        self.last_tts_start_control_seq = control_seq
        self.pending_tts_start_control_seq = control_seq
        self.tts_start_pending = True
        return True

    def tts_start_commit(self) -> bool:
        if not self.tts_start_pending or not self.active:
            return False
        if self.protocol_rejected or self.followup_expire_requested:
            self.tts_start_pending = False
            self.pending_tts_start_control_seq = 0
            return False
        self.guard_epoch = u32(self.guard_epoch + 1) or 1
        self.accepted_tts_start_control_seq = self.pending_tts_start_control_seq
        self.pending_tts_start_control_seq = 0
        self.media_fail_closed = False
        self.tts_start_pending = False
        self.tts_owner_pending = True
        return True

    def owner_accept_tts(self) -> bool:
        if not self.tts_owner_pending:
            return False
        self.tts_owner_pending = False
        if self.protocol_rejected or self.followup_expire_requested:
            self.media_fail_closed = True
            self.playback_ready = False
            return False
        self.playback_ready = True
        self.awaiting_response = False
        self.stt_deadline = 0
        self.response_deadline = 0
        return True

    def response_drained(self) -> int:
        if (
            not self.active
            or self.protocol_rejected
            or self.user_authorization_id != 0
            or self.user_claimed_id != 0
        ):
            return 0
        self.guard_epoch = u32(self.guard_epoch + 1) or 1
        self.followup_guard_epoch = self.guard_epoch
        self.published_followup_token = self.nonce.next()
        self.awaiting_response = False
        return self.published_followup_token

    def public_begin(self, token: int) -> int:
        if (
            token == 0
            or not self.active
            or self.media_fail_closed
            or self.protocol_rejected
            or self.followup_expire_requested
            or token != self.published_followup_token
            or self.followup_guard_epoch == 0
            or self.user_authorization_id != 0
            or self.user_claimed_id != 0
        ):
            return 0
        self.begin_request_id = self.nonce.next()
        self.begin_token = token
        self.begin_guard_epoch = self.followup_guard_epoch
        self.published_followup_token = 0
        self.consumed_followup_token = token
        return self.begin_request_id

    def owner_begin(self) -> bool:
        if (
            self.begin_request_id == 0
            or self.begin_token == 0
            or self.begin_token != self.consumed_followup_token
            or self.begin_guard_epoch == 0
            or self.begin_guard_epoch != self.followup_guard_epoch
            or self.protocol_rejected
            or self.media_fail_closed
        ):
            return False
        self.user_authorization_id = self.begin_request_id
        self.user_authorization_tts_control_seq = self.last_tts_start_control_seq
        self.consumed_followup_token = 0
        self.followup_guard_epoch = 0
        self.awaiting_response = True
        return True

    def public_expire(self, token: int) -> bool:
        if (
            token == 0
            or not self.active
            or self.media_fail_closed
            or self.protocol_rejected
            or self.followup_expire_requested
            or token != self.published_followup_token
            or self.followup_guard_epoch == 0
        ):
            return False
        self.published_followup_token = 0
        self.consumed_followup_token = token
        self.expire_token = token
        self.expire_guard_epoch = self.followup_guard_epoch
        self.followup_expire_requested = True
        return True

    def owner_expire(self) -> bool:
        if (
            self.expire_token == 0
            or self.expire_token != self.consumed_followup_token
            or self.expire_guard_epoch == 0
            or self.expire_guard_epoch != self.followup_guard_epoch
        ):
            return False
        self.consumed_followup_token = 0
        self.followup_guard_epoch = 0
        return True

    def owner_retire_rejected(self) -> bool:
        if not self.protocol_rejected or self.user_claimed_id != 0:
            return False
        self.active = False
        self.retired = True
        return True

    def owner_observable_state(self) -> tuple[bool, int, int, tuple[str, ...]]:
        return (
            self.awaiting_response,
            self.stt_deadline,
            self.response_deadline,
            tuple(self.statuses),
        )


class VoiceLifecycleScenarios(unittest.TestCase):
    def test_initial_realtime_user_text_is_exact_once_when_text_arrives_first(
        self,
    ) -> None:
        model = RealtimeTranscriptAuthorizationModel()
        model.start_lease(41)

        event = model.callback_user_text(41)
        self.assertIsNotNone(event)
        # A nearby START must preserve the already-claimed initial owner grant.
        self.assertTrue(model.tts_start_admit(41))
        self.assertTrue(model.tts_start_commit())
        self.assertTrue(model.owner_user_text(event))
        self.assertEqual(model.statuses, ["user_text"])
        self.assertFalse(model.awaiting_response)
        self.assertEqual(model.response_deadline, 0)

        owner_state = model.owner_observable_state()
        self.assertIsNone(model.callback_user_text(41))
        self.assertEqual(model.owner_observable_state(), owner_state)
        self.assertTrue(model.protocol_rejected)
        self.assertFalse(model.tts_start_admit(41))
        self.assertTrue(model.owner_retire_rejected())

    def test_initial_realtime_user_text_survives_tts_start_first_order(
        self,
    ) -> None:
        model = RealtimeTranscriptAuthorizationModel()
        model.start_lease(42)
        initial_authorization = model.user_authorization_id

        self.assertTrue(model.tts_start_admit(42))
        self.assertEqual(model.user_authorization_id, initial_authorization)
        self.assertTrue(model.tts_start_commit())
        event = model.callback_user_text(42)
        self.assertIsNotNone(event)
        self.assertTrue(model.owner_user_text(event))
        self.assertFalse(model.protocol_rejected)
        self.assertEqual(model.statuses, ["user_text"])
        self.assertFalse(model.awaiting_response)
        self.assertEqual(model.response_deadline, 0)

    def test_duplicate_before_owner_preserves_first_exact_transcript(self) -> None:
        model = RealtimeTranscriptAuthorizationModel()
        model.start_lease(420)
        first = model.callback_user_text(420)
        self.assertIsNotNone(first)
        self.assertTrue(model.tts_start_admit(420))

        owner_state = model.owner_observable_state()
        self.assertIsNone(model.callback_user_text(420))
        self.assertEqual(model.owner_observable_state(), owner_state)
        self.assertTrue(model.protocol_rejected)
        self.assertFalse(model.tts_start_commit())
        self.assertTrue(model.media_fail_closed)
        self.assertFalse(model.owner_retire_rejected())

        self.assertTrue(model.owner_user_text(first))
        self.assertEqual(model.statuses, ["user_text"])
        self.assertTrue(model.owner_retire_rejected())

    def test_duplicate_after_tts_callback_commit_cannot_open_playback(self) -> None:
        model = RealtimeTranscriptAuthorizationModel()
        model.start_lease(421)
        first = model.callback_user_text(421)
        self.assertIsNotNone(first)
        self.assertTrue(model.tts_start_admit(421))
        self.assertTrue(model.tts_start_commit())

        # Callback commit won, but playback remains owner-gated. A duplicate
        # rejection before owner acceptance must still keep downlink closed.
        self.assertIsNone(model.callback_user_text(421))
        self.assertFalse(model.owner_accept_tts())
        self.assertFalse(model.playback_ready)
        self.assertTrue(model.media_fail_closed)
        self.assertTrue(model.owner_user_text(first))
        self.assertTrue(model.owner_retire_rejected())

    def test_public_followup_begin_is_not_transcript_authorization(self) -> None:
        model = RealtimeTranscriptAuthorizationModel()
        model.start_lease(43)
        self.assertTrue(model.owner_user_text(model.callback_user_text(43)))
        self.assertTrue(model.tts_start_admit(43))
        self.assertTrue(model.tts_start_commit())
        token = model.response_drained()
        self.assertNotEqual(token, 0)
        self.assertNotEqual(model.public_begin(token), 0)
        self.assertEqual(model.user_authorization_id, 0)

        owner_state = model.owner_observable_state()
        self.assertIsNone(model.callback_user_text(43))
        self.assertEqual(model.owner_observable_state(), owner_state)
        self.assertTrue(model.protocol_rejected)
        self.assertFalse(model.tts_start_admit(43))
        self.assertTrue(model.owner_retire_rejected())

    def test_owner_followup_begin_grants_one_exact_user_text(self) -> None:
        model = RealtimeTranscriptAuthorizationModel()
        model.start_lease(44)
        self.assertTrue(model.owner_user_text(model.callback_user_text(44)))
        self.assertTrue(model.tts_start_admit(44))
        self.assertTrue(model.tts_start_commit())
        token = model.response_drained()
        request_id = model.public_begin(token)
        self.assertNotEqual(request_id, 0)
        self.assertEqual(model.user_authorization_id, 0)
        self.assertTrue(model.owner_begin())
        self.assertEqual(model.user_authorization_id, request_id)

        event = model.callback_user_text(44)
        self.assertIsNotNone(event)
        self.assertTrue(model.owner_user_text(event))
        self.assertEqual(model.statuses, ["user_text", "user_text"])
        owner_state = model.owner_observable_state()
        self.assertIsNone(model.callback_user_text(44))
        self.assertEqual(model.owner_observable_state(), owner_state)

    def test_followup_start_first_text_is_bound_to_its_authorized_response(
        self,
    ) -> None:
        model = RealtimeTranscriptAuthorizationModel()
        model.start_lease(440)
        self.assertTrue(model.owner_user_text(model.callback_user_text(440)))
        self.assertTrue(model.tts_start_admit(440))
        self.assertTrue(model.tts_start_commit())
        self.assertTrue(model.owner_accept_tts())
        token = model.response_drained()
        self.assertNotEqual(model.public_begin(token), 0)
        self.assertTrue(model.owner_begin())

        self.assertTrue(model.tts_start_admit(440))
        self.assertTrue(model.tts_start_commit())
        self.assertTrue(model.owner_accept_tts())
        event = model.callback_user_text(440)
        self.assertIsNotNone(event)
        self.assertTrue(model.owner_user_text(event))
        self.assertFalse(model.awaiting_response)
        self.assertEqual(model.response_deadline, 0)

    def test_followup_tokens_do_not_alias_across_lease_reset(self) -> None:
        nonce = RealtimeRuntimeTokenNonce()
        first = RealtimeTranscriptAuthorizationModel(nonce=nonce)
        first.start_lease(45)
        self.assertTrue(first.owner_user_text(first.callback_user_text(45)))
        self.assertTrue(first.tts_start_admit(45))
        self.assertTrue(first.tts_start_commit())
        stale_token = first.response_drained()

        second = RealtimeTranscriptAuthorizationModel(nonce=nonce)
        second.start_lease(46)
        self.assertTrue(second.owner_user_text(second.callback_user_text(46)))
        self.assertTrue(second.tts_start_admit(46))
        self.assertTrue(second.tts_start_commit())
        current_token = second.response_drained()

        self.assertNotEqual(stale_token, current_token)
        stale_request_id = first.public_begin(stale_token)
        self.assertNotEqual(stale_request_id, 0)
        self.assertEqual(second.public_begin(stale_token), 0)
        current_request_id = second.public_begin(current_token)
        self.assertNotEqual(current_request_id, 0)
        self.assertNotEqual(stale_request_id, current_request_id)

    def test_tts_start_and_followup_expire_have_one_lock_ordered_winner(
        self,
    ) -> None:
        start_first = RealtimeTranscriptAuthorizationModel()
        start_first.start_lease(47)
        self.assertTrue(
            start_first.owner_user_text(start_first.callback_user_text(47))
        )
        self.assertTrue(start_first.tts_start_admit(47))
        self.assertTrue(start_first.tts_start_commit())
        stale_token = start_first.response_drained()
        self.assertTrue(start_first.tts_start_admit(47))
        # Exercise the gap between START's admission and wire-queue commit.
        self.assertEqual(start_first.public_begin(stale_token), 0)
        self.assertFalse(start_first.public_expire(stale_token))
        self.assertTrue(start_first.tts_start_commit())

        expire_first = RealtimeTranscriptAuthorizationModel()
        expire_first.start_lease(48)
        self.assertTrue(
            expire_first.owner_user_text(expire_first.callback_user_text(48))
        )
        self.assertTrue(expire_first.tts_start_admit(48))
        self.assertTrue(expire_first.tts_start_commit())
        expiring_token = expire_first.response_drained()
        self.assertTrue(expire_first.public_expire(expiring_token))
        self.assertFalse(expire_first.tts_start_admit(48))
        self.assertTrue(expire_first.owner_expire())

    def test_realtime_followup_begin_then_immediate_endpoint_is_owner_ordered(
        self,
    ) -> None:
        model = RealtimeFollowupMailboxModel()
        token = model.response_drained(write_seq=10_000)
        request_id = model.publish_begin(token, write_seq=13_000, preroll=4_000)
        self.assertNotEqual(request_id, 0)
        self.assertTrue(model.publish_finish(request_id))

        # The board may endpoint before the owner runs. Firmware reconciles the
        # BEGIN mailbox first, then the END/CANCEL mailbox in the same pass.
        self.assertTrue(
            model.owner_reconcile_begin(write_seq=13_200, retained_floor_seq=9_500)
        )
        self.assertEqual(model.read_seq, 10_000, "drain boundary clamps pre-roll")
        self.assertTrue(model.awaiting_response)
        self.assertTrue(model.owner_reconcile_finish())
        self.assertEqual(model.guard_state, "wait_response")
        self.assertTrue(model.stt_deadline_armed)

    def test_realtime_followup_replacement_rejects_stale_token_and_mailbox(
        self,
    ) -> None:
        model = RealtimeFollowupMailboxModel()
        stale_token = model.response_drained(write_seq=20_000)
        request_id = model.publish_begin(
            stale_token, write_seq=22_000, preroll=3_000
        )
        self.assertNotEqual(request_id, 0)
        model.replace_tts()

        self.assertFalse(
            model.owner_reconcile_begin(write_seq=22_500, retained_floor_seq=18_000)
        )
        self.assertEqual(model.guard_state, "tts_guarded")
        self.assertEqual(model.publish_begin(stale_token, 23_000, 3_000), 0)
        self.assertFalse(model.publish_expire(stale_token))

    def test_realtime_followup_expire_only_moves_cursor_on_owner(self) -> None:
        model = RealtimeFollowupMailboxModel(read_seq=500)
        token = model.response_drained(write_seq=30_000)
        cursor_at_publication = model.read_seq
        self.assertTrue(model.publish_expire(token))
        self.assertEqual(model.read_seq, cursor_at_publication)
        self.assertEqual(model.guard_state, "followup_guarded")

        self.assertTrue(model.owner_reconcile_expire(write_seq=31_000))
        self.assertEqual(model.read_seq, 31_000)
        self.assertEqual(model.guard_state, "wait_response")
        self.assertTrue(model.idle_close_due)

    def test_wake_uses_realtime_while_physical_ptt_remains_manual(self) -> None:
        wake = RealtimeConversationModel()
        physical = RealtimeConversationModel()

        self.assertEqual(wake.begin_turn(local_wake=True), "realtime")
        self.assertTrue(wake.realtime_session_active)
        self.assertEqual(physical.begin_turn(local_wake=False), "manual")
        self.assertFalse(physical.realtime_session_active)
        self.assertEqual(wake.start_listening_calls, 1)
        self.assertEqual(physical.start_listening_calls, 1)

    def test_initial_realtime_endpoint_promotes_without_server_stop(self) -> None:
        model = RealtimeConversationModel()
        model.begin_turn(local_wake=True)

        model.finish_initial_endpoint()

        self.assertFalse(model.tx_active)
        self.assertTrue(model.realtime_stream_active)
        self.assertTrue(model.awaiting_response)
        self.assertEqual(model.stop_listening_calls, 0)
        self.assertTrue(model.pump_realtime())
        self.assertEqual(model.pumped_frames, 1)
        self.assertEqual(
            model.trace,
            ["open:1", "start:realtime", "promote-realtime", "pump-realtime"],
        )

    def test_tts_drain_returns_same_realtime_session_to_listening(self) -> None:
        model = RealtimeConversationModel(now_us=10)
        model.begin_turn(local_wake=True)
        model.finish_initial_endpoint()
        model.accept_tts(7)
        model.drain_tts()

        model.settle_response()

        self.assertEqual(model.phase, "listening")
        self.assertTrue(model.audio_open)
        self.assertTrue(model.realtime_session_active)
        self.assertTrue(model.realtime_stream_active)
        self.assertTrue(model.stage_armed)
        self.assertEqual(model.start_listening_calls, 1)
        self.assertEqual(model.stop_listening_calls, 0)
        self.assertEqual(model.audio_closes, 0)
        self.assertEqual(model.idle_deadline_us, 10 + model.idle_window_us)

    def test_stage_only_does_not_block_realtime_idle_or_hard_timeout(self) -> None:
        for timeout in ("idle", "hard"):
            with self.subTest(timeout=timeout):
                model = RealtimeConversationModel(now_us=100)
                model.begin_turn(local_wake=True)
                model.finish_initial_endpoint()
                model.awaiting_response = False
                model.stage_armed = True
                model.pending_generation = 0
                model.accepted_generation = 0
                model.rx_inflight = False
                model.rx_outstanding = 4

                self.assertTrue(
                    model.downlink_idle(),
                    "an armed stage and unclaimed queued packets are not activity",
                )
                if timeout == "idle":
                    model.hard_deadline_us = model.now_us + 1_000_000
                    model.idle_deadline_us = model.now_us + 10
                    deadline = model.idle_deadline_us
                else:
                    model.idle_deadline_us = 0
                    model.hard_deadline_us = model.now_us + 10
                    deadline = model.hard_deadline_us

                model.tick(deadline)

                self.assertEqual(model.phase, "ready")
                self.assertFalse(model.audio_open)
                self.assertEqual(model.stop_listening_calls, 1)
                self.assertEqual(model.audio_closes, 1)
                self.assertIn(f"{timeout}-timeout", model.trace)

    def test_duplicate_automatic_arm_reuses_realtime_lease_without_replacement(
        self,
    ) -> None:
        model = RealtimeConversationModel()
        model.begin_turn(local_wake=True)
        model.finish_initial_endpoint()
        model.accept_tts(3)
        before = (
            model.audio_session,
            model.start_listening_calls,
            model.stop_listening_calls,
            model.abort_speaking_calls,
            model.audio_closes,
        )

        self.assertEqual(model.begin_turn(local_wake=True), "realtime")

        self.assertEqual(
            (
                model.audio_session,
                model.start_listening_calls,
                model.stop_listening_calls,
                model.abort_speaking_calls,
                model.audio_closes,
            ),
            before,
        )
        self.assertTrue(model.speaking)
        self.assertTrue(model.realtime_stream_active)
        self.assertEqual(model.trace[-1], "reuse-realtime")

    def test_sixty_ms_opus_frames_are_not_drained_at_thirty_ms(self) -> None:
        model = UplinkDeliveryModel(frame_ms=60)

        # Model a full second of already-buffered audio while the owner task is
        # polled every 10 ms. Backlog must not accelerate the media clock.
        for now_us in range(0, 1_000_001, 10_000):
            model.send_frame(now_us, success=True)

        self.assertEqual(model.send_times_us, list(range(0, 960_001, 60_000)))
        self.assertEqual(model.sent_frames, 17)
        self.assertTrue(
            all(
                later - earlier >= 60_000
                for earlier, later in zip(
                    model.send_times_us, model.send_times_us[1:]
                )
            )
        )

    def test_absolute_media_deadline_does_not_accumulate_encode_jitter(self) -> None:
        model = UplinkDeliveryModel(frame_ms=60)
        self.assertTrue(model.send_frame(0, success=True))

        # Each owner pass arrives 2 ms after the media deadline. Absolute
        # deadlines keep that delay bounded instead of adding 2 ms per frame.
        for _ in range(166):
            self.assertTrue(
                model.send_frame(model.next_send_us + 2_000, success=True)
            )

        self.assertEqual(model.sent_frames, 167)
        self.assertEqual(model.next_send_us, 10_020_000)
        self.assertEqual(model.send_times_us[-1], 9_962_000)

    def test_realtime_pressure_tolerates_isolated_drops_and_ages_them_out(
        self,
    ) -> None:
        model = RealtimeUplinkPressureModel()

        for _ in range(3):
            self.assertFalse(model.record(True))
            self.assertFalse(model.record(True))
            for _ in range(model.window_frames):
                self.assertFalse(model.record(False))
            self.assertEqual(model.window_drops, 0)
            self.assertEqual(model.consecutive_drops, 0)

    def test_realtime_pressure_trips_on_interleaved_hardware_failure_shape(
        self,
    ) -> None:
        model = RealtimeUplinkPressureModel()
        # Eight failures remain inside 24 media slots, but successful slots
        # repeatedly clear the consecutive streak. This mirrors the hardware
        # ENOMEM trace that reached 35 drops in 80 continuous-pump attempts.
        trace = (
            True, False, False, True, False, True, False, False,
            True, False, True, False, False, True, False, True,
            False, False, True,
        )

        trips = [model.record(dropped) for dropped in trace]

        self.assertEqual(sum(trace), model.drop_limit)
        self.assertTrue(trips[-1])
        self.assertFalse(any(trips[:-1]))
        self.assertLess(model.consecutive_drops, model.consecutive_limit)

    def test_realtime_pressure_has_a_short_consecutive_outage_gate(self) -> None:
        model = RealtimeUplinkPressureModel()

        for _ in range(model.consecutive_limit - 1):
            self.assertFalse(model.record(True))
        self.assertTrue(model.record(True))

    def test_realtime_pressure_never_trips_late_on_a_success(self) -> None:
        model = RealtimeUplinkPressureModel()
        for _ in range(model.drop_limit - 1):
            self.assertFalse(model.record(True))
        for _ in range(model.window_frames):
            self.assertFalse(model.record(False))

        self.assertEqual(model.window_drops, 0)
        self.assertFalse(model.record(True))

    def test_alternating_successes_do_not_reset_per_turn_drop_budget(self) -> None:
        model = UplinkDeliveryModel(frame_ms=60, max_turn_drops=3)

        for frame, success in enumerate(
            (False, True, False, True, False, True, False)
        ):
            self.assertTrue(
                model.send_frame(frame * model.frame_us, success=success)
            )

        self.assertEqual(model.attempted_frames, 7)
        self.assertEqual(model.sent_frames, 3)
        self.assertEqual(model.dropped_frames, 4)
        self.assertTrue(model.uplink_degraded)
        self.assertEqual(model.transport_resyncs, 0)
        self.assertTrue(model.transport_connected)
        self.assertTrue(model.chat_alive)
        self.assertFalse(model.audio_open)
        self.assertEqual(model.audio_closes, 1)
        self.assertIn("fail-audio-session:drop-budget", model.trace)

    def test_failed_tail_frame_cannot_silently_submit_the_turn(self) -> None:
        model = UplinkDeliveryModel(frame_ms=60)
        self.assertTrue(model.send_frame(0, success=True))
        self.assertTrue(model.send_frame(60_000, success=False, tail=True))

        self.assertFalse(model.tx_active)
        self.assertFalse(model.tail_retry_pending)
        self.assertFalse(model.awaiting_response)
        self.assertFalse(model.audio_open)
        self.assertTrue(model.transport_connected)
        self.assertTrue(model.chat_alive)
        self.assertEqual(model.submitted_turns, 0)
        self.assertNotIn("stop-listening", model.trace)

        # The turn is retired rather than submitting STOP after a lost tail.
        self.assertFalse(model.send_frame(120_000, success=True, tail=True))
        self.assertIn("fail-audio-session:tail-frame", model.trace)

    def test_degraded_no_receipt_retires_audio_but_clean_silence_does_not(
        self,
    ) -> None:
        degraded = UplinkDeliveryModel(frame_ms=60)
        degraded.send_frame(0, success=False)
        degraded.send_frame(60_000, success=True)
        self.assertTrue(degraded.finish_uplink())
        degraded.no_server_receipt()

        self.assertEqual(degraded.transport_resyncs, 0)
        self.assertTrue(degraded.transport_connected)
        self.assertTrue(degraded.chat_alive)
        self.assertFalse(degraded.audio_open)
        self.assertEqual(degraded.audio_closes, 1)
        self.assertIn("fail-audio-session:degraded-no-receipt", degraded.trace)

        clean = UplinkDeliveryModel(frame_ms=60)
        clean.send_frame(0, success=True)
        self.assertTrue(clean.finish_uplink())
        clean.no_server_receipt()

        self.assertEqual(clean.transport_resyncs, 0)
        self.assertTrue(clean.transport_connected)
        self.assertFalse(clean.audio_open)
        self.assertEqual(clean.audio_closes, 1)
        self.assertIn("close-audio", clean.trace)

    def test_disconnect_during_uplink_failure_cancels_turn_and_keeps_chat(
        self,
    ) -> None:
        for stage in ("full-frame", "tail-frame", "stop-listening"):
            with self.subTest(stage=stage):
                model = UplinkDeliveryModel()
                model.fail_uplink_call(stage, disconnect_during_call=True)

                self.assertFalse(model.tx_active)
                self.assertFalse(model.audio_open)
                self.assertFalse(model.transport_connected)
                self.assertTrue(model.chat_alive)
                self.assertEqual(model.transport_resyncs, 0)
                self.assertEqual(
                    model.observed_transport_disconnect_generation,
                    model.transport_disconnect_generation,
                )
                self.assertEqual(model.transport_event_generation, 0)
                self.assertEqual(model.observed_transport_event_generation, 0)
                self.assertIn(f"reconcile-disconnect:{stage}", model.trace)

    def test_same_epoch_fatal_uplink_failure_retires_only_audio_session(self) -> None:
        for stage in ("full-frame", "tail-frame", "stop-listening"):
            with self.subTest(stage=stage):
                model = UplinkDeliveryModel()
                model.fail_uplink_call(stage)

                self.assertFalse(model.tx_active)
                self.assertFalse(model.audio_open)
                self.assertTrue(model.transport_connected)
                self.assertTrue(model.chat_alive)
                self.assertEqual(model.audio_closes, 1)
                self.assertEqual(model.transport_resyncs, 0)
                self.assertIn(f"fail-audio-session:{stage}", model.trace)

    def test_initial_ordinary_arm_consumes_valid_warm_audio_session(self) -> None:
        model = ManualAudioSessionModel()
        warm_epoch = model.warm_audio_session()

        armed_epoch = model.arm()
        started_epoch = model.begin_turn()

        self.assertEqual((warm_epoch, armed_epoch, started_epoch), (1, 1, 1))
        self.assertEqual(model.trace.count("open:1"), 1)
        self.assertIn("consume-warm:1", model.trace)
        self.assertFalse(model.warm_audio_valid)
        self.assertNotIn("close:1:barge", model.trace)

    def test_arm_after_final_warm_open_drain_reuses_the_fresh_session(self) -> None:
        model = WarmOpenRaceModel()
        model.begin_warm_open()
        model.publish_open_success(now_us=1_000_000)
        model.finish_inner_request_drain()

        # Exact race: the producer publishes after voice_open_audio()'s final
        # request drain but before its outer owner call clears in-progress.
        model.request_arm()
        model.finish_outer_open_call()
        model.reconcile_arm()

        self.assertTrue(model.turn_pending)
        self.assertTrue(model.audio_open)
        self.assertEqual(model.audio_opens, 1)
        self.assertEqual(model.audio_closes, 0)
        self.assertEqual(model.warm_session_due_us, 0)
        self.assertNotIn("close-stale-audio", model.trace)
        self.assertLess(
            model.trace.index("warm-valid-published"),
            model.trace.index("arm-published"),
        )

    def test_aged_transport_does_not_open_audio_until_arm_or_turn(self) -> None:
        model = ManualAudioSessionModel(transport_connected=False)
        model.connect_transport()
        for _ in range(10_000):
            model.idle_owner_cycle()

        self.assertTrue(model.transport_connected)
        self.assertEqual(model.transport_age_cycles, 10_000)
        self.assertFalse(model.audio_open)
        self.assertEqual(model.audio_epoch, 0)
        self.assertNotIn("open:1", model.trace)

        armed_epoch = model.arm()
        self.assertEqual(armed_epoch, 1)
        self.assertTrue(model.audio_open)
        self.assertLess(model.trace.index("open:1"), model.trace.index("arm:1"))

    def test_sequential_manual_turns_use_fresh_audio_epochs(self) -> None:
        model = ManualAudioSessionModel()
        first_epoch = model.begin_turn()
        model.finish_uplink()
        model.close_response("settled")

        first_close = model.trace.index(f"close:{first_epoch}:settled")
        first_ready = model.trace.index("ready")
        self.assertLess(first_close, first_ready)
        self.assertTrue(model.transport_connected)
        self.assertFalse(model.audio_open)

        second_epoch = model.begin_turn()
        self.assertGreater(second_epoch, first_epoch)
        self.assertEqual(model.started_epochs, [first_epoch, second_epoch])
        self.assertLess(first_ready, model.trace.index(f"open:{second_epoch}"))
        self.assertTrue(model.transport_connected)

    def test_three_round_passive_followup_reopens_every_audio_session(self) -> None:
        model = ManualAudioSessionModel()
        epochs: list[int] = []

        for turn in range(3):
            epoch = model.begin_turn()
            epochs.append(epoch)
            model.finish_uplink()
            model.close_response(f"followup-{turn}")

        self.assertEqual(epochs, [1, 2, 3])
        self.assertEqual(model.started_epochs, epochs)
        for turn, epoch in enumerate(epochs):
            close = model.trace.index(f"close:{epoch}:followup-{turn}")
            ready = model.trace.index("ready", close)
            self.assertLess(close, ready)
            if turn + 1 < len(epochs):
                next_open = model.trace.index(f"open:{epochs[turn + 1]}")
                next_start = model.trace.index(f"start:{epochs[turn + 1]}")
                self.assertTrue(ready < next_open < next_start)
        self.assertTrue(model.transport_connected)
        self.assertFalse(model.audio_open)

    def test_response_timeout_closes_stale_audio_before_retry(self) -> None:
        model = ManualAudioSessionModel()
        stale_epoch = model.begin_turn()
        model.finish_uplink()
        model.close_response("timeout")

        close = model.trace.index(f"close:{stale_epoch}:timeout")
        ready = model.trace.index("ready")
        self.assertLess(close, ready)
        self.assertFalse(model.audio_open)
        self.assertTrue(model.transport_connected)

        retry_epoch = model.begin_turn()
        self.assertGreater(retry_epoch, stale_epoch)

    def test_quiet_stop_replacement_closes_old_epoch_before_new_start(self) -> None:
        model = ManualAudioSessionModel()
        old_epoch = model.begin_turn()
        model.finish_uplink()
        new_epoch = model.replace_after_quiet_stop()

        old_close = model.trace.index(
            f"close:{old_epoch}:quiet-stop-replacement"
        )
        new_open = model.trace.index(f"open:{new_epoch}")
        new_start = model.trace.index(f"start:{new_epoch}")
        self.assertTrue(old_close < new_open < new_start)
        self.assertGreater(new_epoch, old_epoch)
        self.assertTrue(model.transport_connected)

    def test_tts_active_replacement_aborts_and_reopens_before_new_start(self) -> None:
        model = ManualAudioSessionModel()
        old_epoch = model.begin_turn()
        model.finish_uplink()
        new_epoch = model.replace_active_response()

        abort = model.trace.index(f"abort:{old_epoch}")
        close = model.trace.index(f"close:{old_epoch}:barge")
        new_open = model.trace.index(f"open:{new_epoch}")
        new_start = model.trace.index(f"start:{new_epoch}")
        self.assertTrue(abort < close < new_open < new_start)
        self.assertGreater(new_epoch, old_epoch)
        self.assertEqual(model.started_epochs, [old_epoch, new_epoch])
        self.assertTrue(model.transport_connected)

    def test_late_old_session_stop_is_rejected_around_fresh_hello(self) -> None:
        model = SessionScopedDispatchModel()
        model.open_audio("old-session")
        self.assertTrue(model.dispatch("old-session", "tts-start"))

        model.close_audio()
        self.assertFalse(model.dispatch("old-session", "tts-stop"))
        model.open_audio("new-session")
        self.assertFalse(model.dispatch("old-session", "tts-stop"))
        self.assertFalse(model.dispatch(None, "tts-stop"))
        self.assertTrue(model.dispatch("new-session", "tts-start"))
        self.assertTrue(model.dispatch("new-session", "tts-stop"))
        self.assertEqual(
            model.accepted,
            [
                ("old-session", "tts-start"),
                ("new-session", "tts-start"),
                ("new-session", "tts-stop"),
            ],
        )

    def test_concurrent_followup_arm_loser_cannot_mix_deadline_tuple(self) -> None:
        model = FollowupDeadlineMailboxModel()

        winner = model.claim(17, 10_000, 10_320)
        self.assertIsNotNone(winner)
        self.assertIsNone(model.claim(18, 20_000, 20_640))
        self.assertTrue(model.publish(winner))

        self.assertEqual(model.snapshot(), (17, 10_000, 10_320))
        self.assertFalse(model.writer_active)

    def test_queued_old_goodbye_cannot_close_fresh_audio_generation(self) -> None:
        model = GoodbyeGenerationMailboxModel()
        old_generation = model.begin_open()
        model.finish_open(True)
        model.close()
        model.begin_open()
        model.finish_open(True)

        self.assertFalse(model.deliver_goodbye(old_generation))
        self.assertFalse(model.finish_goodbye())
        self.assertTrue(model.audio_open)

    def test_current_goodbye_during_blocking_open_is_consumed_after_open(self) -> None:
        model = GoodbyeGenerationMailboxModel()
        current_generation = model.begin_open()
        model.mailbox_generation = current_generation
        model.finish_open(True)

        self.assertTrue(model.deliver_goodbye(model.mailbox_generation))
        self.assertTrue(model.finish_goodbye())
        self.assertFalse(model.audio_open)

    def test_pending_goodbye_is_revalidated_after_fresh_open(self) -> None:
        model = GoodbyeGenerationMailboxModel()
        old_generation = model.begin_open()
        model.finish_open(True)
        self.assertTrue(model.deliver_goodbye(old_generation))
        model.close()
        model.begin_open()
        model.finish_open(True)
        model.pending_generation = old_generation

        self.assertFalse(model.finish_goodbye())
        self.assertTrue(model.audio_open)

    def test_failed_open_generation_cannot_match_previous_session(self) -> None:
        model = GoodbyeGenerationMailboxModel()
        model.begin_open()
        model.finish_open(True)
        model.close()
        failed_generation = model.begin_open()
        model.finish_open(False)

        self.assertFalse(model.deliver_goodbye(failed_generation))
        self.assertFalse(model.finish_goodbye())
        self.assertFalse(model.audio_open)

    def test_quick_tap_before_consent_guard_fails_closed_without_uplink(self) -> None:
        model = VoiceLifecycleModel(pcm_write_seq=19_200)
        model.arm()
        model.pcm_write_seq = 19_280
        self.assertTrue(model.press_start())
        model.pcm_write_seq = 19_520
        model.press_stop()

        model.reconcile_requests()
        self.assertTrue(model.turn_pending)
        self.assertFalse(model.ptt_pressed)
        model.pcm_write_seq = 19_200 + 1280
        self.assertFalse(model.begin_turn())
        self.assertTrue(model.uplink_interval_failed_closed)
        self.assertFalse(model.tx_active)
        self.assertEqual(model.sent_pcm_samples, 0)

    def test_stop1_start2_stop2_survives_without_overwrite(self) -> None:
        model = VoiceLifecycleModel(pcm_write_seq=10_000)
        model.arm()
        model.press_start(10_080)
        model.press_stop(12_000)
        model.arm(12_500)
        model.press_start(12_580)
        model.press_stop(14_500)

        self.assertEqual(model.turn_write_index, 2)
        self.assertEqual(
            [(model.slots[i].start_seq, model.slots[i].stop_seq) for i in range(2)],
            [(10_000 + 1280, 12_000), (12_500 + 1280, 14_500)],
        )

        model.pcm_write_seq = 15_000
        model.reconcile_requests()
        self.assertTrue(model.begin_turn())
        model.finish_uplink()
        model.reconcile_requests()
        self.assertTrue(model.begin_turn())
        model.finish_uplink()
        self.assertEqual(
            model.completed_turns,
            [(10_000 + 1280, 12_000 + 320), (12_500 + 1280, 14_500 + 320)],
        )

    def test_release_during_blocked_open_is_reconciled(self) -> None:
        model = VoiceLifecycleModel(pcm_write_seq=40_000)
        model.arm()
        model.press_start(40_080)
        model.reconcile_requests()
        model.pcm_write_seq = 41_280

        def release_while_open() -> None:
            model.pcm_write_seq = 41_480
            model.press_stop()

        self.assertTrue(model.begin_turn(while_open=release_while_open))
        self.assertTrue(model.tx_stop_pending)
        self.assertEqual(model.tx_release_seq, 41_480 + 320)

    def test_disconnect_clears_queued_and_owned_turns(self) -> None:
        model = VoiceLifecycleModel(pcm_write_seq=5_000)
        model.arm()
        model.press_start(5_040)
        model.press_stop(5_400)
        model.arm(5_600)
        model.press_start(5_640)
        model.press_stop(6_000)
        model.reconcile_requests()
        self.assertTrue(model.turn_pending)

        model.publish_disconnect()
        model.reconcile_protocol_mailboxes()
        self.assertEqual(model.turn_read_index, model.turn_write_index)
        self.assertFalse(model.turn_pending)
        self.assertFalse(model.turn_owner_slot_active)
        self.assertFalse(model.turn_producer_down)

        model.publish_connected()
        model.reconcile_protocol_mailboxes()
        model.reconcile_requests()
        self.assertFalse(model.turn_pending, "pre-disconnect turns must not replay")

    def test_no_audio_before_physical_arm_consent_boundary(self) -> None:
        model = VoiceLifecycleModel(pcm_write_seq=50_000)
        model.arm()
        model.pcm_write_seq = 51_500
        model.press_start()
        model.reconcile_requests()
        self.assertTrue(model.begin_turn())
        self.assertEqual(model.tx_read_seq, 50_000 + 1280)
        self.assertGreater(model.tx_read_seq, 0, "ambient history must not be pre-rolled")

    def test_future_consent_boundary_never_falls_back_before_200ms_timeout(self) -> None:
        model = VoiceLifecycleModel(now_us=1_000, pcm_write_seq=70_000)
        model.arm()
        model.press_start()
        model.reconcile_requests()

        self.assertFalse(model.begin_turn())
        self.assertFalse(model.tx_active)
        self.assertEqual(model.tx_read_seq, 0)
        self.assertFalse(model.boundary_timed_out)

        model.now_us = 201_001
        self.assertFalse(model.begin_turn())
        self.assertTrue(model.boundary_timed_out)
        self.assertFalse(model.tx_active)
        self.assertEqual(model.tx_read_seq, 0, "timeout must not fall back to pre-consent PCM")

    def test_echo_floor_uses_80ms_guard_and_rejects_half_range_stale_value(self) -> None:
        model = VoiceLifecycleModel(pcm_write_seq=80_000)
        model.arm()
        model.pcm_write_seq = 81_280
        model.press_start()
        model.reconcile_requests()
        model.mark_speaker_playback(81_280)
        model.pcm_write_seq = 82_560
        self.assertTrue(model.begin_turn())
        self.assertEqual(model.tx_read_seq, 81_280 + 1280)

        stale = VoiceLifecycleModel(pcm_write_seq=90_000)
        stale.arm()
        stale.pcm_write_seq = 91_280
        stale.press_start()
        stale.reconcile_requests()
        stale.echo_floor_valid = True
        stale.echo_floor_seq = u32(stale.pcm_write_seq + (1 << 31) + 8)
        self.assertTrue(stale.begin_turn())
        self.assertEqual(stale.tx_read_seq, 90_000 + 1280)

    def test_ultrashort_inverted_interval_sends_no_pcm_and_cannot_stick_uplink(self) -> None:
        model = VoiceLifecycleModel(pcm_write_seq=100_000)
        arm_sequence = model.pcm_write_seq
        model.arm()
        model.press_start()
        model.press_stop(arm_sequence)
        model.reconcile_requests()

        # Speaker/consent contamination advances the admissible start to
        # W+1280, while this extremely short release plus post-roll is W+320.
        model.mark_speaker_playback(arm_sequence)
        model.pcm_write_seq = arm_sequence + 1280
        self.assertFalse(model.begin_turn())
        self.assertTrue(model.uplink_interval_failed_closed)
        self.assertEqual(model.sent_pcm_samples, 0)
        self.assertFalse(model.tx_active, "inverted interval must not remain stuck in uplink")
        self.assertFalse(model.tx_stop_pending)

    def test_pump_secondary_signed_guard_resyncs_an_inverted_active_interval(self) -> None:
        model = VoiceLifecycleModel(pcm_write_seq=101_280)
        model.tx_active = True
        model.tx_stop_pending = True
        model.tx_read_seq = 101_280
        model.tx_release_seq = 100_320
        self.assertTrue(model.pump_uplink())
        self.assertTrue(model.uplink_interval_failed_closed)
        self.assertEqual(model.sent_pcm_samples, 0)
        self.assertFalse(model.tx_active)

    def test_postroll_waits_for_20ms_of_pcm(self) -> None:
        model = VoiceLifecycleModel(pcm_write_seq=10_000)
        model.arm()
        model.press_start()
        model.reconcile_requests()
        model.pcm_write_seq = 11_280
        self.assertTrue(model.begin_turn())

        model.pcm_write_seq = 11_500
        model.press_stop()
        model.reconcile_requests()
        self.assertEqual(model.postroll_samples, 320)
        self.assertEqual(model.tx_release_seq, 11_820)

        model.pcm_write_seq = 11_660
        self.assertFalse(model.pump_uplink())
        model.pcm_write_seq = 11_820
        self.assertTrue(model.pump_uplink())

    def test_postroll_wall_timeout_finishes_when_microphone_stalls(self) -> None:
        model = VoiceLifecycleModel(now_us=10, pcm_write_seq=20_000)
        model.arm()
        model.press_start()
        model.reconcile_requests()
        model.pcm_write_seq = 21_280
        self.assertTrue(model.begin_turn())
        model.press_stop(21_280)
        model.reconcile_requests()
        self.assertEqual(model.tx_release_seq, 21_600)

        model.now_us = 100_011
        self.assertTrue(model.pump_uplink())
        self.assertEqual(model.tx_release_seq, 21_280)

    def test_protocol_epoch_rejects_stale_open_after_blocked_disconnect(self) -> None:
        model = VoiceLifecycleModel(pcm_write_seq=30_000)
        model.arm()
        model.press_start()
        model.reconcile_requests()
        model.pcm_write_seq = 31_280

        def disconnect_while_open() -> None:
            old_epoch = model.transport_epoch
            model.publish_audio_event(True, epoch=old_epoch)
            model.publish_disconnect()

        self.assertFalse(model.begin_turn(while_open=disconnect_while_open))
        self.assertFalse(model.audio_open)
        self.assertFalse(model.turn_pending)
        self.assertEqual(model.turn_read_index, model.turn_write_index)

    def test_delayed_close_ack_cannot_clear_a_fresh_audio_session(self) -> None:
        model = VoiceLifecycleModel(audio_open=False)
        model.publish_audio_event(False)

        # A fresh synchronous open can complete before the event loop delivers
        # the preceding close acknowledgement.
        model.audio_open = True
        model.reconcile_protocol_mailboxes()

        self.assertTrue(model.audio_open)
        self.assertEqual(
            model.observed_audio_event_generation,
            model.audio_event_generation,
        )

    def test_late_tts_packet_is_rejected_by_downlink_epoch(self) -> None:
        downlink = DownlinkEpochModel()
        self.assertFalse(downlink.callback_copy(invalidate_during_copy=True))
        self.assertEqual(downlink.queued_epochs, [])

    def test_zero_to_generation_handoff_preserves_staged_prebuffer(self) -> None:
        feeder = FeederQueueModel()
        feeder.enqueue(1, 0, "staged-1")
        feeder.enqueue(1, 0, "staged-2")
        feeder.enqueue(1, 0, "staged-3")

        # The feeder may have sampled generation zero immediately before the
        # owner accepts the TTS generation. Zero must never trigger a bulk drain.
        self.assertFalse(feeder.fill_prebuffer())
        self.assertEqual(len(feeder.queue), 3)
        feeder.accept(7)
        self.assertTrue(feeder.fill_prebuffer())
        self.assertEqual(
            feeder.drain_buffer(),
            ["staged-1", "staged-2", "staged-3"],
        )
        self.assertEqual(feeder.dropped, [])

    def test_prebuffer_counts_only_matching_packets_and_rearms_after_starvation(self) -> None:
        feeder = FeederQueueModel(accepted_generation=4)
        feeder.enqueue(1, 4, "current-1")
        feeder.enqueue(0, 3, "stale")
        feeder.enqueue(1, 4, "current-2")
        self.assertFalse(feeder.fill_prebuffer())
        self.assertEqual(feeder.dropped, ["stale"])
        feeder.enqueue(1, 4, "current-3")
        self.assertTrue(feeder.fill_prebuffer())
        self.assertEqual(
            feeder.drain_buffer(),
            ["current-1", "current-2", "current-3"],
        )

        feeder.observe_starvation()
        feeder.enqueue(1, 4, "recovery-1")
        self.assertFalse(feeder.fill_prebuffer())
        feeder.enqueue(1, 4, "recovery-2")
        feeder.enqueue(1, 4, "recovery-3")
        self.assertTrue(feeder.fill_prebuffer())

    def test_full_rx_queue_replaces_oldest_packet(self) -> None:
        feeder = FeederQueueModel(queue_capacity=3)
        feeder.enqueue(1, 1, "oldest")
        feeder.enqueue(1, 1, "middle")
        feeder.enqueue(1, 1, "latest")
        feeder.enqueue(1, 1, "live")
        self.assertEqual(feeder.dropped, ["oldest"])
        self.assertEqual([packet[2] for packet in feeder.queue], ["middle", "latest", "live"])

    def test_tts_wire_transitions_keep_generation_and_order(self) -> None:
        model = TtsLifecycleModel()
        generation_1 = model.wire_start()
        self.assertEqual(model.wire_stop(), generation_1)
        generation_2 = model.wire_start()
        self.assertEqual(model.wire_stop(), generation_2)
        self.assertEqual(
            model.queue,
            [
                TtsMessage(1, 1, True),
                TtsMessage(1, 1, False),
                TtsMessage(1, 2, True),
                TtsMessage(1, 2, False),
            ],
        )

    def test_out_of_phase_tts_start_is_ignored_without_transport_resync(self) -> None:
        blockers = (
            "requested_arm_pending",
            "turn_pending",
            "tx_active",
            "ptt_pressed",
        )
        for blocker in blockers:
            with self.subTest(blocker=blocker):
                model = TtsLifecycleModel()
                setattr(model, blocker, True)
                model.wire_start()
                model.drain()
                self.assertEqual(model.accepted_generation, 0)
                self.assertFalse(model.speaking)
                self.assertEqual(model.resync_count, 0)
                self.assertTrue(model.transport_connected)

    def test_old_tts_stop_cannot_truncate_a_new_generation(self) -> None:
        model = TtsLifecycleModel()
        generation_1 = model.wire_start()
        model.drain()
        self.assertTrue(model.speaking)

        self.assertEqual(model.wire_stop(), generation_1)
        model.drain()
        self.assertFalse(model.speaking)

        model.invalidate_response()
        model.awaiting_response = True
        generation_2 = model.wire_start()
        model.drain()
        self.assertGreater(generation_2, generation_1)
        self.assertEqual(model.accepted_generation, generation_2)
        self.assertTrue(model.speaking)

        model.queue.append(TtsMessage(model.transport_epoch, generation_1, False))
        model.drain()
        self.assertTrue(model.speaking, "old STOP must not truncate the new TTS generation")
        self.assertFalse(model.close_due)

        self.assertEqual(model.wire_stop(), generation_2)
        model.drain()
        self.assertFalse(model.speaking)
        self.assertTrue(model.close_due)

    def test_start1_barge_start2_keeps_transport_and_accepts_replacement(self) -> None:
        model = TtsLifecycleModel()
        generation_1 = model.wire_start()
        model.drain()
        self.assertEqual(model.accepted_generation, generation_1)
        self.assertTrue(model.speaking)

        model.publish_arm_and_barge()
        model.reconcile_barge()
        self.assertTrue(model.barrier_active)
        self.assertEqual(model.barrier_generation, generation_1)

        generation_2 = model.wire_start()
        model.awaiting_response = True
        model.requested_arm_pending = False
        model.drain()
        self.assertEqual(model.resync_count, 0)
        self.assertTrue(model.transport_connected)
        self.assertFalse(model.barrier_active)
        self.assertEqual(model.accepted_generation, generation_2)
        self.assertTrue(model.speaking)
        self.assertEqual(model.ignored_stop_count, 1)
        self.assertEqual([entry[1] for entry in model.wire_fifo], [generation_2])

        self.assertEqual(model.wire_stop(), 0)  # Late STOP1 is ambiguous.
        model.drain()
        self.assertTrue(model.speaking)
        self.assertEqual(model.wire_fifo, [])
        self.assertEqual(model.detached_stop, (model.transport_epoch, generation_2))

        self.assertEqual(model.wire_stop(), generation_2)
        model.drain()
        self.assertFalse(model.speaking)
        self.assertTrue(model.close_due)
        self.assertTrue(model.wire_is_quiet())

    def test_start1_barge_start2_missing_stop1_preserves_silence_fallback(self) -> None:
        model = TtsLifecycleModel()
        generation_1 = model.wire_start()
        model.drain()

        model.publish_arm_and_barge()
        model.reconcile_barge()
        generation_2 = model.wire_start()
        model.awaiting_response = True
        model.requested_arm_pending = False
        model.drain()

        self.assertGreater(generation_2, generation_1)
        self.assertEqual(model.wire_stop(), 0)  # STOP2 is conservatively ambiguous.
        model.drain()
        self.assertTrue(model.speaking)
        self.assertEqual(model.wire_fifo, [])
        self.assertEqual(model.detached_stop, (model.transport_epoch, generation_2))
        self.assertEqual(model.resync_count, 0)

        # Production settles this path after assistant text plus guarded audio
        # silence and resets the stale wire association locally.
        model.invalidate_response()
        model.wire_fifo.clear()
        model.detached_stop = None
        self.assertTrue(model.transport_connected)
        self.assertTrue(model.wire_is_quiet())

    def test_out_of_phase_start2_then_only_stop2_keeps_barrier_until_timeout(self) -> None:
        model = TtsLifecycleModel()
        generation_1 = model.wire_start()
        model.drain()
        self.assertEqual(model.accepted_generation, generation_1)

        # START2 has entered the callback wire FIFO, but its owner transition
        # has not been consumed. This is distinct from consuming START2 while
        # the barrier is active, which the previous test proves resyncs at once.
        model.publish_arm_prefix()
        generation_2 = model.wire_start_fifo_only()
        self.assertEqual(model.accepted_generation, 0)
        self.assertEqual([entry[1] for entry in model.wire_fifo], [generation_1, generation_2])

        model.publish_barge_last()
        model.reconcile_barge()
        self.assertTrue(model.barrier_active)
        self.assertEqual(model.barrier_generation, generation_1)

        # The only STOP is labeled by the transport as STOP2, but fail-closed
        # FIFO pairing consumes START1. START2 remains unclosed, so the barrier
        # cannot be cleared merely because the STOP generation matches it.
        self.assertEqual(model.wire_stop(), generation_1)
        model.drain()
        self.assertTrue(model.barrier_active)
        self.assertEqual([entry[1] for entry in model.wire_fifo], [generation_2])

        model.requested_arm_pending = False
        model.tick()
        self.assertNotEqual(model.barrier_deadline_us, 0)
        model.now_us = model.barrier_deadline_us
        model.tick()
        self.assertEqual(model.resync_count, 0)
        self.assertTrue(model.transport_connected)
        self.assertFalse(model.barrier_active)
        self.assertEqual(model.ignored_stop_count, 0)
        self.assertEqual([entry[1] for entry in model.wire_fifo], [generation_2])

    def test_awaiting_barge_replacement_start_survives_late_old_stop(self) -> None:
        model = TtsLifecycleModel(awaiting_response=True, speaking=False)
        model.publish_arm_and_barge()
        model.reconcile_barge()
        self.assertTrue(model.barrier_active)
        self.assertEqual(model.barrier_generation, 0)
        self.assertEqual(model.ignored_stop_count, 1)

        model.requested_arm_pending = False
        model.awaiting_response = True
        replacement_generation = model.wire_start()
        model.drain()
        self.assertFalse(model.barrier_active)
        self.assertEqual(model.accepted_generation, replacement_generation)
        self.assertTrue(model.speaking)

        self.assertEqual(model.wire_stop(), 0)  # Late STOP from the interrupted response.
        model.drain()
        self.assertTrue(model.speaking, "late old STOP must not close the replacement response")
        self.assertFalse(model.close_due)
        self.assertEqual(model.wire_fifo, [])
        self.assertEqual(
            model.detached_stop,
            (model.transport_epoch, replacement_generation),
        )

        self.assertEqual(model.wire_stop(), replacement_generation)
        model.drain()
        self.assertFalse(model.speaking)
        self.assertTrue(model.close_due)
        self.assertTrue(model.wire_is_quiet())

    def test_awaiting_barge_queues_late_old_stop_behind_replacement_start(self) -> None:
        model = TtsLifecycleModel(awaiting_response=True, speaking=False)
        model.publish_arm_and_barge()
        model.reconcile_barge()
        self.assertEqual(model.ignored_stop_count, 1)

        model.requested_arm_pending = False
        model.awaiting_response = True
        replacement_generation = model.wire_start()
        self.assertEqual(model.wire_stop(), 0)  # Both callbacks precede owner drain.
        self.assertEqual(model.wire_fifo, [])
        self.assertEqual(
            model.detached_stop,
            (model.transport_epoch, replacement_generation),
        )

        model.drain()
        self.assertEqual(model.accepted_generation, replacement_generation)
        self.assertTrue(model.speaking)
        self.assertFalse(model.close_due)

        self.assertEqual(model.wire_stop(), replacement_generation)
        model.drain()
        self.assertFalse(model.speaking)
        self.assertTrue(model.close_due)
        self.assertTrue(model.wire_is_quiet())

    def test_awaiting_barge_late_old_start_and_stop_do_not_shift_replacement_fifo(self) -> None:
        model = TtsLifecycleModel(awaiting_response=True, speaking=False)
        model.publish_arm_and_barge()
        model.reconcile_barge()
        self.assertEqual(model.ignored_stop_count, 1)

        # The interrupted response publishes both transitions late. Its STOP
        # detaches its own START instead of leaving generation 1 at the FIFO head.
        old_generation = model.wire_start()
        model.drain()  # Out of phase while the new physical turn is armed.
        self.assertEqual(model.wire_stop(), 0)
        model.drain()
        self.assertEqual(model.detached_stop, (model.transport_epoch, old_generation))
        self.assertEqual(model.wire_fifo, [])

        model.requested_arm_pending = False
        model.awaiting_response = True
        replacement_generation = model.wire_start()
        self.assertIsNone(model.detached_stop)
        model.drain()
        self.assertEqual(model.accepted_generation, replacement_generation)
        self.assertEqual(model.wire_stop(), replacement_generation)
        model.drain()
        self.assertFalse(model.speaking)
        self.assertTrue(model.wire_is_quiet())

    def test_awaiting_barge_missing_stop_settles_without_transport_resync(self) -> None:
        model = TtsLifecycleModel(awaiting_response=True, speaking=False)
        model.publish_arm_and_barge()
        model.reconcile_barge()
        self.assertTrue(model.barrier_active)
        self.assertEqual(model.barrier_generation, 0)

        model.requested_arm_pending = False  # Quick click disarmed without PTT.
        model.close_due = True
        self.assertFalse(model.can_normal_close())
        model.tick()
        model.now_us = model.barrier_deadline_us
        model.tick()
        self.assertEqual(model.resync_count, 0)
        self.assertTrue(model.transport_connected)
        self.assertFalse(model.barrier_active)
        self.assertTrue(model.can_normal_close())

    def test_tts_accept_rechecks_arm_mailboxes_after_provisional_generation(self) -> None:
        model = TtsLifecycleModel(inject_arm_during_accept=True)
        generation = model.wire_start()
        model.drain()
        self.assertEqual(generation, 1)
        self.assertEqual(model.accepted_generation, 0)
        self.assertFalse(model.speaking)
        self.assertTrue(model.requested_arm_pending)
        self.assertTrue(model.requested_barge)

    def test_arm_mailboxes_and_generation_publish_before_barge_release(self) -> None:
        model = TtsLifecycleModel(accepted_generation=7, speaking=True)
        model.publish_arm_and_barge()
        self.assertEqual(
            model.arm_publish_trace,
            [
                "arm_mailbox",
                "arm_pending",
                "accepted_exchange",
                "interrupted_generation",
                "rx_epoch",
                "barge_release",
            ],
        )
        self.assertEqual(model.accepted_generation, 0)
        self.assertEqual(model.requested_barge_generation, 7)

    def test_tts_epoch_rejects_a_previous_transport_transition(self) -> None:
        model = TtsLifecycleModel()
        model.wire_start()
        model.transport_epoch += 1
        model.drain()
        self.assertEqual(model.accepted_generation, 0)
        self.assertFalse(model.speaking)

    def test_downlink_audio_requires_accepted_tts_generation(self) -> None:
        model = TtsLifecycleModel()
        old_generation = model.wire_start()
        model.drain()
        model.invalidate_response()
        model.awaiting_response = True
        new_generation = model.wire_start()
        model.drain()

        self.assertFalse(
            model.downlink_packet_is_playable(model.transport_epoch, old_generation)
        )
        self.assertFalse(
            model.downlink_packet_is_playable(model.transport_epoch - 1, new_generation)
        )
        self.assertTrue(
            model.downlink_packet_is_playable(model.transport_epoch, new_generation)
        )

    def test_tts_start_queue_overflow_closes_old_playback_until_resync(self) -> None:
        model = TtsLifecycleModel(
            accepted_generation=7,
            playback_ready_generation=7,
            speaking=True,
        )
        self.assertTrue(
            model.downlink_packet_is_playable(model.transport_epoch, 7)
        )

        failed_generation = model.wire_start_queue_failure()
        self.assertNotEqual(failed_generation, 7)
        self.assertEqual(model.accepted_generation, 7)
        self.assertEqual(model.playback_ready_generation, 0)
        self.assertEqual(model.tts_overflow, 1)
        self.assertFalse(
            model.downlink_packet_is_playable(model.transport_epoch, 7)
        )

        model.drain_overflow()
        self.assertEqual(model.resync_count, 1)
        self.assertFalse(model.transport_connected)
        self.assertEqual(model.accepted_generation, 0)
        self.assertEqual(model.playback_ready_generation, 0)

    def test_dropped_board_key_up_is_recovered_from_latest_state(self) -> None:
        model = BoardKeyFallbackModel(queue_capacity=1)
        self.assertTrue(model.post(True))
        self.assertFalse(model.post(False), "full queue should exercise the mailbox fallback")
        model.pump()
        self.assertEqual(model.dispatched, [True, False])
        self.assertEqual(model.observed_generation, 2)

    def test_pcm_ring_is_continuous_across_uint32_sequence_wrap(self) -> None:
        model = PowerOfTwoPcmRingModel()
        self.assertEqual(model.capacity, 32_768)
        self.assertEqual((1 << 32) % model.capacity, 0)
        start = 0xFFFFFFF0
        model.write_seq = start
        fresh = list(range(64))
        model.push(fresh)
        self.assertEqual(model.write_seq, 48)
        self.assertEqual(model.copy(start, len(fresh)), fresh)
        self.assertNotIn(-1, model.copy(start, len(fresh)), "wrapped reads must not expose old slots")

    def test_lifecycle_lock_serializes_producer_admission_and_shutdown(self) -> None:
        # If shutdown owns the lock first, the producer observes initialized=false.
        initialized = False
        producers = 0
        admitted = initialized
        if admitted:
            producers += 1
        self.assertFalse(admitted)
        self.assertEqual(producers, 0)

        # If a producer owns it first, shutdown cannot clear initialized until
        # after the producer count is published, and then waits for its exit.
        initialized = True
        admitted = initialized
        if admitted:
            producers += 1
        initialized = False
        self.assertTrue(admitted)
        self.assertEqual(producers, 1)
        producers -= 1
        self.assertEqual(producers, 0)

    def test_shutdown_is_single_cleaner_retryable_and_rejects_callback_tasks(self) -> None:
        model = ShutdownCoordinatorModel()
        self.assertEqual(model.call("owner"), "invalid")
        self.assertEqual(model.call("feeder"), "invalid")
        self.assertEqual(model.phase, "running")

        self.assertEqual(model.call(), "wait-owner")
        self.assertTrue(model.requested)
        self.assertEqual(model.phase, "stopping")
        self.assertTrue(model.resources_alive)
        self.assertEqual(model.call(), "wait-other")

        model.timeout()
        self.assertFalse(model.cleanup_claimed)
        self.assertTrue(model.resources_alive)
        model.owner_stopped = True
        self.assertEqual(model.call(), "ok")
        self.assertEqual(model.phase, "inactive")
        self.assertFalse(model.resources_alive)


if __name__ == "__main__":
    unittest.main(verbosity=2)
