import { ref } from 'vue';
import { invoke } from '@tauri-apps/api/core';

export interface BgPreset {
  id: string;
  name: string;
  dot: string;
  hue: number;
  surfaces?: [string, string, string, string]; // [sidebar, main, card, tile]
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

export const bgPresetId = ref(localStorage.getItem('ph_bg_preset') || 'auto');
export const currentHue = ref(222);
export const previewDataUrl = ref('');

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

    const matched = matchPresetByPath(filePath);
    if (matched) {
      applyBgPreset(undefined, filePath);
      return;
    }

    await new Promise<void>((resolve) => {
      const img = new Image();
      img.onload = () => {
        if (bgPresetId.value === 'auto') {
          const canvas = document.createElement('canvas');
          canvas.width = 32; canvas.height = 32;
          const ctx = canvas.getContext('2d');
          if (ctx) {
            ctx.drawImage(img, 0, 0, 32, 32);
            const d = ctx.getImageData(0, 0, 32, 32).data;
            let rS = 0, gS = 0, bS = 0, cnt = 0;
            for (let i = 0; i < d.length; i += 4) {
              if (Math.max(d[i], d[i + 1], d[i + 2]) - Math.min(d[i], d[i + 1], d[i + 2]) > 18) {
                rS += d[i]; gS += d[i + 1]; bS += d[i + 2]; cnt++;
              }
            }
            if (cnt) {
              const r = rS / cnt / 255, g = gS / cnt / 255, b = bS / cnt / 255;
              const max = Math.max(r, g, b), min = Math.min(r, g, b), diff = max - min;
              let h = 222;
              if (diff > 0) {
                const raw = max === r ? ((g - b) / diff + (g < b ? 6 : 0)) : max === g ? ((b - r) / diff + 2) : ((r - g) / diff + 4);
                h = Math.round(raw * 60);
              }
              applyDynamicHue(h);
            }
          }
        }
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