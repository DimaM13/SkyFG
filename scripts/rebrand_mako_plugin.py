#!/usr/bin/env python3
"""Rebrand MAKO v5.5.0 Decky plugin UI strings and i18n bundles to SkyFG / SkyFrame.

Keeps all i18n keys, placeholders, and strict i18n-contract.mjs invariants intact:
- Every t("KEY", "fallback") literal in src/ matches defaults/i18n/template.json exactly.
- Unused keys (removed Lossless Scaling / Ko-fi UI) are pruned across template.json and every locale.
- Preserves explicit credit that SkyFG is based on MAKO v5.5.0 (GPL-3.0-or-later).
"""

from __future__ import annotations

import json
import re
from pathlib import Path

PLUGIN_DIR = Path(r"D:\SkyFG\mako-exp\mako-repo\plugin")
I18N_DIR = PLUGIN_DIR / "defaults" / "i18n"
SRC_DIR = PLUGIN_DIR / "src"

METADATA_FILES = {"language_metadata.json", "steam_language_map.json", "template.json"}

# Bespoke English overrides (must match t(KEY, fallback) in src/)
EN_OVERRIDES: dict[str, str] = {
    "SCALING_ENABLED_DESC": (
        "Enable before launch for SkyFG Scaler; off disables scaling. "
        "Test Fullscreen, Borderless Fullscreen, or Windowed if Scaling does not work."
    ),
    "SCALING_METHOD_MAKO": "SkyFG Scaler",
    "SCALING_SHARPNESS_DESC": "SkyFG Scaler: 0–100% of its 3x sharpening baseline.",
    "CONFIG_ULTRA_PERFORMANCE_DESC": (
        "Cuts GPU and memory use on low-power devices at some cost to image quality. "
        "Locks Flow Scale at 60% for SkyFrame, uses at least Performance mode, "
        "and selects SkyFG Scaler when Scaling is enabled."
    ),
    "CONFIG_ALLOW_FP16_DESC": (
        "Global precision setting for all profiles: on requests FP16; off uses FP32. "
        "Applies to SkyFrame and SkyFG Scaler. Restart the game after changing it."
    ),
    "CONFIG_FG_MODEL_DESC": (
        "SkyFrame Fluid Cinema runs natively over Vulkan 1.2 on top of the MAKO v5.5.0 "
        "Gamescope renderer. No external DLLs required."
    ),
    "CONFIG_MAKO_FG_MODE": "SkyFrame Mode",
    "CONFIG_MAKO_FG_MODE_DESC": (
        "Controls SkyFrame optical-flow density. Balanced is tuned for Steam Deck 15W. "
        "Performance and Extra Performance save more GPU time; Quality uses denser motion analysis. "
        "Ultra Performance uses at least Performance."
    ),
}

# Bespoke Russian overrides
RU_OVERRIDES: dict[str, str] = {
    "SCALING_ENABLED_DESC": (
        "Включите перед запуском для SkyFG Scaler; отключение выключает масштабирование. "
        "Если масштабирование не работает, попробуйте полноэкранный режим, окно без рамок или оконный режим."
    ),
    "SCALING_METHOD_MAKO": "SkyFG Scaler",
    "SCALING_SHARPNESS_DESC": "SkyFG Scaler: 0–100% от базового уровня 3x резкости.",
    "CONFIG_ULTRA_PERFORMANCE_DESC": (
        "Снижает нагрузку на GPU и память на портативных устройствах ценой небольшого снижения качества. "
        "Фиксирует масштаб потока на 60% для SkyFrame, использует режим не ниже «Производительность» "
        "и выбирает SkyFG Scaler при включённом масштабировании."
    ),
    "CONFIG_ALLOW_FP16_DESC": (
        "Глобальная настройка точности для всех профилей: включено — FP16; выключено — FP32. "
        "Применяется к SkyFrame и SkyFG Scaler. После изменения перезапустите игру."
    ),
    "CONFIG_FG_MODEL_DESC": (
        "SkyFrame Fluid Cinema работает нативно через Vulkan 1.2 на базе рендерера MAKO v5.5.0 для Gamescope. "
        "Внешние DLL не требуются."
    ),
    "CONFIG_MAKO_FG_MODE": "Режим SkyFrame",
    "CONFIG_MAKO_FG_MODE_DESC": (
        "Управляет плотностью оптического потока SkyFrame. «Баланс» настроен под Steam Deck 15W. "
        "«Производительность» и «Ультра-производительность» экономят ресурсы GPU; «Качество» даёт более детальный анализ движения. "
        "«Ультра-производительность» использует режим не ниже «Производительность»."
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
    # Preserve placeholders {name} completely untouched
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
    """Find every translation key passed to t("KEY", ...) in src/."""
    used: set[str] = set()
    pattern = re.compile(r'\bt\(\s*["\']([A-Z][A-Z0-9_]*)["\']\s*,')
    for path in SRC_DIR.rglob("*"):
        if path.suffix not in (".ts", ".tsx"):
            continue
        content = path.read_text(encoding="utf-8")
        for m in pattern.finditer(content):
            used.add(m.group(1))
    return used


def js_quote_matching(orig_literal: str, new_value: str) -> str:
    """Format new_value using the same JS string quote style where safe."""
    # Always use JSON double-quoted string (valid in TS/JS for all newlines/quotes/unicode)
    return json.dumps(new_value, ensure_ascii=False)


def sync_src_fallbacks(template: dict[str, str]) -> int:
    """Rewrite second argument of every t("KEY", "fallback"[, ...]) in src/ to match template[KEY]."""
    # Match t( "KEY" , <string literal>  where string literal is "..." or '...'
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
            new_lit = js_quote_matching(m.group(0), template[key])
            replacement = f"{prefix}{new_lit}"
            if replacement != m.group(0):
                updated_calls += 1
            return replacement

        new_content = call_re.sub(repl, orig)
        if new_content != orig:
            path.write_text(new_content, encoding="utf-8", newline="\n")
    return updated_calls


def main() -> None:
    # 1. Remove SupportMakoButton.tsx (Ko-fi button referencing ../../../engine/)
    support_btn = SRC_DIR / "components" / "SupportMakoButton.tsx"
    if support_btn.exists():
        support_btn.unlink()
        print("Removed src/components/SupportMakoButton.tsx")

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
    print(f"Updated template.json: {len(new_template)} keys kept, {len(pruned)} pruned: {pruned}")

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
