# OTA 升级逻辑设计：网络升级 + SD/USB 卡升级

> 状态：逻辑设计稿（接口未定，URL/版本策略待补）
> 参考：`~/hcrtos/hcrtos`（hcfota 网络升级）、本 SDK 的 `apps/common/update/`、
> `apps/common/dev_manager/dev_update.c`、`apps/common/example/update/sd_udisk_upgrade/`

---

## 一、先看两套参考实现

### 1.1 hcrtos 的网络升级（hcfota）

hcrtos 把网络升级拆成**两个独立阶段**，这是最值得借鉴的地方：

```
阶段 A：查配置（很小，几百字节）
  GET  NETWORK_UPGRADE_URL            // 例：.../HCFOTA.jsonp
  jsonp_callback({ product, version, force_upgrade, url })
  → 产品名匹配？版本比本地新？force_upgrade 是否允许自动升？
  → 得到固件 url（或 backup url）

阶段 B：下载 + 烧录（大文件）
  hcfota_url(url, report_cb, usrdata)
    ├─ 网络地址：先下载到本地（hcfota_download），再按本地文件升级
    ├─ 本地路径：直接读
    ├─ 校验：header CRC / payload CRC / product / version
    ├─ 烧录：写 flash
    └─ report_cb(HCFOTA_REPORT_EVENT_DOWNLOAD_PROGRESS / UPGRADE_PROGRESS, percent)
  最后 reboot，由 hcboot 完成/收尾
```

要点：

1. **配置与固件分离**：先拉小配置判断“要不要升”，不是每次都拉整个固件。
2. **配置字段**：`product`（产品名）、`version`（版本号，建议构建时间/单调递增）、
   `force_upgrade`（是否允许自动升级）、`url`（固件地址）。可扩展 `backup_url`、`size`、`crc`。
3. **版本比较规则**（`network_api.c: network_check_upgrade_url`）：
   - 产品名必须一致；
   - `force_upgrade == true` 才允许自动升级；
   - `web_version > local_version` 才升，相等/更旧直接放弃。
4. **进度回调分两段**：下载进度、烧录进度分别上报 UI。
5. **落地方式有二**：
   - `hcfota_url`：下载+烧录一体；
   - `hcfota_download(url, path)` + `hcfota_reboot(modes)`：先落盘，再置标志重启，
     由 bootloader 接管（适合单备份/断电续传）。
6. 状态机（`network_upg.c`）：取文件长度 → 分配缓冲 → 下载（带进度）→ 烧录 → 置 IDLE；
   下载失败/用户中止都有明确状态。

### 1.2 本 SDK 的单备份升级底座（必须复用，不要另造）

本 SDK（JL AC79NN）已经有一套完整的“文件源无关”的升级框架：

```
update_op_api_t            // 文件源抽象：f_open / f_read / f_seek / f_stop / notify_size
        │
app_active_update_task_init(&info)     // info = { type, state_cbk, p_op_api, task_en }
        │
升级 loader（ota.bin，预先烧在 fw 里）
  读 UFW → 写 flash 备份区 → 校验 CRC
        │
UPDATE_CH_EXIT 成功
        │
update_mode_api_v2(type, priv_param_fill, jump_handle)
  · 组装 UPDATA_PARM：parm_type / parm_priv / file_patch / ota_addr
  · 写入 UPDATA_FLAG_ADDR
  · system_reset()
        │
uboot 按 parm_type 和 parm_priv 继续完成（读 SD/U盘/网络）
        │
下次启动：update_result_get() / update_success_boot_check()
          → UPDATA_SUCC / UPDATA_DEV_ERR / UPDATA_PARM_ERR ...
```

关键事实（当前工程）：

- `CONFIG_DOUBLE_BANK_ENABLE = 0`：**单备份**。
- 单备份下 `register_update_percent_info_callback_handle()` 不生效（只支持双备份），
  所以**烧录阶段没有 SDK 进度**，进度只能来自我们自己的下载器。
- 升级文件：`update.ufw`；loader：`cpu/wl82/tools/ota.bin`（内含
  `sd_update2.bin / usb_update2.bin / net_ota.bin / usb_hid_ota.bin / lcflash_ota.bin`）。
- 单备份升级是“**应用里读一遍 UFW → loader 写 flash → 复位 → uboot 收尾**”。
  因此**升级源在复位前不能消失**：SD 卡不能拔、SD 供电/时钟不能掉；
  网络升级则需要把 URL 和 WiFi 信息持久化，供 uboot 的 `net_ota.bin` 使用。

### 1.3 为什么 U 盘升级“简单”、SD 升级要多做一步

两者在应用层是**同一条代码路径**（`dev_update_check()` + `strg_dev_update_op`），
差别只在 `UPDATA_PARM` 的私有参数和 uboot 侧如何重新找到设备：

| 项 | USB（U 盘） | SD 卡 |
|---|---|---|
| parm_type | `USB_UPDATA` | `SD0_UPDATA` / `SD1_UPDATA` |
| 文件根路径 | `storage/udisk0/C/` | `storage/sd0/C/` |
| 私有参数 `parm_priv` | 全 0（uboot 自己枚举 U 盘） | `UPDATA_SD{ control_type, control_io(port 组), power }` |
| uboot 侧重新访问 | USB host 枚举 | 按 controller + IO 组初始化 SD |
| 前置动作 | USB 枚举/挂载 | `dev_manager_init()` + SD 初始化/挂载 |
| 卡/盘必须保持 | 是 | 是（单备份，复位后 uboot 还要读） |

**结论：SD 升级不要写一套新流程，复用 USB 那条 `dev_update` 通用流程；
唯一必须补对的是 `UPDATA_SD` 私有参数（尤其是 port 组）。**

---

## 二、网络升级逻辑设计（本工程）

### 2.1 分层

```
┌─────────────────────────────────────────────────────────┐
│ ota_policy   ：何时检查（手动/联网自动/周期）、强制与否、电源/语音互斥 │
├─────────────────────────────────────────────────────────┤
│ ota_check    ：GET 配置 → 解析 → product/version 校验      │
├─────────────────────────────────────────────────────────┤
│ ota_transport：HTTP(S) GET + Range 断点续传 + 超时/重试     │
├─────────────────────────────────────────────────────────┤
│ ota_update   ：把 HTTP 流包装成 update_op_api_t，喂给 loader │
│                （或先落盘，再走 SD/USB 同一套 dev_update）    │
├─────────────────────────────────────────────────────────┤
│ ota_store    ：URL / 备份 URL / WiFi 信息持久化（VM + 预留区）│
├─────────────────────────────────────────────────────────┤
│ ota_report   ：下载 %、校验、烧录、成功/失败 → UI 事件        │
└─────────────────────────────────────────────────────────┘
```

### 2.2 状态机

```
IDLE
 ├─(手动点“检查更新” / 联网后自动策略触发)→ CHECKING
CHECKING
 ├─ 配置拉取失败（超时/无网）→ IDLE + 报错（可重试）
 ├─ product 不匹配           → IDLE + 报“产品不匹配”
 ├─ version <= local         → UP_TO_DATE
 └─ version >  local && (force_upgrade || 用户确认) → DOWNLOADING
DOWNLOADING
 ├─ 网络错误/断流 → RETRY(N 次，带 Range 续传) → 用尽则 FAIL
 ├─ 用户取消     → ABORT（清理，回到 IDLE）
 └─ 下载完成     → VERIFYING
VERIFYING
 ├─ 文件大小/CRC/UFW 头不符 → FAIL（不复位，可重下）
 └─ 通过                    → UPGRADING
UPGRADING
 ├─ loader 校验/写 flash 失败 → FAIL（留在应用，允许重试）
 └─ 成功 → 写 UPDATA_PARM（NET_UFW_UPDATA + 预留信息）→ REBOOT
REBOOT → uboot 完成 → 下次启动读 upgrade 结果 → SUCCESS / FAIL(code)
```

### 2.3 配置协议（建议）

hcrtos 用 JSONP 是为了给手机浏览器直接加载；设备端自动升级用**普通 JSON** 即可，
也可以兼容 JSONP（先 `strstr("jsonp_callback(")` 再按 `)` 截断，和 hcrtos 一样）：

```json
{
  "product": "AC7912AB_STORY",
  "version": "202612071200",
  "force_upgrade": true,
  "size": 3584000,
  "crc": "0x1234",
  "url": "http://<server>/ota/AC7912AB/update.ufw",
  "backup_url": "http://<backup>/ota/AC7912AB/update.ufw"
}
```

- `version`：单调递增（建议 `YYMMDDHHMM` 或整数 build number）；
- `force_upgrade`：true 才允许“联网后自动升”；手动升级可忽略该字段但需要用户确认；
- `size/crc`：可选；有则下载完成后先本地校验，避免把坏文件交给 loader；
- `backup_url`：主 URL 连续失败后切换（hcrtos 的 `reserved_wifi_config` 也预留了 backup_url）。

### 2.4 版本号来源

本 SDK 没有现成的“产品固件版本”宏。建议：

- 在 `app_config.h`（或构建时生成的头文件）里定义 `CONFIG_FW_VERSION`（字符串/整数），
  例如 `202612071200`；和服务器配置同格式；
- 对外提供 `const char *ota_local_version(void)`，`ota_check` 只比较这一个来源；
- 产品名同理：`CONFIG_OTA_PRODUCT_NAME`，与 uboot/UFW 内的 board/product 校验互补
  （uboot 侧还会返回 `UPDATE_RESULT_PRODUCT_INFO_NOT_MATCH` / `UBOOT_NOT_MATCH`）。

### 2.5 下载数据的三种落点（关键决策）

| 方案 | 做法 | 优点 | 代价 |
|---|---|---|---|
| **A. 流式（推荐）** | HTTP 读一块 → `update_op_api.f_read` 交给 loader；`f_seek` 用 HTTP `Range` 实现 | 不占大缓冲、不依赖 SD；和 `net_single_backup_update.c` 一致 | 下载期间 WiFi 必须稳定；复位即断，需要续传 |
| B. 先落盘 | `hcfota_download` 式：下载到 `storage/sd0/C/update.ufw`，再走现有 SD/USB 升级 | 复用已验证的 `dev_update` 流程；断电可续 | 依赖 SD/U 盘；需要额外空间 |
| C. 预留区 | 下载到内置 flash 预留区再升级 | 不依赖外设 | 需要预留 UFW 大小（约 3.5MB）的空间，当前 `HttpUpdate=0x1000` 不够 |

建议：

- **产品量产走 A**（无外设依赖）；
- **调试/兜底走 B**（有卡时先落盘，逻辑与 SD 升级完全一致）；
- 不推荐 C（除非确认能划出 4MB 预留区）。

### 2.6 断点续传

- 下载前把 `url / 已下载 offset / 文件总长` 存 VM 或预留区；
- 重试时发 `Range: bytes=<offset>-`，校验响应 `206` + `Content-Range`；
- 服务器不支持 Range（返回 200）→ 丢弃已下内容，从 0 重来；
- 复位/断电后：先读持久化信息，若 URL 与配置一致则续传，否则重查配置。

### 2.7 URL / WiFi 持久化（复位后 uboot 要用）

本 SDK 的 `ota.bin` 里有 `net_ota.bin`，它会用持久化的 **WiFi + update_url**
在 uboot 阶段继续/收尾。现有两套落点，二选一或都写：

- `syscfg_write(VM_HTTP_SINGLE_UPDATE_URL, url, len+1)`（见 `net_single_backup_update.c`）；
- 预留区结构 `struct reserved_wifi_config`（`CONFIG_NET_UPGRADE_INFO_USE_RESERVED`，
  含 `wifi_info`、`update_url[128]`、`backup_url[128]`），
  由 `reserved_config.c` 读写，预留区在 `isd_config_rule.c` 里配置为 `HttpUpdate`。

> 注意：故事机 Makefile 目前**没有**编译 `net_single_backup_update.c` /
> `reserved_config.c`（wifi_camera 编了）。要做网络升级需要一起加进来，
> 并给 `HttpUpdate` 预留区（大小按是否需要落盘决定）。

### 2.8 触发策略与互斥

- **手动**：豆包页“检查更新/升级”按钮（和现在 SD 升级按钮同一入口）。
- **自动**：DHCP 成功后触发一次；建议限制“每次开机最多一次 / 每天一次”，
  且仅在空闲（没有在语音对话/放音）时进行；`force_upgrade=false` 时只提示不自动升。
- 与语音/音频互斥：下载/校验/写 flash 期间停止唤醒/录音/放音，避免卡音和抢占。
- 电源：建议电量阈值/充电中才允许；升级中禁止关机（或提示“请勿断电”）。

### 2.9 失败与断电恢复

- 网络失败：指数退避重试（如 3 次），再切 `backup_url`；最终失败留在原固件，不清任何标志。
- 校验失败：不发 `update_mode_api_v2`、不复位，允许重新下载。
- 断电：靠 `update_result_get()` 和持久化的 offset/URL 判断是“继续下载”还是“升级失败回滚”。
- 升级结果：`UPDATA_SUCC` / `UPDATA_DEV_ERR` / `UPDATA_PARM_ERR` / `UPDATA_KEY_ERR` → 对应 UI 文案。

### 2.10 UI 事件（建议枚举）

```c
typedef enum {
    OTA_EVT_CHECKING,
    OTA_EVT_UP_TO_DATE,        // 无需升级
    OTA_EVT_AVAILABLE,         // 发现新版本（带 version）
    OTA_EVT_NEED_CONFIRM,
    OTA_EVT_DOWNLOADING,       // percent 0-100
    OTA_EVT_VERIFYING,
    OTA_EVT_UPGRADING,         // 单备份无 SDK 进度，可显示不确定进度
    OTA_EVT_SUCCESS,
    OTA_EVT_FAIL,              // code
} ota_event_t;
```

### 2.11 hcrtos ↔ 本 SDK 映射

| hcrtos | 本 SDK 对应 | 说明 |
|---|---|---|
| `network_check_upgrade_url()` | 新增 `ota_check()` | 拉配置、解析、版本比较 |
| `hcfota_url(url, cb)` | `update_op_api_t` 包 HTTP + `app_active_update_task_init(NET_UFW_UPDATA)` | 流式升级 |
| `hcfota_download(url, path)` | 先下载到 `storage/sd0/C/update.ufw`，再 `dev_update_check` | 落盘方案 |
| `hcfota_reboot(modes)` | `update_mode_api_v2()` + `system_reset()` | 复位交 uboot |
| `report_cb(DOWNLOAD/UPGRADE_PROGRESS)` | 下载回调 + UI 事件 | 单备份烧录进度受限 |
| `/dev/persistentmem` | `syscfg(VM_*)` 或预留区 `HttpUpdate` | URL/WiFi/offset |
| `HCFOTA.jsonp` | 设备配置 JSON（可兼容 JSONP） | 字段见 2.3 |

---

## 三、SD 卡升级逻辑（对齐 USB）

### 3.1 目标流程（USB 与 SD 完全同构）

```
设备插入/启动
  → 确认存储已挂载（SD：dev_manager_init + 等 storage ready；USB：枚举完成）
  → 定位升级文件（storage/<logo>/C/update.ufw）
  → 打开文件，做存在性/大小/UFW 头预校验
  → app_active_update_task_init({
        .type = USB_UPDATA | SD0_UPDATA | SD1_UPDATA,
        .state_cbk = ...,
        .p_op_api = &strg_dev_update_op,   // fopen/fread/fseek/fclose
        .task_en = 0,
    })
  → loader 读 UFW → 写 flash → CRC 校验
  → UPDATE_CH_EXIT 成功：
        update_mode_api_v2(type, priv_param_fill, jump)
          · SD：填 UPDATA_SD（controller / IO 组 / power）
          · USB：parm_priv 清 0
          · file_patch = 升级文件名
        system_reset()
  → uboot 重新初始化 SD/USB，读取 UFW 完成升级
  → 下次启动 update_result_get() → UI 显示结果
```

### 3.2 本工程现状与风险（实现前必须处理）

1. **`dev_update.c` 的 SD 组号宏用错（高优先级）**
   - `apps/common/dev_manager/dev_update.c` 用 `TCFG_SD0_PORTS` 判断 A/B/C/D，
     但本工程只定义了 `TCFG_SD_PORTS`（`board_7912AB_cfg.h` 覆盖为 `'B'`）。
   - 结果：`UPDATA_SD.control_io` 保持 0（未初始化），复位后 uboot 拿不到 SD 组号，
     应用侧升级成功也会在 uboot 阶段失败。
   - 对比：`apps/common/update/fs_update.c` 用的就是 `TCFG_SD_PORTS`，是对的。
   - 修复（逻辑层面）：定义 `TCFG_SD0_PORTS` 为 `TCFG_SD_PORTS`，或统一改用
     `TCFG_SD_PORTS`（推荐后者，和 fs_update.c 一致）。

2. **升级文件名不一致**
   - `update.c` 里 `updata_file_name[] = "/*.UFW"`（大写、通配符），
     而本产品文件是 `update.ufw`。
   - 应用侧 `dev_update_check` 会拼成 `storage/sd0/C/*.UFW` 去 `fopen`；
     需要确认 JLFS 是否支持通配符/大小写；若不支持，应用侧用
     `CONFIG_UPGRADE_FILE_NAME` 精确定位，`file_patch` 仍按 uboot 要求填。

3. **触发前必须真正挂载完成**
   - 当前豆包页是“按需 `dev_manager_init()`”，要等 SD 挂载成功再调
     `dev_update_check`，避免 `sd0 add fail` 时直接判“未找到升级文件”。
   - USB 同理，要等 U 盘枚举/挂载完成。

4. **单备份对源的持续性要求**
   - 从 `update_mode_api_v2` 到 uboot 收尾之间：SD 卡不能拔、SD 供电/时钟不能掉；
     不要在这段路径上做 `dev_manager` 卸载或 SD 断电。
   - 当前 PA4 是板级电源（必须保持高），不要把它当“升级结束就拉低”的 SD 电源。

5. **结果判断**
   - `update_success_boot_check()` 只识别 `SD0/SD1/USB` 类型；
     网络升级（`NET_UFW_UPDATA`）要单独判断结果，否则可能重复触发。

6. **UFW 预校验**
   - 打开文件后先读 UFW 头做基本校验（大小/CRC/产品），
     不合法就直接报错，不要进入 loader，避免反复重启。

### 3.3 触发方式（与 USB 对齐）

- **手动**：豆包页“升级”按钮（当前实现），检查文件→启动升级；
- **自动**（可选）：SD 挂载完成/开机后检测到 `update.ufw` 时提示用户，
  或按产品策略直接升级；需要和音乐播放/语音互斥，并显示进度/结果。
- 两种方式最终都调用同一个 `dev_update_check(logo)`，不要为 SD 单独写一套。

---

## 四、SD/USB 与网络升级的共用部分

| 能力 | 复用点 |
|---|---|
| UFW 文件格式与校验 | 升级 loader 统一处理；应用侧只做预校验 |
| 私有参数组装 | `update_mode_api_v2(priv_fill)`，按 type 分支 |
| 结果上报 | `update_result_get()` + 自家 UI 状态 |
| 复位/断电 | `system_reset()`；升级源需在复位后仍可访问 |
| 互斥 | 统一一个 `ota_busy` 标志，禁止并发触发 |

建议把“入口”统一成一个 `ota_start(source)`：

```
source = OTA_SRC_SD0 / OTA_SRC_SD1 / OTA_SRC_UDISK / OTA_SRC_NET
```

内部再分派到 `dev_update_check()` 或网络升级模块；UI/豆包页只关心事件。

---

## 五、落地阶段（决定：网络升级优先，SD 暂缓）

> 2026-12-07 决策：先做“界面一键网络升级”，SD 卡升级被硬件问题挡住，先放一放。

### N0（v1 最小可用：固定 URL 一键升级）

不做配置/版本检查，界面点“升级”后直接对固定 URL 发 HTTP GET，
边下边喂升级 loader，成功后复位由 uboot 收尾：

```
按钮 → 检查 WiFi 已连(DHCP) → 停语音/放音 → HTTP GET <固定 UFW URL>
     → 每收到一块：update_op_api.f_read 提供给 loader（单备份 NET_UFW_UPDATA）
     → Content-Length 计算下载进度 → UI
     → 文件结束：写 URL + WiFi 到 VM/预留区 → update_mode_api_v2 → system_reset
     → 重启后读 update_result_get() → UI 显示成功/失败
```

注意：**不能直接用 `http_update.c: get_update_data()` + `net_update.c`** ——
那条路走的是 `dual_bank_*`（`support_dual_bank_update_en=1` 才成立），
本工程是单备份。正确参考是 `apps/common/update/net_single_backup_update.c`
（HTTP Range + `update_op_api_t` + `NET_UFW_UPDATA`），需要加入故事机 Makefile。

### N0 已实现的代码位置（2026-12-07）

| 文件 | 作用 |
|---|---|
| `apps/wifi_story_machine/ota/net_ota_update.c/.h` | http_ops 传输 + `update_op_api_t` + `NET_UFW_UPDATA`；进度/状态查询；成功后写 VM、复位 |
| `apps/wifi_story_machine/ui/ui_wifi_cfg.c` | 豆包页“升级”按钮改走网络升级；主循环轮询进度并重绘 |
| `apps/wifi_story_machine/include/app_config.h` | `CONFIG_OTA_NET_UPDATE`、`CONFIG_OTA_FW_URL`（直链，待填） |
| `apps/wifi_story_machine/board/wl82/Makefile` | 加入 `ota/net_ota_update.c` |

注意：

- `CONFIG_OTA_FW_URL` 为空时，编译器会把 `net_ota_update_start()` 调用整段常量折叠掉，
  只保留“未配置升级地址”提示；填上非空 URL 后会正常链接到升级流程。
- 传输用 `http_ops`（支持 http/https + Range），不要再走 `http_update.c` + `net_update.c`
  的 dual_bank 路径（本工程单备份）。
- 复位前把 URL 写 `VM_HTTP_SINGLE_UPDATE_URL`，供 uboot 的 net_ota 使用；
  该 VM 项的长度上限需要在实际 URL 确定后确认。
- 待硬件验证：构建日志里 `unknown upgrade file net_ota.bin ... ignore` 是 SDK 打包工具的
  提示（net_ota 不参与 UFW 升级方式表），但 `jl_isd.fw` 里能看到 net_ota 的字符串。
  需实测复位后 uboot 第二阶段是否正常完成；若失败，先查 uboot/ota.bin 版本。

### N1（v1.1：可配置）

- 增加配置 JSON（product/version/force_upgrade/url/backup_url）；
- 版本比较、手动/自动策略；
- Range 断点续传、失败重试、备份 URL。

### P0（SD 基础设施，等网络升级完成后再做）

1. 修正 `dev_update.c` 的 SD 组号宏（`TCFG_SD_PORTS`）；
2. 核对 `update.ufw` 文件名/通配符；
3. SD 挂载完成后再触发，结果 UI 区分 `UPDATA_*`。

### P1（统一入口）

- `ota_start(source)` + 事件回调；SD/USB 走现有 `dev_update` 流程验证一遍。

---

## 六、待确认的输入（拿到后可继续细化/实现）

1. 配置 JSON 的 **URL**（以及是否有 backup URL）；
2. 固件 URL 的命名/路径规则（是否按 product/version 分目录）；
3. 产品名、版本号格式与递增规则；
4. `force_upgrade` 的产品策略（自动升/必须用户确认）；
5. 服务器是否支持 HTTP Range（断点续传）与 HTTPS（证书/内存开销）；
6. 是否需要“无 SD 卡也能升级”（决定走流式还是落盘）；
7. 升级期间 UI/语音/电源的产品约束（能否自动重启、是否要求充电中）。
