"""Decky Loader Python backend for SkyFG — auto-installs bundled Vulkan layer, manages live config & telemetry."""

import hashlib
import json
import os
import shutil
import stat
import subprocess
from pathlib import Path
from typing import Any, Dict

SKYFG_VERSION = "1.0.3"

DEFAULT_CONFIG: Dict[str, Any] = {
    "enabled": True,
    "policy": "fixed",
    "multiplier": 2,
    "adaptiveTargetFps": 60,
    "flowScalePercent": 50,
    "hudProtect": 0.85,
    "compareMode": False,
    "allowHdr": True,
    "presentMode": "auto",
    "maxRefreshHz": 90,
    "sourceFpsCap": 0,
    "diagnostics": False,
}


def _user_home() -> Path:
    decky_user_home = os.environ.get("DECKY_USER_HOME")
    if decky_user_home:
        return Path(decky_user_home)
    return Path.home()


def _plugin_dir() -> Path:
    d = os.environ.get("DECKY_PLUGIN_DIR")
    if d:
        return Path(d)
    return Path(__file__).resolve().parent


def _chown_to_user(path: Path) -> None:
    """Ensure files created while Decky runs as root remain owned by the desktop user (deck)."""
    if not hasattr(os, "chown"):
        return
    try:
        home_stat = os.stat(_user_home())
        os.chown(path, home_stat.st_uid, home_stat.st_gid)
    except Exception:
        pass


def _ensure_dir(path: Path) -> None:
    if path.exists():
        return
    # Create parents one by one so each new folder inherits user ownership
    parts_to_create = []
    cur = path
    while not cur.exists() and cur != cur.parent:
        parts_to_create.append(cur)
        cur = cur.parent
    for p in reversed(parts_to_create):
        p.mkdir(exist_ok=True)
        _chown_to_user(p)


def _sha256(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(65536), b""):
            h.update(chunk)
    return h.hexdigest()


def _config_path() -> Path:
    return _user_home() / ".config" / "skyfg" / "config.json"


def _status_path() -> Path:
    return _user_home() / ".cache" / "skyfg" / "status.json"


def _log_path() -> Path:
    return _user_home() / ".cache" / "skyfg" / "skyfg.log"


def _layer_lib_dir() -> Path:
    return _user_home() / ".local" / "share" / "skyfg" / "lib"


def _layer_so_path() -> Path:
    return _layer_lib_dir() / "libVkLayer_skyfg.so"


def _priv_manifest_path() -> Path:
    return _user_home() / ".local" / "share" / "skyfg" / "implicit_layer.d" / "VkLayer_skyfg.json"


def _user_manifest_path() -> Path:
    return _user_home() / ".local" / "share" / "vulkan" / "implicit_layer.d" / "VkLayer_skyfg.json"


def _launcher_path() -> Path:
    return _user_home() / ".local" / "bin" / "skyfg-run"


def _bundled_so() -> Path:
    return _plugin_dir() / "bin" / "libVkLayer_skyfg.so"


def _bundled_manifest_in() -> Path:
    return _plugin_dir() / "bin" / "VkLayer_skyfg.json.in"


def _bundled_launcher() -> Path:
    return _plugin_dir() / "bin" / "skyfg-run"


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
        cfg["enabled"] = bool(cfg.get("enabled", True))
        cfg["policy"] = "adaptive" if cfg.get("policy") == "adaptive" else "fixed"
        cfg["multiplier"] = max(2, min(4, int(cfg.get("multiplier", 2))))
        cfg["adaptiveTargetFps"] = max(30, min(240, int(cfg.get("adaptiveTargetFps", 60))))
        cfg["flowScalePercent"] = max(25, min(100, int(cfg.get("flowScalePercent", 50))))
        cfg["hudProtect"] = round(max(0.0, min(1.0, float(cfg.get("hudProtect", 0.85)))), 2)
        cfg["compareMode"] = bool(cfg.get("compareMode", False))
        cfg["allowHdr"] = bool(cfg.get("allowHdr", True))
        cfg["presentMode"] = (
            cfg.get("presentMode")
            if cfg.get("presentMode") in ("auto", "fifo", "mailbox", "immediate")
            else "auto"
        )
        cfg["maxRefreshHz"] = max(30, min(360, int(cfg.get("maxRefreshHz", 90))))
        raw_cap = int(cfg.get("sourceFpsCap", 0))
        cfg["sourceFpsCap"] = 0 if raw_cap == 0 else max(20, min(120, raw_cap))
        cfg["diagnostics"] = bool(cfg.get("diagnostics", False))

        p = _config_path()
        _ensure_dir(p.parent)
        tmp = p.with_suffix(".json.tmp")
        tmp.write_text(json.dumps(cfg, indent=2) + "\n", encoding="utf-8")
        _chown_to_user(tmp)
        tmp.replace(p)
        _chown_to_user(p)
        return cfg

    async def reset_config(self) -> Dict[str, Any]:
        return await self.save_config(dict(DEFAULT_CONFIG))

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
        bundled = _bundled_so()
        needs_update = False
        if so.is_file() and bundled.is_file():
            try:
                needs_update = _sha256(so) != _sha256(bundled)
            except Exception:
                needs_update = False

        return {
            "version": SKYFG_VERSION,
            "layerInstalled": so.is_file() and _priv_manifest_path().is_file(),
            "layerPath": str(so),
            "logPath": str(_log_path()),
            "launcherInstalled": launcher.is_file(),
            "bundledReady": bundled.is_file(),
            "needsUpdate": needs_update,
            "launchOption": f"{launcher} %command%",
        }

    async def install_layer(self) -> Dict[str, Any]:
        bundled_so = _bundled_so()
        bundled_launcher = _bundled_launcher()
        bundled_manifest = _bundled_manifest_in()

        if not bundled_so.is_file():
            return {
                "ok": False,
                "message": f"В пакете плагина не найден libVkLayer_skyfg.so ({bundled_so})",
            }

        try:
            _ensure_dir(_layer_lib_dir())
            _ensure_dir(_priv_manifest_path().parent)
            _ensure_dir(_user_manifest_path().parent)
            _ensure_dir(_launcher_path().parent)
            _ensure_dir(_config_path().parent / "profiles")
            _ensure_dir(_status_path().parent)

            # Copy native Vulkan x86_64 layer
            dst_so = _layer_so_path()
            tmp_so = dst_so.with_suffix(".so.tmp")
            shutil.copy2(bundled_so, tmp_so)
            os.chmod(tmp_so, 0o755)
            _chown_to_user(tmp_so)
            tmp_so.replace(dst_so)
            _chown_to_user(dst_so)

            # Copy skyfg-run launcher
            if bundled_launcher.is_file():
                dst_run = _launcher_path()
                raw_run = bundled_launcher.read_bytes().replace(b"\r\n", b"\n")
                dst_run.write_bytes(raw_run)
                os.chmod(dst_run, 0o755)
                _chown_to_user(dst_run)

            # Generate Vulkan implicit layer JSON manifest
            if bundled_manifest.is_file():
                template = bundled_manifest.read_text(encoding="utf-8")
            else:
                template = json.dumps(
                    {
                        "file_format_version": "1.1.2",
                        "layer": {
                            "name": "VK_LAYER_SKYFG_framegen",
                            "type": "GLOBAL",
                            "library_path": "@SKYFG_LAYER_LIB_PATH@",
                            "api_version": "1.3.290",
                            "implementation_version": "1",
                            "description": "SkyFG — Native Vulkan 1.2 Fluid Cinema Frame Generation Layer",
                            "functions": {
                                "vkNegotiateLoaderLayerInterfaceVersion": "vkNegotiateLoaderLayerInterfaceVersion",
                                "vkGetInstanceProcAddr": "vkGetInstanceProcAddr",
                                "vkGetDeviceProcAddr": "vkGetDeviceProcAddr",
                            },
                            "enable_environment": {"ENABLE_SKYFG": "1"},
                            "disable_environment": {"DISABLE_SKYFG": "1"},
                        },
                    },
                    indent=2,
                )
            escaped_so = json.dumps(str(dst_so))[1:-1]
            manifest_text = template.replace("@SKYFG_LAYER_LIB_PATH@", escaped_so)
            for mp in (_priv_manifest_path(), _user_manifest_path()):
                mp.write_text(manifest_text, encoding="utf-8")
                os.chmod(mp, 0o644)
                _chown_to_user(mp)

            # Ensure config.json exists
            if not _config_path().is_file():
                await self.save_config(dict(DEFAULT_CONFIG))

            return {
                "ok": True,
                "message": f"SkyFG Layer v{SKYFG_VERSION} успешно установлен!",
                "env": await self.get_environment(),
            }
        except Exception as exc:
            return {"ok": False, "message": f"Ошибка установки: {exc}"}

    async def uninstall_layer(self) -> Dict[str, Any]:
        try:
            for p in (_user_manifest_path(), _priv_manifest_path(), _layer_so_path(), _launcher_path()):
                try:
                    if p.exists():
                        p.unlink()
                except Exception:
                    pass
            return {
                "ok": True,
                "message": "Слой SkyFG удалён (настройки в ~/.config/skyfg сохранены).",
                "env": await self.get_environment(),
            }
        except Exception as exc:
            return {"ok": False, "message": f"Ошибка удаления: {exc}"}

    async def copy_to_clipboard(self, text: str) -> Dict[str, Any]:
        """Write text to the desktop user's X11/Wayland clipboard on SteamOS as a reliable fallback."""
        if not isinstance(text, str) or not text:
            return {"ok": False}
        uid = None
        gid = None
        try:
            st = os.stat(_user_home())
            uid, gid = st.st_uid, st.st_gid
        except Exception:
            pass

        env = dict(os.environ)
        if uid is not None:
            runtime_dir = f"/run/user/{uid}"
            env.setdefault("XDG_RUNTIME_DIR", runtime_dir)
            # Detect active Gamescope / Wayland / X11 display sockets for user deck
            if "WAYLAND_DISPLAY" not in env and os.path.isdir(runtime_dir):
                for name in ("gamescope-0", "wayland-0"):
                    if os.path.exists(os.path.join(runtime_dir, name)):
                        env["WAYLAND_DISPLAY"] = name
                        break
            env.setdefault("DISPLAY", ":0")

        candidates = [
            ["wl-copy"],
            ["xclip", "-selection", "clipboard"],
            ["xsel", "--clipboard", "--input"],
        ]
        for cmd in candidates:
            if not shutil.which(cmd[0]):
                continue
            try:
                kwargs: Dict[str, Any] = {
                    "input": text.encode("utf-8"),
                    "stdout": subprocess.DEVNULL,
                    "stderr": subprocess.DEVNULL,
                    "env": env,
                    "timeout": 2,
                }
                if hasattr(os, "geteuid") and os.geteuid() == 0 and uid is not None and gid is not None:
                    kwargs["user"] = uid
                    kwargs["group"] = gid
                res = subprocess.run(cmd, **kwargs)
                if res.returncode == 0:
                    return {"ok": True, "tool": cmd[0]}
            except Exception:
                continue
        return {"ok": False}

    async def _main(self) -> None:
        _ensure_dir(_config_path().parent)
        _ensure_dir(_status_path().parent)
        # Auto-install or auto-update the bundled native Vulkan layer on plugin startup
        if _bundled_so().is_file():
            env = await self.get_environment()
            if not env["layerInstalled"] or not env["launcherInstalled"] or env["needsUpdate"]:
                await self.install_layer()

    async def _unload(self) -> None:
        pass
