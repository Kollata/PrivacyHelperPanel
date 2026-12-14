import { ref } from 'vue';
import { invoke } from '@tauri-apps/api/core';

export interface BgPreset {
  id: string;
  name: string;
  dot: string;
  hue: number;
  surfaces?: [string, string, string, string];
}

export interface LocalWallHistoryItem {
  path: string;
  name: string;
  thumb: string;
  hue: number;
  lastCheckedAt: number;
}

export interface RemoteWallState {
  kind: 'image' | 'color' | 'none';
  thumb: string;
  color: string;
  signature: string;
}

interface DesktopWallpaperPayload {
  changed: boolean;
  kind: 'image' | 'color' | 'none';
  dataUrl: string;
  color: string;
  signature: string;
}

export const BG_PRESETS: BgPreset[] = [
  { id: 'auto', name: '随壁纸自动', dot: 'linear-gradient(135deg,#3b82f6,#8b5cf6)', hue: 222 },
  { id: 'oled', name: 'OLED 曜石黑', dot: '#09090b', hue: 222, surfaces: ['#000000', '#09090b', '#121216', '#1a1a21'] },
  { id: 'nord', name: 'Nord 极地蓝', dot: '#88c0d0', hue: 215, surfaces: ['#1c2028', '#242933', '#2e3440', '#38404e'] },
  { id: 'aurora', name: '极光蓝紫', dot: '#6366f1', hue: 228, surfaces: ['#0c1120', '#12182b', '#192238', '#222d48'] },
  { id: 'forest', name: '森系深翠', dot: '#10b981', hue: 158, surfaces: ['#09100e', '#0e1714', '#15221d', '#1d2e27'] },
  { id: 'sunset', name: '落日琥珀', dot: '#f97316', hue: 22, surfaces: ['#160d0b', '#1f1310', '#291a16', '#36231e'] },
  { id: 'sakura', name: 'V+ 樱花暗夜', dot: '#F472B6', hue: 330, surfaces: ['#120c14', '#18101b', '#211726', '#2b1f31'] },
  { id: 'foundation', name: 'Foundation 蓝', dot: '#3B82F6', hue: 220, surfaces: ['#080b14', '#0e1424', '#162036', '#1e2b45'] },
  { id: 'mocha', name: 'Catppuccin Mocha', dot: '#cba6f7', hue: 245, surfaces: ['#11111b', '#181825', '#1e1e2e', '#28283d'] },
  { id: 'rosepine', name: 'Rosé Pine', dot: '#eb6f92', hue: 252, surfaces: ['#14121d', '#191724', '#211f30', '#2b283d'] },
];

const HISTORY_KEY = 'ph_wall_history';
const REMOTE_WALL_KEY = 'ph_remote_wall_cache';
const MAX_WALL_HISTORY = 8;
const ONE_HOUR_MS = 60 * 60 * 1000;

function loadWallHistory(): LocalWallHistoryItem[] {
  try {
    const raw = localStorage.getItem(HISTORY_KEY);
    if (!raw) return [];
    const parsed = JSON.parse(raw);
    return Array.isArray(parsed) ? parsed.filter((x) => x && typeof x.path === 'string' && typeof x.thumb === 'string') : [];
  } catch {
    return [];
  }
}

function persistWallHistory(items: LocalWallHistoryItem[]) {
  try {
    localStorage.setItem(HISTORY_KEY, JSON.stringify(items.slice(0, MAX_WALL_HISTORY)));
  } catch {
    // 忽略配额异常
  }
}

function loadRemoteWallCache(): RemoteWallState {
  try {
    const raw = localStorage.getItem(REMOTE_WALL_KEY);
    if (!raw) return { kind: 'none', thumb: '', color: '', signature: '' };
    const parsed = JSON.parse(raw);
    return {
      kind: parsed?.kind === 'image' || parsed?.kind === 'color' ? parsed.kind : 'none',
      thumb: typeof parsed?.thumb === 'string' ? parsed.thumb : '',
      color: typeof parsed?.color === 'string' ? parsed.color : '',
      signature: typeof parsed?.signature === 'string' ? parsed.signature : '',
    };
  } catch {
    return { kind: 'none', thumb: '', color: '', signature: '' };
  }
}

function persistRemoteWallCache(state: RemoteWallState) {
  try {
    localStorage.setItem(REMOTE_WALL_KEY, JSON.stringify(state));
  } catch {
    // 忽略配额异常
  }
}

export const bgPresetId = ref(localStorage.getItem('ph_bg_preset') || 'auto');
export const currentHue = ref(222);
export const previewDataUrl = ref('');
export const localWallHistory = ref<LocalWallHistoryItem[]>(loadWallHistory());
export const remoteWallpaper = ref<RemoteWallState>(loadRemoteWallCache());

export function applyDynamicHue(hue: number) {
  currentHue.value = hue;
  document.documentElement.style.setProperty('--m3-hue', String(hue));
}

function applySurfacePreset(preset?: BgPreset) {
  const isLight = document.documentElement.getAttribute('data-theme') === 'light';
  const r = document.documentElement.style;
  if (isLight || !preset || !preset.surfaces) {
    r.removeProperty('--m3-surface');
    r.removeProperty('--m3-surface-low');
    r.removeProperty('--m3-surface-mid');
    r.removeProperty('--m3-surface-high');
    if (preset) applyDynamicHue(preset.hue);
    return;
  }
  const [s0, s1, s2, s3] = preset.surfaces;
  r.setProperty('--m3-surface', s0);
  r.setProperty('--m3-surface-low', s1);
  r.setProperty('--m3-surface-mid', s2);
  r.setProperty('--m3-surface-high', s3);
  applyDynamicHue(preset.hue);
}

function matchPresetByPath(filePath: string): BgPreset | undefined {
  const norm = filePath.toLowerCase().replace(/\//g, '\\');
  return BG_PRESETS.find((p) => p.surfaces && norm.endsWith(`\\${p.id}.png`));
}

function isBuiltinPresetFile(filePath: string): boolean {
  const norm = filePath.toLowerCase().replace(/\//g, '\\');
  return norm.includes('\\privacyhelper\\presets\\') && Boolean(matchPresetByPath(filePath));
}

export function applyBgPreset(id?: string, currentImagePath = '') {
  if (id) {
    bgPresetId.value = id;
    localStorage.setItem('ph_bg_preset', id);
  }
  if (bgPresetId.value === 'auto') {
    const matched = currentImagePath ? matchPresetByPath(currentImagePath) : undefined;
    if (matched) {
      applySurfacePreset(matched);
    } else {
      applySurfacePreset(undefined);
      if (!currentImagePath) applyDynamicHue(222);
    }
    return;
  }
  const preset = BG_PRESETS.find((p) => p.id === bgPresetId.value);
  applySurfacePreset(preset);
}

function extractHueFromImage(img: HTMLImageElement): number {
  const canvas = document.createElement('canvas');
  canvas.width = 32; canvas.height = 32;
  const ctx = canvas.getContext('2d');
  if (!ctx) return 222;
  ctx.drawImage(img, 0, 0, 32, 32);
  const d = ctx.getImageData(0, 0, 32, 32).data;
  let rS = 0, gS = 0, bS = 0, cnt = 0;
  for (let i = 0; i < d.length; i += 4) {
    if (Math.max(d[i], d[i + 1], d[i + 2]) - Math.min(d[i], d[i + 1], d[i + 2]) > 18) {
      rS += d[i]; gS += d[i + 1]; bS += d[i + 2]; cnt++;
    }
  }
  if (!cnt) return 222;
  const r = rS / cnt / 255, g = gS / cnt / 255, b = bS / cnt / 255;
  const max = Math.max(r, g, b), min = Math.min(r, g, b), diff = max - min;
  if (diff <= 0) return 222;
  const raw = max === r ? ((g - b) / diff + (g < b ? 6 : 0)) : max === g ? ((b - r) / diff + 2) : ((r - g) / diff + 4);
  return Math.round(raw * 60);
}

function createCoverThumb(img: HTMLImageElement, targetW: number, targetH: number, quality: number): string {
  const canvas = document.createElement('canvas');
  canvas.width = targetW; canvas.height = targetH;
  const ctx = canvas.getContext('2d');
  if (!ctx) return '';
  const iw = Math.max(1, img.naturalWidth || img.width);
  const ih = Math.max(1, img.naturalHeight || img.height);
  const scale = Math.max(targetW / iw, targetH / ih);
  const dw = iw * scale;
  const dh = ih * scale;
  ctx.drawImage(img, (targetW - dw) / 2, (targetH - dh) / 2, dw, dh);
  return canvas.toDataURL('image/jpeg', quality);
}

function saveImageToHistory(filePath: string, img: HTMLImageElement, hue: number) {
  if (!filePath || isBuiltinPresetFile(filePath)) return;
  const thumb = createCoverThumb(img, 240, 150, 0.72);
  if (!thumb) return;
  const fileName = filePath.split(/[/\\]/).pop() || filePath;
  const normKey = filePath.toLowerCase();
  const next: LocalWallHistoryItem[] = [
    { path: filePath, name: fileName, thumb, hue, lastCheckedAt: Date.now() },
    ...localWallHistory.value.filter((item) => item.path.toLowerCase() !== normKey),
  ].slice(0, MAX_WALL_HISTORY);
  localWallHistory.value = next;
  persistWallHistory(next);
}

export function removeLocalWallHistory(filePath: string) {
  const normKey = filePath.toLowerCase();
  localWallHistory.value = localWallHistory.value.filter((item) => item.path.toLowerCase() !== normKey);
  persistWallHistory(localWallHistory.value);
}

let pruningHistory = false;
export async function pruneLocalWallHistory(force = false) {
  if (pruningHistory || !localWallHistory.value.length) return;
  const now = Date.now();
  const stale = localWallHistory.value.filter((item) => force || now - item.lastCheckedAt >= ONE_HOUR_MS);
  if (!stale.length) return;

  pruningHistory = true;
  try {
    const aliveList = await invoke<string[]>('check_files_exist', { paths: stale.map((item) => item.path) });
    const aliveSet = new Set(aliveList.map((p) => p.toLowerCase()));
    const staleSet = new Set(stale.map((item) => item.path.toLowerCase()));
    const updated = localWallHistory.value
      .filter((item) => !staleSet.has(item.path.toLowerCase()) || aliveSet.has(item.path.toLowerCase()))
      .map((item) => (staleSet.has(item.path.toLowerCase()) ? { ...item, lastCheckedAt: now } : item));
    localWallHistory.value = updated;
    persistWallHistory(updated);
  } catch {
    // 校验失败时保留现状
  } finally {
    pruningHistory = false;
  }
}

let lastRemoteCheckAt = 0;
let fetchingRemoteWall = false;
export async function refreshRemoteDesktopWallpaper(force = false) {
  const now = Date.now();
  if (fetchingRemoteWall || (!force && now - lastRemoteCheckAt < 5000)) return;
  fetchingRemoteWall = true;
  lastRemoteCheckAt = now;
  try {
    const res = await invoke<DesktopWallpaperPayload>('get_desktop_wallpaper', {
      cachedSig: remoteWallpaper.value.signature || null,
    });
    if (!res.changed) return;
    if (res.kind === 'color') {
      const next: RemoteWallState = { kind: 'color', thumb: '', color: res.color, signature: res.signature };
      remoteWallpaper.value = next;
      persistRemoteWallCache(next);
      return;
    }
    if (res.kind === 'image' && res.dataUrl) {
      await new Promise<void>((resolve) => {
        const img = new Image();
        img.onload = () => {
          const thumb = createCoverThumb(img, 480, 270, 0.78);
          if (thumb) {
            const next: RemoteWallState = { kind: 'image', thumb, color: '', signature: res.signature };
            remoteWallpaper.value = next;
            persistRemoteWallCache(next);
          }
          resolve();
        };
        img.onerror = () => resolve();
        img.src = res.dataUrl;
      });
    }
  } catch {
    // 读取失败时保留最近一次缓存壁纸
  } finally {
    fetchingRemoteWall = false;
  }
}

export async function loadPreviewAndTheme(filePath: string) {
  if (!filePath) {
    previewDataUrl.value = '';
    applyBgPreset(undefined, '');
    return;
  }
  try {
    const dataUrl = await invoke<string>('read_image_preview', { path: filePath });
    previewDataUrl.value = dataUrl;
    if (!dataUrl) {
      applyBgPreset(undefined, '');
      return;
    }

    const matched = isBuiltinPresetFile(filePath) ? matchPresetByPath(filePath) : undefined;
    if (matched) {
      applyBgPreset(undefined, filePath);
      return;
    }

    await new Promise<void>((resolve) => {
      const img = new Image();
      img.onload = () => {
        const h = extractHueFromImage(img);
        if (bgPresetId.value === 'auto') {
          applyDynamicHue(h);
        }
        saveImageToHistory(filePath, img, h);
        applyBgPreset(undefined, filePath);
        resolve();
      };
      img.onerror = () => resolve();
      img.src = dataUrl;
    });
  } catch {
    previewDataUrl.value = '';
    applyBgPreset(undefined, '');
  }
}