<script setup lang="ts">
import { ref, computed, onMounted, onUnmounted, watch } from 'vue';
import { invoke } from '@tauri-apps/api/core';
import { getCurrentWindow } from '@tauri-apps/api/window';
import { open } from '@tauri-apps/plugin-dialog';
import {
  appState, pollingOptions, refreshStatus, DEFAULT_HOTKEYS, usePrivacyPolling, saveCurrentConfig, toggleOverlayCore, setSwitch, setCursorModeValue, type DoctorStatus,
} from './composables/usePrivacyBackend';
import { BG_PRESETS, bgPresetId, currentHue, previewDataUrl, applyBgPreset, loadPreviewAndTheme } from './composables/useDynamicTheme';

usePrivacyPolling();

type TabName = 'dashboard' | 'appearance' | 'hotkeys' | 'doctor' | 'diagnostics';
type HotkeyField = 'hotkeyToggle' | 'hotkeyExit' | 'hotkeyMouse' | 'hotkeyKeyboard' | 'hotkeyCursor';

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
  toastMsg.value = msg;
  setTimeout(() => (toastMsg.value = ''), 3200);
}

watch(() => appState.image, (val) => { loadPreviewAndTheme(val); }, { immediate: true });
watch(activeTab, (tab) => { pollingOptions.fetchLogs = (tab === 'diagnostics'); if (tab === 'diagnostics') refreshStatus(); });

const monitorLayout = computed(() => {
  const list = appState.monitors;
  if (!list.length) return [];
  const minX = Math.min(...list.map((m) => m.x));
  const minY = Math.min(...list.map((m) => m.y));
  const maxX = Math.max(...list.map((m) => m.x + m.width));
  const maxY = Math.max(...list.map((m) => m.y + m.height));
  const totalW = Math.max(1, maxX - minX);
  const totalH = Math.max(1, maxY - minY);
  const scale = Math.min(82 / totalW, 74 / totalH);
  const offsetX = (100 - totalW * scale) / 2;
  const offsetY = (100 - totalH * scale) / 2;
  return list.map((m, idx) => ({
    ...m, idx,
    style: { left: `${offsetX + (m.x - minX) * scale}%`, top: `${offsetY + (m.y - minY) * scale}%`, width: `${m.width * scale}%`, height: `${m.height * scale}%` },
  }));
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
  { id: 'nord',       name: 'Nord 极地蓝',      c1: '#1c2028', c2: '#2e3440', c3: '#5e81ac' },
  { id: 'aurora',     name: '极光蓝紫',         c1: '#0f172a', c2: '#3b82f6', c3: '#8b5cf6' },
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
      await selectBuiltinWall(presetWalls[0]); // 当前为纯黑时直接使用内置 Nord 极地蓝
    }
  } else {
    // 仅遮屏防窥：只改输入隔离策略，不动用户当前的壁纸和背景配色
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
    showToast('已更新壁纸并提取动态主题色');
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
  try { await invoke('run_elevated_installer'); showToast('已请求管理员权限执行安装与签名'); }
  catch (e: any) { showToast(String(e)); }
}
async function runTool(mode: 'mousetest' | 'keyboardtest' | 'restorecursor') {
  try {
    await invoke('launch_core', { mode });
    showToast(mode === 'restorecursor' ? '已恢复系统默认光标' : `已启动 20 秒 ${mode} 诊断，请看日志`);
  } catch (e: any) { showToast(String(e)); }
}

onMounted(async () => {
  const savedTheme = localStorage.getItem('ph_theme') as 'dark' | 'light' | null;
  if (savedTheme) { theme.value = savedTheme; document.documentElement.setAttribute('data-theme', savedTheme); getCurrentWindow().setTheme(savedTheme).catch(() => {}); }
  applyBgPreset(undefined, appState.image);
  applyBgPreset();
  window.addEventListener('keydown', handleRecordKeydown, true);
  runDoctor();
  panelHkErr.value = await invoke<string>('get_panel_hotkey_error');
});
onUnmounted(() => { window.removeEventListener('keydown', handleRecordKeydown, true); });
</script>

<template>
  <div class="shell">
    <aside class="sidebar" :class="{ collapsed }">
      <div class="logo-row">
        <div class="logo-mark">P</div>
        <div class="hide-col">
          <div style="font-weight:700;font-size:14.5px;">PrivacyHelper</div>
          <div style="font-size:11px;opacity:.65;">M3E · UIAccess Sidecar</div>
        </div>
      </div>

      <button class="nav-item" :class="{ active: activeTab === 'dashboard' }" @click="activeTab = 'dashboard'"><span>◫</span><span class="hide-col">控制台</span></button>
      <button class="nav-item" :class="{ active: activeTab === 'appearance' }" @click="activeTab = 'appearance'"><span>🖼</span><span class="hide-col">壁纸与预设</span></button>
      <button class="nav-item" :class="{ active: activeTab === 'hotkeys' }" @click="activeTab = 'hotkeys'"><span>⌨</span><span class="hide-col">快捷键</span></button>
      <button class="nav-item" :class="{ active: activeTab === 'doctor' }" @click="activeTab = 'doctor'"><span>🛡</span><span class="hide-col">环境自检</span></button>
      <button class="nav-item" :class="{ active: activeTab === 'diagnostics' }" @click="activeTab = 'diagnostics'"><span>⌘</span><span class="hide-col">诊断与日志</span></button>

      <div style="margin-top:auto;">
        <button class="btn btn-ghost" style="width:100%;padding:8px;justify-content:center;" @click="collapsed = !collapsed">
          <span>⇆</span><span class="hide-col">折叠边栏</span>
        </button>
      </div>
    </aside>

    <main class="main">
      <header class="topbar">
        <div>
          <h1 style="font-size:21px;font-weight:700;">
            {{ activeTab === 'dashboard' ? '控制台' : activeTab === 'appearance' ? '壁纸与预设' : activeTab === 'hotkeys' ? '全局快捷键' : activeTab === 'doctor' ? '环境自检' : '诊断与日志' }}
          </h1>
          <div style="font-size:12px;opacity:.68;margin-top:2px;">
            {{ appState.running ? `核心引擎运行中 · Band ${appState.windowBand} · UIAccess=${appState.uiAccess ? 1 : 0}` : `核心引擎待机中 · 全局开关: ${appState.hotkeyToggle}` }}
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
          <div class="card hero">
            <div>
              <h2 style="font-size:20px;font-weight:700;">
                {{ appState.running ? (appState.testMode ? `隐私屏安全测试中（剩余 ${appState.remainingSec}s）` : '物理屏幕隐私遮罩已激活') : '物理屏幕隐私保护待命中' }}
              </h2>
              <p style="font-size:13px;opacity:.8;margin-top:6px;">支持随时按 {{ appState.hotkeyToggle }} 一键开启/关闭；兼容的远程桌面可透过 WDA_EXCLUDEFROMCAPTURE 正常操控。</p>
            </div>
            <div style="display:flex;gap:10px;">
              <button class="btn btn-tonal" :disabled="appState.running" @click="toggleOverlayCore('test')">⏱ {{ appState.testMode ? `倒计时 ${appState.remainingSec}s` : '10 秒安全测试' }}</button>
              <button class="btn" :class="appState.running ? 'btn-danger' : 'btn-primary'" @click="toggleOverlayCore('run')">
                {{ appState.running ? `■ 退出隐私屏 (${appState.hotkeyExit})` : `▶ 启动隐私屏 (${appState.hotkeyToggle})` }}
              </button>
            </div>
          </div>

          <div class="card">
            <div style="font-weight:700;font-size:15px;margin-bottom:12px;">快速场景预设</div>
            <div class="presets-grid">
              <button class="preset-card" :class="{ selected: activePreset === 'unattended' }" @click="applyPreset('unattended')">
                <div style="font-weight:700;font-size:13.5px;">🌑 纯黑无人值守</div>
                <div style="font-size:12px;opacity:.72;margin-top:4px;">纯黑省电遮罩，全锁键鼠并隐藏光标</div>
              </button>
              <button class="preset-card" :class="{ selected: activePreset === 'wallpaper' }" @click="applyPreset('wallpaper')">
                <div style="font-weight:700;font-size:13.5px;">🖼 壁纸伪装模式</div>
                <div style="font-size:12px;opacity:.72;margin-top:4px;">显示自定义背景并动态匹配界面主题色</div>
              </button>
              <button class="preset-card" :class="{ selected: activePreset === 'peekonly' }" @click="applyPreset('peekonly')">
                <div style="font-weight:700;font-size:13.5px;">👀 仅遮屏防窥</div>
                <div style="font-size:12px;opacity:.72;margin-top:4px;">锁鼠标并隐藏光标，保留本地键盘操作</div>
              </button>
            </div>
          </div>

          <div class="dash-grid">
            <div class="card">
              <div style="font-weight:700;font-size:15px;margin-bottom:12px;">输入隔离与光标控制</div>
              <div class="tiles-grid">
                <div class="tile">
                  <div style="display:flex;justify-content:space-between;align-items:center;">
                    <span style="font-weight:600;font-size:13.5px;">阻断本地鼠标</span>
                    <label class="switch"><input type="checkbox" :checked="appState.blockMouse" @change="(e: any) => setSwitch('mouse', e.target.checked)" /><span class="slider"></span></label>
                  </div>
                  <div style="font-size:11.5px;opacity:.68;">{{ appState.hotkeyMouse }} · 拦截非注入事件</div>
                </div>
                <div class="tile">
                  <div style="display:flex;justify-content:space-between;align-items:center;">
                    <span style="font-weight:600;font-size:13.5px;">阻断本地键盘</span>
                    <label class="switch"><input type="checkbox" :checked="appState.blockKeyboard" @change="(e: any) => setSwitch('keyboard', e.target.checked)" /><span class="slider"></span></label>
                  </div>
                  <div style="font-size:11.5px;opacity:.68;">{{ appState.hotkeyKeyboard }} · 豁免控制热键</div>
                </div>
                <div class="tile wide">
                  <div>
                    <div style="font-weight:600;font-size:13.5px;">隐藏本地光标 ({{ appState.hotkeyCursor }})</div>
                    <div style="font-size:11.5px;opacity:.68;">{{ appState.cursorMode === 'magnify' ? 'Magnification API（推荐）' : '⚠ replace 模式重连后可能隐藏远控光标' }}</div>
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
              <div style="display:flex;justify-content:space-between;align-items:center;margin-bottom:12px;">
                <span style="font-weight:700;font-size:15px;">真实多显示器拓扑预览</span>
                <div class="segmented">
                  <button class="seg-btn" :class="{ active: perspective === 'local' }" @click="perspective = 'local'">物理屏视角</button>
                  <button class="seg-btn" :class="{ active: perspective === 'remote' }" @click="perspective = 'remote'">远控端视角</button>
                </div>
              </div>
              <div class="topo-stage">
                <div v-for="m in monitorLayout" :key="m.idx" class="topo-screen" :style="[m.style, perspective === 'remote' ? { background: 'linear-gradient(135deg,#1e293b,#0f172a)' } : {}]">
                  <img v-if="perspective === 'local' && previewDataUrl" :src="previewDataUrl" alt="" />
                  <span style="position:absolute;bottom:4px;left:5px;font-size:10px;background:rgba(0,0,0,0.65);color:#fff;padding:1px 5px;border-radius:4px;">{{ m.isPrimary ? '主屏' : '副屏' }} {{ m.width }}×{{ m.height }}</span>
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
            </div>
          </div>
          <div class="card">
            <div style="font-weight:700;font-size:15px;">界面背景底色（仅改变底色，保留原按钮质感）</div>
            <div style="font-size:12px;opacity:.7;margin-top:3px;margin-bottom:12px;">选「随壁纸自动」会根据下方壁纸取色；其余 7 款为固定协调暗色底</div>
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
            <div>
              <h2 style="font-size:18px;font-weight:700;">自定义全局快捷键</h2>
              <p style="font-size:12.5px;opacity:.8;margin-top:4px;">点击右侧按键胶囊后直接按下新组合键（需带 Ctrl 或 Alt，按 Esc 取消）。修改后 1 秒内热生效。</p>
            </div>
            <button class="btn btn-ghost" @click="resetDefaultHotkeys">↺ 恢复默认键位</button>
          </div>
          <div class="card" style="display:flex;flex-direction:column;gap:10px;">
            <div v-for="item in hotkeyItems" :key="item.key" style="display:flex;justify-content:space-between;align-items:center;padding:14px 16px;border-radius:18px;background:var(--m3-surface-high);border:1px solid var(--m3-outline);gap:12px;">
              <div>
                <div style="font-weight:600;font-size:14px;">{{ item.title }}</div>
                <div style="font-size:12px;opacity:.68;margin-top:2px;">{{ item.desc }}</div>
              </div>
              <button class="btn mono" :class="recordingKey === item.key ? 'btn-primary' : 'btn-tonal'" style="min-width:155px;justify-content:center;" @click="recordingKey = (recordingKey === item.key ? null : item.key)">
                {{ recordingKey === item.key ? '请按下组合键...' : appState[item.key] }}
              </button>
            </div>
          </div>
        </template>

        <template v-else-if="activeTab === 'doctor'">
          <div class="card hero">
            <div>
              <h2 style="font-size:18px;font-weight:700;">UIAccess 环境与签名自检 (Doctor)</h2>
              <p style="font-size:12.5px;opacity:.8;margin-top:4px;">需部署在受保护 Program Files 目录并完成本机受信任代码签名。</p>
            </div>
            <div style="display:flex;gap:10px;">
              <button class="btn btn-ghost" @click="runDoctor">重新检测</button>
              <button class="btn btn-primary" @click="runInstaller">⚡ 一键安装与签名</button>
            </div>
          </div>
          <div class="card" v-if="doctor" style="display:flex;flex-direction:column;gap:10px;">
            <div style="display:flex;justify-content:space-between;padding:12px;border-radius:16px;background:var(--m3-surface-high);">
              <div><b>安装目录</b><div class="mono" style="font-size:12px;opacity:.7;">{{ doctor.exePath }}</div></div>
              <span>{{ doctor.inProgramFiles ? '✅ 通过' : '❌ 需移入 Program Files' }}</span>
            </div>
            <div style="display:flex;justify-content:space-between;padding:12px;border-radius:16px;background:var(--m3-surface-high);">
              <div><b>Authenticode 代码签名</b><div class="mono" style="font-size:12px;opacity:.7;">{{ doctor.signatureMessage }}</div></div>
              <span>{{ doctor.signatureValid ? '✅ 有效' : '❌ 未签名或未信任' }}</span>
            </div>
            <div style="display:flex;justify-content:space-between;padding:12px;border-radius:16px;background:var(--m3-surface-high);">
              <div><b>Windows 版本 (19041+)</b><div class="mono" style="font-size:12px;opacity:.7;">支持 WDA_EXCLUDEFROMCAPTURE</div></div>
              <span>{{ doctor.windowsBuildOk ? '✅ 兼容' : '❌ 版本过低' }}</span>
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