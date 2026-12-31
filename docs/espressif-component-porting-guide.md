# 乐鑫组件注册表（Espressif Component Registry）经典组件移植与兼容指南

- **目标生态**：[https://components.espressif.com/](https://components.espressif.com/)（ESP-IDF v5 / ESP-IoT-Solution / 社区组件）
- **兼容层组件**：[`components/bk_esp_compat`](../components/bk_esp_compat/)
- **CMake 构建桥接**：[`components/bk_esp_compat/cmake/bk_esp_idf_compat.cmake`](../components/bk_esp_compat/cmake/bk_esp_idf_compat.cmake) 与 [`package_manager.cmake`](../components/bk_esp_compat/cmake/package_manager.cmake)
- **注册表拉取工具**：`./tools/bk esp-fetch`（[`tools/bk_esp_registry.py`](../tools/bk_esp_registry.py)，读取标准 `idf_component.yml` 并锁定 `dependencies.lock.yaml`）

---

## 1. 核心结论与兼容分级（Tier A ~ Tier D）

`bk_esp_compat` 面向 **跨架构开源 C/C++ 组件** 提供 ESP-IDF v5 核心原语、FreeRTOS 垫片、I2C/GPIO HAL 与 `idf_component_register` / `cmake_utilities` 构建桥接，可对 **Tier A / Tier B 与 I2C/GPIO 类 Tier C 组件实现 0 行源码修改直接拉取编译运行**；对于 Xtensa/RISC-V 闭源二进制或 ESP32 专有硬件外设（Tier D），按架构边界使用 BK7259/BK7258 原生能力替代。

| 分级 | 典型代表组件（来自 `components.espressif.com`） | 接入方式 | 源码改动量 |
| :--- | :--- | :--- | :--- |
| **Tier A：纯 C/C++ 算法、协议与解析库** | `espressif/json_generator`、`espressif/jsmn`、`espressif/qrcode`、`zorxx/multipart-parser`、`bblanchon/arduinojson` | `idf_component.yml` + `./tools/bk esp-fetch` + `bk_esp_add_managed_components()` | **0 行修改** |
| **Tier B：依赖 ESP-IDF 核心原语与 FreeRTOS 的通用中间件** | `espressif/button` (v4.x)、`espressif/esp_schedule`、`espressif/led_indicator`（v2 API 适配）、基于 `freertos/*` / `esp_timer` / `esp_event` / `nvs` / `esp_heap_caps` 的业务组件 | 自动链接 [`bk_esp_compat`](../components/bk_esp_compat/) 与内置 `package_manager.cmake`（兼容 `cmake_utilities`） | **0 行修改**（已通过 12 个注册表原包标杆验证） |
| **Tier C：I2C/GPIO/UART 传感器、工业协议与外设驱动** | `espressif/esp_io_expander`、`espressif/esp_io_expander_tca9554`、`espressif/aht20`、`espressif/esp-modbus`（Serial RTU/ASCII）、基于 `driver/i2c_master.h` / `i2c_bus.h` / `driver/gpio.h` / `driver/uart.h` 的外设与协议组件 | I2C/GPIO/UART(RS485) 直接通过 `bk_esp_compat` 桥接至 Armino `bk_i2c_*` / `bk_gpio_*` / `bk_uart_*`（Host 下支持 Mock 单测与虚拟串口交叉直连）；SPI/LCD/Codec 或 Modbus TCP(`eventfd`+`esp_netif`) 类需补对应 Adapter | **I2C/GPIO/UART 类 0 行修改**；SPI/LCD/TCP 等需补对应 Adapter |
| **Tier D：Non-Goals（架构/硬件专有）** | `espressif/esp-sr`、`espressif/esp_jpeg`、`espressif/esp-dsp`（PIE 汇编）、`espressif/esp-zigbee-lib`、`espressif/esp32-camera`、`espressif/led_strip`(RMT)、`espressif/mdns`/`esp_wifi` | **不兼容原包**（含 Xtensa/RISC-V 闭源 `.a` 或绑定 ESP32 专有外设/协议栈）；统一使用本框架原生组件 `bk_audio_session`、`bk_video_frame_pool`、`bk_net` 等替代 | **使用本框架原生能力** |

---

## 2. `bk_esp_compat` 兼容层架构

### 2.1 构建期与依赖管理桥接

- **注册表拉取（`./tools/bk esp-fetch`）**：解析标准 `idf_component.yml`，按 SemVer 约束递归解析传递依赖，自动跳过已内置垫片化的组件（`idf`、`espressif/cmake_utilities`、`espressif/i2c_bus`、`espressif/led_indicator`），校验 Zip 安全路径并解压至 `managed_components/<namespace>__<name>/`，生成 SHA-256 锁文件 `dependencies.lock.yaml`（支持 `--verify-only` 离线校验）。
- **CMake 桥接（`bk_esp_idf_compat.cmake` + `package_manager.cmake`）**：
  - 自动暴露 `IDF_VERSION_MAJOR=5`、`IDF_VERSION_MINOR=3`、`IDF_VERSION_PATCH=0` 与 `COMPONENT_LIB`。
  - 内置 `package_manager.cmake`，原生支持 `include(package_manager)` 与 `cu_pkg_define_version(${CMAKE_CURRENT_LIST_DIR})`（自动从 `idf_component.yml` 注入 `<PKG>_VER_MAJOR/MINOR/PATCH`）。
  - 自动解析组件 `idf_component.yml` 传递依赖、`Kconfig` 默认值，以及短名 Target Alias（如 `esp_io_expander -> espressif__esp_io_expander`）。
  - `bk_esp_add_managed_components(<dir>)` 按 `idf_component.yml` 依赖拓扑顺序自动注册全部 `managed_components/*/`。
  - **Armino 头文件隔离**：与 Armino 原生路径冲突的 ESP-IDF 头文件（`driver/gpio.h`、`driver/rtc_io.h`、`driver/uart.h`、`spinlock.h`、`sys/lock.h`、`sdkconfig.h`）隔离在 `components/bk_esp_compat/include_esp_idf/`，仅注入给 `idf_component_register()` 注册的组件，不污染 Armino 原生代码。

### 2.2 运行期头文件与原语桥接矩阵

| ESP-IDF / Registry 头文件 | 实现位置 | 兼容能力与底层映射 |
| :--- | :--- | :--- |
| `esp_err.h` / `esp_check.h` / `esp_bit_defs.h` / `esp_attr.h` / `esp_types.h` / `esp_idf_version.h` | `components/bk_esp_compat/include/` | 完整错误码（含 `ESP_ERR_NOT_FINISHED` / `ESP_ERR_NVS_*`）、`ESP_RETURN/GOTO_ON_ERROR[_ISR]`、`BIT`/`BIT64`、`__containerof`、`IRAM_ATTR`、`ESP_IDF_VERSION` (5.3.0) |
| `esp_log.h` | `include/esp_log.h`、`src/bk_esp_compat.c` | `ESP_LOGE/W/I/D/V`、`esp_log_level_set/get`、`esp_log_timestamp`、`ESP_LOG_BUFFER_HEX` |
| `esp_heap_caps.h` | `include/esp_heap_caps.h`、`src/bk_esp_compat.c` | `malloc` / `calloc` / `realloc` / `free` / `aligned_alloc` / `aligned_calloc` / `aligned_free` / `malloc_prefer` / `calloc_prefer` / `get_free_size`；`MALLOC_CAP_DMA` 强制 64B 对齐；普通分配与标准 `free()` 互通 |
| `freertos/FreeRTOS.h` / `task.h` / `semphr.h` / `queue.h` / `timers.h` / `event_groups.h` / `portmacro.h` / `spinlock.h` / `sys/lock.h` | `include/freertos/`、`include_esp_idf/`、`src/bk_esp_freertos.c` | `portMUX_TYPE` 临界区、`spinlock_t`、Newlib `_lock_t`、`vTaskDelay`/`vTaskDelayUntil`/`xTaskGetTickCount`/`xTaskCreate*`/`vTaskDelete`（支持长循环任务安全退出）、`xTaskNotifyGive`/`ulTaskNotifyTake`、二值/计数/互斥/递归信号量（含 `uxSemaphoreGetCount`）、线程安全环形 `Queue`（含 `uxQueueSpacesAvailable`）、基于 `esp_timer` 的软件定时器、`EventGroup` |
| `esp_timer.h` | `include/esp_timer.h`、`src/bk_esp_compat.c` | **真实后台调度线程**自动触发一次性与周期定时器（支持 `esp_timer_restart`、`esp_timer_get_next_alarm`、`skip_unhandled_events`），同时保留 `bk_esp_timer_step_us()` 供确定性单测使用 |
| `esp_event.h` | `include/esp_event.h`、`src/bk_esp_compat.c` | 默认事件循环（`esp_event_loop_create/delete_default`、`esp_event_handler_[instance_]register/unregister`、`esp_event_post`）与自定义事件循环，底层映射 `bk_core_event` |
| `nvs.h` / `nvs_flash.h` | `include/nvs.h`、`include/nvs_flash.h`、`src/bk_esp_compat.c` | `nvs_flash_init()` 自动初始化默认内存后备存储（也可通过 `bk_esp_nvs_bind_storage()` 绑定外部存储）；完整支持 `i8/u8/i16/u16/i32/u32/i64/u64/str/blob`、`nvs_open_from_partition` 与 `nvs_entry_find`/`next`/`info`/`release_iterator` |
| `driver/i2c_master.h` / `i2c_bus.h` | `include/driver/i2c_master.h`、`include/i2c_bus.h`、`src/bk_esp_i2c.c` | ESP-IDF v5 `i2c_master_*` 与 `espressif/i2c_bus` API；Armino 映射到 `bk_i2c_*`，Host 支持 `bk_esp_i2c_register_mock()` |
| `driver/gpio.h` / `driver/rtc_io.h` / `esp_sleep.h` / `soc/soc_caps.h` / `soc/gpio_num.h` | `include_esp_idf/driver/`、`src/bk_esp_gpio.c` | ESP-IDF v5 GPIO 配置/读写/中断服务（Armino 映射到 `bk_gpio_*`，Host 支持 `bk_esp_gpio_set_mock_level()` 与 `bk_esp_gpio_trigger_mock_isr()`） |
| `driver/uart.h` / `esp_intr_alloc.h` | `include_esp_idf/driver/uart.h`、`src/bk_esp_uart.c` | ESP-IDF v5 UART 驱动安装/配置/读写/`uart_event_t` 队列/RS485 半双工（软件 GPIO 控 DE/RTS + 11-bit TX 收尾延时补偿）；Armino 映射到 `bk_uart_*`，Host 支持 `bk_esp_uart_connect_mock_pair()` 虚拟双口交叉直连 |
| `led_indicator.h` (`espressif/led_indicator` v2.x) | `include/led_indicator.h`、`src/bk_esp_compat.c` | 兼容标准 v2.x 2 参数接口（`led_indicator_new_gpio_device`、`led_indicator_start(h, blink_type)`、`led_indicator_stop`、`preempt_start/stop`、`set_on_off`/`set_brightness`），底层由 `bk_led_effect` 驱动 |

---

## 3. 已验证组件清单

### 3.1 零源码修改标杆组件（直接从 `components.espressif.com` 拉取）

由 [`components/bk_esp_compat/idf_component.yml`](../components/bk_esp_compat/idf_component.yml) 声明、`./tools/bk esp-fetch` 拉取并在 Host ASan/UBSan（[`test_esp_registry_benchmarks.c`](../components/bk_esp_compat/tests/test_esp_registry_benchmarks.c)、[`test_esp_qrcode.c`](../components/bk_esp_compat/tests/test_esp_qrcode.c)、[`test_esp_schedule.c`](../components/bk_esp_compat/tests/test_esp_schedule.c)、[`test_esp_modbus.c`](../components/bk_esp_compat/tests/test_esp_modbus.c)、[`test_bk_esp_cam_bridge.c`](../components/bk_esp_cam_bridge/tests/test_bk_esp_cam_bridge.c)）及 Armino 目标编译/依赖展开测试中通过端到端验证（共 **12 个**托管原包，上游源码与 `CMakeLists.txt` **0 行修改**）：

| 注册表组件 | 锁定版本 | 覆盖的关键兼容能力 |
| :--- | :--- | :--- |
| `espressif/qrcode` | `0.2.0` | 纯 C 二维码生成（已在 `qrcode_display` / `xiaozhi_robot` / `video_push` 验证） |
| `espressif/esp_schedule` | `1.5.0` | FreeRTOS 静态递归互斥量 + 软件定时器 + `nvs_entry_find` 持久化索引 + `esp_sntp` + 自动传递依赖 `esp_daylight` |
| `espressif/esp_daylight` | `1.0.1` | 由 `esp_schedule` 传递拉取的日出日落天文算法库 |
| `espressif/json_generator` | `2.1.0` | `idf_component_register` + `${COMPONENT_LIB}` + 纯 C 序列化 |
| `espressif/jsmn` | `1.2.0` | Header-only `INTERFACE` 库注册 + `${COMPONENT_LIB}` |
| `espressif/esp_io_expander` | `1.2.1` | `IDF_VERSION_MAJOR/MINOR` 条件分支 + `esp_driver_gpio` 映射 + `esp_bit_defs.h` |
| `espressif/esp_io_expander_tca9554` | `2.0.3` | ESP-IDF v5 `driver/i2c_master.h` + `idf_component.yml` 传递依赖自动链接 + `__containerof` |
| `espressif/aht20` | `2.0.0` | `espressif/i2c_bus` + `freertos/task.h` (`vTaskDelay`/`pdMS_TO_TICKS`) + `cmake_utilities` (`cu_pkg_define_version`) |
| `espressif/button` | `4.2.3` | `freertos/FreeRTOS.h` (`portMUX_TYPE`) + `driver/gpio.h` + **真实后台周期 `esp_timer`** + `Kconfig` 默认值自动提取 + `cmake_utilities` |
| `espressif/esp-modbus` | `2.1.4` | **Serial RTU & ASCII Master/Slave**（TCP 待 Phase 2）：`driver/uart.h`（`uart_event_t` 队列 + RS485 DE 控制）+ `xTaskNotifyGive`/`ulTaskNotifyTake` + `vTaskDelete` + `spinlock.h` + Newlib `sys/lock.h` + `esp_timer` + `add_prefix`（已通过 Host 双端真帧闭环与 BK7259 ARM 交叉编译） |
| `espressif/esp_cam_sensor` | `2.7.0` | 通用图像传感器驱动框架（搭配 [`bk_esp_cam_bridge`](../components/bk_esp_cam_bridge/) 桥接至 Armino ISP，已通过 Host 模拟 SCCB/传感器探测与格式切换单测） |
| `espressif/esp_sccb_intf` | `1.1.0` | 由 `esp_cam_sensor` 传递拉取的 SCCB / I2C 传感器寄存器读写接口层（基于 `driver/i2c_master.h`） |

### 3.2 参考乐鑫生态以 BK 原生重写的组件

| 组件名 | 来源 / 定位 | 接入方式与说明 |
| :--- | :--- | :--- |
| [`bk_modem_uart`](../components/bk_modem_uart/) | 参考 `78/esp-ml307`（C 重写） | 已在 `bk7259_robot` 完成 NT26K 4G UART 实机验证 |

---

## 4. 快速接入第三方乐鑫组件（Step-by-Step）

### 方式 1：通过 `idf_component.yml` 自动拉取（推荐）

1. 在 `components/bk_esp_compat/idf_component.yml`（或自定义清单）中声明组件与版本约束：
   ```yaml
   dependencies:
     espressif/aht20: "^2.0.0"
     espressif/button: "^4.2.0"
   ```
2. 拉取并锁定组件：
   ```bash
   ./tools/bk esp-fetch
   ```
3. 在工程 `CMakeLists.txt` 中引入桥接并自动注册 `managed_components/`：
   - **Host 无板构建**：根 `CMakeLists.txt` 已自动调用：
     ```cmake
     include(components/bk_esp_compat/cmake/bk_esp_idf_compat.cmake)
     bk_esp_add_managed_components("${CMAKE_CURRENT_SOURCE_DIR}/components/bk_esp_compat/managed_components")
     ```
   - **BK7259/BK7258 目标板固件构建（`./tools/bk build`）**：[`tools/sdk_patch/prepare_sdk_workspace.sh`](../tools/sdk_patch/prepare_sdk_workspace.sh) 会自动将 `components/bk_esp_compat/managed_components/*` 与示例私有 `examples/<name>/managed_components/*` 注入至 Armino `ap/components/`（仅在 `.build/` 临时工作区副本注入 1 行桥接，不改动仓库源码）；应用侧 `examples/<name>/app/CMakeLists.txt` 直接在 `PRIV_REQUIRES` 中引用即可：
     ```cmake
     armino_component_register(
         SRCS "ap_main.c"
         PRIV_REQUIRES bk_esp_compat espressif__aht20 espressif__button
     )
     ```
4. 在业务代码中直接按 ESP-IDF v5 写法调用（例如 `espressif/button` v4 + `led_indicator` v2）：
   ```c
   #include "button_gpio.h"
   #include "iot_button.h"
   #include "led_indicator.h"

   static void on_single_click(void *button_handle, void *usr_data) {
       led_indicator_handle_t led = (led_indicator_handle_t)usr_data;
       led_indicator_start(led, BLINK_FAST);
   }

   void app_input_init(led_indicator_handle_t my_led) {
       const button_config_t btn_cfg = { .long_press_time = 1500, .short_press_time = 180 };
       const button_gpio_config_t gpio_cfg = { .gpio_num = 12, .active_level = 0 };
       button_handle_t btn = NULL;
       iot_button_new_gpio_device(&btn_cfg, &gpio_cfg, &btn);
       iot_button_register_cb(btn, BUTTON_SINGLE_CLICK, NULL, on_single_click, my_led);
   }
   ```

---

## 5. 移植到 Armino（BK7258 / BK7259 及后续芯片）时的三大架构红线

`bk_esp_compat` 与 `managed_components` 面向所有基于 Armino SMP 的芯片通用（自动适配 `ARMINO_SOC` / `BK_OF_TARGET_ARMINO`，不绑定单一芯片型号），实机移植时需注意：

1. **DMA 与 D-Cache 对齐差异（Cache Line / 64B vs ESP32）**：BK7259 等带 D-Cache / `bk_frame_queue` 的芯片强制要求 64 字节对齐（`BK_FRAME_QUEUE_ALIGN_SIZE = 64`）。`heap_caps_malloc(..., MALLOC_CAP_DMA | MALLOC_CAP_SPIRAM)` 已自动请求 64B 对齐，外设直接 DMA 访问 PSRAM 区域仍需按具体芯片与板级实测确认。
2. **多核 AP/CP 职责边界**：在 BK7258 / BK7259 等多核 Armino 芯片上，底层射频与部分音频硬件流水线分布在 AP 与 CP 核心上，跨核缓冲区严禁传递栈指针。
3. **非目标领域不强行模拟**：音频 AFE/KWS（`esp-sr`）、闭源 JPEG/Zigbee、ESP32 专有外设（RMT/Camera/USB/Wi-Fi）统一使用 `bk_audio_session`、`bk_video_frame_pool`、`bk_net` 等框架原生能力。
