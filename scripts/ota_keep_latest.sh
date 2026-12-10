#!/bin/sh
# 只保留 cpu/wl82/tools 下最新的 N 个版本化固件
#   WB-AC79-01_R01_<YYMMDDHHMM>.ufw
#
# 用法:
#   scripts/ota_keep_latest.sh              # 默认保留最新 2 个
#   scripts/ota_keep_latest.sh --keep 3
#   scripts/ota_keep_latest.sh --dry-run    # 只打印,不删除
set -eu

ROOT=$(git rev-parse --show-toplevel 2>/dev/null || pwd)
DIR="$ROOT/cpu/wl82/tools"
KEEP=2
DRY=0

while [ $# -gt 0 ]; do
    case "$1" in
        --keep)
            [ $# -ge 2 ] || { echo "--keep 需要参数" >&2; exit 1; }
            KEEP=$2
            shift 2
            ;;
        --dry-run)
            DRY=1
            shift
            ;;
        -h|--help)
            echo "用法: $0 [--keep N] [--dry-run]"
            exit 0
            ;;
        *)
            echo "未知参数: $1" >&2
            exit 1
            ;;
    esac
done

case "$KEEP" in
    ''|*[!0-9]*|0)
        echo "--keep 必须是 >=1 的整数" >&2
        exit 1
        ;;
esac

files=$(find "$DIR" -maxdepth 1 -type f -name 'WB-AC79-01_R01_*.ufw' | sort -r)
if [ -z "$files" ]; then
    echo "没有找到 $DIR/WB-AC79-01_R01_*.ufw"
    exit 0
fi

i=0
printf '%s\n' "$files" | while IFS= read -r f; do
    i=$((i + 1))
    if [ "$i" -le "$KEEP" ]; then
        echo "保留 $(basename "$f")"
    elif [ "$DRY" -eq 1 ]; then
        echo "将删除 $(basename "$f")"
    else
        rm -f "$f"
        echo "删除 $(basename "$f")"
    fi
done
