#!/usr/bin/env python3
"""Rebrand & streamline MAKO v5.5.0 Decky plugin UI strings and i18n bundles for SkyFG v2.0.1.

Removes unused non-FG UI components (Scaling, Shaders, External Tools, Manual Overrides,
Remote Play, Flatpak Setup, Fgmod, Lossless Scaling) and keeps every remaining t(KEY, fallback)
in src/ 100% synced with defaults/i18n/template.json and all Steam locales.
"""

from __future__ import annotations

import json
import re
import shutil
from pathlib import Path

PLUGIN_DIR = Path(r"D:\SkyFG\mako-exp\mako-repo\plugin")
I18N_DIR = PLUGIN_DIR / "defaults" / "i18n"
SRC_DIR = PLUGIN_DIR / "src"

METADATA_FILES = {"language_metadata.json", "steam_language_map.json", "template.json"}

# Unused UI component files removed for streamlined SkyFG (Frame Gen + Overlay + Fixes only)
OBSOLETE_SRC_PATHS = [
    SRC_DIR / "components" / "SupportMakoButton.tsx",
    SRC_DIR / "components" / "ScalingControl.tsx",
    SRC_DIR / "components" / "FgmodClipboardButton.tsx",
    SRC_DIR / "components" / "FlatpaksModal.tsx",
    SRC_DIR / "components" / "RemotePlaySection.tsx",
    SRC_DIR / "components" / "ModelDropdown.tsx",
    SRC_DIR / "components" / "ModelWarning.tsx",
    SRC_DIR / "components" / "settings" / "ExternalToolsConfigurationGroup.tsx",
    SRC_DIR / "components" / "settings" / "ManualOverridesConfigurationGroup.tsx",
    SRC_DIR / "components" / "settings" / "ShadersConfigurationGroup.tsx",
    SRC_DIR / "components" / "settings" / "shaders",
]

# Bespoke English overrides (synced directly into src/ t(KEY, fallback) & template.json)
EN_OVERRIDES: dict[str, str] = {
    "CONTENT_TAB_FRAME_GENERATION": "Frame-gen",
    "CONTENT_TAB_PERFORMANCE": "Performance",
    "CONTENT_TAB_PERFORMANCE_SHORT": "Perf",
    "CONTENT_TAB_ADVANCED": "Overlay",
    "CONTENT_TAB_COMPATIBILITY": "Fixes",
    "CONFIG_SECTION_TITLE": "Overlay & Limits",
    "CONFIG_WORKAROUNDS_TITLE": "Compatibility Fixes",
    "FRAME_GENERATION_PROVISIONED_DESC": (
        "Enable before launch to load SkyFrame Frame Generation; turn off to disable generation completely."
    ),
    "CONFIG_MAKO_FG_MODE": "SkyFrame Mode",
    "CONFIG_MAKO_FG_MODE_DESC": (
        "Controls SkyFrame optical-flow density. Balanced is tuned for Steam Deck 15W. "
        "Performance and Extra Performance save more GPU time; Quality uses denser motion analysis. "
        "Ultra Performance uses at least Performance."
    ),
    "CONFIG_ULTRA_PERFORMANCE_DESC": (
        "Cuts GPU and memory use on low-power devices at some cost to image quality. "
        "Locks Flow Scale at 60% for SkyFrame and uses at least Performance mode."
    ),
    "CONFIG_MAKO_OVERLAY": "SkyFG Overlay",
    "CONFIG_MAKO_OVERLAY_DESC": (
        "Shows live SkyFG FPS, frame times, SkyFrame mode, and GPU details in game. Applies live."
    ),
    "CONFIG_GAMESCOPE_WSI_COMPATIBILITY_DESC": (
        "May reduce coloured or pixelated motion artifacts through Gamescope presentation. "
        "Optional with Frame Generation; enable only if needed."
    ),
    "LIVE_STATUS_FEATURES_OFF_DESC": "Frame Generation is off in this profile.",
    "LIVE_STATUS_WAITING_DESC": (
        "Live metrics unavailable; SkyFG may still work. Launch the game with skyfg-run to see active telemetry."
    ),
    "CONTENT_ENGINE_FILES_DIFFER": (
        "Installed SkyFG Renderer or SkyFrame host files differ from this plugin's copies."
    ),
    "CONTENT_ENGINE_UPDATE_DESC": (
        "Update installs this plugin's isolated SkyFG Renderer and SkyFrame engine without touching official MAKO."
    ),
    "USAGE_ISOLATION_NOTE": (
        "Do not combine SkyFG with another frame-generation tool in the same game's launch options. "
        "Official MAKO can remain installed in Decky for other games without conflicts."
    ),
    "LAUNCH_GAMES_SHORTCUT_FLATPAK": (
        "Flatpak shortcut: add skyfg-run directly in the app's launcher settings"
    ),
}

# Bespoke Russian overrides
RU_OVERRIDES: dict[str, str] = {
    "CONTENT_TAB_FRAME_GENERATION": "Генерация",
    "CONTENT_TAB_PERFORMANCE": "Производительность",
    "CONTENT_TAB_PERFORMANCE_SHORT": "Произв.",
    "CONTENT_TAB_ADVANCED": "Оверлей",
    "CONTENT_TAB_COMPATIBILITY": "Фиксы",
    "CONFIG_SECTION_TITLE": "Оверлей и лимиты",
    "CONFIG_WORKAROUNDS_TITLE": "Фиксы совместимости",
    "FRAME_GENERATION_PROVISIONED_DESC": (
        "Включите перед запуском для загрузки генерации кадров SkyFrame; отключение полностью убирает генерацию."
    ),
    "CONFIG_MAKO_FG_MODE": "Режим SkyFrame",
    "CONFIG_MAKO_FG_MODE_DESC": (
        "Управляет плотностью оптического потока SkyFrame. «Баланс» настроен под Steam Deck 15W. "
        "«Производительность» и «Ультра-производительность» экономят ресурсы GPU; «Качество» даёт более детальный анализ движения. "
        "«Ультра-производительность» использует режим не ниже «Производительность»."
    ),
    "CONFIG_ULTRA_PERFORMANCE_DESC": (
        "Снижает нагрузку на GPU и память на портативных устройствах ценой небольшого снижения качества. "
        "Фиксирует масштаб потока на 60% для SkyFrame и использует режим не ниже «Производительность»."
    ),
    "CONFIG_MAKO_OVERLAY": "Оверлей SkyFG",
    "CONFIG_MAKO_OVERLAY_DESC": (
        "Показывает FPS, время кадра, режим SkyFrame и данные GPU прямо в игре в стиле SkyFG. Применяется на лету."
    ),
    "CONFIG_GAMESCOPE_WSI_COMPATIBILITY_DESC": (
        "Может уменьшить цветовые или пиксельные артефакты движения через презентацию Gamescope. "
        "Опционально для генерации кадров; включайте только при необходимости."
    ),
    "LIVE_STATUS_FEATURES_OFF_DESC": "Генерация кадров отключена в этом профиле.",
    "LIVE_STATUS_WAITING_DESC": (
        "Живые метрики недоступны; SkyFG всё равно может работать. Запустите игру с параметром skyfg-run."
    ),
    "CONTENT_ENGINE_FILES_DIFFER": (
        "Установленные файлы SkyFG Renderer или хоста SkyFrame отличаются от версии в плагине."
    ),
    "CONTENT_ENGINE_UPDATE_DESC": (
        "Обновление установит изолированный SkyFG Renderer и движок SkyFrame, не затрагивая официальный MAKO."
    ),
    "USAGE_ISOLATION_NOTE": (
        "Не совмещайте SkyFG с другими генераторами кадров в параметрах запуска одной игры. "
        "Официальный MAKO может спокойно стоять рядом в Decky для других игр без конфликтов."
    ),
    "LAUNCH_GAMES_SHORTCUT_FLATPAK": (
        "Ярлык Flatpak: добавьте skyfg-run напрямую в параметрах запуска этого приложения"
    ),
    "STATUS_ENGINE_CHECKING": "Проверка SkyFG Renderer…",
    "STATUS_ENGINE_INSTALLED": "SkyFG Renderer установлен",
    "STATUS_ENGINE_NOT_INSTALLED": "SkyFG Renderer не установлен",
    "STATUS_ENGINE_INSTALLING": "Установка SkyFG Renderer...",
    "STATUS_ENGINE_UPDATING": "Обновление SkyFG Renderer...",
    "STATUS_ENGINE_REMOVING": "Удаление SkyFG Renderer...",
    "STATUS_ENGINE_REMOVED": "SkyFG Renderer успешно удалён!",
    "STATUS_MAKO_FG_SHADERS_READY": "Шейдеры SkyFrame готовы",
    "STATUS_MAKO_FG_SHADERS_PREPARING": "Подготовка шейдеров SkyFrame ({completed} из {total})",
    "STATUS_MAKO_FG_SHADERS_NOT_PREPARED": "Шейдеры SkyFrame скомпилируются при следующем запуске игры",
    "STATUS_MAKO_FG_SHADERS_FAILED": "Не удалось подготовить шейдеры SkyFrame",
    "STATUS_MAKO_FG_SHADERS_STARTING": "Подготовка шейдеров SkyFrame…",
    "STATUS_MAKO_FG_SHADERS_PREPARE": "Подготовить шейдеры SkyFrame",
    "INSTALL_RENDERER": "Установить SkyFG Renderer",
    "INSTALL_REMOVE_RENDERER": "Удалить SkyFG Renderer",
    "INSTALL_INSTALLING": "Установка SkyFG Renderer...",
    "INSTALL_UNINSTALLING": "Удаление SkyFG Renderer...",
    "CONTENT_UPDATE_RENDERER": "Обновить SkyFG Renderer",
    "CONTENT_UPDATING_RENDERER": "Обновление SkyFG Renderer...",
    "CONTENT_ENGINE_UPDATE_REQUIRED": "Требуется обновление SkyFG Renderer",
    "ADVANCED_DETAILS_RENDERER": "SkyFG Renderer",
}


def rebrand_text(text: str) -> str:
    parts = re.split(r"(\{[a-z][a-z0-9_]*\})", text)
    out = []
    for i, part in enumerate(parts):
        if i % 2 == 1:
            out.append(part)
            continue
        s = part
        s = s.replace("MAKO Decky", "SkyFG")
        s = s.replace("MAKO FG", "SkyFrame")
        s = s.replace("MAKO Renderer", "SkyFG Renderer")
        s = s.replace("MAKO Scaler", "SkyFG Scaler")
        s = s.replace("MAKO Overlay", "SkyFG Overlay")
        s = re.sub(r"\bMAKO\b", "SkyFG", s)
        out.append(s)
    return "".join(out)


def extract_used_keys() -> set[str]:
    used: set[str] = set()
    pattern = re.compile(r'\bt\(\s*["\']([A-Z][A-Z0-9_]*)["\']\s*,')
    for path in SRC_DIR.rglob("*"):
        if path.suffix not in (".ts", ".tsx"):
            continue
        content = path.read_text(encoding="utf-8")
        for m in pattern.finditer(content):
            used.add(m.group(1))
    return used


def sync_src_fallbacks(template: dict[str, str]) -> int:
    call_re = re.compile(
        r'(\bt\(\s*["\']([A-Z][A-Z0-9_]*)["\']\s*,\s*)(?:"(?:[^"\\]|\\.)*"|\'(?:[^\'\\]|\\.)*\')',
        re.DOTALL,
    )
    updated_calls = 0
    for path in sorted(SRC_DIR.rglob("*")):
        if path.suffix not in (".ts", ".tsx"):
            continue
        orig = path.read_text(encoding="utf-8")

        def repl(m: re.Match[str]) -> str:
            nonlocal updated_calls
            prefix, key = m.group(1), m.group(2)
            if key not in template:
                return m.group(0)
            new_lit = json.dumps(template[key], ensure_ascii=False)
            replacement = f"{prefix}{new_lit}"
            if replacement != m.group(0):
                updated_calls += 1
            return replacement

        new_content = call_re.sub(repl, orig)
        if new_content != orig:
            path.write_text(new_content, encoding="utf-8", newline="\n")
    return updated_calls


def main() -> None:
    # 1. Remove obsolete non-FG UI components so Rollup & auditI18n stay lean and clean
    for p in OBSOLETE_SRC_PATHS:
        if p.is_dir():
            shutil.rmtree(p)
            print(f"Removed dir: {p.relative_to(PLUGIN_DIR)}")
        elif p.exists():
            p.unlink()
            print(f"Removed file: {p.relative_to(PLUGIN_DIR)}")

    # 2. Load template.json, rebrand + apply EN overrides, prune unused keys
    template_path = I18N_DIR / "template.json"
    orig_template: dict[str, str] = json.loads(template_path.read_text(encoding="utf-8"))
    used_keys = extract_used_keys()

    new_template: dict[str, str] = {}
    pruned: list[str] = []
    for k, v in orig_template.items():
        if k not in used_keys:
            pruned.append(k)
            continue
        new_template[k] = EN_OVERRIDES.get(k, rebrand_text(v))

    template_path.write_text(
        json.dumps(new_template, indent=2, ensure_ascii=False) + "\n",
        encoding="utf-8",
        newline="\n",
    )
    print(f"Updated template.json: {len(new_template)} keys kept, {len(pruned)} pruned")

    # 3. Update every locale file in exact template key order
    for locale_path in sorted(I18N_DIR.glob("*.json")):
        if locale_path.name in METADATA_FILES:
            continue
        orig_loc: dict[str, str] = json.loads(locale_path.read_text(encoding="utf-8"))
        new_loc: dict[str, str] = {}
        is_ru = locale_path.name == "ru.json"
        for k in new_template:
            if is_ru and k in RU_OVERRIDES:
                new_loc[k] = RU_OVERRIDES[k]
            else:
                new_loc[k] = rebrand_text(orig_loc[k])
        locale_path.write_text(
            json.dumps(new_loc, indent=2, ensure_ascii=False) + "\n",
            encoding="utf-8",
            newline="\n",
        )
        print(f"Updated {locale_path.name}: {len(new_loc)} keys")

    # 4. Sync src/ t("KEY", fallback) calls to match template.json 100%
    n_updated = sync_src_fallbacks(new_template)
    print(f"Synced {n_updated} t() fallback literals across src/")


if __name__ == "__main__":
    main()
