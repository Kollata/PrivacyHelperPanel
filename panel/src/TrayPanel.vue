<script setup lang="ts">
import { onMounted, onUnmounted, watch } from 'vue';
import { invoke } from '@tauri-apps/api/core';
import { appState, pollingOptions, refreshStatus, usePrivacyPolling, toggleOverlayCore, setSwitch } from './composables/usePrivacyBackend';
import { applyBgPreset } from './composables/useDynamicTheme';

usePrivacyPolling({ startPaused: true });
watch(() => appState.image, (img) => applyBgPreset(undefined, img), { immediate: true });

function syncThemeFromStorage() {
  const t = localStorage.getItem('ph_theme') || 'dark';
  document.documentElement.setAttribute('data-theme', t);
  applyBgPreset(localStorage.getItem('ph_bg_preset') || 'auto', appState.image);
}

function onStorage(e: StorageEvent) {
  if (e.key === 'ph_bg_preset' || e.key === 'ph_theme') syncThemeFromStorage();
}

function onBlur() { pollingOptions.paused = true; }
function onFocus() { pollingOptions.paused = false; void refreshStatus(true); }

onMounted(() => {
  document.documentElement.classList.add('tray-mode');
  syncThemeFromStorage();
  window.addEventListener('storage', onStorage);
  window.addEventListener('blur', onBlur);
  window.addEventListener('focus', onFocus);
});
onUnmounted(() => {
  window.removeEventListener('storage', onStorage);
  window.removeEventListener('blur', onBlur);
  window.removeEventListener('focus', onFocus);
});

async function restoreCursor() { await invoke('launch_core', { mode: 'restorecursor' }); }
async function openMain() { await invoke('show_main_window'); }
</script>

<template>
  <div style="height:100vh;padding:10px;">
    <div style="height:100%;border-radius:26px;padding:16px;background:color-mix(in srgb, var(--m3-surface-mid) 92%, transparent);backdrop-filter:blur(24px);border:1px solid var(--m3-outline);display:flex;flex-direction:column;gap:10px;box-shadow:0 18px 42px rgba(0,0,0,0.45);">
      <div style="display:flex;justify-content:space-between;align-items:center;">
        <div style="display:flex;align-items:center;gap:8px;font-weight:700;font-size:13.5px;">
          <span style="width:9px;height:9px;border-radius:50%;" :style="{ background: appState.running ? '#10b981' : '#71717a' }"></span>
          <span>PrivacyHelper</span>
        </div>
        <button class="btn btn-ghost" style="padding:4px 10px;font-size:11.5px;" @click="openMain">主界面 ↗</button>
      </div>

      <button class="btn" :class="appState.running ? 'btn-danger' : 'btn-primary'" style="width:100%;justify-content:center;" @click="toggleOverlayCore('run')">
        {{ appState.running ? `■ 退出隐私屏 (${appState.hotkeyToggle})` : `▶ 开启隐私屏 (${appState.hotkeyToggle})` }}
      </button>

      <div style="display:flex;justify-content:space-between;align-items:center;padding:8px 12px;border-radius:14px;background:var(--m3-surface-high);font-size:12px;">
        <span>阻断鼠标 ({{ appState.hotkeyMouse }})</span>
        <label class="switch"><input type="checkbox" :checked="appState.blockMouse" @change="(e: any) => setSwitch('mouse', e.target.checked)" /><span class="slider"></span></label>
      </div>
      <div style="display:flex;justify-content:space-between;align-items:center;padding:8px 12px;border-radius:14px;background:var(--m3-surface-high);font-size:12px;">
        <span>阻断键盘 ({{ appState.hotkeyKeyboard }})</span>
        <label class="switch"><input type="checkbox" :checked="appState.blockKeyboard" @change="(e: any) => setSwitch('keyboard', e.target.checked)" /><span class="slider"></span></label>
      </div>
      <div style="display:flex;justify-content:space-between;align-items:center;padding:8px 12px;border-radius:14px;background:var(--m3-surface-high);font-size:12px;">
        <span>隐藏光标 ({{ appState.hotkeyCursor }})</span>
        <label class="switch"><input type="checkbox" :checked="appState.hideCursor" @change="(e: any) => setSwitch('cursor', e.target.checked)" /><span class="slider"></span></label>
      </div>

      <div style="margin-top:auto;display:flex;gap:8px;">
        <button class="btn btn-tonal" style="flex:1;padding:8px;justify-content:center;font-size:12px;" @click="toggleOverlayCore('test')">10s 测试</button>
        <button class="btn btn-ghost" style="flex:1;padding:8px;justify-content:center;font-size:12px;" @click="restoreCursor">恢复光标</button>
      </div>
    </div>
  </div>
</template>