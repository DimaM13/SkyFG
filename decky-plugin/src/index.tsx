import React, { useEffect, useState, useCallback, useMemo } from 'react';
import {
  definePlugin,
  callable,
  toaster,
} from '@decky/api';
import {
  PanelSection,
  PanelSectionRow,
  ToggleField,
  SliderField,
  DropdownItem,
  ButtonItem,
  ConfirmModal,
  TextField,
  showModal,
  staticClasses,
} from '@decky/ui';
import { FaBolt } from 'react-icons/fa';

interface SkyFgConfig {
  enabled: boolean;
  policy: 'fixed' | 'adaptive';
  multiplier: number;
  adaptiveTargetFps: number;
  flowScalePercent: number;
  hudProtect: number;
  compareMode: boolean;
  allowHdr: boolean;
  presentMode: 'auto' | 'fifo' | 'mailbox' | 'immediate';
  maxRefreshHz: number;
  sourceFpsCap: number;
  diagnostics: boolean;
}

interface LiveStatus {
  version?: string;
  active: boolean;
  hdr?: boolean;
  compareMode?: boolean;
  width?: number;
  height?: number;
  flowScalePercent?: number;
  activeMultiplier?: number;
  sourceFps?: number;
  outputFps?: number;
  gpuMs?: number;
  policy?: string;
  gpu?: string;
  format?: string;
  state?: string;
}

interface EnvStatus {
  version: string;
  layerInstalled: boolean;
  layerPath: string;
  logPath?: string;
  launcherInstalled: boolean;
  bundledReady: boolean;
  needsUpdate: boolean;
  launchOption: string;
}

interface ActionResult {
  ok: boolean;
  message: string;
  env?: EnvStatus;
}

interface InstalledGame {
  appId: number;
  name: string;
  isShortcut: boolean;
}

const getConfig = callable<[], SkyFgConfig>('get_config');
const saveConfig = callable<[Partial<SkyFgConfig>], SkyFgConfig>('save_config');
const resetConfig = callable<[], SkyFgConfig>('reset_config');
const getLiveStatus = callable<[], LiveStatus>('get_live_status');
const getEnvironment = callable<[], EnvStatus>('get_environment');
const installLayer = callable<[], ActionResult>('install_layer');
const uninstallLayer = callable<[], ActionResult>('uninstall_layer');
const copyClipboardBackend = callable<[string], { ok: boolean; tool?: string }>('copy_to_clipboard');

const STATE_LABELS: Record<string, string> = {
  generating: 'Активно',
  warmup: 'Прогрев',
  disabled: 'Выключено',
  hdr_disabled: 'HDR отключён',
  passthrough: 'Без генерации',
  idle: 'Ожидание игры',
  init_failed: 'Ошибка слоя',
};

const PRESET_MAP: Record<string, { label: string; patch: Partial<SkyFgConfig> }> = {
  deck60: {
    label: 'Steam Deck 60 FPS (30→60)',
    patch: {
      enabled: true,
      policy: 'fixed',
      multiplier: 2,
      flowScalePercent: 50,
      hudProtect: 0.85,
      maxRefreshHz: 60,
      sourceFpsCap: 30,
      presentMode: 'fifo',
    },
  },
  oled90: {
    label: 'Deck OLED 90 FPS (30→90)',
    patch: {
      enabled: true,
      policy: 'fixed',
      multiplier: 3,
      flowScalePercent: 45,
      hudProtect: 0.85,
      maxRefreshHz: 90,
      sourceFpsCap: 30,
      presentMode: 'fifo',
    },
  },
  oled45: {
    label: 'Deck OLED 90 FPS (45→90)',
    patch: {
      enabled: true,
      policy: 'fixed',
      multiplier: 2,
      flowScalePercent: 50,
      hudProtect: 0.85,
      maxRefreshHz: 90,
      sourceFpsCap: 45,
      presentMode: 'fifo',
    },
  },
  fast15w: {
    label: '15W Макс. скорость (35%)',
    patch: {
      enabled: true,
      policy: 'fixed',
      multiplier: 2,
      flowScalePercent: 35,
      hudProtect: 0.85,
      maxRefreshHz: 60,
      sourceFpsCap: 30,
      presentMode: 'fifo',
    },
  },
  adapt60: {
    label: 'Адаптивный 60 FPS',
    patch: {
      enabled: true,
      policy: 'adaptive',
      adaptiveTargetFps: 60,
      flowScalePercent: 50,
      hudProtect: 0.85,
      maxRefreshHz: 60,
      sourceFpsCap: 0,
      presentMode: 'fifo',
    },
  },
  adapt90: {
    label: 'Адаптивный 90 FPS',
    patch: {
      enabled: true,
      policy: 'adaptive',
      adaptiveTargetFps: 90,
      flowScalePercent: 45,
      hudProtect: 0.85,
      maxRefreshHz: 90,
      sourceFpsCap: 0,
      presentMode: 'fifo',
    },
  },
};

/**
 * Reliable SteamOS Game Mode clipboard copy:
 * Uses document.execCommand('copy') on a focused <input> FIRST (works inside Steam CEF where
 * navigator.clipboard.writeText rejects silently), plus backend wl-copy/xclip fallback.
 */
async function copyTextSteamDeck(text: string): Promise<boolean> {
  let ok = false;

  const input = document.createElement('input');
  input.type = 'text';
  input.value = text;
  input.setAttribute('readonly', '');
  input.style.position = 'fixed';
  input.style.top = '0';
  input.style.left = '-9999px';
  input.style.opacity = '0';
  document.body.appendChild(input);

  try {
    input.focus();
    input.select();
    input.setSelectionRange(0, text.length);
    try {
      ok = document.execCommand('copy');
    } catch {
      ok = false;
    }
  } finally {
    document.body.removeChild(input);
  }

  if (!ok && navigator.clipboard?.writeText) {
    try {
      await navigator.clipboard.writeText(text);
      ok = true;
    } catch {
      ok = false;
    }
  }

  // Also sync OS clipboard via backend wl-copy / xclip so desktop/virtual-keyboard paste works
  try {
    const res = await copyClipboardBackend(text);
    if (res?.ok) ok = true;
  } catch {
    // ignore backend errors if CEF copy already succeeded
  }

  return ok;
}

// ==================== Steam Launch Options Helpers ====================

function getSteamAppsApi(): any {
  return (globalThis as any).SteamClient?.Apps;
}

function getInstalledSteamGames(): InstalledGame[] {
  const store = (globalThis as any).collectionStore;
  const rawApps = [
    ...(store?.localGamesCollection?.allApps ?? []),
    ...(store?.deckDesktopApps?.allApps ?? []),
  ];
  const map = new Map<number, InstalledGame & { sortKey: string }>();
  for (const app of rawApps) {
    const appId = Number(app?.appid);
    if (!Number.isInteger(appId) || appId <= 0 || map.has(appId)) continue;
    const isShortcut =
      app.app_type === 1073741824 ||
      (typeof app.BIsShortcut === 'function' && app.BIsShortcut());
    if (!isShortcut && app.app_type !== undefined && app.app_type !== 1) continue;
    const name = (app.display_name || String(appId)).trim();
    map.set(appId, {
      appId,
      name,
      isShortcut,
      sortKey: (app.sort_as || name).toLocaleLowerCase(),
    });
  }
  return [...map.values()]
    .sort((a, b) => a.sortKey.localeCompare(b.sortKey))
    .map(({ appId, name, isShortcut }) => ({ appId, name, isShortcut }));
}

function canEditSteamLaunchOptions(): boolean {
  const apps = getSteamAppsApi();
  return (
    typeof apps?.RegisterForAppDetails === 'function' &&
    typeof apps?.SetAppLaunchOptions === 'function'
  );
}

function hasSkyFgInOptions(opts: string): boolean {
  return /(^|\s)(?:[^\s]*\/)?skyfg-run(\s|$)/.test(opts);
}

function toggleSkyFgInOptions(opts: string, launcherPath: string, enable: boolean): string {
  const trimmed = (opts || '').trim();
  if (enable) {
    if (hasSkyFgInOptions(trimmed)) return trimmed;
    if (!trimmed) return `${launcherPath} %command%`;
    if (trimmed.includes('%command%')) {
      return `${launcherPath} ${trimmed}`;
    }
    return `${launcherPath} %command% ${trimmed}`;
  } else {
    if (!trimmed) return '';
    let cleaned = trimmed
      .replace(/(^|\s)(?:[^\s]*\/)?skyfg-run(?=\s|$)/g, ' ')
      .replace(/\s+/g, ' ')
      .trim();
    if (cleaned === '%command%') cleaned = '';
    return cleaned;
  }
}

const GameRow: React.FC<{ game: InstalledGame; launcherPath: string }> = ({ game, launcherPath }) => {
  const [launchOpts, setLaunchOpts] = useState<string | null>(null);

  useEffect(() => {
    const apps = getSteamAppsApi();
    if (!apps?.RegisterForAppDetails) return undefined;
    let alive = true;
    const reg = apps.RegisterForAppDetails(game.appId, (details: any) => {
      if (!alive) return;
      const val = game.isShortcut ? details?.strShortcutLaunchOptions : details?.strLaunchOptions;
      if (typeof val === 'string') setLaunchOpts(val);
    });
    return () => {
      alive = false;
      reg?.unregister?.();
    };
  }, [game.appId, game.isShortcut]);

  const enabled = launchOpts !== null ? hasSkyFgInOptions(launchOpts) : false;

  const onToggle = (next: boolean) => {
    const apps = getSteamAppsApi();
    const setter = game.isShortcut ? apps?.SetShortcutLaunchOptions : apps?.SetAppLaunchOptions;
    if (typeof setter !== 'function') return;
    const updated = toggleSkyFgInOptions(launchOpts || '', launcherPath, next);
    setLaunchOpts(updated);
    setter.call(apps, game.appId, updated);
    toaster.toast({
      title: 'SkyFG',
      body: next ? `Добавлено в «${game.name}»` : `Убрано из «${game.name}»`,
    });
  };

  return (
    <ToggleField
      label={game.name}
      description={
        launchOpts === null
          ? 'Загрузка...'
          : enabled
            ? 'SkyFG включён в параметрах запуска'
            : game.isShortcut
              ? 'Сторонняя игра'
              : 'Выключено'
      }
      disabled={launchOpts === null}
      checked={enabled}
      onChange={onToggle}
    />
  );
};

const ManageGamesModal: React.FC<{ launcherPath: string; closeModal?: () => void }> = ({
  launcherPath,
  closeModal,
}) => {
  const [query, setQuery] = useState('');
  const allGames = useMemo(() => getInstalledSteamGames(), []);
  const filtered = useMemo(() => {
    const q = query.trim().toLocaleLowerCase();
    if (!q) return allGames;
    return allGames.filter((g) => g.name.toLocaleLowerCase().includes(q));
  }, [allGames, query]);

  return (
    <ConfirmModal
      strTitle="Добавить SkyFG в игры Steam"
      strOKButtonText="Готово"
      bAlertDialog
      onOK={closeModal}
      onCancel={closeModal}
    >
      <div style={{ display: 'flex', flexDirection: 'column', gap: '8px', maxHeight: '60vh' }}>
        <TextField
          label="Поиск игры"
          value={query}
          onChange={(e) => setQuery(e.target.value)}
        />
        <div style={{ overflowY: 'auto', maxHeight: '42vh', paddingRight: '4px' }}>
          {filtered.length === 0 ? (
            <div style={{ fontSize: '12px', opacity: 0.7, padding: '12px 0' }}>
              Установленные игры не найдены.
            </div>
          ) : (
            filtered.map((game) => (
              <GameRow key={game.appId} game={game} launcherPath={launcherPath} />
            ))
          )}
        </div>
      </div>
    </ConfirmModal>
  );
};

// ==================== Main QAM Panel ====================

const Content: React.FC = () => {
  const [cfg, setCfg] = useState<SkyFgConfig | null>(null);
  const [status, setStatus] = useState<LiveStatus>({ active: false, state: 'idle' });
  const [env, setEnv] = useState<EnvStatus | null>(null);
  const [busy, setBusy] = useState(false);
  const [copied, setCopied] = useState(false);
  const [selectedPreset, setSelectedPreset] = useState<string>('deck60');

  const refreshAll = useCallback(() => {
    getConfig().then(setCfg).catch(() => {});
    getEnvironment().then(setEnv).catch(() => {});
    getLiveStatus().then(setStatus).catch(() => {});
  }, []);

  useEffect(() => {
    refreshAll();
    const timer = window.setInterval(() => {
      getLiveStatus().then(setStatus).catch(() => {});
    }, 1000);
    return () => window.clearInterval(timer);
  }, [refreshAll]);

  const update = useCallback((patch: Partial<SkyFgConfig>) => {
    setCfg((prev) => (prev ? { ...prev, ...patch } : prev));
    saveConfig(patch).then(setCfg).catch(() => {});
  }, []);

  const handleSelectPreset = useCallback(
    (presetId: string) => {
      const preset = PRESET_MAP[presetId];
      if (!preset) return;
      setSelectedPreset(presetId);
      update(preset.patch);
      toaster.toast({ title: 'SkyFG', body: `Пресет: ${preset.label}` });
    },
    [update]
  );

  const handleInstall = useCallback(async () => {
    setBusy(true);
    try {
      const res = await installLayer();
      if (res.env) setEnv(res.env);
      toaster.toast({ title: 'SkyFG', body: res.message });
    } catch (e) {
      toaster.toast({ title: 'SkyFG', body: `Ошибка установки: ${String(e)}` });
    } finally {
      setBusy(false);
    }
  }, []);

  const handleUninstall = useCallback(async () => {
    setBusy(true);
    try {
      const res = await uninstallLayer();
      if (res.env) setEnv(res.env);
      toaster.toast({ title: 'SkyFG', body: res.message });
    } catch (e) {
      toaster.toast({ title: 'SkyFG', body: `Ошибка удаления: ${String(e)}` });
    } finally {
      setBusy(false);
    }
  }, []);

  const handleReset = useCallback(async () => {
    const next = await resetConfig();
    setCfg(next);
    toaster.toast({ title: 'SkyFG', body: 'Настройки сброшены' });
  }, []);

  const handleCopyLaunch = useCallback(async () => {
    const cmd = env?.launchOption || '/home/deck/.local/bin/skyfg-run %command%';
    const ok = await copyTextSteamDeck(cmd);
    if (ok) {
      setCopied(true);
      window.setTimeout(() => setCopied(false), 2000);
      toaster.toast({ title: 'SkyFG', body: 'Команда скопирована в буфер!' });
    } else {
      toaster.toast({ title: 'SkyFG', body: 'Используйте «Добавить в игры Steam» выше' });
    }
  }, [env]);

  const handleOpenGamesModal = useCallback(() => {
    const launcherPath = env?.launchOption
      ? env.launchOption.replace(/\s+%command%\s*$/, '')
      : '/home/deck/.local/bin/skyfg-run';
    showModal(<ManageGamesModal launcherPath={launcherPath} />);
  }, [env]);

  if (!cfg) {
    return (
      <PanelSection title="SkyFG">
        <PanelSectionRow>
          <div style={{ fontSize: '12px', opacity: 0.8 }}>Загрузка SkyFG...</div>
        </PanelSectionRow>
      </PanelSection>
    );
  }

  const srcFps = Math.round(status.sourceFps || 0);
  const outFps = Math.round(status.outputFps || 0);
  const stateText = STATE_LABELS[status.state || 'idle'] || status.state || 'Ожидание игры';
  const steamApiReady = canEditSteamLaunchOptions();

  return (
    <>
      {/* 1. Live Status Card (strictly 100% box-sizing, zero horizontal overflow) */}
      <PanelSection title={`SkyFG v${env?.version || '1.0.3'}`}>
        <PanelSectionRow>
          <div
            style={{
              width: '100%',
              boxSizing: 'border-box',
              overflow: 'hidden',
              padding: '8px 10px',
              borderRadius: '8px',
              background: status.active ? 'rgba(56, 189, 248, 0.14)' : 'rgba(255, 255, 255, 0.06)',
              border: status.active
                ? '1px solid rgba(56, 189, 248, 0.35)'
                : '1px solid rgba(255, 255, 255, 0.12)',
              fontSize: '12px',
              lineHeight: 1.45,
            }}
          >
            <div style={{ display: 'flex', justifyContent: 'space-between', alignItems: 'center', gap: '6px' }}>
              <strong style={{ color: status.active ? '#7dd3fc' : '#e2e8f0', minWidth: 0 }}>
                {status.active ? `● ${stateText} ${status.activeMultiplier || cfg.multiplier}x` : `○ ${stateText}`}
              </strong>
              {status.active && srcFps > 0 ? (
                <span style={{ fontFamily: 'monospace', fontWeight: 700, color: '#fbbf24', flexShrink: 0 }}>
                  {srcFps}→{outFps}
                </span>
              ) : null}
            </div>
            {status.width && status.height ? (
              <div style={{ opacity: 0.82, fontSize: '11px', marginTop: 2, wordBreak: 'break-word' }}>
                {status.width}×{status.height} • {status.format || 'SDR'}
                {status.hdr ? ' • HDR' : ''}
                {status.gpuMs ? ` • ${status.gpuMs.toFixed(1)} мс` : ''}
                {status.compareMode ? ' • Сравнение' : ''}
              </div>
            ) : (
              <div style={{ opacity: 0.72, fontSize: '11px', marginTop: 2 }}>
                Добавьте SkyFG в игру ниже и запустите её
              </div>
            )}
          </div>
        </PanelSectionRow>

        {env && (!env.layerInstalled || env.needsUpdate) ? (
          <PanelSectionRow>
            <ButtonItem layout="below" disabled={busy} onClick={handleInstall}>
              {busy
                ? 'Установка...'
                : env.needsUpdate
                  ? `Обновить слой до v${env.version}`
                  : `Установить слой v${env.version}`}
            </ButtonItem>
          </PanelSectionRow>
        ) : null}

        {steamApiReady ? (
          <PanelSectionRow>
            <ButtonItem layout="below" onClick={handleOpenGamesModal}>
              Добавить SkyFG в игры Steam
            </ButtonItem>
          </PanelSectionRow>
        ) : null}
      </PanelSection>

      {/* 2. Main Live Controls (100% native full-width QAM rows) */}
      <PanelSection title="Генерация кадров">
        <PanelSectionRow>
          <ToggleField
            label="Включить SkyFG"
            description="Меняется на лету без перезапуска"
            checked={cfg.enabled}
            onChange={(v) => update({ enabled: v })}
          />
        </PanelSectionRow>

        <PanelSectionRow>
          <DropdownItem
            label="Пресет"
            rgOptions={Object.entries(PRESET_MAP).map(([id, p]) => ({
              data: id,
              label: p.label,
            }))}
            selectedOption={selectedPreset}
            onChange={(opt) => handleSelectPreset(String(opt.data))}
          />
        </PanelSectionRow>

        <PanelSectionRow>
          <DropdownItem
            label="Режим"
            rgOptions={[
              { data: 'fixed', label: 'Фиксированный (2x–4x)' },
              { data: 'adaptive', label: 'Адаптивный FPS' },
            ]}
            selectedOption={cfg.policy}
            onChange={(opt) => update({ policy: opt.data })}
          />
        </PanelSectionRow>

        {cfg.policy === 'fixed' ? (
          <PanelSectionRow>
            <SliderField
              label="Множитель"
              description="2x: 30→60 / 45→90 • 3x: 30→90"
              value={cfg.multiplier}
              min={2}
              max={4}
              step={1}
              showValue
              notchCount={3}
              notchLabels={[
                { notchIndex: 0, label: '2x', value: 2 },
                { notchIndex: 1, label: '3x', value: 3 },
                { notchIndex: 2, label: '4x', value: 4 },
              ]}
              onChange={(v) => update({ multiplier: v })}
            />
          </PanelSectionRow>
        ) : (
          <PanelSectionRow>
            <SliderField
              label="Целевой FPS"
              description="Автоподбор множителя под FPS"
              value={cfg.adaptiveTargetFps}
              min={45}
              max={120}
              step={15}
              showValue
              onChange={(v) => update({ adaptiveTargetFps: v })}
            />
          </PanelSectionRow>
        )}

        <PanelSectionRow>
          <DropdownItem
            label="Лимит FPS игры"
            description="Лок до генерации (лимит SteamOS лучше выключить)"
            rgOptions={[
              { data: 0, label: 'Выкл (как в игре)' },
              { data: 30, label: '30 FPS → 60 / 90' },
              { data: 40, label: '40 FPS → 80' },
              { data: 45, label: '45 FPS → 90 (OLED)' },
              { data: 60, label: '60 FPS → 120' },
            ]}
            selectedOption={cfg.sourceFpsCap ?? 0}
            onChange={(opt) => update({ sourceFpsCap: Number(opt.data) })}
          />
        </PanelSectionRow>

        <PanelSectionRow>
          <SliderField
            label="Flow Scale (%)"
            description="50% оптимум Deck • 35% макс. FPS • 75% качество"
            value={cfg.flowScalePercent}
            min={25}
            max={100}
            step={5}
            showValue
            onChange={(v) => update({ flowScalePercent: v })}
          />
        </PanelSectionRow>

        <PanelSectionRow>
          <SliderField
            label="Защита HUD (%)"
            description="Чёткий прицел и интерфейс"
            value={Math.round(cfg.hudProtect * 100)}
            min={0}
            max={100}
            step={5}
            showValue
            onChange={(v) => update({ hudProtect: v / 100 })}
          />
        </PanelSectionRow>

        <PanelSectionRow>
          <ToggleField
            label="Сравнение (Split)"
            description="Слева оригинал, справа SkyFG"
            checked={cfg.compareMode}
            onChange={(v) => update({ compareMode: v })}
          />
        </PanelSectionRow>
      </PanelSection>

      {/* 3. Display & Advanced */}
      <PanelSection title="Экран и система">
        <PanelSectionRow>
          <ToggleField
            label="HDR10 / scRGB"
            description="Нативный FP16 / PQ для Deck OLED"
            checked={cfg.allowHdr}
            onChange={(v) => update({ allowHdr: v })}
          />
        </PanelSectionRow>

        <PanelSectionRow>
          <DropdownItem
            label="Герцовка"
            rgOptions={[
              { data: 60, label: '60 Гц (Deck LCD)' },
              { data: 90, label: '90 Гц (Deck OLED)' },
              { data: 120, label: '120 Гц' },
              { data: 144, label: '144 Гц' },
            ]}
            selectedOption={cfg.maxRefreshHz}
            onChange={(opt) => update({ maxRefreshHz: opt.data })}
          />
        </PanelSectionRow>

        <PanelSectionRow>
          <DropdownItem
            label="Вывод (VSync)"
            description="Нужен перезапуск игры"
            rgOptions={[
              { data: 'auto', label: 'Авто (FIFO)' },
              { data: 'fifo', label: 'FIFO (ровный)' },
              { data: 'mailbox', label: 'Mailbox' },
              { data: 'immediate', label: 'Immediate' },
            ]}
            selectedOption={cfg.presentMode}
            onChange={(opt) => update({ presentMode: opt.data })}
          />
        </PanelSectionRow>

        <PanelSectionRow>
          <ToggleField
            label="Логи отладки"
            checked={cfg.diagnostics}
            onChange={(v) => update({ diagnostics: v })}
          />
        </PanelSectionRow>

        <PanelSectionRow>
          <ButtonItem layout="below" onClick={handleReset}>
            Сбросить настройки
          </ButtonItem>
        </PanelSectionRow>
      </PanelSection>

      {/* 4. Manual Launch Option & Layer Management */}
      <PanelSection title="Параметр запуска и слой">
        <PanelSectionRow>
          <div
            style={{
              width: '100%',
              boxSizing: 'border-box',
              padding: '6px 8px',
              borderRadius: '6px',
              background: 'rgba(0,0,0,0.4)',
              fontFamily: 'monospace',
              fontSize: '10px',
              wordBreak: 'break-all',
              color: '#7dd3fc',
              lineHeight: 1.35,
            }}
          >
            {env?.launchOption || '/home/deck/.local/bin/skyfg-run %command%'}
          </div>
        </PanelSectionRow>

        <PanelSectionRow>
          <ButtonItem layout="below" onClick={handleCopyLaunch}>
            {copied ? '✓ Скопировано!' : 'Скопировать команду'}
          </ButtonItem>
        </PanelSectionRow>

        <PanelSectionRow>
          <ButtonItem layout="below" disabled={busy} onClick={handleInstall}>
            {env?.layerInstalled ? 'Переустановить слой' : 'Установить слой'}
          </ButtonItem>
        </PanelSectionRow>

        {env?.layerInstalled ? (
          <PanelSectionRow>
            <ButtonItem layout="below" disabled={busy} onClick={handleUninstall}>
              Удалить слой SkyFG
            </ButtonItem>
          </PanelSectionRow>
        ) : null}

        <PanelSectionRow>
          <div
            style={{
              width: '100%',
              boxSizing: 'border-box',
              fontSize: '10px',
              opacity: 0.72,
              wordBreak: 'break-all',
              lineHeight: 1.35,
            }}
          >
            Лог слоя: <span style={{ fontFamily: 'monospace' }}>{env?.logPath || '/home/deck/.cache/skyfg/skyfg.log'}</span>
          </div>
        </PanelSectionRow>
      </PanelSection>
    </>
  );
};

export default definePlugin(() => ({
  name: 'SkyFG',
  titleView: <div className={staticClasses.Title}>SkyFG</div>,
  content: <Content />,
  icon: <FaBolt />,
  onDismount() {},
}));
