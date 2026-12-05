import test from 'node:test';
import assert from 'node:assert/strict';
import { snapshotFromFrame, modeRequest } from '../src/lib/deviceSync.js';

test('reconnecting USB preserves elapsed focus time and OLED target', () => {
  const snapshot = snapshotFromFrame({ mode: 'Focus', elapsed: 120, uptime: 500,
    focusTarget: 1500, breakTarget: 300, focusCount: 2, oled: true }, 1_000_000);
  assert.equal(snapshot.mode_started_at, new Date(880_000).toISOString());
  assert.equal(snapshot.focus_target_seconds - 120, 1380);
  assert.equal(snapshot.focus_count, 2);
  assert.equal(snapshot.oled_ready, true);
});

test('requesting a transition never fabricates state, duration or session totals', () => {
  assert.deepEqual(modeRequest('Break'), { pending_mode: 'Break' });
  assert.throws(() => modeRequest('Reset'));
});

test('a completed session frame projects resulting device state', () => {
  const snapshot = snapshotFromFrame({ mode: 'Break', elapsed: 0, focusSeconds: 60,
    focusCount: 1, completed: { mode: 'Focus', duration: 60 } }, 120_000);
  assert.equal(snapshot.mode, 'Break');
  assert.equal(snapshot.focus_count, 1);
  assert.equal(snapshot.focus_seconds, 60);
  assert.equal(snapshot.mode_started_at, new Date(120_000).toISOString());
});

test('bad frames cannot create invalid dates or unknown modes', () => {
  assert.throws(() => snapshotFromFrame({ mode: 'bogus' }));
  assert.equal(snapshotFromFrame({ mode: 'Idle', elapsed: 'bad' }, 1000).mode_started_at,
    '1970-01-01T00:00:01.000Z');
});
