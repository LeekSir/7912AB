# AI 音箱 UI PC 模拟器（Windows / Linux）

把 `apps/wifi_story_machine/ui/talk_ui/custom/` 下的实际 UI 源码（`watch_ui.c` / `ui_speaker.c` / 字体 / 开机图）
接到 LVGL v8 上，在 PC 上直接跑 296x240 的完整界面。嵌入式 SDK（WiFi / 蓝牙 / KWS / 语音 / syscfg / 电量）
由 `src/sim_stubs.c` 里的假实现代替，`watch_ui.c` 本身无需改动。

## Windows 编译运行（推荐 Win32 后端，零外部依赖）

### 方式 A：直接用仓库里的 simulator/（Windows 上已 clone 本仓库）

需要：CMake ≥ 3.16 + 支持 C11 的编译器（VS2019/VS2022，或 MSYS2 MinGW-w64 GCC）。

在仓库根目录执行：

```bat
cmake -S simulator -B simulator\build
cmake --build simulator\build --config Release
simulator\build\Release\ai_speaker_sim.exe
```

如果使用 MinGW Makefiles（单配置生成器）：

```bat
cmake -S simulator -B simulator\build -G "MinGW Makefiles"
cmake --build simulator\build -j
simulator\build\ai_speaker_sim.exe
```

Windows 默认使用 `src/main_win32.c`（Win32 GDI 窗口，不需要 SDL2）。

如果本机已经有 SDL2，也可以强制走 SDL2 后端：

```bat
cmake -S simulator -B simulator\build -DUI_SIM_USE_SDL2=ON
```

若 VS 版本较老、C 编译器不支持 C11 指定初始化器，请用 MSYS2 的 MinGW-w64 GCC 编译（上述 `-G "MinGW Makefiles"`）。

## Linux 编译运行（SDL2 后端）

```bash
sudo apt install libsdl2-dev cmake build-essential
cmake -S simulator -B simulator/build -DCMAKE_BUILD_TYPE=Release
cmake --build simulator/build -j
./simulator/build/ai_speaker_sim
```

无显示器环境可用 `SDL_VIDEODRIVER=dummy` 运行并自动截图：

```bash
SDL_VIDEODRIVER=dummy ./simulator/build/ai_speaker_sim --shot clock.bmp --delay 4000
```

## 操作说明

- 鼠标左键 = 触摸；按住拖动 = 滑动（右滑返回上一页，和实机手势一致）。
- 窗口可自由拉伸，画面会按 296x240 等比拉伸显示。
- 键盘模拟按键（窗口获得焦点时）：
  - `Space`：模拟唤醒词“小杰小杰”（任意页面触发进入 AI 对话 / 在 AI 页开始收音）
  - `B`：切换蓝牙连接（模拟手机连上/断开；可用于测试配对、蓝牙设置和音乐页）
  - `W`：切换 WiFi 已连接 / 断开
  - `S`：保存当前画面到 `ui_shot.bmp`（当前工作目录）
  - `P`：模拟单击电源键（亮屏时息屏，息屏时唤醒）
  - `C`：模拟手机侧蓝牙来电/通话状态切换（无 → 来电 → 通话中 → 挂断）
- 自动演示/截图（仅 SDL 后端支持）：`--shot out.bmp --delay 4000`，
  以及 `--key space@3500`、`--tap x,y@5000`（可重复，时间单位 ms）。

## 模拟的假数据

- WiFi：默认已连接 `Demo-WiFi`；扫描返回 6 个假热点；点热点输入 ≥8 位密码（或空密码）后约 1.5s 连接成功。
  AI 页「重新配网」会清掉模拟器内存里的已保存 SSID，再走扫描→连接流程。
- 蓝牙/音乐：默认已连接，假歌单 `Sunflower / Moonlight / 小星星`；播放/暂停/上一首/下一首会作用到假状态；
  进度按时间推进。
- AI 对话：默认就绪；轻触 AI 页圆核或按 `Space` 进入“在听”，约 2.2s 自动进入思考、1.6s 后回答、2.6s 后回空闲；
  播放中再点一下圆核会提前结束收音。平台芯片（豆包/千问）只切换 UI 配色。
- 蓝牙通话：按 `C` 模拟来电/通话状态；来电会自动弹全屏来电页并响本地铃声（模拟），接听/拒绝/断开按钮走真实的 `USER_CTRL_HFP_CALL_*` 桩。
- KWS：始终就绪（所以 AI 页唤醒提示不会出现橙色“未唤醒”状态）。
- 电量固定 86% 未充电；闹钟、日历、亮度等页面逻辑是真实 UI 代码。
- OTA：模拟当前版本 `2612151203`，点检查更新约 0.9s 后显示新版本 `2612151300`，
  点下载约 3.5s 进度到 100% 并进入“正在重启”（对应双备份写入完成）。
- 空闲息屏：3 分钟无操作自动关背光并停止画面刷新，单击电源键（模拟器按 `P`）可切换息屏/唤醒；
  双击屏幕或按 `Space`（唤醒词）点亮。调试时可在编译参数加 `-DWATCH_IDLE_SCREEN_OFF_MS=2000` 缩短超时。

## 目录说明

- `lv_conf.h`：基于实机 `lvgl_v8/lv_conf.h` 改出的模拟器配置（固定 296x240、`LV_TICK_CUSTOM=0`、
  `LV_COLOR_16_SWAP=1` 与实机配色/图片数据格式一致）。
- `include/`：替换嵌入式 SDK 头文件的最小桩（`wifi/wifi_connect.h`、`syscfg/syscfg_id.h`、
  `btstack/avctp_user.h`、`gui_guider.h`）。
- `src/sim_stubs.c`：WiFi / 蓝牙 / 语音 / KWS / syscfg / 电量假实现。
- `src/sim_runtime.c`：LVGL 显示/输入/帧缓冲及热键。
- `src/main_win32.c` / `src/main_sdl.c`：平台窗口后端。
- 实际 UI 源码直接引用仓库里的 `apps/wifi_story_machine/ui/talk_ui/custom/*` 与
  `apps/common/example/third_party/lvgl_v8`，改完 UI 重新 `cmake --build` 即可。
