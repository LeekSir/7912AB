#!/usr/bin/env python3
"""把 simulator/ + 实际 UI 源码 + LVGL v8 源码打成可单独拷到 Windows 的目录/zip。"""
import shutil
import sys
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
SIM = ROOT / "simulator"
OUT = ROOT / "simulator_standalone"
ZIP = ROOT / "ai_speaker_ui_sim_win.zip"

UI_CUSTOM = ROOT / "apps/wifi_story_machine/ui/talk_ui/custom"
LVGL = ROOT / "apps/common/example/third_party/lvgl_v8"
LLM = ROOT / "apps/wifi_story_machine/llm"

UI_FILES = [
    "watch_ui.c",
    "ui_speaker.c",
    "ui_speaker.h",
    "audio_focus.c",
    "audio_focus.h",
    "alarm_sound.h",
    "ui_theme.h",
    "custom.h",
    "lv_font_watch_20.c",
    "lv_font_watch_14.c",
    "lv_font_supp_20.c",
    "lv_font_supp_14.c",
    "lv_font_supp2_20.c",
    "lv_font_supp2_14.c",
    "lv_font_music_16.c",
    "sunflower_logo.c",
]

def copy_file(src: Path, dst: Path):
    dst.parent.mkdir(parents=True, exist_ok=True)
    shutil.copy2(src, dst)

def main():
    if OUT.exists():
        shutil.rmtree(OUT)
    if ZIP.exists():
        ZIP.unlink()
    OUT.mkdir(parents=True)

    # 模拟器自身文件
    for name in ["CMakeLists.txt", "lv_conf.h", "README.md", "build_win.bat", ".gitignore"]:
        copy_file(SIM / name, OUT / name)
    shutil.copytree(SIM / "include", OUT / "include")
    shutil.copytree(SIM / "src", OUT / "src")

    # UI 源码（保持相对路径结构，watch_ui.c 里的 ../../../llm/story_voice.h 才能解析到）
    for name in UI_FILES:
        copy_file(UI_CUSTOM / name, OUT / "ui" / "talk_ui" / "custom" / name)
    copy_file(LLM / "story_voice.h", OUT / "llm" / "story_voice.h")
    copy_file(ROOT / "apps/wifi_story_machine/ota/net_ota_update.h",
              OUT / "ota" / "net_ota_update.h")

    # LVGL v8 源码（只要 lvgl.h + src/）
    copy_file(LVGL / "lvgl.h", OUT / "vendor" / "lvgl_v8" / "lvgl.h")
    shutil.copytree(LVGL / "src", OUT / "vendor" / "lvgl_v8" / "src")

    # 打包 zip（解压后直接运行 build_win.bat）
    with zipfile.ZipFile(ZIP, "w", zipfile.ZIP_DEFLATED) as zf:
        for f in sorted(OUT.rglob("*")):
            if f.is_file():
                zf.write(f, Path("ai_speaker_ui_sim") / f.relative_to(OUT))

    total = sum(1 for _ in OUT.rglob("*") if _.is_file())
    print(f"standalone dir: {OUT}")
    print(f"zip: {ZIP} ({ZIP.stat().st_size / 1024 / 1024:.1f} MB, {total} files)")

if __name__ == "__main__":
    main()
