#pragma once

// 应用级常量（版本、NVS 命名空间、行缓冲、蓝牙配对与接近自动化时序）

#define CONSOLE_APP_NAME "car-assistant-firmware"
#define CONSOLE_APP_VERSION "1.0.0"

// 设备类型标识（与 GitHub Release 固件包的 board 字段、APP 下载选择一致）
#ifndef CONSOLE_BOARD_NAME
#if defined(CONSOLE_BOARD_ESP32S3) || defined(CONFIG_IDF_TARGET_ESP32S3)
#define CONSOLE_BOARD_NAME "esp32s3"
#else
#define CONSOLE_BOARD_NAME "esp32c3"
#endif
#endif

// NVS 命名空间（最长 15 字符）
#define CONSOLE_NVS_NAMESPACE "byd_console"

// 单行最大 255 字符，缓冲区含结尾 NUL
#define CONSOLE_LINE_CAPACITY 256
#define CONSOLE_LINE_MAX_CHARS 255

// 主循环节拍（库建议 5–20 ms 调用一次 poll）
#define CONSOLE_POLL_INTERVAL_MS 5
// 空闲时主循环让出 CPU 的最短间隔（ms）；有待处理输入/事件时跳过等待立即处理
#define CONSOLE_IDLE_DELAY_MS 1

// 启动后等待 USB 枚举再输出横幅
#define CONSOLE_BOOT_DELAY_MS 100

// OTA 启动时控车仍占用会话，排队等待其释放的最长时间（ms）；超时上报 pending_timeout
#define CONSOLE_OTA_PENDING_TIMEOUT_MS 20000u

// 控制事件环形队列容量
#define CONSOLE_EVENT_QUEUE_DEPTH 8

// ---------------------------------------------------------------------------
// 手机 BLE HID 外设与配对
// ---------------------------------------------------------------------------

// 设备名：BYD-Key-XXXX（XXXX 由芯片 MAC 派生，保证跨重启稳定）
#define CONSOLE_PHONE_NAME_PREFIX "BYD-Key-"
#define CONSOLE_PHONE_NAME_LEN 20

// ESP32-C3 4.0.0 预编译 NimBLE 的实际上限（CONFIG_BT_NIMBLE_MAX_BONDS=3）
#define CONSOLE_PHONE_MAX_BONDS 3
#define CONSOLE_PHONE_MAX_CONNECTIONS 4

// 配对窗口：命令默认 120 s，显式窗口允许 10..900 s；无绑定启动时无限等待
#define CONSOLE_PHONE_PAIR_WINDOW_DEFAULT_S 120u
#define CONSOLE_PHONE_PAIR_WINDOW_MIN_S 10u
#define CONSOLE_PHONE_PAIR_WINDOW_MAX_S 900u

// 数值比较确认：串口提示后等待 BOOT 单击的最长时间与轮询间隔
#define CONSOLE_PHONE_CONFIRM_TIMEOUT_MS 20000
#define CONSOLE_PHONE_CONFIRM_POLL_MS 10

// 未完成加密/绑定的连接超时
#define CONSOLE_PHONE_UNAUTH_TIMEOUT_MS 12000
#define CONSOLE_PHONE_UNAUTH_PAIRING_TIMEOUT_MS 45000

// 已绑定手机在线时的 RSSI 采样间隔
#define CONSOLE_PHONE_RSSI_INTERVAL_MS 500

// 广播间隔（毫秒）：配对窗口快速广播，回连模式低占空比后台广播
#define CONSOLE_PHONE_ADV_PAIRING_MIN_MS 60
#define CONSOLE_PHONE_ADV_PAIRING_MAX_MS 100
// 回连广播对齐参考固件验证过的 152.5–211.25 ms（库内换算为 floor(ms*1.6) 个 0.625 ms 单位，
// 153 ms / 212 ms 对应 244 / 339 单位，即 152.5 ms / 211.875 ms）
#define CONSOLE_PHONE_ADV_RECONNECT_MIN_MS 153
#define CONSOLE_PHONE_ADV_RECONNECT_MAX_MS 212

// 连接参数：7.5–15 ms 间隔、latency 0、2 s 监督超时（单位见 BLEConnParams）
#define CONSOLE_PHONE_CONN_MIN_INTERVAL 6
#define CONSOLE_PHONE_CONN_MAX_INTERVAL 12
#define CONSOLE_PHONE_CONN_LATENCY 0
#define CONSOLE_PHONE_CONN_TIMEOUT 200

#define CONSOLE_PHONE_EVENT_QUEUE_DEPTH 16
#define CONSOLE_PHONE_RAW_QUEUE_DEPTH 24

// ---------------------------------------------------------------------------
// 接近自动化
// ---------------------------------------------------------------------------

#define PROXIMITY_NVS_KEY "auto_cfg"

// 默认阈值与判定参数（沿用参考固件 pppos-probe）
#define PROXIMITY_DEFAULT_NEAR -85
#define PROXIMITY_DEFAULT_FAR -90
#define PROXIMITY_DEFAULT_COOLDOWN_S 30u
#define PROXIMITY_DEFAULT_TIMEOUT_S 45u
#define PROXIMITY_DEFAULT_NEAR_SAMPLES 1u
#define PROXIMITY_DEFAULT_FAR_SAMPLES 3u

#define PROXIMITY_NEAR_MIN -100
#define PROXIMITY_NEAR_MAX -20
#define PROXIMITY_FAR_MIN -110
#define PROXIMITY_COOLDOWN_MIN_S 5u
#define PROXIMITY_COOLDOWN_MAX_S 3600u
#define PROXIMITY_TIMEOUT_MIN_S 8u
#define PROXIMITY_TIMEOUT_MAX_S 300u
#define PROXIMITY_NEAR_SAMPLES_MIN 1u
#define PROXIMITY_NEAR_SAMPLES_MAX 3u
#define PROXIMITY_FAR_SAMPLES_MIN 1u
#define PROXIMITY_FAR_SAMPLES_MAX 3u
#define PROXIMITY_HOLD_2_MS 300
#define PROXIMITY_HOLD_MS 800
#define PROXIMITY_SAMPLE_FRESH_MS 1000
#define PROXIMITY_RESUME_GRACE_MS 1000
#define PROXIMITY_RETRY_MAX 2
#define PROXIMITY_RETRY_DELAY_1_MS 1000
#define PROXIMITY_RETRY_DELAY_2_MS 2000

// 复合锁车步骤间隔（lock_step_ms）：0 表示不额外等待，步进 100 ms
#define PROXIMITY_LOCK_STEP_DEFAULT_MS 1000u
#define PROXIMITY_LOCK_STEP_MIN_MS 0u
#define PROXIMITY_LOCK_STEP_MAX_MS 3000u
#define PROXIMITY_LOCK_STEP_UNIT_MS 100u

// 临时驻留（由 APP 车控页控制）
#define PROXIMITY_STAY_DEFAULT_MINUTES 30u
#define PROXIMITY_STAY_MIN_MINUTES 1u
#define PROXIMITY_STAY_MAX_MINUTES 1440u

// 自动空调发送前手机样本等待上限
#define PROXIMITY_AC_SAMPLE_WAIT_MS 1000u

#define PROXIMITY_MAX_PEERS 4
#define PROXIMITY_EVENT_QUEUE_DEPTH 8
