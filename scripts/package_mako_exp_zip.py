#!/usr/bin/env python3
"""Assemble and verify SkyFG-Decky-v2.0.0-mako-exp.zip for Decky Loader.

Produces a self-contained Decky plugin ZIP (top-level folder: SkyFG/) with:
- Rebranded SkyFG frontend (dist/index.js) & Python backend (py_modules/, main.py, shared_*.py)
- Bundled SkyFG-Renderer-v2.0.0-mako-exp-linux.tar.xz (MAKO v5.5.0 base + native skyframe-fg-host)
- Bundled diagnostics helper & renderer-management tools with exact Unix permissions (0755/0644)
- Full GPL-3.0-or-later license, THIRD_PARTY_NOTICES.md, ASSET_PROVENANCE.md, and dependency licenses
"""

from __future__ import annotations

import hashlib
import json
import os
import shutil
import stat
import tarfile
import zipfile
from pathlib import Path

ROOT = Path(r"D:\SkyFG")
MAKO_REPO = ROOT / "mako-exp" / "mako-repo"
PLUGIN_DIR = MAKO_REPO / "plugin"
RENDERER_STAGE = ROOT / "mako-exp" / "stage" / "renderer-repack"
RENDERER_TAR = ROOT / "mako-exp" / "stage" / "SkyFG-Renderer-v2.0.1-linux.tar.xz"
RENDERER_META = ROOT / "mako-exp" / "stage" / "renderer-metadata.json"
ZIP_STAGE = ROOT / "mako-exp" / "stage" / "decky-pkg"
OUT_ZIP = ROOT / "release" / "SkyFG-Decky-v2.0.1.zip"

PKG_TOP_DIR = "SkyFG"


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1024 * 1024), b""):
            h.update(chunk)
    return h.hexdigest()


def copy_file(src: Path, dst: Path) -> None:
    dst.parent.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(src, dst)


def main() -> None:
    if not (PLUGIN_DIR / "dist" / "index.js").is_file():
        raise FileNotFoundError("Frontend bundle dist/index.js not built yet!")
    if not RENDERER_TAR.is_file():
        raise FileNotFoundError(f"Renderer archive missing: {RENDERER_TAR}")
    meta = json.loads(RENDERER_META.read_text(encoding="utf-8"))

    if ZIP_STAGE.exists():
        shutil.rmtree(ZIP_STAGE)
    pkg = ZIP_STAGE / PKG_TOP_DIR
    pkg.mkdir(parents=True, exist_ok=True)

    # 1. Core plugin files
    for fname in (
        "main.py",
        "package.json",
        "plugin.json",
        "shared_config.py",
        "shared_flatpak_runtimes.py",
    ):
        copy_file(PLUGIN_DIR / fname, pkg / fname)

    # Custom SkyFG README crediting MAKO v5.5.0
    readme_text = (
        "# SkyFG (v2.0.1)\n\n"
        "Native Vulkan 1.2 **SkyFrame Fluid Cinema** frame generation for Steam Deck & SteamOS,\n"
        "built on top of **MAKO v5.5.0** (by Eugenio Segala & contributors, GPL-3.0-or-later).\n\n"
        "Installs completely isolated under `~/.local/share/skyfg-render/` and `~/.config/skyfg-render/`\n"
        "so it can coexist side-by-side with official MAKO v5.5.0 without any conflicts.\n\n"
        "- Repository: https://github.com/DimaM13/SkyFG\n"
        "- Upstream Renderer & Plugin Base: https://github.com/eugeniosegala/MAKO (v5.5.0)\n"
        "- License: GPL-3.0-or-later (see `LICENSE.md` and `THIRD_PARTY_NOTICES.md`)\n"
        "- Host log: `~/.cache/skyfg/skyframe-host.log`\n"
    )
    (pkg / "README.md").write_text(readme_text, encoding="utf-8", newline="\n")

    # 2. License & provenance notices
    for doc in ("LICENSE.md", "THIRD_PARTY_NOTICES.md", "ASSET_PROVENANCE.md"):
        copy_file(MAKO_REPO / doc, pkg / doc)

    dep_licenses = [
        (PLUGIN_DIR / "node_modules" / "@decky" / "api" / "LICENSE", "@decky-api-LGPL-2.1.txt"),
        (PLUGIN_DIR / "node_modules" / "react-icons" / "LICENSE", "react-icons-LICENSE.txt"),
        (PLUGIN_DIR / "node_modules" / "tslib" / "LICENSE.txt", "tslib-0BSD.txt"),
    ]
    for src, dst_name in dep_licenses:
        if src.is_file():
            copy_file(src, pkg / "third_party_licenses" / dst_name)

    # 3. Frontend bundle (dist/)
    shutil.copytree(PLUGIN_DIR / "dist", pkg / "dist")

    # 4. Python backend (py_modules/, stripping __pycache__ / *.pyc)
    def ignore_pycache(_dir: str, names: list[str]) -> set[str]:
        return {n for n in names if n == "__pycache__" or n.endswith((".pyc", ".pyo"))}

    shutil.copytree(PLUGIN_DIR / "py_modules", pkg / "py_modules", ignore=ignore_pycache)

    # 5. Bundled renderer archive + diagnostics + management tools (bin/)
    copy_file(RENDERER_TAR, pkg / "bin" / RENDERER_TAR.name)
    copy_file(RENDERER_STAGE / "bin" / "mako-diagnostics", pkg / "bin" / "mako-diagnostics")

    mgmt = pkg / "bin" / "renderer-management"
    copy_file(RENDERER_STAGE / "bin" / "mako-installer", mgmt / "bin" / "mako-installer")
    copy_file(RENDERER_STAGE / "bin" / "mako-remote-play", mgmt / "bin" / "mako-remote-play")
    copy_file(
        RENDERER_STAGE / "share" / "applications" / "io.github.eugeniosegala.mako.uninstaller.desktop",
        mgmt / "share" / "applications" / "io.github.eugeniosegala.mako.uninstaller.desktop",
    )
    for mod in ("__init__.py", "remote_play_core.py", "remote_play_launch.py", "managed_files.py"):
        # Use our updated remote_play_core.py (which accepts skyfg-run!)
        src_mod = PLUGIN_DIR / "py_modules" / "mako_plugin" / mod
        if not src_mod.is_file():
            src_mod = RENDERER_STAGE / "share" / "mako-render" / "mako_remote_play" / mod
        copy_file(src_mod, mgmt / "share" / "mako-render" / "mako_remote_play" / mod)

    # Ensure package.json bundled_renderer matches archive checksums exactly
    pkg_json_path = pkg / "package.json"
    pkg_json = json.loads(pkg_json_path.read_text(encoding="utf-8"))
    br = pkg_json.get("bundled_renderer")
    assert isinstance(br, dict), "package.json missing bundled_renderer"
    actual_sha = sha256_file(pkg / "bin" / RENDERER_TAR.name)
    assert br["sha256hash"] == actual_sha, f"Archive SHA mismatch: {br['sha256hash']} vs {actual_sha}"
    assert br["payload_sha256hash"] == meta["payload_sha256hash"], "Payload SHA mismatch"
    assert "remote_binary" not in pkg_json, "package.json must not define remote_binary alongside bundled_renderer"

    # 6. Create ZIP with exact Unix permissions (0755 for executables & dirs, 0644 for files)
    OUT_ZIP.parent.mkdir(parents=True, exist_ok=True)
    if OUT_ZIP.exists():
        OUT_ZIP.unlink()

    exec_relpaths = {
        f"{PKG_TOP_DIR}/bin/mako-diagnostics",
        f"{PKG_TOP_DIR}/bin/renderer-management/bin/mako-installer",
        f"{PKG_TOP_DIR}/bin/renderer-management/bin/mako-remote-play",
    }

    with zipfile.ZipFile(OUT_ZIP, "w", compression=zipfile.ZIP_DEFLATED, compresslevel=6) as zf:
        for dp, dns, fns in os.walk(pkg):
            dns.sort()
            fns.sort()
            rel_dir = Path(dp).relative_to(ZIP_STAGE).as_posix()
            zi_dir = zipfile.ZipInfo(rel_dir + "/")
            zi_dir.create_system = 3  # Unix
            zi_dir.external_attr = (stat.S_IFDIR | 0o755) << 16
            zf.writestr(zi_dir, b"")
            for fn in fns:
                fp = Path(dp) / fn
                rel_file = fp.relative_to(ZIP_STAGE).as_posix()
                mode = 0o755 if rel_file in exec_relpaths else 0o644
                zi = zipfile.ZipInfo(rel_file)
                zi.create_system = 3  # Unix
                zi.external_attr = (stat.S_IFREG | mode) << 16
                # Don't double-compress already-xz compressed archive
                comp = zipfile.ZIP_STORED if fn.endswith(".tar.xz") else zipfile.ZIP_DEFLATED
                zf.writestr(zi, fp.read_bytes(), compress_type=comp)

    zip_sha = sha256_file(OUT_ZIP)
    print(f"Created {OUT_ZIP} ({OUT_ZIP.stat().st_size:,} bytes, sha256={zip_sha})")


if __name__ == "__main__":
    main()
