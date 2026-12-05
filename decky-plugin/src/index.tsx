import React, { useEffect, useState, useCallback } from 'react';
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

const getConfig = callable<[], SkyFgConfig>('get_config');
const saveConfig = callable<[Partial<SkyFgConfig>], SkyFgConfig>('save_config');
const resetConfig = callable<[], SkyFgConfig>('reset_config');
const getLiveStatus = callable<[], LiveStatus>('get_live_status');
const getEnvironment = callable<[], EnvStatus>('get_environment');
const installLayer = callable<[], ActionResult>('install_layer');
const uninstallLayer = callable<[], ActionResult>('uninstall_layer');

const STATE_LABELS: Record<string, string> = {
  generating: 'Активно',
  warmup: 'Прогрев',
  disabled: 'Выключено',
  hdr_disabled: 'HDR отключён',
  passthrough: 'Без генерации',
  idle: 'Ожидание игры',
  init_failed: 'Ошибка инициализации',
};

const Content: React.FC = () => {
  const [cfg, setCfg] = useState<SkyFgConfig | null>(null);
  const [status, setStatus] = useState<LiveStatus>({ active: false, state: 'idle' });
  const [env, setEnv] = useState<EnvStatus | null>(null);
  const [busy, setBusy] = useState(false);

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

  const applyPreset = useCallback(
    (name: string, patch: Partial<SkyFgConfig>) => {
      update(patch);
      toaster.toast({ title: 'SkyFG', body: `Пресет «${name}» применён` });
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
    toaster.toast({ title: 'SkyFG', body: 'Настройки сброшены по умолчанию' });
  }, []);

  const handleCopyLaunch = useCallback(() => {
    const cmd = env?.launchOption || '/home/deck/.local/bin/skyfg-run %command%';
    try {
      if (navigator.clipboard?.writeText) {
        navigator.clipboard.writeText(cmd);
      } else {
        const ta = document.createElement('textarea');
        ta.value = cmd;
        document.body.appendChild(ta);
        ta.select();
        document.execCommand('copy');
        document.body.removeChild(ta);
      }
      toaster.toast({ title: 'SkyFG', body: 'Команда запуска скопирована' });
    } catch {
      toaster.toast({ title: 'SkyFG', body: cmd });
    }
  }, [env]);

  if (!cfg) {
    return (
      <PanelSection title="SkyFG">
        <PanelSectionRow>
          <div style={{ fontSize: '12px', opacity: 0.8 }}>Загрузка настроек SkyFG...</div>
        </PanelSectionRow>
      </PanelSection>
    );
  }

  const srcFps = Math.round(status.sourceFps || 0);
  const outFps = Math.round(status.outputFps || 0);
  const stateText = STATE_LABELS[status.state || 'idle'] || status.state || 'Ожидание игры';

  return (
    <>
      {/* 1. Live Status Card */}
      <PanelSection title={`SkyFG v${env?.version || '1.0.0'} • Статус`}>
        <PanelSectionRow>
          <div
            style={{
              padding: '8px 10px',
              borderRadius: '8px',
              background: status.active ? 'rgba(56, 189, 248, 0.14)' : 'rgba(255, 255, 255, 0.06)',
              border: status.active ? '1px solid rgba(56, 189, 248, 0.35)' : '1px solid rgba(255, 255, 255, 0.1)',
              fontSize: '12px',
              lineHeight: 1.5,
            }}
          >
            <div style={{ display: 'flex', justifyContent: 'space-between', alignItems: 'center' }}>
              <strong style={{ color: status.active ? '#7dd3fc' : '#e2e8f0' }}>
                {status.active ? `● ${stateText} (${status.activeMultiplier || cfg.multiplier}x)` : `○ ${stateText}`}
              </strong>
              {status.active && srcFps > 0 ? (
                <span style={{ fontFamily: 'monospace', fontWeight: 700, color: '#fbbf24' }}>
                  {srcFps} → {outFps} FPS
                </span>
              ) : null}
            </div>
            {status.width && status.height ? (
              <div style={{ opacity: 0.8, fontSize: '11px', marginTop: 2 }}>
                {status.width}×{status.height} • {status.format || 'SDR'}
                {status.hdr ? ' • HDR' : ''}
                {status.gpuMs ? ` • ${status.gpuMs.toFixed(1)} мс` : ''}
                {status.compareMode ? ' • Сравнение' : ''}
              </div>
            ) : (
              <div style={{ opacity: 0.7, fontSize: '11px', marginTop: 2 }}>
                Запустите игру с параметром skyfg-run %command%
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
                  ? `Обновить слой SkyFG до v${env.version}`
                  : `Установить слой SkyFG v${env.version}`}
            </ButtonItem>
          </PanelSectionRow>
        ) : null}
      </PanelSection>

      {/* 2. Quick Presets */}
      <PanelSection title="Быстрые пресеты (на лету)">
        <PanelSectionRow>
          <div style={{ display: 'grid', gridTemplateColumns: '1fr 1fr', gap: '6px', width: '100%' }}>
            <ButtonItem
              layout="below"
              onClick={() =>
                applyPreset('Deck 60 FPS (2x)', {
                  enabled: true,
                  policy: 'fixed',
                  multiplier: 2,
                  flowScalePercent: 75,
                  hudProtect: 0.85,
                  maxRefreshHz: 60,
                })
              }
            >
              60 FPS (2x)
            </ButtonItem>
            <ButtonItem
              layout="below"
              onClick={() =>
                applyPreset('OLED 90 FPS (3x)', {
                  enabled: true,
                  policy: 'fixed',
                  multiplier: 3,
                  flowScalePercent: 65,
                  hudProtect: 0.85,
                  maxRefreshHz: 90,
                })
              }
            >
              OLED 90 (3x)
            </ButtonItem>
            <ButtonItem
              layout="below"
              onClick={() =>
                applyPreset('Deck 15W (Быстрый)', {
                  enabled: true,
                  policy: 'fixed',
                  multiplier: 2,
                  flowScalePercent: 50,
                  hudProtect: 0.85,
                })
              }
            >
              15W Быстрый
            </ButtonItem>
            <ButtonItem
              layout="below"
              onClick={() =>
                applyPreset('Адаптивный 60', {
                  enabled: true,
                  policy: 'adaptive',
                  adaptiveTargetFps: 60,
                  flowScalePercent: 70,
                  hudProtect: 0.85,
                })
              }
            >
              Авто 60 FPS
            </ButtonItem>
          </div>
        </PanelSectionRow>
      </PanelSection>

      {/* 3. Main Live Controls */}
      <PanelSection title="Генерация кадров (живые настройки)">
        <PanelSectionRow>
          <ToggleField
            label="Включить SkyFG"
            description="Генерация кадров Fluid Cinema (без перезапуска игры)"
            checked={cfg.enabled}
            onChange={(v) => update({ enabled: v })}
          />
        </PanelSectionRow>

        <PanelSectionRow>
          <DropdownItem
            label="Режим"
            rgOptions={[
              { data: 'fixed', label: 'Фиксированный (2x–4x)' },
              { data: 'adaptive', label: 'Адаптивный целевой FPS' },
            ]}
            selectedOption={cfg.policy}
            onChange={(opt) => update({ policy: opt.data })}
          />
        </PanelSectionRow>

        {cfg.policy === 'fixed' ? (
          <PanelSectionRow>
            <SliderField
              label="Множитель кадров"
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
              description="Автоподбор множителя под выбранную частоту"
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
          <SliderField
            label="Масштаб потока (Flow Scale %)"
            description="75% баланс • 50% макс. скорость и ниже нагрузка на Steam Deck"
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
            label="Защита HUD и прицела (%)"
            description="Удерживает прицел, миникарту и интерфейс без искажений"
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
            label="Режим сравнения (Split-Screen)"
            description="Слева оригинал, справа SkyFG — включается прямо в игре"
            checked={cfg.compareMode}
            onChange={(v) => update({ compareMode: v })}
          />
        </PanelSectionRow>
      </PanelSection>

      {/* 4. Display & Advanced */}
      <PanelSection title="Экран и дополнительно">
        <PanelSectionRow>
          <ToggleField
            label="Поддержка HDR10 / scRGB"
            description="Нативная FP16 / PQ генерация для Steam Deck OLED"
            checked={cfg.allowHdr}
            onChange={(v) => update({ allowHdr: v })}
          />
        </PanelSectionRow>

        <PanelSectionRow>
          <DropdownItem
            label="Лимит герцовки экрана"
            rgOptions={[
              { data: 60, label: '60 Гц (Steam Deck LCD)' },
              { data: 90, label: '90 Гц (Steam Deck OLED)' },
              { data: 120, label: '120 Гц (Внешний монитор)' },
              { data: 144, label: '144 Гц' },
            ]}
            selectedOption={cfg.maxRefreshHz}
            onChange={(opt) => update({ maxRefreshHz: opt.data })}
          />
        </PanelSectionRow>

        <PanelSectionRow>
          <DropdownItem
            label="Синхронизация (Present Mode)"
            description="Применяется при перезапуске игры"
            rgOptions={[
              { data: 'auto', label: 'Авто (как в игре)' },
              { data: 'fifo', label: 'FIFO (VSync, ровный frame-time)' },
              { data: 'mailbox', label: 'Mailbox (меньше задержка)' },
              { data: 'immediate', label: 'Immediate (без VSync)' },
            ]}
            selectedOption={cfg.presentMode}
            onChange={(opt) => update({ presentMode: opt.data })}
          />
        </PanelSectionRow>

        <PanelSectionRow>
          <ToggleField
            label="Диагностические логи"
            description="Подробный вывод в stderr для отладки"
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

      {/* 5. Launch Option & Layer Management */}
      <PanelSection title="Параметр запуска Steam">
        <PanelSectionRow>
          <div style={{ fontSize: '11px', lineHeight: 1.4, opacity: 0.85 }}>
            Откройте <strong>Свойства игры → Параметры запуска</strong> и вставьте:
            <div
              style={{
                marginTop: 6,
                padding: '6px 8px',
                borderRadius: 6,
                background: 'rgba(0,0,0,0.4)',
                fontFamily: 'monospace',
                fontSize: '10.5px',
                wordBreak: 'break-all',
                color: '#7dd3fc',
              }}
            >
              {env?.launchOption || '/home/deck/.local/bin/skyfg-run %command%'}
            </div>
          </div>
        </PanelSectionRow>

        <PanelSectionRow>
          <ButtonItem layout="below" onClick={handleCopyLaunch}>
            Скопировать параметр запуска
          </ButtonItem>
        </PanelSectionRow>

        <PanelSectionRow>
          <ButtonItem layout="below" disabled={busy} onClick={handleInstall}>
            {env?.layerInstalled ? 'Переустановить слой SkyFG' : 'Установить слой SkyFG'}
          </ButtonItem>
        </PanelSectionRow>

        {env?.layerInstalled ? (
          <PanelSectionRow>
            <ButtonItem layout="below" disabled={busy} onClick={handleUninstall}>
              Удалить слой SkyFG
            </ButtonItem>
          </PanelSectionRow>
        ) : null}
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
