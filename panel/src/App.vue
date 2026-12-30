<script setup lang="ts">
import { ref, computed, onMounted, onUnmounted, watch } from 'vue';
import { invoke } from '@tauri-apps/api/core';
import { getCurrentWindow } from '@tauri-apps/api/window';
import { open } from '@tauri-apps/plugin-dialog';
import {
  appState, pollingOptions, refreshStatus, DEFAULT_HOTKEYS, usePrivacyPolling, saveCurrentConfig, toggleOverlayCore, setSwitch, setCursorModeValue, type DoctorStatus,
} from './composables/usePrivacyBackend';
import {
  BG_PRESETS, bgPresetId, currentHue, previewDataUrl, localWallHistory, remoteWallpaper,
  applyBgPreset, loadPreviewAndTheme, removeLocalWallHistory, pruneLocalWallHistory, refreshRemoteDesktopWallpaper,
  type LocalWallHistoryItem,
} from './composables/useDynamicTheme';

usePrivacyPolling({ pauseOnHidden: true });

type TabName = 'dashboard' | 'appearance' | 'hotkeys' | 'doctor' | 'diagnostics';
type HotkeyField = 'hotkeyToggle' | 'hotkeyExit' | 'hotkeyMouse' | 'hotkeyKeyboard' | 'hotkeyCursor';

const tabMeta: Record<TabName, { title: string; subtitle: string }> = {
  dashboard: { title: '控制台', subtitle: '管理物理屏幕遮罩、本地输入隔离与实时运行状态' },
  appearance: { title: '壁纸与预设', subtitle: '自定义遮罩图像、动态主题取色与 PrivacyHelper.cfg 热同步' },
  hotkeys: { title: '全局快捷键', subtitle: '自定义全局控制与输入隔离热键，支持冲突检测与热重载' },
  doctor: { title: '环境自检', subtitle: '验证 Program Files 路径、Authenticode 签名与 UIAccess Window Band' },
  diagnostics: { title: '诊断与日志', subtitle: '测试 INJECTED 输入注入标志，查看 %TEMP%\\PrivacyHelper.log' },
};

const activeTab = ref<TabName>('dashboard');
const collapsed = ref(false);
const theme = ref<'dark' | 'light'>('dark');
const perspective = ref<'local' | 'remote'>('local');
const activePreset = computed<'unattended' | 'wallpaper' | 'peekonly' | null>(() => {
  if (appState.blockMouse && appState.blockKeyboard && appState.hideCursor) {
    return appState.image ? 'wallpaper' : 'unattended';
  }
  if (appState.blockMouse && !appState.blockKeyboard && appState.hideCursor) {
    return 'peekonly';
  }
  return null;
});
const doctor = ref<DoctorStatus | null>(null);
const toastMsg = ref('');
let toastTimer: number | null = null;
const recordingKey = ref<HotkeyField | null>(null);
const panelHkErr = ref('');

function toggleTheme() {
  theme.value = theme.value === 'dark' ? 'light' : 'dark';
  document.documentElement.setAttribute('data-theme', theme.value);
  localStorage.setItem('ph_theme', theme.value);
  applyBgPreset(undefined, appState.image);
  getCurrentWindow().setTheme(theme.value).catch(() => {});
}
function showToast(msg: string) {
  if (toastTimer) clearTimeout(toastTimer);
  toastMsg.value = msg;
  toastTimer = window.setTimeout(() => { toastMsg.value = ''; toastTimer = null; }, 3200);
}

watch(() => appState.image, (val) => { loadPreviewAndTheme(val); }, { immediate: true });
watch(activeTab, (tab) => {
  pollingOptions.fetchLogs = (tab === 'diagnostics');
  if (tab === 'diagnostics') void refreshStatus(true);
  if (tab === 'dashboard') void refreshRemoteDesktopWallpaper();
  if (tab === 'appearance') void pruneLocalWallHistory();
});

const remoteDesktopStyle = computed(() => {
  const rw = remoteWallpaper.value;
  if (rw.kind === 'image' && rw.thumb) {
    return { backgroundImage: `url(${rw.thumb})`, backgroundSize: 'cover', backgroundPosition: 'center' };
  }
  if (rw.kind === 'color' && rw.color) {
    return { background: rw.color };
  }
  return {};
});

function switchPerspective(mode: 'local' | 'remote') {
  perspective.value = mode;
  if (mode === 'remote') void refreshRemoteDesktopWallpaper();
}

const stageRef = ref<HTMLElement | null>(null);
const stageSize = ref({ w: 380, h: 152 });
watch(stageRef, (el, _prev, onCleanup) => {
  if (!el) return;
  const update = () => {
    const r = el.getBoundingClientRect();
    if (r.width > 40 && r.height > 40) stageSize.value = { w: r.width, h: r.height };
  };
  update();
  const ro = new ResizeObserver(update);
  ro.observe(el);
  onCleanup(() => ro.disconnect());
});

const monitorLayout = computed(() => {
  const list = appState.monitors;
  if (!list.length) return [];
  const minX = Math.min(...list.map((m) => m.x));
  const minY = Math.min(...list.map((m) => m.y));
  const maxX = Math.max(...list.map((m) => m.x + m.width));
  const maxY = Math.max(...list.map((m) => m.y + m.height));
  const totalW = Math.max(1, maxX - minX);
  const totalH = Math.max(1, maxY - minY);
  const availW = Math.max(80, stageSize.value.w - 24);
  const availH = Math.max(60, stageSize.value.h - 14);
  const scale = Math.min(availW / totalW, availH / totalH);
  const offsetX = (stageSize.value.w - totalW * scale) / 2;
  const offsetY = (stageSize.value.h - totalH * scale) / 2;
  const gap = list.length > 1 ? 6 : 0;
  return list.map((m, idx) => ({
    ...m, idx,
    style: {
      left: `${offsetX + (m.x - minX) * scale + gap / 2}px`,
      top: `${offsetY + (m.y - minY) * scale + gap / 2}px`,
      width: `${Math.max(24, m.width * scale - gap)}px`,
      height: `${Math.max(24, m.height * scale - gap)}px`,
    },
  }));
});

const hasPrimaryMonitor = computed(() => monitorLayout.value.some((m) => m.isPrimary));
const virtualDesktopSize = computed(() => {
  const list = appState.monitors;
  if (!list.length) return '';
  const minX = Math.min(...list.map((m) => m.x));
  const minY = Math.min(...list.map((m) => m.y));
  const maxX = Math.max(...list.map((m) => m.x + m.width));
  const maxY = Math.max(...list.map((m) => m.y + m.height));
  return `${maxX - minX}×${maxY - minY}`;
});

const doctorChecks = computed(() => {
  const d = doctor.value;
  if (!d) return [];
  const tokenOk = appState.running ? appState.uiAccess : (d.inProgramFiles && d.signatureValid);
  const bandOk = appState.running ? appState.windowBand === 2 : (d.inProgramFiles && d.signatureValid && d.windowsBuildOk);
  return [
    {
      title: '受保护安装目录',
      detail: d.inProgramFiles ? d.exePath : `当前位于 ${d.exePath}（UIAccess 将被系统拒绝）`,
      ok: d.inProgramFiles,
    },
    {
      title: 'Authenticode 代码签名',
      detail: d.signatureValid ? d.signatureMessage : `${d.signatureMessage} · 未检测到有效受信任证书`,
      ok: d.signatureValid,
    },
    {
      title: '进程令牌 UIAccess',
      detail: appState.running
        ? (appState.uiAccess ? 'HasUIAccess = 1' : 'HasUIAccess = 0 (请先运行安装签名脚本)')
        : (tokenOk ? 'HasUIAccess = 1' : 'HasUIAccess = 0 (请先运行安装签名脚本)'),
      ok: tokenOk,
    },
    {
      title: 'DWM 窗口层级 (Window Band)',
      detail: appState.running
        ? (appState.windowBand === 2 ? 'band = 2 (ZBID_UIACCESS · 可覆盖开始菜单/任务栏)' : `band = ${appState.windowBand} (ZBID_DESKTOP · 无法覆盖系统栏)`)
        : (bandOk ? 'band = 2 (ZBID_UIACCESS · 可覆盖开始菜单/任务栏)' : 'band = 1 (ZBID_DESKTOP · 无法覆盖系统栏)'),
      ok: bandOk,
    },
    {
      title: 'UIAccess 兼容服务 (PrivacyHelperElevator)',
      detail: d.elevatorRunning
        ? '服务运行中 · 原生启动拿不到 Band 2 时将自动接管'
        : d.elevatorInstalled
          ? '服务已安装但未运行 · 请点击右侧「一键安装与签名」重启服务'
          : '未安装服务 · 若遇到新版本 Windows 无法进入 Band 2，请点击「一键安装与签名」',
      ok: d.elevatorRunning,
    },
  ];
});
const doctorPassCount = computed(() => doctorChecks.value.filter((c) => c.ok).length);

const uiAccessPill = computed(() => {
  if (appState.running) {
    if (appState.windowBand === 2 && appState.uiAccess) {
      return { text: '🛡 ZBID_UIACCESS (Band 2)', tone: 'ok' };
    }
    return { text: `⚠ Band ${appState.windowBand} · UIAccess=${appState.uiAccess ? 1 : 0}`, tone: 'warn' };
  }
  if (!doctor.value) return { text: '🛡 ZBID_UIACCESS (检测中)', tone: '' };
  if (doctor.value.inProgramFiles && doctor.value.signatureValid) {
    return { text: '🛡 ZBID_UIACCESS (Band 2)', tone: '' };
  }
  return { text: '⚠ UIAccess 未就绪 (去自检)', tone: 'warn' };
});

const wdaPill = computed(() => {
  if (doctor.value && !doctor.value.windowsBuildOk) {
    return { text: '⚠ 不支持 WDA (需 Win10 19041+)', tone: 'warn' };
  }
  return { text: '👁 WDA_EXCLUDEFROMCAPTURE', tone: '' };
});

const cfgPreview = computed(() => [
  '# PrivacyHelper.cfg (%LOCALAPPDATA%\\PrivacyHelper\\PrivacyHelper.cfg)',
  `hidecursor=${appState.hideCursor ? 1 : 0}`,
  `cursormode=${appState.cursorMode}`,
  `blockmouse=${appState.blockMouse ? 1 : 0}`,
  `blockkeyboard=${appState.blockKeyboard ? 1 : 0}`,
  `hotkey_toggle=${appState.hotkeyToggle}`,
  `hotkey_exit=${appState.hotkeyExit}`,
  `hotkey_mouse=${appState.hotkeyMouse}`,
  `hotkey_keyboard=${appState.hotkeyKeyboard}`,
  `hotkey_cursor=${appState.hotkeyCursor}`,
  appState.image ? `image=${appState.image}` : '# image=纯黑遮罩',
].join('\n'));

const presetWalls = [
  { id: 'aurora',     name: '极光蓝紫',         c1: '#0f172a', c2: '#3b82f6', c3: '#8b5cf6' },
  { id: 'nord',       name: 'Nord 极地蓝',      c1: '#1c2028', c2: '#2e3440', c3: '#5e81ac' },
  { id: 'forest',     name: '森系深翠',         c1: '#051f16', c2: '#0f766e', c3: '#10b981' },
  { id: 'sunset',     name: '落日琥珀',         c1: '#27100c', c2: '#ea580c', c3: '#db2777' },
  { id: 'sakura',     name: 'V+ 樱花暗夜',      c1: '#120c14', c2: '#3b1d45', c3: '#ec4899' },
  { id: 'foundation', name: 'Foundation 蓝',    c1: '#080b14', c2: '#172554', c3: '#3b82f6' },
  { id: 'mocha',      name: 'Catppuccin Mocha', c1: '#11111b', c2: '#1e1e2e', c3: '#89b4fa' },
  { id: 'rosepine',   name: 'Rosé Pine',        c1: '#14121d', c2: '#26233a', c3: '#eb6f92' },
];
function renderGradientDataUrl(w: number, h: number, c1: string, c2: string, c3: string) {
  const c = document.createElement('canvas'); c.width = w; c.height = h;
  const ctx = c.getContext('2d')!;
  const g = ctx.createLinearGradient(0, 0, w, h);
  g.addColorStop(0, c1); g.addColorStop(0.55, c2); g.addColorStop(1, c3);
  ctx.fillStyle = g; ctx.fillRect(0, 0, w, h);
  ctx.fillStyle = 'rgba(255,255,255,0.08)'; ctx.beginPath(); ctx.arc(w * 0.75, h * 0.32, h * 0.34, 0, Math.PI * 2); ctx.fill();
  return c.toDataURL('image/png');
}
const wallThumbs = presetWalls.map((w) => ({ ...w, thumb: renderGradientDataUrl(320, 200, w.c1, w.c2, w.c3) }));

const wallCache: Record<string, string> = {};
async function selectBuiltinWall(w: typeof presetWalls[number]) {
  if (!wallCache[w.id]) {
    const hdPng = renderGradientDataUrl(1920, 1080, w.c1, w.c2, w.c3);
    wallCache[w.id] = await invoke<string>('save_preset_wallpaper', { id: w.id, base64Png: hdPng });
  }
  appState.image = wallCache[w.id];
  await saveCurrentConfig();
  showToast(`已切换「${w.name}」`);
}

async function selectHistoryWall(hw: LocalWallHistoryItem) {
  const alive = await invoke<string[]>('check_files_exist', { paths: [hw.path] }).catch(() => [] as string[]);
  if (!alive.length) {
    removeLocalWallHistory(hw.path);
    if (appState.image.toLowerCase() === hw.path.toLowerCase()) {
      appState.image = '';
      await saveCurrentConfig();
    }
    showToast(`「${hw.name}」已在电脑中被删除或移动，已从预设移除`);
    return;
  }
  appState.image = hw.path;
  await saveCurrentConfig();
  showToast(`已切换本机壁纸「${hw.name}」`);
}

async function applyPreset(name: 'unattended' | 'wallpaper' | 'peekonly') {
  if (name === 'unattended') {
    await setSwitch('mouse', true);
    await setSwitch('keyboard', true);
    await setSwitch('cursor', true);
    await setCursorModeValue('magnify');
    appState.image = '';
    await saveCurrentConfig();
  } else if (name === 'wallpaper') {
    await setSwitch('mouse', true);
    await setSwitch('keyboard', true);
    await setSwitch('cursor', true);
    await setCursorModeValue('magnify');
    if (!appState.image) {
      await selectBuiltinWall(presetWalls[0]);
    }
  } else {
    await setSwitch('mouse', true);
    await setSwitch('keyboard', false);
    await setSwitch('cursor', true);
    await setCursorModeValue('magnify');
  }
  showToast('预设已同步应用');
}

async function pickWallpaper() {
  const file = await open({ multiple: false, filters: [{ name: '壁纸图片', extensions: ['png', 'jpg', 'jpeg', 'bmp'] }] });
  if (typeof file === 'string') {
    appState.image = file;
    await saveCurrentConfig();
    showToast('已更新壁纸并加入历史预设');
  }
}
async function clearWallpaper() { appState.image = ''; await saveCurrentConfig(); }

const hotkeyItems: Array<{ key: HotkeyField; title: string; desc: string }> = [
  { key: 'hotkeyToggle', title: '全局启动 / 关闭隐私屏', desc: '由控制面板常驻监听，随时一键开启或退出' },
  { key: 'hotkeyExit', title: '退出隐私屏（核心独立热键）', desc: '即使未开控制面板也可直接退出遮罩' },
  { key: 'hotkeyMouse', title: '切换本地鼠标阻断', desc: '运行中临时放行/锁定物理鼠标' },
  { key: 'hotkeyKeyboard', title: '切换本地键盘阻断', desc: '运行中临时放行/锁定物理键盘' },
  { key: 'hotkeyCursor', title: '切换本地光标隐藏', desc: '运行中临时显示/隐藏物理光标' },
];

const hotkeyConflicts = computed(() => {
  const counts = new Map<string, number>();
  for (const it of hotkeyItems) {
    const val = appState[it.key].trim().toLowerCase();
    if (val) counts.set(val, (counts.get(val) || 0) + 1);
  }
  const dupes = new Set<string>();
  for (const [k, c] of counts) {
    if (c > 1) dupes.add(k);
  }
  return dupes;
});
const hasHotkeyWarning = computed(() => Boolean(panelHkErr.value) || hotkeyConflicts.value.size > 0);

function codeToKeyLabel(code: string): string | null {
  if (/^F([1-9]|1[0-2])$/.test(code)) return code;
  if (/^Key([A-Z])$/.test(code)) return code.slice(3);
  if (/^Digit([0-9])$/.test(code)) return code.slice(5);
  if (['Home', 'End', 'Insert', 'Delete', 'PageUp', 'PageDown', 'Pause', 'Space'].includes(code)) return code;
  return null;
}

async function handleRecordKeydown(e: KeyboardEvent) {
  if (!recordingKey.value) return;
  e.preventDefault();
  e.stopPropagation();

  if (e.code === 'Escape' && !e.ctrlKey && !e.altKey && !e.shiftKey) { recordingKey.value = null; return; }
  if (['ControlLeft', 'ControlRight', 'AltLeft', 'AltRight', 'ShiftLeft', 'ShiftRight', 'MetaLeft', 'MetaRight'].includes(e.code)) return;
  if (!e.ctrlKey && !e.altKey) { showToast('快捷键必须包含 Ctrl 或 Alt 修饰键'); return; }
  const mainKey = codeToKeyLabel(e.code);
  if (!mainKey) { showToast('仅支持 F1~F12、字母 A~Z、数字 0~9 或 Home/End/Space'); return; }

  const parts: string[] = [];
  if (e.ctrlKey) parts.push('Ctrl');
  if (e.altKey) parts.push('Alt');
  if (e.shiftKey) parts.push('Shift');
  parts.push(mainKey);
  const combo = parts.join('+');

  const field = recordingKey.value;
  const conflict = hotkeyItems.find((it) => it.key !== field && appState[it.key].toLowerCase() === combo.toLowerCase());
  if (conflict) { showToast(`快捷键冲突：${combo} 已被「${conflict.title}」占用`); return; }

  const oldVal = appState[field];
  appState[field] = combo;
  recordingKey.value = null;
  await saveCurrentConfig();

  if (field === 'hotkeyToggle') {
    try {
      await invoke('reload_panel_hotkey');
      panelHkErr.value = '';
      showToast(`全局启动热键已更新为 ${combo}`);
    } catch (err: any) {
      appState[field] = oldVal;
      await saveCurrentConfig();
      await invoke('reload_panel_hotkey').catch(() => {});
      showToast(String(err));
    }
  } else {
    showToast(`已更新为 ${combo}（1 秒内热生效）`);
  }
}

async function resetDefaultHotkeys() {
  Object.assign(appState, DEFAULT_HOTKEYS);
  await saveCurrentConfig();
  await invoke('reload_panel_hotkey').catch((e) => showToast(String(e)));
  panelHkErr.value = await invoke<string>('get_panel_hotkey_error');
  showToast('已恢复全部默认快捷键');
}

async function runDoctor() { doctor.value = await invoke<DoctorStatus>('check_doctor'); }
async function runInstaller() {
  try { await invoke('run_elevated_installer'); showToast('已请求管理员权限执行安装与签名，完成后请从桌面快捷方式重启面板'); }
  catch (e: any) { showToast(String(e)); }
}
async function runTool(mode: 'mousetest' | 'keyboardtest' | 'restorecursor') {
  try {
    await invoke('launch_core', { mode });
    showToast(mode === 'restorecursor' ? '已恢复系统默认光标' : `已启动 20 秒 ${mode} 诊断，请看日志`);
  } catch (e: any) { showToast(String(e)); }
}

function onVisChange() {
  if (!document.hidden) {
    void refreshRemoteDesktopWallpaper();
    void pruneLocalWallHistory();
  }
}

onMounted(async () => {
  const savedTheme = localStorage.getItem('ph_theme') as 'dark' | 'light' | null;
  if (savedTheme) { theme.value = savedTheme; document.documentElement.setAttribute('data-theme', savedTheme); getCurrentWindow().setTheme(savedTheme).catch(() => {}); }
  applyBgPreset(undefined, appState.image);
  window.addEventListener('keydown', handleRecordKeydown, true);
  document.addEventListener('visibilitychange', onVisChange);
  void runDoctor();
  void refreshRemoteDesktopWallpaper(true);
  void pruneLocalWallHistory();
  panelHkErr.value = await invoke<string>('get_panel_hotkey_error');
});
onUnmounted(() => {
  window.removeEventListener('keydown', handleRecordKeydown, true);
  document.removeEventListener('visibilitychange', onVisChange);
});
</script>

<template>
  <div class="shell">
    <aside class="sidebar" :class="{ collapsed }">
      <div class="logo-row">
        <div class="logo-mark">
          <svg width="18" height="18" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2.3">
            <path d="M12 22s8-4 8-10V5l-8-3-8 3v7c0 6 8 10 8 10z" />
            <path d="m9 12 2 2 4-4" />
          </svg>
        </div>
        <div class="hide-col">
          <div style="font-weight:700;font-size:14.5px;">PrivacyHelper</div>
          <div style="font-size:11px;opacity:.68;">v0.4.3 · Sidecar UI</div>
        </div>
      </div>

      <nav class="nav-list">
        <button class="nav-item" :class="{ active: activeTab === 'dashboard' }" @click="activeTab = 'dashboard'">
          <svg width="17" height="17" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2">
            <rect x="3" y="3" width="7" height="9" rx="2" /><rect x="14" y="3" width="7" height="5" rx="2" />
            <rect x="14" y="12" width="7" height="9" rx="2" /><rect x="3" y="16" width="7" height="5" rx="2" />
          </svg>
          <span class="hide-col">控制台</span>
        </button>

        <button class="nav-item" :class="{ active: activeTab === 'appearance' }" @click="activeTab = 'appearance'">
          <svg width="17" height="17" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2">
            <rect x="3" y="3" width="18" height="18" rx="3" /><circle cx="8.5" cy="8.5" r="1.5" /><path d="m21 15-5-5L5 21" />
          </svg>
          <span class="hide-col">壁纸与预设</span>
        </button>

        <button class="nav-item" :class="{ active: activeTab === 'hotkeys' }" @click="activeTab = 'hotkeys'">
          <svg width="17" height="17" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2">
            <rect x="2" y="6" width="20" height="12" rx="2" /><path d="M6 10h.01M10 10h.01M14 10h.01M18 10h.01M8 14h8" />
          </svg>
          <span class="hide-col">快捷键</span>
          <span v-if="hasHotkeyWarning" class="nav-badge warn hide-col" title="存在快捷键冲突或注册失败">!</span>
        </button>

        <button class="nav-item" :class="{ active: activeTab === 'doctor' }" @click="activeTab = 'doctor'; runDoctor()">
          <svg width="17" height="17" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2">
            <path d="M12 22s8-4 8-10V5l-8-3-8 3v7c0 6 8 10 8 10z" />
          </svg>
          <span class="hide-col">环境自检</span>
          <span v-if="doctorChecks.length" class="nav-badge hide-col" :class="doctorPassCount === doctorChecks.length ? 'ok' : 'warn'">
            {{ doctorPassCount }}/{{ doctorChecks.length }}
          </span>
        </button>

        <button class="nav-item" :class="{ active: activeTab === 'diagnostics' }" @click="activeTab = 'diagnostics'">
          <svg width="17" height="17" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2">
            <polyline points="4 17 10 11 4 5" /><line x1="12" y1="19" x2="20" y2="19" />
          </svg>
          <span class="hide-col">诊断与日志</span>
        </button>
      </nav>

      <div class="sidebar-footer">
        <div class="sidebar-footer-text hide-col">
          <div>退出热键: <span class="kbd">{{ appState.hotkeyExit }}</span></div>
          <div>架构: UIAccess Sidecar</div>
        </div>
        <button class="collapse-btn" @click="collapsed = !collapsed">
          <svg width="15" height="15" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2">
            <rect x="3" y="3" width="18" height="18" rx="2" /><line x1="9" y1="3" x2="9" y2="21" />
          </svg>
          <span class="hide-col">折叠边栏</span>
        </button>
      </div>
    </aside>

    <main class="main">
      <header class="topbar">
        <div>
          <h1 style="font-size:21px;font-weight:700;">
            {{ tabMeta[activeTab].title }}
          </h1>
          <div style="font-size:12px;opacity:.72;margin-top:2px;">
            {{ tabMeta[activeTab].subtitle }}
          </div>
        </div>
        <div style="display:flex;align-items:center;gap:10px;">
          <span class="btn btn-tonal" style="padding:6px 12px;font-size:11.5px;cursor:default;">🎨 HCT 动态取色 H:{{ currentHue }}°</span>
          <button class="btn btn-ghost" style="padding:7px 13px;font-size:12px;" @click="toggleTheme">{{ theme === 'dark' ? '☀ 浅色' : '🌙 深色' }}</button>
          <button class="btn btn-ghost" style="padding:7px 13px;font-size:12px;" @click="runTool('restorecursor')">恢复默认光标</button>
        </div>
      </header>

      <div class="scroll-body">
        <div v-if="toastMsg || panelHkErr" class="card" style="padding:10px 16px;background:var(--m3-primary-container);color:var(--m3-on-primary-container);font-size:13px;font-weight:600;">
          {{ toastMsg || panelHkErr }}
        </div>

        <template v-if="activeTab === 'dashboard'">
          <div
            v-if="doctor && (!doctor.inProgramFiles || !doctor.signatureValid)"
            class="card"
            style="padding:12px 18px;border-color:rgba(245,158,11,0.45);background:rgba(245,158,11,0.12);display:flex;align-items:center;justify-content:space-between;gap:12px;flex-wrap:wrap;"
          >
            <div style="font-size:12.5px;line-height:1.45;">
              <strong style="color:#f59e0b;">⚠ 尚未安装到受保护目录或缺少本地签名：</strong>
              <span style="opacity:.88;">直接运行无法覆盖任务栏与开始菜单，点击右侧按钮可自动部署并创建桌面快捷方式。</span>
            </div>
            <button class="btn btn-primary" style="padding:7px 14px;font-size:12.5px;flex-shrink:0;" @click="runInstaller">⚡ 一键安装与签名</button>
          </div>

          <!-- Band 1 运行时降级强提示 -->
          <div
            v-if="appState.running && (appState.windowBand !== 2 || !appState.uiAccess)"
            class="card"
            style="padding:12px 18px;border-color:rgba(239,68,68,0.55);background:rgba(239,68,68,0.14);display:flex;align-items:center;justify-content:space-between;gap:12px;flex-wrap:wrap;"
          >
            <div style="font-size:12.5px;line-height:1.45;">
              <strong style="color:#f87171;">⚠ 当前遮罩仅运行在 Band {{ appState.windowBand }}，无法覆盖开始菜单与任务栏！</strong>
              <span style="opacity:.9;">请先退出遮罩，点击右侧修复或前往「环境自检」确认 Elevator 服务正在运行。</span>
            </div>
            <button class="btn btn-danger" style="padding:7px 14px;font-size:12.5px;flex-shrink:0;" @click="activeTab = 'doctor'; runDoctor()">前往自检</button>
          </div>
          <div class="card hero hero-stacked">
            <div class="hero-left">
              <h2 style="font-size:20px;font-weight:700;">
                {{ appState.running ? (appState.testMode ? `隐私屏安全测试中（剩余 ${appState.remainingSec}s）` : '物理屏幕隐私遮罩已激活') : '物理屏幕隐私保护待命中' }}
              </h2>
              <p style="font-size:13px;opacity:.82;margin-top:7px;">启动后将覆盖所有显示器（含虚拟屏）并屏蔽本地物理键鼠；兼容的远程桌面仍可正常观看与操作底层桌面。</p>
              <div class="hero-meta">
                <button
                  type="button"
                  class="meta-pill"
                  :class="uiAccessPill.tone"
                  @click="uiAccessPill.tone === 'warn' && (activeTab = 'doctor', runDoctor())"
                >{{ uiAccessPill.text }}</button>
                <span class="meta-pill" :class="wdaPill.tone">{{ wdaPill.text }}</span>
                <span class="meta-pill">⚡ 配置 1s 热重载</span>
              </div>
            </div>
            <div class="hero-actions">
              <button class="btn btn-tonal" :disabled="appState.running" @click="toggleOverlayCore('test')">⏱ {{ appState.testMode ? `倒计时 ${appState.remainingSec}s` : '10 秒安全测试' }}</button>
              <button class="btn" :class="appState.running ? 'btn-danger' : 'btn-primary'" @click="toggleOverlayCore('run')">
                {{ appState.running ? `■ 退出隐私屏 (${appState.hotkeyExit})` : `▶ 启动隐私屏 (${appState.hotkeyToggle})` }}
              </button>
            </div>
          </div>
          <div class="card">
            <div class="card-header">
              <div class="card-title">快速场景预设 <span class="card-sub">— 点击即热同步至 PrivacyHelper.cfg</span></div>
            </div>
            <div class="presets-grid">
              <button class="preset-card" :class="{ selected: activePreset === 'unattended' }" @click="applyPreset('unattended')">
                <div class="preset-top">
                  <span style="font-weight:700;font-size:13.5px;">🌑 纯黑无人值守</span>
                  <span class="mini-tag">推荐</span>
                </div>
                <div style="font-size:12px;opacity:.75;margin-top:4px;line-height:1.45;">纯黑省电遮罩，全锁键鼠并隐藏光标</div>
              </button>
              <button class="preset-card" :class="{ selected: activePreset === 'wallpaper' }" @click="applyPreset('wallpaper')">
                <div class="preset-top">
                  <span style="font-weight:700;font-size:13.5px;">🖼 壁纸伪装模式</span>
                </div>
                <div style="font-size:12px;opacity:.75;margin-top:4px;line-height:1.45;">显示自定义背景并动态匹配界面主题色</div>
              </button>
              <button class="preset-card" :class="{ selected: activePreset === 'peekonly' }" @click="applyPreset('peekonly')">
                <div class="preset-top">
                  <span style="font-weight:700;font-size:13.5px;">👀 仅遮屏防窥</span>
                </div>
                <div style="font-size:12px;opacity:.75;margin-top:4px;line-height:1.45;">锁鼠标并隐藏光标，保留本地键盘操作</div>
              </button>
            </div>
          </div>

          <div class="dash-grid">
            <div class="card">
              <div class="card-header">
                <div class="card-title">输入隔离与光标控制</div>
                <span class="card-sub">支持运行中热键切换</span>
              </div>
              <div class="tiles-grid">
                <div class="tile">
                  <div style="display:flex;justify-content:space-between;align-items:center;">
                    <span style="font-weight:600;font-size:13.5px;">阻断本地鼠标</span>
                    <label class="switch"><input type="checkbox" :checked="appState.blockMouse" @change="(e: any) => setSwitch('mouse', e.target.checked)" /><span class="slider"></span></label>
                  </div>
                  <div class="tile-sub">{{ appState.hotkeyMouse }} · 拦截非注入事件</div>
                </div>
                <div class="tile">
                  <div style="display:flex;justify-content:space-between;align-items:center;">
                    <span style="font-weight:600;font-size:13.5px;">阻断本地键盘</span>
                    <label class="switch"><input type="checkbox" :checked="appState.blockKeyboard" @change="(e: any) => setSwitch('keyboard', e.target.checked)" /><span class="slider"></span></label>
                  </div>
                  <div class="tile-sub">{{ appState.hotkeyKeyboard }} · 豁免控制热键</div>
                </div>
                <div class="tile wide">
                  <div>
                    <div style="font-weight:600;font-size:13.5px;">隐藏本地光标 ({{ appState.hotkeyCursor }})</div>
                    <div class="tile-sub">{{ appState.cursorMode === 'magnify' ? 'Magnification API（推荐）' : '⚠ SetSystemCursor 透明替换 · 部分远控重连后光标可能消失' }}</div>
                  </div>
                  <div style="display:flex;align-items:center;gap:10px;">
                    <div class="segmented">
                      <button class="seg-btn" :class="{ active: appState.cursorMode === 'magnify' }" @click="setCursorModeValue('magnify')">magnify</button>
                      <button class="seg-btn" :class="{ active: appState.cursorMode === 'replace' }" @click="setCursorModeValue('replace')">replace</button>
                    </div>
                    <label class="switch"><input type="checkbox" :checked="appState.hideCursor" @change="(e: any) => setSwitch('cursor', e.target.checked)" /><span class="slider"></span></label>
                  </div>
                </div>
              </div>
            </div>

            <div class="card">
              <div class="card-header">
                <div class="card-title">多显示器效果实时预览</div>
                <div class="segmented">
                  <button class="seg-btn" :class="{ active: perspective === 'local' }" @click="switchPerspective('local')">物理屏视角</button>
                  <button class="seg-btn" :class="{ active: perspective === 'remote' }" @click="switchPerspective('remote')">远控端视角</button>
                </div>
              </div>
              <div class="monitor-stage">
                <div ref="stageRef" class="topo-stage">
                  <div v-for="m in monitorLayout" :key="m.idx" class="topo-screen" :style="m.style">
                    <div class="monitor-desktop-sim" :class="{ visible: perspective === 'remote' }" :style="remoteDesktopStyle">
                      <div class="fake-win"><div class="fake-line short"></div><div class="fake-line"></div><div class="fake-line"></div></div>
                      <div class="fake-taskbar"></div>
                    </div>
                    <img v-if="perspective === 'local' && previewDataUrl" :src="previewDataUrl" alt="" />
                    <svg
                      v-if="m.isPrimary || (!hasPrimaryMonitor && m.idx === 0)"
                      class="cursor-ghost"
                      viewBox="0 0 16 22"
                      fill="#fff"
                      stroke="#000"
                      stroke-width="1.2"
                      :style="{ opacity: (perspective === 'remote' ? !(appState.hideCursor && appState.cursorMode === 'replace') : !appState.hideCursor) ? 1 : 0 }"
                    >
                      <polygon points="1,1 1,17 5,13 9,20 11,19 7,12 13,12" />
                    </svg>
                    <span class="monitor-label">{{ m.isPrimary ? '显示器 1' : '副屏' }} · {{ m.width }}×{{ m.height }}</span>
                  </div>
                </div>
                <div style="display:flex;justify-content:space-between;font-size:11.5px;opacity:.74;gap:8px;flex-wrap:wrap;">
                  <span v-if="appState.monitors.length > 0">
                    {{ appState.monitors.length > 1 ? `已识别 ${appState.monitors.length} 台显示器 · 合并 ${virtualDesktopSize}` : `已识别 1 台显示器 · ${appState.monitors[0].width}×${appState.monitors[0].height}` }}
                  </span>
                  <span style="margin-left:auto;">
                    {{ perspective === 'remote' ? (remoteWallpaper.kind === 'image' ? '当前显示: 远控端视角 · 本机桌面壁纸' : '当前显示: 远控端视角 (WDA_EXCLUDEFROMCAPTURE)') : (previewDataUrl ? '当前显示: 本地遮罩 + 自定义壁纸' : '当前显示: 本地纯黑遮罩') }}
                  </span>
                </div>
              </div>
            </div>
          </div>
        </template>

        <template v-else-if="activeTab === 'appearance'">
          <div class="card">
            <div style="display:flex;justify-content:space-between;align-items:center;gap:12px;flex-wrap:wrap;margin-bottom:14px;">
              <div>
                <div style="font-weight:700;font-size:15px;">遮罩背景与动态取色</div>
                <div style="font-size:12.5px;opacity:.72;margin-top:4px;">{{ appState.image || '当前为默认纯黑省电遮罩 (#000000)' }}</div>
              </div>
              <button class="btn btn-primary" @click="pickWallpaper">+ 选择本地图片</button>
            </div>
            <div class="wallpaper-grid">
              <div class="wall-item" :class="{ active: !appState.image }" @click="clearWallpaper">
                <div style="width:100%;height:100%;display:grid;place-items:center;color:#71717a;font-size:12.5px;">纯黑省电</div>
                <div class="wall-name">默认纯黑 (#000)</div>
              </div>
              <div v-for="w in wallThumbs" :key="w.id" class="wall-item" :class="{ active: (appState.image.toLowerCase().endsWith('\\' + w.id + '.png') || appState.image.toLowerCase().endsWith('/' + w.id + '.png')) }" @click="selectBuiltinWall(w)">
                <img :src="w.thumb" :alt="w.name" />
                <div class="wall-name">{{ w.name }}</div>
              </div>
              <div
                v-for="hw in localWallHistory"
                :key="hw.path"
                class="wall-item"
                :class="{ active: appState.image.toLowerCase() === hw.path.toLowerCase() }"
                :title="hw.path"
                @click="selectHistoryWall(hw)"
              >
                <img :src="hw.thumb" :alt="hw.name" />
                <span class="wall-tag">本机</span>
                <button type="button" class="wall-del" title="从历史预设移除" @click.stop="removeLocalWallHistory(hw.path)">×</button>
                <div class="wall-name">{{ hw.name }}</div>
              </div>
            </div>
          </div>
          <div class="card">
            <div style="font-weight:700;font-size:15px;">界面背景底色（仅改变底色，保留原按钮质感）</div>
            <div style="font-size:12px;opacity:.72;margin-top:3px;margin-bottom:12px;">选「随壁纸自动」会根据下方壁纸取色；其余 9 款为固定协调暗色底</div>
            <div style="display:flex;flex-wrap:wrap;gap:8px;">
              <button
                v-for="bg in BG_PRESETS"
                :key="bg.id"
                class="btn"
                :class="bgPresetId === bg.id ? 'btn-primary' : 'btn-ghost'"
                style="padding:7px 13px;font-size:12px;"
                @click="applyBgPreset(bg.id); if (bg.id === 'auto') loadPreviewAndTheme(appState.image);"
              >
                <span style="width:12px;height:12px;border-radius:50%;border:1px solid rgba(255,255,255,0.35);display:inline-block;" :style="{ background: bg.dot }"></span>
                <span>{{ bg.name }}</span>
              </button>
            </div>
          </div>
          <div class="card">
            <div style="font-weight:700;font-size:15px;margin-bottom:10px;">实时配置文件预览</div>
            <pre class="log-box mono" style="height:auto;color:#7dd3fc;">{{ cfgPreview }}</pre>
          </div>
        </template>

        <template v-else-if="activeTab === 'hotkeys'">
          <div class="card hero">
            <div class="hero-left">
              <h2 style="font-size:18px;font-weight:700;">自定义全局快捷键</h2>
              <p style="font-size:12.5px;opacity:.82;margin-top:4px;">点击右侧按键胶囊后直接按下新组合键（需带 Ctrl 或 Alt，按 Esc 取消）。修改后 1 秒内热生效。</p>
            </div>
            <button class="btn btn-ghost" @click="resetDefaultHotkeys">↺ 恢复默认键位</button>
          </div>
          <div v-if="panelHkErr" class="card" style="padding:12px 18px;border-color:rgba(245,158,11,0.45);background:rgba(245,158,11,0.12);color:#fbbf24;font-size:13px;font-weight:600;">
            ⚠ {{ panelHkErr }}
          </div>
          <div class="card" style="display:flex;flex-direction:column;gap:10px;">
            <div v-for="item in hotkeyItems" :key="item.key" style="display:flex;justify-content:space-between;align-items:center;padding:14px 16px;border-radius:18px;background:var(--m3-surface-high);border:1px solid var(--m3-outline);gap:12px;">
              <div>
                <div style="font-weight:600;font-size:14px;display:flex;align-items:center;gap:8px;">
                  <span>{{ item.title }}</span>
                  <span v-if="hotkeyConflicts.has(appState[item.key].trim().toLowerCase())" class="doc-badge fail">⚠ 热键冲突</span>
                </div>
                <div style="font-size:12px;opacity:.72;margin-top:2px;">{{ item.desc }}</div>
              </div>
              <button class="btn mono" :class="recordingKey === item.key ? 'btn-primary' : 'btn-tonal'" style="min-width:155px;justify-content:center;" @click="recordingKey = (recordingKey === item.key ? null : item.key)">
                {{ recordingKey === item.key ? '请按下组合键...' : appState[item.key] }}
              </button>
            </div>
          </div>
        </template>

        <template v-else-if="activeTab === 'doctor'">
          <div class="card hero">
            <div class="hero-left">
              <h2 style="font-size:18px;font-weight:700;">UIAccess 环境与签名自检 (Doctor)</h2>
              <p style="font-size:12.5px;opacity:.82;margin-top:4px;">Windows 要求 uiAccess="true" 程序必须经过受信任证书签名并位于受保护目录，否则无法进入 Band 2 覆盖开始菜单与任务栏。</p>
            </div>
            <div class="hero-actions">
              <button class="btn btn-ghost" @click="runDoctor">重新检测</button>
              <button class="btn btn-primary" @click="runInstaller">⚡ 一键安装与签名</button>
            </div>
          </div>
          <div class="card" v-if="doctor">
            <div class="doctor-list">
              <div v-for="row in doctorChecks" :key="row.title" class="doctor-row">
                <div>
                  <div style="font-size:13.5px;font-weight:700;">{{ row.title }}</div>
                  <div class="mono" style="font-size:11.5px;opacity:.74;margin-top:3px;">{{ row.detail }}</div>
                </div>
                <span class="doc-badge" :class="row.ok ? 'pass' : 'fail'">{{ row.ok ? '✓ 通过' : '✕ 异常' }}</span>
              </div>
            </div>
          </div>
        </template>

        <template v-else>
          <div class="card" style="display:flex;gap:10px;flex-wrap:wrap;">
            <button class="btn btn-tonal" @click="runTool('mousetest')">🖱 20s 鼠标注入诊断</button>
            <button class="btn btn-tonal" @click="runTool('keyboardtest')">⌨ 20s 键盘注入诊断</button>
            <button class="btn btn-danger" @click="runTool('restorecursor')">🚑 紧急恢复系统光标</button>
          </div>
          <div class="card">
            <div style="font-weight:700;font-size:15px;margin-bottom:10px;">%TEMP%\PrivacyHelper.log 实时流</div>
            <div class="log-box"><div v-for="(line, i) in appState.logs" :key="i">{{ line }}</div></div>
          </div>
        </template>
      </div>
    </main>
  </div>
</template>
