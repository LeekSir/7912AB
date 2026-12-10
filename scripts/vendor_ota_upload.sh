#!/bin/bash
#
# OTA 包上传 (供应商 / 其他芯片项目)
#
# 用法:
#   vendor_ota_upload.sh <芯片> <机型> <版本> <包文件> [包文件...]
#
# 发布后地址:
#   https://ota.smoothvaa.com:8080/vendor/<芯片>/<机型>/<版本>/<包文件名>
#
# 流程: 上传到服务器暂存区(.part 临时名) -> md5 校验 -> 改名发布
#       -> 等 cron 同步(每分钟一次) -> 线上验证
# 中途失败不会自动回滚: 已改名的文件保持已发布状态。
#
set -e

# ── 服务器配置 (勿改) ─────────────────────────────
HOST=${OTA_HOST:-8.134.132.120}
PORT=${OTA_PORT:-12119}
REMOTE_USER=${OTA_USER:-litchijun}
AUTH=${OTA_AUTH:-smoothvaa:bailv0801}
BASE_URL=${OTA_URL:-https://ota.smoothvaa.com:8080}
PREFIX=${OTA_PREFIX:-vendor}
WAIT_TIMEOUT=${OTA_WAIT_TIMEOUT:-180}
DOCROOT=/var/www/hcota
# ──────────────────────────────────────────────────

SSH="ssh -p ${PORT} -o ConnectTimeout=15"
SCP="scp -P ${PORT} -o ConnectTimeout=15"
ME=$(basename "$0")

DRY_RUN=0
usage() {
    cat <<EOF
用法: ${ME} [--dry-run] <芯片> <机型> <版本> <包文件> [包文件...]

示例:
  ${ME} rk3566 abd100 v1.0.2 OTA_v1.0.2.bin
  ${ME} rk3566 abd100 v1.0.2 OTA_v1.0.2.bin desc.json
  ${ME} --dry-run rk3566 abd100 v1.0.2 OTA_v1.0.2.bin    # 只看流程, 不上传

地址: ${BASE_URL}/${PREFIX}/<芯片>/<机型>/<版本>/<包文件名>

规则:
  路径段和文件名只用 字母/数字/._-
  文件名必须带扩展名, 不能以 .part 结尾, 不能以 - 开头
EOF
    exit 1
}

while [ $# -gt 0 ]; do
    case "$1" in
        -h|--help) usage ;;
        --dry-run) DRY_RUN=1; shift ;;
        --) shift; break ;;
        -*) echo "错误: 未知选项 $1"; echo; usage ;;
        *) break ;;
    esac
done

[ $# -ge 4 ] || usage

CHIP=$1
MODEL=$2
VERSION=$3
shift 3

check_segment() {
    local name=$1 value=$2
    [ -n "$value" ] || { echo "错误: ${name} 为空"; exit 1; }
    case "$value" in
        *..*) echo "错误: ${name} 「${value}」不能含 .."; exit 1 ;;
    esac
    echo "$value" | grep -qE '^[A-Za-z0-9._-]+$' || {
        echo "错误: ${name} 「${value}」含非法字符, 只允许字母/数字/._-"; exit 1
    }
}

# 前缀允许多级目录, 同样禁止 ..
if ! echo "$PREFIX" | grep -qE '^[A-Za-z0-9._/-]+$' || echo "$PREFIX" | grep -q '\.\.'; then
    echo "错误: OTA_PREFIX 非法 (只允许字母/数字/._-/, 不允许 ..)"
    exit 1
fi
PREFIX=${PREFIX#/}
PREFIX=${PREFIX%/}
[ -n "$PREFIX" ] || { echo "错误: OTA_PREFIX 不能为空"; exit 1; }

check_segment "芯片" "$CHIP"
check_segment "机型" "$MODEL"
check_segment "版本" "$VERSION"

case "$WAIT_TIMEOUT" in
    ''|*[!0-9]*) WAIT_TIMEOUT=180 ;;
esac

REL_DIR="${PREFIX}/${CHIP}/${MODEL}/${VERSION}"
STAGE_DIR="/tmp/hcota/${REL_DIR}"

run() {
    local desc=$1
    shift
    if [ "$DRY_RUN" -eq 1 ]; then
        echo "    [dry-run] ${desc}"
    else
        "$@"
    fi
}

# 本地文件 + 文件名规则检查
FILES=()
URLS=()
for f in "$@"; do
    [ -f "$f" ] || { echo "错误: 文件不存在: $f"; exit 1; }
    base=$(basename "$f")
    case "$base" in
        -*)     echo "错误: 文件名不能以 - 开头: $base"; exit 1 ;;
        *.part) echo "错误: 文件名不能以 .part 结尾: $base"; exit 1 ;;
        *.*)    ;;
        *)      echo "错误: 文件名必须带扩展名, 否则服务器不会同步: $base"; exit 1 ;;
    esac
    echo "$base" | grep -qE '^[A-Za-z0-9._-]+$' || {
        echo "错误: 文件名含非法字符 (只允许字母/数字/._-): $base"; exit 1
    }
    FILES+=("$(cd "$(dirname "$f")" && pwd)/$base")
    URLS+=("${BASE_URL}/${REL_DIR}/${base}")
done

echo "芯片/机型/版本: ${CHIP}/${MODEL}/${VERSION}"
echo "发布目录:       ${DOCROOT}/${REL_DIR}/"
echo

for f in "${FILES[@]}"; do
    base=$(basename "$f")
    echo ">>> ${base}"

    # 每个文件传前重建目录: 同步任务会清掉暂存区里的空目录
    run "建暂存目录" ${SSH} ${REMOTE_USER}@${HOST} "mkdir -p '${STAGE_DIR}' >/dev/null 2>&1"
    [ "$DRY_RUN" -eq 1 ] || echo "    上传中..."
    run "上传到暂存区 (.part 临时名)" ${SCP} -q "$f" "${REMOTE_USER}@${HOST}:${STAGE_DIR}/${base}.part"

    local_md5=$(md5sum "$f")
    local_md5=${local_md5%% *}

    if [ "$DRY_RUN" -eq 1 ]; then
        echo "    [dry-run] md5 校验 + 改名发布"
        continue
    fi

    # 不接 awk: 连接失败时让 set -e 直接中止, 避免误报成 md5 不一致
    remote_out=$(${SSH} ${REMOTE_USER}@${HOST} "md5sum '${STAGE_DIR}/${base}.part'")
    remote_md5=${remote_out%% *}
    if [ "$local_md5" != "$remote_md5" ]; then
        echo "    md5 校验失败, 未发布 (本地 ${local_md5} / 服务器 ${remote_md5})"
        echo "    直接重跑本命令即可覆盖重传"
        exit 1
    fi
    echo "    md5 一致"

    # 改名即发布
    run "改名发布" ${SSH} ${REMOTE_USER}@${HOST} "mv '${STAGE_DIR}/${base}.part' '${STAGE_DIR}/${base}'"
    echo "    已交付暂存区"
done

echo

if [ "$DRY_RUN" -eq 1 ]; then
    echo "[dry-run] 跳过同步等待与线上验证, 预期地址:"
    for url in "${URLS[@]}"; do
        echo "  ${url}"
    done
    exit 0
fi

echo "等待服务器同步 (每分钟一次)..."

wait_published() {
    local url=$1 elapsed=0
    while [ $elapsed -lt $WAIT_TIMEOUT ]; do
        code=$(curl -s -o /dev/null -w '%{http_code}' -u "$AUTH" --max-time 10 "$url" || true)
        case "$code" in
            200|206) return 0 ;;
        esac
        sleep 5
        elapsed=$((elapsed + 5))
    done
    return 1
}

FAILED=0
for url in "${URLS[@]}"; do
    if wait_published "$url"; then
        echo "已发布: ${url}"
    else
        echo "超时未发布: ${url}"
        echo "  稍后复查: curl -u '${AUTH}' -sI '${url}'"
        FAILED=1
    fi
done

[ $FAILED -eq 0 ] || exit 1

echo
echo "================ 交付供应商 ================"
for url in "${URLS[@]}"; do
    echo "地址: ${url}"
done
echo
echo "下载: curl -u '${AUTH}' -O <地址>"
echo "要求: HTTPS (TLS 1.2/1.3), Let's Encrypt 证书,"
echo "      设备需内置 ISRG Root X1 且系统时间正确"
echo "能力: 支持 HEAD 取大小, 支持 Range 断点续传"
echo "边界: 服务器只做静态文件分发, 版本比较/校验/回滚由设备端实现"
echo "============================================"
