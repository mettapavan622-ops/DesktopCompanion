import React, { useCallback, useEffect, useMemo, useRef, useState } from 'react';
import {
  Activity,
  Clock,
  Coffee,
  Cpu,
  Download,
  Flame,
  Play,
  RefreshCw,
  Sparkles,
  Trash2,
  Usb,
  Wifi,
} from 'lucide-react';
import { DEVICE_ID, supabase } from './lib/supabase.js';
import {
  buildSessionsCsv,
  formatDuration,
  formatMmSs,
  formatRelativeTime,
  formatShortDuration,
  formatTimestamp,
} from './lib/format.js';

const MODE_META = {
  Idle: {
    color: '#ff7777',
    led: 'Red LED',
    hint: 'Ready when you are. Tap the desk sensor or click Start Focus.',
  },
  Focus: {
    color: '#7dea9c',
    led: 'Green LED',
    hint: 'Pomodoro focus active. Tap the sensor early or wait for the chime.',
  },
  Break: {
    color: '#f5cc69',
    led: 'Yellow LED',
    hint: 'Recharge break active. Tap the sensor to wrap up this cycle.',
  },
};

const NEXT_MODE = {
  Idle: 'Focus',
  Focus: 'Break',
  Break: 'Idle',
};

const DEFAULT_DEVICE = {
  id: DEVICE_ID,
  name: 'SmartDesk Focus Beacon',
  mode: 'Idle',
  mode_started_at: new Date().toISOString(),
  uptime_seconds: 0,
  focus_count: 0,
  focus_seconds: 0,
  break_seconds: 0,
  daily_goal_minutes: 120,
  focus_target_seconds: 1500,
  break_target_seconds: 300,
  pending_mode: null,
  wifi_ssid: null,
  local_ip: null,
  last_seen_at: null,
};

export default function App() {
  const [device, setDevice] = useState(DEFAULT_DEVICE);
  const [sessions, setSessions] = useState([]);
  const [nowMs, setNowMs] = useState(() => Date.now());
  const [realtimeStatus, setRealtimeStatus] = useState('CONNECTING');
  const [loading, setLoading] = useState(true);
  const [busy, setBusy] = useState(false);
  const [errorMsg, setErrorMsg] = useState('');
  const [filterMode, setFilterMode] = useState('All');
  const [goalDraft, setGoalDraft] = useState(120);
  const [focusMinDraft, setFocusMinDraft] = useState(25);
  const [breakMinDraft, setBreakMinDraft] = useState(5);
  const [localUrl, setLocalUrl] = useState('http://192.168.4.1');
  const [localLive, setLocalLive] = useState(null);
  const [usbConnected, setUsbConnected] = useState(false);
  const [usbStatus, setUsbStatus] = useState('');

  const autoAdvancedAtRef = useRef('');
  const serialPortRef = useRef(null);
  const serialWriterRef = useRef(null);
  const serialReaderRef = useRef(null);
  const pendingSerialSessionRef = useRef(null);
  const lastUsbSyncWriteRef = useRef(0);

  const loadInitialData = useCallback(async () => {
    setErrorMsg('');
    const [deviceRes, sessionsRes] = await Promise.all([
      supabase.from('devices').select('*').eq('id', DEVICE_ID).maybeSingle(),
      supabase
        .from('sessions')
        .select('*')
        .eq('device_id', DEVICE_ID)
        .order('ended_at', { ascending: false })
        .limit(100),
    ]);

    if (deviceRes.error) {
      setErrorMsg(`Supabase device read failed: ${deviceRes.error.message}`);
    } else if (deviceRes.data) {
      setDevice(deviceRes.data);
      setGoalDraft(deviceRes.data.daily_goal_minutes ?? 120);
      setFocusMinDraft(Math.max(1, Math.round((deviceRes.data.focus_target_seconds ?? 1500) / 60)));
      setBreakMinDraft(Math.max(1, Math.round((deviceRes.data.break_target_seconds ?? 300) / 60)));
    }

    if (sessionsRes.error) {
      setErrorMsg((prev) => prev || `Supabase sessions read failed: ${sessionsRes.error.message}`);
    } else if (sessionsRes.data) {
      setSessions(sessionsRes.data);
    }

    setLoading(false);
  }, []);

  const writeSerialCommand = useCallback(async (line) => {
    if (!serialWriterRef.current) return false;
    try {
      const encoded = new TextEncoder().encode(`${line}\n`);
      await serialWriterRef.current.write(encoded);
      return true;
    } catch {
      return false;
    }
  }, []);

  const handleSerialLine = useCallback(
    async (line) => {
      if (line.startsWith('@SESSION:')) {
        try {
          pendingSerialSessionRef.current = JSON.parse(line.slice(9));
        } catch {
          // Ignore malformed serial frame
        }
        return;
      }
      if (!line.startsWith('@SYNC:')) return;

      let payload;
      try {
        payload = JSON.parse(line.slice(6));
      } catch {
        return;
      }

      const completed = pendingSerialSessionRef.current;
      const modeChanged = payload.mode && payload.mode !== device.mode;
      const now = Date.now();
      if (!completed && !modeChanged && now - lastUsbSyncWriteRef.current < 10000) {
        return;
      }

      lastUsbSyncWriteRef.current = now;
      pendingSerialSessionRef.current = null;

      const { data, error } = await supabase.rpc('sync_device_state', {
        p_device_id: DEVICE_ID,
        p_mode: payload.mode || 'Idle',
        p_uptime_seconds: Number(payload.uptime || 0),
        p_focus_count: Number(payload.focusCount || 0),
        p_focus_seconds: Number(payload.focusSeconds || 0),
        p_break_seconds: Number(payload.breakSeconds || 0),
        p_wifi_ssid: payload.wifi ? 'Wi-Fi + USB' : 'USB Serial Bridge',
        p_local_ip: 'USB-COM',
        p_completed_mode: completed?.mode || null,
        p_completed_duration:
          typeof completed?.duration === 'number' ? completed.duration : null,
        p_completed_uptime_start:
          typeof completed?.start === 'number' ? completed.start : null,
        p_completed_uptime_end:
          typeof completed?.end === 'number' ? completed.end : null,
        p_source: 'usb-bridge',
        p_clear_pending: true,
      });

      if (!error && data) {
        setDevice(data);
        if (completed) loadInitialData();
      }
    },
    [device.mode, loadInitialData]
  );

  const handleSerialLineRef = useRef(handleSerialLine);
  useEffect(() => {
    handleSerialLineRef.current = handleSerialLine;
  }, [handleSerialLine]);

  const disconnectUsbSerial = useCallback(async () => {
    try {
      if (serialReaderRef.current) {
        await serialReaderRef.current.cancel();
        serialReaderRef.current.releaseLock();
        serialReaderRef.current = null;
      }
      if (serialWriterRef.current) {
        serialWriterRef.current.releaseLock();
        serialWriterRef.current = null;
      }
      if (serialPortRef.current) {
        await serialPortRef.current.close();
        serialPortRef.current = null;
      }
    } catch {
      // Ignore close errors
    }
    setUsbConnected(false);
    setUsbStatus('USB Serial disconnected.');
  }, []);

  const connectUsbSerial = useCallback(async () => {
    if (!('serial' in navigator)) {
      setUsbStatus('Web Serial requires Chrome or Edge on desktop.');
      return;
    }
    setErrorMsg('');
    try {
      const port = await navigator.serial.requestPort();
      await port.open({ baudRate: 115200 });
      serialPortRef.current = port;
      serialWriterRef.current = port.writable.getWriter();
      setUsbConnected(true);
      setUsbStatus('USB connected at 115200 baud. Syncing live…');

      await writeSerialCommand('@PING');

      const decoder = new TextDecoder();
      let buffer = '';
      const reader = port.readable.getReader();
      serialReaderRef.current = reader;

      (async () => {
        try {
          while (true) {
            const { value, done } = await reader.read();
            if (done) break;
            buffer += decoder.decode(value, { stream: true });
            const lines = buffer.split('\n');
            buffer = lines.pop() || '';
            for (const raw of lines) {
              const trimmed = raw.trim();
              if (trimmed) {
                await handleSerialLineRef.current(trimmed);
              }
            }
          }
        } catch {
          // Port disconnected or closed
        } finally {
          setUsbConnected(false);
        }
      })();
    } catch (err) {
      const msg = err?.message || 'Could not open COM port.';
      setUsbStatus(
        msg.toLowerCase().includes('open') || msg.toLowerCase().includes('denied')
          ? 'Port busy — close Arduino IDE Serial Monitor and try again.'
          : msg
      );
      setUsbConnected(false);
    }
  }, [writeSerialCommand]);

  useEffect(() => {
    loadInitialData();

    const timer = setInterval(() => {
      setNowMs(Date.now());
    }, 1000);

    const channel = supabase
      .channel(`smartdesk-${DEVICE_ID}`)
      .on(
        'postgres_changes',
        {
          event: '*',
          schema: 'public',
          table: 'devices',
          filter: `id=eq.${DEVICE_ID}`,
        },
        (payload) => {
          if (payload.new && typeof payload.new === 'object') {
            setDevice(payload.new);
            if (typeof payload.new.daily_goal_minutes === 'number') {
              setGoalDraft(payload.new.daily_goal_minutes);
            }
            if (typeof payload.new.focus_target_seconds === 'number') {
              setFocusMinDraft(Math.max(1, Math.round(payload.new.focus_target_seconds / 60)));
            }
            if (typeof payload.new.break_target_seconds === 'number') {
              setBreakMinDraft(Math.max(1, Math.round(payload.new.break_target_seconds / 60)));
            }
          }
        }
      )
      .on(
        'postgres_changes',
        {
          event: 'INSERT',
          schema: 'public',
          table: 'sessions',
          filter: `device_id=eq.${DEVICE_ID}`,
        },
        (payload) => {
          if (payload.new && payload.new.id) {
            setSessions((prev) => {
              if (prev.some((row) => row.id === payload.new.id)) return prev;
              return [payload.new, ...prev].slice(0, 100);
            });
          }
        }
      )
      .on(
        'postgres_changes',
        {
          event: 'DELETE',
          schema: 'public',
          table: 'sessions',
          filter: `device_id=eq.${DEVICE_ID}`,
        },
        () => {
          loadInitialData();
        }
      )
      .subscribe((status) => {
        setRealtimeStatus(status);
      });

    return () => {
      clearInterval(timer);
      supabase.removeChannel(channel);
      disconnectUsbSerial();
    };
  }, [loadInitialData, disconnectUsbSerial]);

  const elapsedSeconds = useMemo(() => {
    if (device.mode === 'Idle' || !device.mode_started_at) return 0;
    const startedMs = new Date(device.mode_started_at).getTime();
    if (Number.isNaN(startedMs)) return 0;
    return Math.max(0, Math.floor((nowMs - startedMs) / 1000));
  }, [device.mode, device.mode_started_at, nowMs]);

  const activeTargetSeconds = useMemo(() => {
    if (device.mode === 'Focus') return Number(device.focus_target_seconds || 1500);
    if (device.mode === 'Break') return Number(device.break_target_seconds || 300);
    return Number(device.focus_target_seconds || 1500);
  }, [device.mode, device.focus_target_seconds, device.break_target_seconds]);

  const pomodoroRemaining = useMemo(() => {
    if (device.mode === 'Idle') return Number(device.focus_target_seconds || 1500);
    return Math.max(0, activeTargetSeconds - elapsedSeconds);
  }, [device.mode, device.focus_target_seconds, activeTargetSeconds, elapsedSeconds]);

  const pomodoroPct = useMemo(() => {
    if (device.mode === 'Idle' || activeTargetSeconds <= 0) return 0;
    return Math.min(100, Math.round((elapsedSeconds / activeTargetSeconds) * 100));
  }, [device.mode, elapsedSeconds, activeTargetSeconds]);

  const liveFocusSeconds =
    Number(device.focus_seconds || 0) + (device.mode === 'Focus' ? elapsedSeconds : 0);
  const liveBreakSeconds =
    Number(device.break_seconds || 0) + (device.mode === 'Break' ? elapsedSeconds : 0);

  const goalSeconds = Math.max(600, (device.daily_goal_minutes || 120) * 60);
  const goalPct = Math.min(100, Math.round((liveFocusSeconds / goalSeconds) * 100));

  const switchMode = useCallback(
    async (targetMode, source = 'dashboard') => {
      if (busy || targetMode === device.mode) return;
      setBusy(true);
      setErrorMsg('');

      const sentOverUsb = await writeSerialCommand(`@MODE:${targetMode}`);

      const completedMode =
        device.mode === 'Focus' || device.mode === 'Break' ? device.mode : null;
      const completedDuration = completedMode
        ? Math.min(elapsedSeconds, 86400)
        : null;

      const nextFocusCount =
        Number(device.focus_count || 0) + (completedMode === 'Focus' ? 1 : 0);
      const nextFocusSeconds =
        Number(device.focus_seconds || 0) + (completedMode === 'Focus' ? completedDuration : 0);
      const nextBreakSeconds =
        Number(device.break_seconds || 0) + (completedMode === 'Break' ? completedDuration : 0);

      const { data, error } = await supabase.rpc('sync_device_state', {
        p_device_id: DEVICE_ID,
        p_mode: targetMode,
        p_uptime_seconds: Number(device.uptime_seconds || 0),
        p_focus_count: nextFocusCount,
        p_focus_seconds: nextFocusSeconds,
        p_break_seconds: nextBreakSeconds,
        p_completed_mode: completedMode,
        p_completed_duration: completedDuration,
        p_source: source,
        p_pending_mode: sentOverUsb ? null : targetMode,
        p_clear_pending: sentOverUsb,
      });

      if (error) {
        setErrorMsg(`Failed to switch mode: ${error.message}`);
      } else if (data) {
        setDevice(data);
        await loadInitialData();
      }
      setBusy(false);
    },
    [busy, device, elapsedSeconds, loadInitialData, writeSerialCommand]
  );

  useEffect(() => {
    if (loading || busy || device.mode === 'Idle') return;
    if (elapsedSeconds < activeTargetSeconds + 2) return;
    const cycleKey = `${device.mode}:${device.mode_started_at}`;
    if (autoAdvancedAtRef.current === cycleKey) return;
    autoAdvancedAtRef.current = cycleKey;
    switchMode(NEXT_MODE[device.mode] || 'Idle', 'dashboard');
  }, [loading, busy, device.mode, device.mode_started_at, elapsedSeconds, activeTargetSeconds, switchMode]);

  const savePomodoroTargets = async () => {
    const focusSec = Math.min(120, Math.max(1, Number(focusMinDraft) || 25)) * 60;
    const breakSec = Math.min(60, Math.max(1, Number(breakMinDraft) || 5)) * 60;
    setFocusMinDraft(Math.round(focusSec / 60));
    setBreakMinDraft(Math.round(breakSec / 60));

    await writeSerialCommand(`@CONFIG:${focusSec},${breakSec}`);

    const { data, error } = await supabase
      .from('devices')
      .update({
        focus_target_seconds: focusSec,
        break_target_seconds: breakSec,
      })
      .eq('id', DEVICE_ID)
      .select()
      .single();

    if (error) {
      setErrorMsg(`Failed to save Pomodoro durations: ${error.message}`);
    } else if (data) {
      setDevice(data);
    }
  };

  const logSampleSession = async () => {
    if (busy) return;
    setBusy(true);
    setErrorMsg('');

    const sampleFocusSec = Number(device.focus_target_seconds || 1500);
    const { data, error } = await supabase.rpc('sync_device_state', {
      p_device_id: DEVICE_ID,
      p_mode: device.mode,
      p_uptime_seconds: Number(device.uptime_seconds || 0) + sampleFocusSec,
      p_focus_count: Number(device.focus_count || 0) + 1,
      p_focus_seconds: Number(device.focus_seconds || 0) + sampleFocusSec,
      p_break_seconds: Number(device.break_seconds || 0),
      p_completed_mode: 'Focus',
      p_completed_duration: sampleFocusSec,
      p_source: 'simulator',
    });

    if (error) {
      setErrorMsg(`Failed to log demo session: ${error.message}`);
    } else if (data) {
      setDevice(data);
      await loadInitialData();
    }
    setBusy(false);
  };

  const saveDailyGoal = async () => {
    const clamped = Math.min(720, Math.max(10, Number(goalDraft) || 120));
    setGoalDraft(clamped);
    const { data, error } = await supabase
      .from('devices')
      .update({ daily_goal_minutes: clamped })
      .eq('id', DEVICE_ID)
      .select()
      .single();

    if (error) {
      setErrorMsg(`Failed to save goal: ${error.message}`);
    } else if (data) {
      setDevice(data);
    }
  };

  const clearHistory = async () => {
    if (busy) return;
    setBusy(true);
    setErrorMsg('');

    await writeSerialCommand('@MODE:Idle');

    const delRes = await supabase.from('sessions').delete().eq('device_id', DEVICE_ID);
    if (delRes.error) {
      setErrorMsg(`Failed to clear sessions: ${delRes.error.message}`);
      setBusy(false);
      return;
    }

    const updRes = await supabase
      .from('devices')
      .update({
        mode: 'Idle',
        mode_started_at: new Date().toISOString(),
        focus_count: 0,
        focus_seconds: 0,
        break_seconds: 0,
        pending_mode: 'Idle',
      })
      .eq('id', DEVICE_ID)
      .select()
      .single();

    if (updRes.error) {
      setErrorMsg(`Failed to reset counters: ${updRes.error.message}`);
    } else if (updRes.data) {
      setDevice(updRes.data);
      setSessions([]);
    }
    setBusy(false);
  };

  const exportCsv = () => {
    const csv = buildSessionsCsv(sessions);
    const blob = new Blob([csv], { type: 'text/csv;charset=utf-8;' });
    const url = URL.createObjectURL(blob);
    const link = document.createElement('a');
    link.href = url;
    link.download = 'smart-desk-sessions.csv';
    document.body.appendChild(link);
    link.click();
    document.body.removeChild(link);
    URL.revokeObjectURL(url);
  };

  const probeLocalEsp32 = async () => {
    setErrorMsg('');
    try {
      const clean = localUrl.replace(/\/+$/, '');
      const controller = new AbortController();
      const t = setTimeout(() => controller.abort(), 3000);
      const res = await fetch(`${clean}/api/status`, {
        cache: 'no-store',
        signal: controller.signal,
      });
      clearTimeout(t);
      if (!res.ok) throw new Error(`HTTP ${res.status}`);
      const json = await res.json();
      setLocalLive(json);
    } catch (err) {
      setLocalLive({
        error:
          err?.message ||
          'Unreachable (HTTPS dashboards cannot directly poll http://192.168.4.1 — configure Wi-Fi on 192.168.4.1 or click Connect USB Beacon).',
      });
    }
  };

  const filteredSessions = useMemo(() => {
    if (filterMode === 'All') return sessions;
    return sessions.filter((s) => s.mode === filterMode);
  }, [sessions, filterMode]);

  const recentChartBars = useMemo(() => {
    const recent = [...sessions].slice(0, 8).reverse();
    const maxDur = Math.max(60, ...recent.map((s) => Number(s.duration_seconds || 0)));
    return recent.map((s) => ({
      id: s.id,
      mode: s.mode,
      duration: Number(s.duration_seconds || 0),
      pct: Math.max(8, Math.round((Number(s.duration_seconds || 0) / maxDur) * 100)),
      label: formatShortDuration(s.duration_seconds),
    }));
  }, [sessions]);

  const meta = MODE_META[device.mode] || MODE_META.Idle;
  const isRealtimeReady = realtimeStatus === 'SUBSCRIBED';
  const lastSeenMs = device.last_seen_at ? new Date(device.last_seen_at).getTime() : 0;
  const isBeaconOnline = usbConnected || (lastSeenMs > 0 && nowMs - lastSeenMs <= 90000);
  const focusRatio =
    liveFocusSeconds + liveBreakSeconds > 0
      ? Math.round((liveFocusSeconds / (liveFocusSeconds + liveBreakSeconds)) * 100)
      : 100;

  return (
    <div className="app-shell">
      <header className="topbar">
        <div>
          <h1 className="brand-title">
            <Cpu size={24} color="#7dea9c" />
            <span>SmartDesk Companion</span>
          </h1>
          <p className="brand-sub">
            Touch Beacon · Traffic Light · OLED Pomodoro · Cloud-Synced Dashboard
          </p>
        </div>

        <div className="status-pills">
          <span className={`pill ${isRealtimeReady ? 'live' : 'warn'}`} role="status">
            <span className="pill-dot" />
            {isRealtimeReady ? 'Supabase Realtime · Live' : `Supabase · ${realtimeStatus}`}
          </span>
          <span className={`pill ${isBeaconOnline ? 'live' : 'warn'}`}>
            <Wifi size={14} />
            {usbConnected
              ? 'ESP32 · USB Live'
              : device.last_seen_at
                ? `ESP32 · ${formatRelativeTime(device.last_seen_at, nowMs)}`
                : 'ESP32 · Not synced yet'}
          </span>
          <button
            type="button"
            className="btn btn-ghost"
            onClick={loadInitialData}
            title="Refresh from Supabase"
          >
            <RefreshCw size={14} />
            Sync
          </button>
        </div>
      </header>

      {errorMsg && <div className="error-banner">{errorMsg}</div>}

      <section className="hero">
        <div>
          <div className="mode-row">
            <span
              className={`beacon-dot ${device.mode !== 'Idle' ? 'pulse' : ''}`}
              style={{ background: meta.color, color: meta.color }}
            />
            <strong>{device.mode}</strong>
            <span className="pill" style={{ padding: '4px 10px', fontSize: 12 }}>
              {meta.led}
            </span>
            {device.pending_mode && !usbConnected && (
              <span className="pill warn" style={{ padding: '4px 10px', fontSize: 12 }}>
                Queued for ESP32 → {device.pending_mode}
              </span>
            )}
          </div>

          <div className="hero-timer">{formatMmSs(pomodoroRemaining)}</div>

          <div className="pomo-meta">
            <span>Elapsed: {formatDuration(elapsedSeconds)}</span>
            <span>
              Pomodoro Target:{' '}
              {formatMmSs(
                device.mode === 'Break'
                  ? device.break_target_seconds || 300
                  : device.focus_target_seconds || 1500
              )}
            </span>
            <span>{pomodoroPct}% complete</span>
          </div>

          <div className="pomo-bar-track" aria-label="Pomodoro countdown progress">
            <div
              className="pomo-bar-fill"
              style={{ width: `${pomodoroPct}%`, background: meta.color }}
            />
          </div>

          <p className="hero-hint">{meta.hint}</p>
        </div>

        <div className="controls-panel">
          <span className="controls-label">Beacon Control &amp; Pomodoro Config</span>
          <button
            type="button"
            className="btn btn-primary"
            disabled={busy}
            onClick={() => switchMode(NEXT_MODE[device.mode] || 'Focus')}
          >
            <Play size={15} />
            Cycle Mode ({device.mode} → {NEXT_MODE[device.mode] || 'Focus'})
          </button>

          <div className="mode-btn-group">
            {['Idle', 'Focus', 'Break'].map((m) => (
              <button
                key={m}
                type="button"
                disabled={busy}
                onClick={() => switchMode(m)}
                className={`mode-chip ${device.mode === m ? `active-${m}` : ''}`}
              >
                {m}
              </button>
            ))}
          </div>

          <div className="pomo-settings-row">
            <div className="mini-field">
              <label htmlFor="focus-mins">Focus (min)</label>
              <div className="mini-field-row">
                <input
                  id="focus-mins"
                  type="number"
                  min={1}
                  max={120}
                  value={focusMinDraft}
                  onChange={(e) => setFocusMinDraft(e.target.value)}
                  className="goal-input"
                />
              </div>
            </div>
            <div className="mini-field">
              <label htmlFor="break-mins">Break (min)</label>
              <div className="mini-field-row">
                <input
                  id="break-mins"
                  type="number"
                  min={1}
                  max={60}
                  value={breakMinDraft}
                  onChange={(e) => setBreakMinDraft(e.target.value)}
                  className="goal-input"
                />
                <button type="button" className="btn btn-ghost" onClick={savePomodoroTargets}>
                  Apply
                </button>
              </div>
            </div>
          </div>

          <button
            type="button"
            className="btn"
            disabled={busy}
            onClick={logSampleSession}
          >
            <Sparkles size={15} />
            Log Demo Focus Session
          </button>
        </div>
      </section>

      <section className="kpi-grid">
        <div className="card">
          <div className="card-label">
            <span>Completed Focus</span>
            <Flame size={15} color="#7dea9c" />
          </div>
          <div className="card-value">{device.focus_count ?? 0}</div>
          <div className="card-sub">Logged cycles since reset</div>
        </div>

        <div className="card">
          <div className="card-label">
            <span>Total Focus Time</span>
            <Clock size={15} color="#7dea9c" />
          </div>
          <div className="card-value">{formatDuration(liveFocusSeconds)}</div>
          <div className="card-sub">{formatShortDuration(liveFocusSeconds)} cumulative</div>
        </div>

        <div className="card">
          <div className="card-label">
            <span>Total Break Time</span>
            <Coffee size={15} color="#f5cc69" />
          </div>
          <div className="card-value">{formatDuration(liveBreakSeconds)}</div>
          <div className="card-sub">{formatShortDuration(liveBreakSeconds)} cumulative</div>
        </div>

        <div className="card">
          <div className="card-label">
            <span>Focus Balance</span>
            <Activity size={15} color="#a9bbb0" />
          </div>
          <div className="card-value">{focusRatio}%</div>
          <div className="card-sub">Focus share of active time</div>
        </div>
      </section>

      <section className="two-col">
        <div className="card">
          <div className="section-header">
            <h2 className="section-title">Daily Goal &amp; Recent Sessions</h2>
            <span className="card-sub" style={{ margin: 0 }}>
              {goalPct}% of {device.daily_goal_minutes || 120}m target
            </span>
          </div>

          <div className="progress-track">
            <div className="progress-fill" style={{ width: `${goalPct}%` }} />
          </div>

          <div className="goal-row">
            <span>{formatShortDuration(liveFocusSeconds)} completed today</span>
            <div className="goal-input-wrap">
              <label htmlFor="goal-mins">Goal (min):</label>
              <input
                id="goal-mins"
                type="number"
                min={10}
                max={720}
                value={goalDraft}
                onChange={(e) => setGoalDraft(e.target.value)}
                className="goal-input"
              />
              <button type="button" className="btn btn-ghost" onClick={saveDailyGoal}>
                Save
              </button>
            </div>
          </div>

          <div className="bars-chart" aria-label="Recent session durations">
            {recentChartBars.length === 0 ? (
              <p className="card-sub">
                Complete a focus or break cycle (or click “Log Demo Focus Session”) to visualize sessions here.
              </p>
            ) : (
              recentChartBars.map((bar) => (
                <div key={bar.id} className="bar-col" title={`${bar.mode}: ${bar.label}`}>
                  <div className="bar-track">
                    <div
                      className="bar-fill"
                      style={{
                        height: `${bar.pct}%`,
                        background: bar.mode === 'Focus' ? '#7dea9c' : '#f5cc69',
                      }}
                    />
                  </div>
                  <span className="bar-caption">{bar.label}</span>
                </div>
              ))
            )}
          </div>
        </div>

        <div className="card">
          <div className="section-header">
            <h2 className="section-title">ESP32 &amp; OLED Live Mirror</h2>
            <span className="tag tag-source">{device.id}</span>
          </div>

          <div className="oled-preview" aria-label="128x64 OLED display preview">
            <div className="oled-top">
              <span>{device.mode.toUpperCase()}</span>
              <span>
                #{device.focus_count ?? 0} · {isBeaconOnline ? 'SYNC' : 'AP'}
              </span>
            </div>
            <div className="oled-clock">{formatMmSs(pomodoroRemaining)}</div>
            <div className="oled-bar">
              <div style={{ width: `${pomodoroPct}%` }} />
            </div>
            <div className="oled-foot">
              <span>{device.local_ip || '192.168.4.1'}</span>
              <span>
                {device.mode === 'Idle' ? 'TAP TO START' : `ELAPSED ${formatMmSs(elapsedSeconds)}`}
              </span>
            </div>
          </div>

          <div className="telemetry-list" style={{ marginTop: 12 }}>
            <div className="telemetry-item">
              <div className="telemetry-k">Device Uptime</div>
              <div className="telemetry-v">{formatDuration(device.uptime_seconds)}</div>
            </div>
            <div className="telemetry-item">
              <div className="telemetry-k">Last Hardware Sync</div>
              <div className="telemetry-v">
                {device.last_seen_at ? formatRelativeTime(device.last_seen_at, nowMs) : 'Waiting…'}
              </div>
            </div>
            <div className="telemetry-item">
              <div className="telemetry-k">Wi-Fi Network</div>
              <div className="telemetry-v">{device.wifi_ssid || 'SmartDesk-Focus (AP)'}</div>
            </div>
            <div className="telemetry-item">
              <div className="telemetry-k">Device IP</div>
              <div className="telemetry-v">{device.local_ip || '192.168.4.1'}</div>
            </div>
          </div>

          <div className="local-bridge-bar">
            {usbConnected ? (
              <button type="button" className="btn btn-danger" onClick={disconnectUsbSerial}>
                <Usb size={15} />
                Disconnect USB
              </button>
            ) : (
              <button type="button" className="btn btn-primary" onClick={connectUsbSerial}>
                <Usb size={15} />
                Connect USB ESP32
              </button>
            )}
            <input
              type="text"
              value={localUrl}
              onChange={(e) => setLocalUrl(e.target.value)}
              placeholder="http://192.168.4.1"
              className="text-input"
              aria-label="Local ESP32 URL"
            />
            <button type="button" className="btn btn-ghost" onClick={probeLocalEsp32}>
              Probe IP
            </button>
          </div>
          {usbStatus && (
            <p className="card-sub" style={{ marginTop: 8 }}>
              {usbStatus}
            </p>
          )}
          {!isBeaconOnline && (
            <p className="card-sub" style={{ marginTop: 8 }}>
              To sync the ESP32: either save your 2.4 GHz Wi-Fi on <code>http://192.168.4.1</code>,
              or click <strong>Connect USB ESP32</strong> above (with Arduino Serial Monitor closed).
            </p>
          )}
          {localLive && (
            <p className="card-sub" style={{ marginTop: 8 }}>
              {localLive.error
                ? localLive.error
                : `Local ESP32 alive: ${localLive.mode} · Pomodoro ${formatMmSs(localLive.pomodoroRemaining ?? 0)}`}
            </p>
          )}
        </div>
      </section>

      <section className="card history-card">
        <div className="section-header">
          <div>
            <h2 className="section-title">Session History</h2>
            <p className="card-sub" style={{ margin: '4px 0 0' }}>
              Persisted in Supabase Postgres ({sessions.length} recent records)
            </p>
          </div>

          <div className="toolbar">
            {['All', 'Focus', 'Break'].map((f) => (
              <button
                key={f}
                type="button"
                onClick={() => setFilterMode(f)}
                className={`filter-tab ${filterMode === f ? 'active' : ''}`}
              >
                {f}
              </button>
            ))}
            <button
              type="button"
              className="btn btn-ghost"
              onClick={exportCsv}
              disabled={sessions.length === 0}
            >
              <Download size={14} />
              Export CSV
            </button>
            <button
              type="button"
              className="btn btn-danger"
              onClick={clearHistory}
              disabled={busy}
            >
              <Trash2 size={14} />
              Reset
            </button>
          </div>
        </div>

        <div className="table-scroll">
          <table>
            <thead>
              <tr>
                <th>Mode</th>
                <th>Started</th>
                <th>Ended</th>
                <th>Duration</th>
                <th>Source</th>
              </tr>
            </thead>
            <tbody>
              {loading ? (
                <tr>
                  <td colSpan={5}>Loading sessions from Supabase…</td>
                </tr>
              ) : filteredSessions.length === 0 ? (
                <tr>
                  <td colSpan={5}>
                    No sessions recorded yet. Tap the ESP32 sensor or use Beacon Control above.
                  </td>
                </tr>
              ) : (
                filteredSessions.map((s) => (
                  <tr key={s.id}>
                    <td>
                      <span className={`tag tag-${s.mode}`}>{s.mode}</span>
                    </td>
                    <td>{formatTimestamp(s.started_at)}</td>
                    <td>{formatTimestamp(s.ended_at)}</td>
                    <td>{formatDuration(s.duration_seconds)}</td>
                    <td>
                      <span className="tag tag-source">{s.source || 'esp32'}</span>
                    </td>
                  </tr>
                ))
              )}
            </tbody>
          </table>
        </div>
      </section>

      <footer className="footer">
        <span>
          GPIO: Touch 27 · Red 25 · Yellow 26 · Green 14 · Buzzer 33 · OLED I2C SDA 21 / SCL 22
        </span>
        <span>Supabase Project: tynphyctvfcguncraczo</span>
      </footer>
    </div>
  );
}
