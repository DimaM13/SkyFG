import React, { useEffect, useState, useCallback } from 'react';
import {
  definePlugin,
  callable,
} from '@decky/api';
import {
  PanelSection,
  PanelSectionRow,
  ToggleField,
  SliderField,
  DropdownItem,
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
  gpu?: string;
  format?: string;
  state?: string;
}

interface EnvStatus {
  layerInstalled: boolean;
  launcherInstalled: boolean;
  launchOption: string;
}

const getConfig = callable<[], SkyFgConfig>('get_config');
const saveConfig = callable<[Partial<SkyFgConfig>], SkyFgConfig>('save_config');
const getLiveStatus = callable<[], LiveStatus>('get_live_status');
const getEnvironment = callable<[], EnvStatus>('get_environment');

const Content: React.FC = () => {
  const [cfg, setCfg] = useState<SkyFgConfig | null>(null);
  const [status, setStatus] = useState<LiveStatus>({ active: false, state: 'idle' });
  const [env, setEnv] = useState<EnvStatus | null>(null);

  useEffect(() => {
    getConfig().then(setCfg).catch(() => {});
    getEnvironment().then(setEnv).catch(() => {});
    getLiveStatus().then(setStatus).catch(() => {});

    const timer = window.setInterval(() => {
      getLiveStatus().then(setStatus).catch(() => {});
    }, 1000);
    return () => window.clearInterval(timer);
  }, []);

  const update = useCallback((patch: Partial<SkyFgConfig>) => {
    setCfg((prev) => (prev ? { ...prev, ...patch } : prev));
    saveConfig(patch).then(setCfg).catch(() => {});
  }, []);

  if (!cfg) {
    return (
      <PanelSection title="SkyFG">
        <PanelSectionRow>
          <div>Loading SkyFG settings...</div>
        </PanelSectionRow>
      </PanelSection>
    );
  }

  const srcFps = Math.round(status.sourceFps || 0);
  const outFps = Math.round(status.outputFps || 0);

  return (
    <>
      <PanelSection title="Live Status">
        <PanelSectionRow>
          <div style={{ fontSize: '12px', lineHeight: 1.5 }}>
            <div>
              <strong>State:</strong>{' '}
              {status.active
                ? `Active (${status.activeMultiplier || cfg.multiplier}x • ${srcFps} → ${outFps} FPS)`
                : status.state || 'Idle'}
            </div>
            {status.width && status.height ? (
              <div style={{ opacity: 0.8 }}>
                {status.width}×{status.height} • {status.format || 'SDR'}
                {status.hdr ? ' • HDR' : ''}
                {status.gpuMs ? ` • ${status.gpuMs.toFixed(1)} ms` : ''}
              </div>
            ) : null}
            {env && !env.layerInstalled ? (
              <div style={{ color: '#f59e0b', marginTop: 4 }}>
                Run install-steamos.sh to install libVkLayer_skyfg.so
              </div>
            ) : null}
          </div>
        </PanelSectionRow>
      </PanelSection>

      <PanelSection title="Frame Generation (Live)">
        <PanelSectionRow>
          <ToggleField
            label="Enable SkyFG"
            description="Fluid Cinema optical-flow frame generation"
            checked={cfg.enabled}
            onChange={(v) => update({ enabled: v })}
          />
        </PanelSectionRow>

        <PanelSectionRow>
          <DropdownItem
            label="Mode"
            rgOptions={[
              { data: 'fixed', label: 'Fixed Multiplier (2x–4x)' },
              { data: 'adaptive', label: 'Adaptive Target FPS' },
            ]}
            selectedOption={cfg.policy}
            onChange={(opt) => update({ policy: opt.data })}
          />
        </PanelSectionRow>

        {cfg.policy === 'fixed' ? (
          <PanelSectionRow>
            <SliderField
              label="Multiplier"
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
              label="Target FPS"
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
            label="Flow Scale (%)"
            description="75% balanced • 50% ultra-fast on Steam Deck 15W"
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
            label="HUD / Crosshair Protection (%)"
            description="Keeps reticles and static HUD elements razor-sharp"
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
            label="Split-Screen Compare Mode"
            description="Left = native FPS, Right = SkyFG (applies live)"
            checked={cfg.compareMode}
            onChange={(v) => update({ compareMode: v })}
          />
        </PanelSectionRow>

        <PanelSectionRow>
          <ToggleField
            label="HDR10 / scRGB Support"
            description="Native FP16 / PQ interpolation on Steam Deck OLED"
            checked={cfg.allowHdr}
            onChange={(v) => update({ allowHdr: v })}
          />
        </PanelSectionRow>
      </PanelSection>

      {env && (
        <PanelSection title="Steam Launch Option">
          <PanelSectionRow>
            <div style={{ fontSize: '11px', fontFamily: 'monospace', wordBreak: 'break-all', opacity: 0.9 }}>
              {env.launchOption}
            </div>
          </PanelSectionRow>
        </PanelSection>
      )}
    </>
  );
};

export default definePlugin(() => ({
  name: 'SkyFG — Frame Generation',
  titleView: <div className={staticClasses.Title}>SkyFG</div>,
  content: <Content />,
  icon: <FaBolt />,
  onDismount() {},
}));
