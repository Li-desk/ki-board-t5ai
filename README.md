# ki-board（TuyaOpen / T5AI-Core）

[English](README_EN.md)

一个跑在 **Ki-board v0.3 扩展板 + T5AI-Core** 上的 AI 智能键盘固件。
基于 [TuyaOpen](https://github.com/tuya/TuyaOpen) 的 `your_chat_bot` 示例移植而来，
在保留云端 AI 语音对话的同时，增加了主页、天气、系统信息、四款内置小游戏，
以及外接 WS2812 灯带支持。

## 功能

- **AI 对话**：涂鸦云端的 ASR / LLM / TTS，默认 HOLD 按住说话，支持打断、模式切换。
- **主页**：2×3 磁贴入口（AI 聊天 / 小游戏 / 天气 / 语言 / 音量 / 系统信息）。
- **天气**：涂鸦云天气服务，当前天气 + 温度/湿度/AQI + 城市 + 5 天预报，无需 GPS 或第三方 API key。
- **小游戏**：贪吃蛇、打砖块、飞机射击、灯带消消乐，最高分本地保存。
- **灯效**：7 颗板载 WS2812（K1~K6 + 旋钮环），支持级联外接灯带。
- **系统**：电量显示、OTA 升级、音量 DP、三连重启配网重置。

## 硬件

| 模块 | 说明 |
|---|---|
| 主控 | T5AI-Core（BK7258） |
| 屏幕 | ST7789 SPI 屏，320×240 横屏 |
| 按键 | K1~K6 机械键 + EC11 旋转编码器（带按压） |
| LED | 7 颗板载 WS2812，SPI1_MOSI（GPIO_4 / 板标 P4），可级联外接灯带 |
| 音频 | 核心板麦克风 / 扬声器，云端语音链路 |

详细引脚见 `include/kb_board_io.h`。

## 编译

本仓库只含自研应用，不含 TuyaOpen SDK。编译前把本目录放到 SDK 的
`apps/tuya.ai/tuya_t5_kiboard/` 下。

1. 在涂鸦 IoT 平台创建 AI 语音类产品，拿到 PID。
2. 填入 PID：
   - `config/TUYA_T5AI_CORE.config` 的 `CONFIG_TUYA_PRODUCT_ID`
   - `app_default.config` 的 `CONFIG_TUYA_PRODUCT_ID`
   - `include/tuya_config.h` 的 `TUYA_PRODUCT_ID`
   
   UUID / AUTHKEY 建议用串口 `auth` 命令烧录，不要写进源码。
3. 编译烧录：

```bash
cd <TuyaOpen SDK 根目录>
. ./export.ps1          # 或 . ./export.sh
cd apps/tuya.ai/tuya_t5_kiboard
tos.py config choice -c TUYA_T5AI_CORE.config
tos.py build
tos.py flash            # T5AI-Core USB 口
```

## 配网

烧录后上电，LED 黄闪进入配网态。用涂鸦 App 添加设备，支持蓝牙和 AP 热点两种方式。
配网失败时，连续重启设备 3 次即可重置配网（聊天界面长按 K1+K6 5 秒、关于页两次确认也可重置）。

## 按键

### 主页
- K1 确认，K2 上移，K5 下移，K4 左移，K6 右移；旋钮旋转移动、按下确认。
- 天气页：K2/K5 或旋钮滚动，K3 返回。
- 音量页：K2/K5 或旋钮 ±5，K3 返回。
- 语言页：K2/K5 或 K4/K6 选择，K1 确认，K3 返回。
- 系统信息页：K2/K5 选择，K1 确认（升级检查 / 重置需按两次），K3 返回。

### 聊天
- K5 按住说话（短按打断 / 长按录音 / 松手上传）。
- K4 打断 AI，K1 切换对话模式，K6 返回主页，旋钮滚动聊天记录、按下返回主页。
- K1+K6 长按 5 秒重置配网。

### 小游戏
- 菜单：K2/K5 选择，K1 开始，K3 暂停/恢复，K6 返回主页。
- 贪吃蛇：K2/K5/K4/K6 方向，K1 暂停/重开。
- 打砖块：K4/K6 移动挡板，K1 发球/开火。
- 飞机射击：K1 开火（长按连射），K4/K6 左右，K2/K5 上下。
- 灯带消消乐：K1 发射，K2 绿 / K4 红 / K5 蓝，旋钮选颜色。

## 外接灯带

外接 WS2812 灯带**串接在板载 7 颗 LED 之后**（同一条 SPI1/P4 数据线），
灯珠数量在 `include/kb_board_io.h` 的 `KB_STRIP_NUM` 配置（默认 150）。
目前只有「灯带消消乐」会把 72 格游戏画面映射到灯带，其他状态灯带保持熄灭。

## 目录

```
src/           应用源码
include/       头文件（引脚定义、硬件配置）
config/        编译配置模板
tools/         字体/图标生成辅助脚本
app_default.config  默认编译配置
Kconfig        功能开关
```

## 许可

Apache-2.0，与 TuyaOpen 保持一致。
