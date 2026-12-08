#!/usr/bin/env python3
"""AC79 故事机 OTA 发布：上传版本化 UFW、更新 latest.txt，并只保留最新两版。

用法（仓库根目录）：
    python3 tools/ota_publish.py                 # 上传最新 UFW，更新清单，保留最新两版
    python3 tools/ota_publish.py --file xxx.ufw  # 指定固件
    python3 tools/ota_publish.py --manifest-only # 只更新 latest.txt，不重传固件
    python3 tools/ota_publish.py --dry-run       # 只打印计划
    python3 tools/ota_publish.py --keep 3        # 保留最新 3 版（默认 2：基线 + 目标）
    python3 tools/ota_publish.py --no-prune      # 不上传旧版本、不清理历史

凭据：~/.config/aitoy-ota/cos.env（COS_SECRET_ID / COS_SECRET_KEY）
清单格式：
    version=YYMMDDHHMM
    url=https://<bucket>.cos.<region>.myqcloud.com/WB-AC79-01_R01_YYMMDDHHMM.ufw
"""

import argparse
import glob
import hashlib
import hmac
import os
import re
import sys
import time
import urllib.error
import urllib.parse
import urllib.request

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
FW_DIR = os.path.join(ROOT, "cpu", "wl82", "tools")
CRED_FILE = os.path.expanduser("~/.config/aitoy-ota/cos.env")
BUCKET = os.environ.get("COS_BUCKET", "ai-talk-1258466190")
REGION = os.environ.get("COS_REGION", "ap-guangzhou")
MANIFEST = os.environ.get("COS_MANIFEST", "latest.txt")
FW_PREFIX = "WB-AC79-01_R01_"
NAME_RE = re.compile(r"^" + re.escape(FW_PREFIX) + r"(\d{10})\.ufw$")


def load_creds():
    cfg = {"COS_SECRET_ID": "", "COS_SECRET_KEY": ""}
    if not os.path.exists(CRED_FILE):
        sys.exit("缺少凭据文件：%s" % CRED_FILE)
    with open(CRED_FILE, "r", encoding="utf-8") as f:
        for line in f:
            line = line.strip()
            if not line or line.startswith("#") or "=" not in line:
                continue
            k, v = line.split("=", 1)
            cfg[k.strip()] = v.strip()
    if not cfg["COS_SECRET_ID"] or not cfg["COS_SECRET_KEY"]:
        sys.exit("凭据文件缺少 COS_SECRET_ID / COS_SECRET_KEY")
    return cfg


def cos_auth(method, path, host, cfg, extra, params=None):
    now = int(time.time())
    key_time = "%d;%d" % (now - 60, now + 3600)
    sign_key = hmac.new(cfg["COS_SECRET_KEY"].encode(), key_time.encode(),
                        hashlib.sha1).hexdigest()
    headers = {"host": host}
    headers.update({k.lower(): v for k, v in extra.items()})
    names = sorted(headers)
    header_list = ";".join(names)
    headers_str = "&".join("%s=%s" % (n, urllib.parse.quote(str(headers[n]), safe=""))
                           for n in names)
    plist = sorted(params or {})
    param_list = ";".join(plist)
    params_str = "&".join("%s=%s" % (urllib.parse.quote(k, safe=""),
                                     urllib.parse.quote(str(params[k]), safe=""))
                          for k in plist)
    http_string = "%s\n%s\n%s\n%s\n" % (method.lower(), path, params_str, headers_str)
    sts = "sha1\n%s\n%s\n" % (key_time,
                              hashlib.sha1(http_string.encode()).hexdigest())
    sig = hmac.new(sign_key.encode(), sts.encode(), hashlib.sha1).hexdigest()
    return ("q-sign-algorithm=sha1&q-ak=%s&q-sign-time=%s&q-key-time=%s"
            "&q-header-list=%s&q-url-param-list=%s&q-signature=%s"
            % (cfg["COS_SECRET_ID"], key_time, key_time, header_list, param_list, sig))


def cos_request(cfg, method, key, data=None, acl=None, ctype=None, timeout=180,
                params=None):
    host = "%s.cos.%s.myqcloud.com" % (BUCKET, REGION)
    path = "/" + urllib.parse.quote(key, safe="/")
    extra = {}
    if acl:
        extra["x-cos-acl"] = acl
    if ctype:
        extra["content-type"] = ctype
    headers = {"Host": host,
               "Authorization": cos_auth(method, path, host, cfg, extra, params)}
    headers.update(extra)
    if data is not None:
        headers["Content-Length"] = str(len(data))
    url = "https://" + host + path
    if params:
        url += "?" + "&".join("%s=%s" % (urllib.parse.quote(k, safe=""),
                                         urllib.parse.quote(str(params[k]), safe=""))
                              for k in sorted(params))
    req = urllib.request.Request(url, data=data, headers=headers, method=method)
    try:
        with urllib.request.urlopen(req, timeout=timeout) as r:
            return r.status, r.read()
    except urllib.error.HTTPError as e:
        return e.code, e.read()


def version_of_name(name):
    m = NAME_RE.match(name)
    return m.group(1) if m else None


def local_firmwares():
    files = glob.glob(os.path.join(FW_DIR, FW_PREFIX + "*.ufw"))
    files = [f for f in files if version_of_name(os.path.basename(f))]
    return sorted(files, key=lambda f: version_of_name(os.path.basename(f)),
                  reverse=True)


def pick_firmware(path):
    if path:
        fw = path if os.path.isabs(path) else os.path.join(ROOT, path)
        if not os.path.exists(fw):
            sys.exit("固件不存在：%s" % fw)
        return fw
    files = local_firmwares()
    if not files:
        sys.exit("没找到 %s/%s*.ufw，请先编译" % (FW_DIR, FW_PREFIX))
    return files[0]


def cloud_firmware_keys(cfg):
    status, body = cos_request(cfg, "GET", "", params={
        "prefix": FW_PREFIX, "max-keys": "1000"})
    if status != 200:
        print("列出云端固件失败 HTTP %d，跳过云端清理" % status)
        return None
    keys = re.findall(r"<Key>([^<]+)</Key>", body.decode("utf-8", "replace"))
    return [k for k in keys if version_of_name(k)]


def upload_file(cfg, path, acl, ctype):
    key = os.path.basename(path)
    with open(path, "rb") as f:
        blob = f.read()
    status, body = cos_request(cfg, "PUT", key, data=blob, acl=acl, ctype=ctype)
    if status != 200:
        sys.exit("上传 %s 失败 HTTP %d: %s" %
                 (key, status, body[:200].decode("utf-8", "replace")))
    print("   上传 %s OK" % key)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--file", help="指定 UFW 文件")
    ap.add_argument("--manifest-only", action="store_true", help="只更新 latest.txt")
    ap.add_argument("--dry-run", action="store_true", help="只打印计划")
    ap.add_argument("--keep", type=int, default=2, help="保留最新几版（默认 2）")
    ap.add_argument("--no-prune", action="store_true", help="不清理历史版本")
    args = ap.parse_args()

    fw = pick_firmware(args.file)
    name = os.path.basename(fw)
    version = version_of_name(name)
    if not version:
        sys.exit("固件名不符合规则 %sYYMMDDHHMM.ufw：%s" % (FW_PREFIX, name))
    size = os.path.getsize(fw)
    # 注意：复位后收尾的 net_ota.bin 只支持 HTTP，固件 URL 必须用 http://
    url = "http://%s.cos.%s.myqcloud.com/%s" % (BUCKET, REGION, name)
    manifest = ("version=%s\nurl=%s\n" % (version, url)).encode()

    # 本地按版本保留最新 keep 个；target 是本次发布，baseline 是次新
    keep_files = [fw]
    for f in local_firmwares():
        if os.path.abspath(f) != os.path.abspath(fw):
            keep_files.append(f)
        if len(keep_files) >= max(1, args.keep):
            break

    print("== OTA 发布")
    print("   固件   %s" % fw)
    print("   版本   %s" % version)
    print("   大小   %d B (%.3f MB)" % (size, size / 1048576.0))
    print("   地址   %s" % url)
    print("   清单   https://%s.cos.%s.myqcloud.com/%s" % (BUCKET, REGION, MANIFEST))
    if args.keep > 1:
        print("   保留   最新 %d 版（本次目标 + 上一版基线）" % args.keep)
    if args.dry_run:
        print("== dry-run，未上传")
        return

    cfg = load_creds()

    if not args.manifest_only:
        print("== 上传固件 ...")
        upload_file(cfg, fw, "public-read", "application/octet-stream")

        # 云端没有上一版基线时补传一份，保证云端也保留“基线 + 目标”
        if args.keep > 1 and not args.no_prune and len(keep_files) > 1:
            keys = cloud_firmware_keys(cfg)
            if keys is not None:
                base = keep_files[1]
                if os.path.basename(base) not in keys:
                    print("== 补传基线 ...")
                    upload_file(cfg, base, "public-read", "application/octet-stream")

    print("== 更新清单 %s ..." % MANIFEST)
    status, body = cos_request(cfg, "PUT", MANIFEST, data=manifest,
                               acl="public-read", ctype="text/plain; charset=utf-8")
    if status != 200:
        sys.exit("清单上传失败 HTTP %d: %s" %
                 (status, body[:200].decode("utf-8", "replace")))
    print("   OK")

    if args.no_prune or args.keep <= 0:
        print("== 完成（未清理历史）")
        return

    # 云端：只保留最新 keep 个版本化固件对象
    keys = cloud_firmware_keys(cfg)
    if keys:
        keys.sort(key=lambda k: version_of_name(k), reverse=True)
        keep_keys = set(keys[:args.keep])
        # 本次目标/基线必须保留
        keep_keys.add(name)
        for f in keep_files:
            keep_keys.add(os.path.basename(f))
        for k in sorted(keys):
            if k not in keep_keys:
                status, body = cos_request(cfg, "DELETE", k)
                if status in (200, 204):
                    print("   云端删除 %s" % k)
                else:
                    print("   云端删除 %s 失败 HTTP %d" % (k, status))

    # 本地：只保留最新 keep 个命名固件；jl_isd.ufw 等非命名文件不动
    for f in local_firmwares():
        if f not in keep_files:
            try:
                os.remove(f)
                print("   本地删除 %s" % os.path.basename(f))
            except OSError as e:
                print("   本地删除 %s 失败: %s" % (os.path.basename(f), e))

    print("== 完成")


if __name__ == "__main__":
    main()
