# OTA 发布与下载指南(双备份)

> 适用:7912AB 故事机(AC7912,双备份 `CONFIG_DOUBLE_BANK_ENABLE=1`)
> 结论:双备份网络 OTA 由 **App 端**通过 HTTPS + Basic 下载,uboot 不再联网,
> 所以 **不需要 HTTP 下载通道**;单备份架构不支持网络 OTA。

---

## 1. 版本与命名约定

| 项 | 约定 |
|---|---|
| 固件版本 | `YYMMDDHHMM`(构建时间,10 位数字) |
| OTA 包名 | `WB-AC79-01_R01_<版本>.ufw` |
| 清单位置 | `<目录>/latest.txt` |
| 清单格式 | `version=<版本>\nurl=<OTA 包 HTTPS 直链>` |
| 芯片/机型/版本目录 | `vendor/AC7912/WB-AC79-01_R01/v1.0.0/` |
| 双备份版本号 | `cpu/wl82/tools/isd_config_rule.c` 的 `BR22_TWS_VERSION`,**每次发布 +1** |

---

## 2. 产物与用途(不要混用)

| 文件 | 用途 | 备注 |
|---|---|---|
| `cpu/wl82/tools/jl_isd_extend.bin` | **8MB 整片镜像** | 首次烧录 / 单备份切双备份 / 全片擦除 |
| `cpu/wl82/tools/jl_isd.fw` / `.bin` | USB 普通烧录 | 不改 flash 布局时使用 |
| `cpu/wl82/tools/db_update_files_data.bin` | **双备份网络 OTA 包** | 上传前改名为 `WB-AC79-01_R01_<版本>.ufw` |
| `cpu/wl82/tools/jl_isd.ufw` | SD/U 盘单备份升级包 | **不能**作为网络 OTA 包 |
| `cpu/wl82/tools/WB-AC79-01_R01_<版本>.ufw`(Makefile 生成) | 是 `jl_isd.ufw` 的版本化拷贝 | 用于 SD/U 盘;网络 OTA 要换成 `db_update_files_data.bin` 的内容 |

> 之前踩过的坑:直接把 `jl_isd.ufw` 当网络 OTA 包上传,双备份会写入/校验失败。
> 网络 OTA 的 **内容** 必须是 `db_update_files_data.bin`,只是文件名按版本规则改成 `.ufw`。

---

## 3. 关键配置(App 端)

`apps/wifi_story_machine/include/app_config.h`:

```c
#define CONFIG_DOUBLE_BANK_ENABLE      1      /* 双备份 */
#define CONFIG_OTA_NET_UPDATE          1
#define CONFIG_OTA_FW_URL              "https://ota.smoothvaa.com:8080/vendor/AC7912/WB-AC79-01_R01/v1.0.0/latest.txt"
#define CONFIG_OTA_HTTP_AUTH           "Authorization: Basic c21vb3RodmFhOmJhaWx2MDgwMQ=="
```

- `CONFIG_OTA_FW_URL`:设备启动后拉取的清单地址(HTTPS 可以)。
- `CONFIG_OTA_HTTP_AUTH`:服务器 Basic 认证头,**不要带结尾 `\r\n`**,`http_cli` 会补。
  - 当前凭据:`smoothvaa:bailv0801`,Base64 = `c21vb3RodmFhOmJhaWx2MDgwMQ==`。
- `CONFIG_OTA_FW_VERSION` / `CONFIG_OTA_FW_NAME`:由 Makefile 用 `FW_OTA_TIME` 以 `-D` 注入。
- 单备份的 `NET_UFW_UPDATA` 分支保留在代码里,但单备份不支持网络 OTA。

---

## 4. 构建

```bash
make ac791n_wifi_story_machine \
  FW_OTA_TIME=2612101130 \
  TOOL_DIR=$HOME/toolchains/jieli/pi32v2/bin \
  JIELI_TOOLCHAIN_BASE=$HOME/toolchains/jieli/pi32v2 -j8
```

注意:

1. `FW_OTA_TIME` 默认取 `date +%y%m%d%H%M`。**同一分钟内多次构建版本号会相同**;
   发布前用 `FW_OTA_TIME=YYMMDDHHMM` 强制指定一个更大的版本。
2. `FW_OTA_TIME` 是通过命令行 `-D` 传的,make **不会**因为命令行宏变化而重编已有对象;
   强制指定版本后要 `touch` 使用该宏的文件,或 `make clean`:
   ```bash
   touch apps/wifi_story_machine/ota/net_ota_update.c \
         apps/wifi_story_machine/ui/ui_wifi_cfg.c
   ```
3. 每次发布前把 `cpu/wl82/tools/isd_config_rule.c` 的 `BR22_TWS_VERSION` +1。
4. 双备份包由 `-update_files normal` 生成:`cpu/wl82/tools/db_update_files_data.bin`。

---

## 5. 生成上传文件

```bash
cd /tmp/ota_upload
cp <repo>/cpu/wl82/tools/db_update_files_data.bin \
   WB-AC79-01_R01_2612101130.ufw

cat > latest.txt <<'EOF'
version=2612101130
url=https://ota.smoothvaa.com:8080/vendor/AC7912/WB-AC79-01_R01/v1.0.0/WB-AC79-01_R01_2612101130.ufw
EOF
```

清单里的 `version`、包名里的版本、设备里的 `CONFIG_OTA_FW_VERSION` 三者要一致/对应。

---

## 6. 上传(vendor_ota_upload.sh)

仓库内脚本:`scripts/vendor_ota_upload.sh`(T14Builder 上已安装到
`/usr/local/bin/vendor_ota_upload.sh`)。新机器安装:

```bash
sudo install -m 755 scripts/vendor_ota_upload.sh /usr/local/bin/
```

上传走 SSH/SCP,不走 HTTPS 域名。需要该机器有可登录
`litchijun@8.134.132.120:12119` 的 SSH 密钥(脚本不处理密码)。
默认值可用环境变量覆盖:`OTA_HOST` / `OTA_PORT` / `OTA_USER` / `OTA_AUTH`
(`OTA_AUTH` 只用于上传后验证下载,不是上传认证)。

```bash
vendor_ota_upload.sh AC7912 WB-AC79-01_R01 v1.0.0 \
    WB-AC79-01_R01_2612101130.ufw latest.txt
```

- 上传地址:`https://ota.smoothvaa.com:8080/vendor/<芯片>/<机型>/<版本>/<文件名>`
- 内部流程:
  1. `ssh/scp` 到 `8.134.132.120:12119`,用户 `litchijun`;
  2. 先传 `/tmp/hcota/vendor/<芯片>/<机型>/<版本>/<文件>.part`;
  3. 服务器 `md5sum` 校验一致后改名为正式文件;
  4. cron 每分钟同步到 `/var/www/hcota/...`;
  5. 脚本用 `smoothvaa:bailv0801` 轮询线上地址,最多等 180 秒。
- 路径/文件名规则:只允许 `字母/数字/._-`,必须有扩展名,不能 `.part` 结尾、不能以 `-` 开头。
- 先看流程可加 `--dry-run`。

读取需要 Basic 认证:

```bash
curl -u 'smoothvaa:bailv0801' -O <地址>
# 等价:
curl -H 'Authorization: Basic c21vb3RodmFhOmJhaWx2MDgwMQ==' -O <地址>
```

删除旧文件需要服务器写权限:文件属于 `www-data`,`litchijun` 直接 `rm` 会 Permission denied;
需要 `sudo`(要密码)或让管理员删除。

---

## 7. 设备端下载/升级流程

```
点“升级”
  → GET <CONFIG_OTA_FW_URL>(HTTPS + Basic)
  → 解析 latest.txt: version / url
  → strcmp(server, CONFIG_OTA_FW_VERSION) < 0 ? 拒绝(-5)
  → get_update_data(url)
      → net_fopen("update-ota.ufw", "w")     // 触发双备份写 flash
      → HTTP GET OTA 包,边下边 net_fwrite
      → net_fclose: 写入另一份 bank + 设置启动信息
  → 2 秒后复位
  → uboot 按 boot info 启动新 bank
```

关键日志:

```
[NET_OTA] manifest version=2612101130
[NET_OTA] version check ok: server 2612101130, current 2612101126
[NET_OTA] dual-bank download: https://.../WB-AC79-01_R01_2612101130.ufw
net_update successfuly, system will reset after 2s
```

- TLS:JL `https_cli` 的 `mbedtls_ssl_conf_authmode` 为 **OPTIONAL**,证书/时间异常不会阻断连接。
- 下载进度:当前 `get_update_data` 没有进度回调,UI 会停在“正在下载 1%”,下载完变“升级中”;后续可补。
- 单备份的 uboot `net_ota` 只支持 HTTP,双备份不需要它联网。

---

## 8. 首次烧录 / 升级前提

1. 新机器或从单备份切换双备份:**必须整片烧 `jl_isd_extend.bin`**(会清 VM/WiFi)。
2. 已经在双备份、且固件里的 `CONFIG_OTA_FW_URL` 指向目标服务器时,才能直接 OTA。
   如果设备固件还指向旧地址(COS),要先 USB 烧一版指向新服务器的固件作为跳板。
3. `BR22_TWS_VERSION` 每次发布 +1,保证 boot info 版本递增。

---

## 9. 版本保留规则

- **`cpu/wl82/tools/` 下最多保留 2 个** `WB-AC79-01_R01_*.ufw`:最新 + 次新。
- 手工清理:
  ```bash
  scripts/ota_keep_latest.sh            # 保留最新 2 个
  scripts/ota_keep_latest.sh --dry-run  # 只看会删哪些
  scripts/ota_keep_latest.sh --keep 3   # 改保留数量
  ```
- `release/` 目录是本地发布包(已被 `.gitignore` 忽略),不保留,需要时临时生成。
- 服务器上的历史包由管理员/`sudo` 维护;`vendor_ota_upload.sh` 只增不删。

---

## 10. 常见问题

| 现象 | 原因/处理 |
|---|---|
| `net ota start fail -5` / UI“服务器固件版本过旧” | 清单 `version` 不大于设备当前版本;发更大的版本 |
| `-6` | 非清单 URL 且文件名没有 `WB-AC79-01_R01_YYMMDDHHMM.ufw` 格式 |
| `-7` | 设备 `CONFIG_OTA_FW_VERSION` 为空(构建未注入) |
| `-8` / `manifest get fail` | 清单拉取失败:401(认证头/凭据)、TLS、URL 错、WiFi 未连 |
| 下载完成但没更新 | OTA 包内容错(用了 `jl_isd.ufw` 而不是 `db_update_files_data.bin`),或 `BR22_TWS_VERSION` 没递增 |
| 上传后马上访问 404 | cron 每分钟同步,脚本会等;手工查可等 1 分钟后 `curl -u ...` |
| 服务器上删文件失败 | 文件属于 `www-data`,需要 `sudo`/管理员 |
| UI 停在 1% | 当前下载无进度回调,等下载完成即可;后续补进度 |

---

## 11. 当前发布状态(示例)

```
目录: https://ota.smoothvaa.com:8080/vendor/AC7912/WB-AC79-01_R01/v1.0.0/
清单: latest.txt
      version=2612101130
      url=https://.../WB-AC79-01_R01_2612101130.ufw
包:   WB-AC79-01_R01_2612101130.ufw   3,582,997 B
认证: Basic smoothvaa:bailv0801
```

跳板固件(指向该服务器、带认证):
`jl_isd.fw`,版本 `2612101126`;烧录后点升级即可 OTA 到 `2612101130`。

---

## 11. 界面资源（GIF / UIPACKRES）在线更新

网络 OTA 包 `db_update_files_data.bin` 只包含 `app_core`，**不包含 UIPACKRES**：
以前换 `ui_res/bg_*.bg` 后只走 OTA，设备上的旧资源不会变，表现为相册 GIF 全部“加载失败”。
现在固件增加了一路独立的界面资源更新：

1. **构建产物**：`make ac791n_wifi_story_machine` 除了 `WB-AC79-01_R01_<版本>.ufw`，
   还会把 `packres/UIPACKRES` 复制为 `WB-AC79-01_R01_<版本>_ui.bin`（约 739KB）。
2. **server 发布**：把 `.ufw`、`_ui.bin` 和 `latest.txt` 一起上传；`latest.txt` 在原有
   `version=` / `url=` 后追加 3 行（`ui_crc` 取自 `_ui.bin` 头部 offset 2 的 `data_crc`，
   小端 u16；`ui_len` 为文件总字节数）：
   ```
   version=2612212358
   url=https://ota.smoothvaa.com:8080/vendor/AC7912/WB-AC79-01_R01/v1.0.0/WB-AC79-01_R01_2612212358.ufw
   ui_len=738592
   ui_crc=8efd
   ui_url=https://ota.smoothvaa.com:8080/vendor/AC7912/WB-AC79-01_R01/v1.0.0/WB-AC79-01_R01_2612212358_ui.bin
   ```
   `tools/ota_publish.py` 已支持自动上传 `<版本>_ui.bin` 并写入这 3 行；走
   `vendor_ota_upload.sh` 时把 3 个文件作为参数一起传即可。
3. **设备端逻辑**：
   - `net_ota_manifest_get()` 解析可选 `ui_url/ui_len/ui_crc`；检查更新时读取本机
     `mnt/sdfile/EXT_RESERVED/uipackres` 的 SDFILE 文件头（`len` + `data_crc`）对比，
     不一致则 `NET_OTA_CHECK_AVAILABLE_UI`。
   - 下载 `_ui.bin` 时边收边按 4KB 扇区写 `UIPACKRES` 预留区，校验文件头 CRC 和
     内容 CRC16 后最后写第 0 扇区，写完全部回读 CRC 校验，然后软复位让 sdfile 重挂载。
   - **老固件先升到带本功能的新固件**：旧固件不认 `ui_*` 字段，只升 app；新固件首次
     开机联网后检测到 VM 记录的旧版本 ≠ 当前版本，自动进升级页检查并补下 UI 资源
     （进度条显示“正在更新内容 xx%”），完成后自动重启。客户只需点一次升级。
   - 之后**只换 GIF/UI 资源**时，可保持 app 版本不变，只更新清单里的 `ui_*` 三行并上传
     新的 `_ui.bin`；设备进「设置 → 系统更新 → 检查更新」会显示“发现新内容”，
     点下载即可（app 不下载，只写资源）。
   - `tools/ota_publish.py` 的 `ui_res_info()` 可校验 `_ui.bin` 文件头/CRC，防止传错包。

