export const DEVICE_MODES = ['Idle', 'Focus', 'Break'];

// Device elapsed time is authoritative; reconnecting must not restart a timer.
export function snapshotFromFrame(frame, receivedAt = Date.now()) {
  if (!DEVICE_MODES.includes(frame.mode)) throw new Error('Unknown device mode');
  const number = (value, fallback = 0) => Number.isFinite(Number(value)) && Number(value) >= 0 ? Number(value) : fallback;
  return {
    mode: frame.mode,
    mode_started_at: new Date(receivedAt - number(frame.elapsed) * 1000).toISOString(),
    uptime_seconds: number(frame.uptime),
    focus_count: number(frame.focusCount),
    focus_seconds: number(frame.focusSeconds),
    break_seconds: number(frame.breakSeconds),
    focus_target_seconds: number(frame.focusTarget, 1500),
    break_target_seconds: number(frame.breakTarget, 300),
    last_seen_at: new Date(receivedAt).toISOString(),
    pending_mode: null,
    oled_ready: frame.oled === true,
  };
}

// A remote click is a request, never evidence that the hardware changed mode.
export function modeRequest(targetMode) {
  if (!DEVICE_MODES.includes(targetMode)) throw new Error('Unknown device mode');
  return { pending_mode: targetMode };
}
