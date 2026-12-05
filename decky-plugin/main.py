"""Decky Loader Python backend for SkyFG — live config, status telemetry, and layer status."""

import json
import os
from pathlib import Path
from typing import Any, Dict

DEFAULT_CONFIG: Dict[str, Any] = {
    "enabled": True,
    "policy": "fixed",
    "multiplier": 2,
    "adaptiveTargetFps": 60,
    "flowScalePercent": 75,
    "hudProtect": 0.85,
    "compareMode": False,
    "allowHdr": True,
    "presentMode": "auto",
    "maxRefreshHz": 90,
    "diagnostics": False,
}


def _user_home() -> Path:
    decky_user_home = os.environ.get("DECKY_USER_HOME")
    if decky_user_home:
        return Path(decky_user_home)
    return Path.home()


def _config_path() -> Path:
    return _user_home() / ".config" / "skyfg" / "config.json"


def _status_path() -> Path:
    return _user_home() / ".cache" / "skyfg" / "status.json"


def _layer_so_path() -> Path:
    return _user_home() / ".local" / "share" / "skyfg" / "lib" / "libVkLayer_skyfg.so"


def _launcher_path() -> Path:
    return _user_home() / ".local" / "bin" / "skyfg-run"


class Plugin:
    async def get_config(self) -> Dict[str, Any]:
        cfg = dict(DEFAULT_CONFIG)
        p = _config_path()
        if p.is_file():
            try:
                loaded = json.loads(p.read_text(encoding="utf-8"))
                if isinstance(loaded, dict):
                    cfg.update(loaded)
            except Exception:
                pass
        return cfg

    async def save_config(self, patch: Dict[str, Any]) -> Dict[str, Any]:
        cfg = await self.get_config()
        if isinstance(patch, dict):
            cfg.update(patch)
        cfg["multiplier"] = max(2, min(4, int(cfg.get("multiplier", 2))))
        cfg["adaptiveTargetFps"] = max(30, min(240, int(cfg.get("adaptiveTargetFps", 60))))
        cfg["flowScalePercent"] = max(25, min(100, int(cfg.get("flowScalePercent", 75))))
        cfg["hudProtect"] = max(0.0, min(1.0, float(cfg.get("hudProtect", 0.85))))
        cfg["maxRefreshHz"] = max(30, min(360, int(cfg.get("maxRefreshHz", 90))))

        p = _config_path()
        p.parent.mkdir(parents=True, exist_ok=True)
        tmp = p.with_suffix(".json.tmp")
        tmp.write_text(json.dumps(cfg, indent=2) + "\n", encoding="utf-8")
        tmp.replace(p)
        return cfg

    async def get_live_status(self) -> Dict[str, Any]:
        p = _status_path()
        if not p.is_file():
            return {"active": False, "state": "idle"}
        try:
            data = json.loads(p.read_text(encoding="utf-8"))
            if isinstance(data, dict):
                return data
        except Exception:
            pass
        return {"active": False, "state": "idle"}

    async def get_environment(self) -> Dict[str, Any]:
        so = _layer_so_path()
        launcher = _launcher_path()
        return {
            "layerInstalled": so.is_file(),
            "layerPath": str(so),
            "launcherInstalled": launcher.is_file(),
            "launchOption": f"{launcher} %command%",
        }

    async def _main(self) -> None:
        _config_path().parent.mkdir(parents=True, exist_ok=True)

    async def _unload(self) -> None:
        pass
