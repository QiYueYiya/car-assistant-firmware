#pragma once

// 控制台编译期开关（可由 platformio.ini 的 build_flags 覆盖）

// 1 = 同时初始化 USB Serial/JTAG 与 UART0 两个端口（同一时间仅一个会话）
#ifndef CONSOLE_DUAL_PORT
#define CONSOLE_DUAL_PORT 0
#endif

// 日志级别：0 错误 / 1 警告 / 2 信息 / 3 调试
#ifndef CONSOLE_LOG_LEVEL
#define CONSOLE_LOG_LEVEL 2
#endif

// UART0（ESP32-C3 DevKitM-1：GPIO20 RX / GPIO21 TX）
#define CONSOLE_UART0_BAUD 115200
#define CONSOLE_UART0_RX_PIN 20
#define CONSOLE_UART0_TX_PIN 21

// BOOT 按键（ESP32-C3 DevKitM-1：GPIO9，低有效，仅用于配对数值比较确认）
#define CONSOLE_BOOT_BUTTON_PIN 9
#define CONSOLE_BOOT_DEBOUNCE_MS 50
#define CONSOLE_BOOT_CLICK_MIN_MS 20
#define CONSOLE_BOOT_CLICK_MAX_MS 800
