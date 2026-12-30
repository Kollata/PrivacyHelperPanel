import { reactive, onMounted, onUnmounted } from 'vue';
import { invoke } from '@tauri-apps/api/core';

export interface MonitorItem {
  name: string; x: number; y: number; width: number; height: number; scaleFactor: number; isPrimary: boolean;
}
export interface DoctorStatus {
  exePath: string; inProgramFiles: boolean; signatureValid: boolean; signatureMessage: string;
  windowsBuildOk: boolean; elevatorInstalled: boolean; elevatorRunning: boolean;
}

export const DEFAULT_HOTKEYS = {
  hotkeyToggle: 'Ctrl+Alt+F9',
  hotkeyExit: 'Ctrl+Alt+F12',
  hotkeyMouse: 'Ctrl+Alt+F11',
  hotkeyKeyboard: 'Ctrl+Alt+F10',
  hotkeyCursor: 'Ctrl+Alt+F8',
};

export const appState = reactive({
  running: false,
  uiAccess: false,
  windowBand: 0,
  testMode: false,
  remainingSec: 0,
  blockMouse: true,
  blockKeyboard: true,
  hideCursor: true,
  cursorMode: 'magnify' as 'magnify' | 'replace',
  image: '',
  ...DEFAULT_HOTKEYS,
  monitors: [] as MonitorItem[],
  logs: [] as string[],
});

export const pollingOptions = reactive({ fetchLogs: false, paused: false });
let timer: number | null = null;
let mutating = false;
let refreshing = false;
let monitorTick = 0;

function applyIpcSnapshot(res: any) {
  appState.running = Boolean(res.running);
  appState.uiAccess = Boolean(res.uiAccess);
  appState.windowBand = Number(res.windowBand || 0);
  appState.testMode = Boolean(res.testMode);
  appState.remainingSec = Number(res.remainingSec || 0);
  appState.blockMouse = Boolean(res.blockMouse);
  appState.blockKeyboard = Boolean(res.blockKeyboard);
  appState.hideCursor = Boolean(res.hideCursor);
  appState.cursorMode = res.cursorMode === 'replace' ? 'replace' : 'magnify';
}

export async function saveCurrentConfig() {
  await invoke('write_config', {
    cfg: {
      hideCursor: appState.hideCursor,
      cursorMode: appState.cursorMode,
      blockMouse: appState.blockMouse,
      blockKeyboard: appState.blockKeyboard,
      image: appState.image,
      hotkeyToggle: appState.hotkeyToggle,
      hotkeyExit: appState.hotkeyExit,
      hotkeyMouse: appState.hotkeyMouse,
      hotkeyKeyboard: appState.hotkeyKeyboard,
      hotkeyCursor: appState.hotkeyCursor,
    },
  });
}

export async function refreshStatus(force = false) {
  if (mutating || refreshing || (!force && pollingOptions.paused)) return;
  refreshing = true;
  try {
    const cfg: any = await invoke('read_config');
    appState.image = cfg.image;
    appState.hotkeyToggle = cfg.hotkeyToggle || DEFAULT_HOTKEYS.hotkeyToggle;
    appState.hotkeyExit = cfg.hotkeyExit || DEFAULT_HOTKEYS.hotkeyExit;
    appState.hotkeyMouse = cfg.hotkeyMouse || DEFAULT_HOTKEYS.hotkeyMouse;
    appState.hotkeyKeyboard = cfg.hotkeyKeyboard || DEFAULT_HOTKEYS.hotkeyKeyboard;
    appState.hotkeyCursor = cfg.hotkeyCursor || DEFAULT_HOTKEYS.hotkeyCursor;

    try {
      const res: any = await invoke('send_ipc', { cmd: 'STATUS' });
      applyIpcSnapshot(res);
    } catch {
      appState.running = false;
      appState.testMode = false;
      appState.remainingSec = 0;
      appState.blockMouse = Boolean(cfg.blockMouse);
      appState.blockKeyboard = Boolean(cfg.blockKeyboard);
      appState.hideCursor = Boolean(cfg.hideCursor);
      appState.cursorMode = cfg.cursorMode === 'replace' ? 'replace' : 'magnify';
    }
    if (pollingOptions.fetchLogs) {
      appState.logs = await invoke('read_log_tail', { maxLines: 100 });
    }
    monitorTick = (monitorTick + 1) % 2;
    if (monitorTick === 0 || !appState.monitors.length) {
      const nextMonitors = await invoke<MonitorItem[]>('get_monitors').catch(() => null);
      if (nextMonitors && JSON.stringify(nextMonitors) !== JSON.stringify(appState.monitors)) {
        appState.monitors = nextMonitors;
      }
    }
  } finally {
    refreshing = false;
  }
}

export async function toggleOverlayCore(mode: 'run' | 'test' = 'run') {
  mutating = true;
  try {
    if (appState.running) {
      await invoke('send_ipc', { cmd: 'STOP' }).catch(() => {});
      appState.running = false;
    } else {
      await saveCurrentConfig();
      await invoke('launch_core', { mode });
    }
  } finally { mutating = false; }
  setTimeout(() => refreshStatus(true), 280);
}

export async function setSwitch(kind: 'mouse' | 'keyboard' | 'cursor', target: boolean) {
  mutating = true;
  try {
    if (kind === 'mouse') appState.blockMouse = target;
    if (kind === 'keyboard') appState.blockKeyboard = target;
    if (kind === 'cursor') appState.hideCursor = target;
    await saveCurrentConfig();
    if (appState.running) {
      const cmd = kind === 'mouse' ? `SET_MOUSE ${target ? 1 : 0}` : kind === 'keyboard' ? `SET_KEYBOARD ${target ? 1 : 0}` : `SET_CURSOR ${target ? 1 : 0}`;
      const res: any = await invoke('send_ipc', { cmd }).catch(() => null);
      if (res) applyIpcSnapshot(res);
    }
  } finally { mutating = false; }
}

export async function setCursorModeValue(mode: 'magnify' | 'replace') {
  mutating = true;
  try {
    appState.cursorMode = mode;
    await saveCurrentConfig();
    if (appState.running) {
      const res: any = await invoke('send_ipc', { cmd: `SET_CURSOR_MODE ${mode}` }).catch(() => null);
      if (res) applyIpcSnapshot(res);
    }
  } finally { mutating = false; }
}

export function usePrivacyPolling(opts: { startPaused?: boolean; pauseOnHidden?: boolean } = {}) {
  const onVisibility = () => {
    if (!opts.pauseOnHidden) return;
    if (document.hidden) {
      pollingOptions.paused = true;
    } else {
      pollingOptions.paused = false;
      refreshStatus(true);
    }
  };

  onMounted(async () => {
    if (opts.startPaused) {
      pollingOptions.paused = true;
    } else if (opts.pauseOnHidden && document.hidden) {
      pollingOptions.paused = true;
    }
    if (!pollingOptions.paused) {
      appState.monitors = await invoke('get_monitors');
      await refreshStatus(true);
    }
    if (opts.pauseOnHidden) {
      document.addEventListener('visibilitychange', onVisibility);
    }
    timer = window.setInterval(() => { void refreshStatus(); }, 800);
  });

  onUnmounted(() => {
    if (timer) clearInterval(timer);
    if (opts.pauseOnHidden) {
      document.removeEventListener('visibilitychange', onVisibility);
    }
  });
}
