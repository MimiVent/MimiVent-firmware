# MimiVent 控制、授权与统计一致性协议基线（第一批修复契约）

本文档锁定第一批修复（Firmware / Gateway / App）的跨端协议语义、错误码边界、并发状态机与验收范围，确保无硬件线下修改有明确不变量可验证。

## 1. 身份标识规范

- `deviceId`：MQTT 与服务授权使用的设备 ID 由出厂 WiFi STA MAC 派生（`SHA256("mimivent-c3:" + MAC)` 前 16 字节，32 位小写十六进制，见 `WifiBindingStore.cpp`），**不是随机 ID，也禁止按 MAC 地址格式解析/冒号切分**。`WifiDeviceIdentity.cpp` 中的遗留随机身份不得与硬件 `deviceId` 合并。
- `appInstanceId` / `credentialId` / `serviceId`：统一为 32 位小写十六进制（`^[0-9a-f]{32}$`）；`setupId` / `requestId` 为小写 UUID。
- 所有 HTTP 路径参数、请求头（`x-app-instance-id`）、请求体及 MQTT/SQLite 迁移均按小写规范化；SQLite 存量大小写碰撞须经身份及凭据内容一致性核验，冲突即回滚报错（`MIGRATION_ID_CONFLICT`），严禁盲目覆盖。

## 2. 控制命令阶段与 `commandPublished` 语义

Gateway 内部将每条控制请求（`pending` 项）严格划分为以下阶段：

| Gateway 内部阶段 | 含义 | 失败/中断时 `commandPublished` | App 侧动作 |
| --- | --- | --- | --- |
| `prepare` | 已创建 `pending` 或正在发送/等待 `prepare` 回执，`execute` 尚未发起 | `false`（确认未进入执行） | 可安全清理本次 `pending` 并回滚乐观 UI，提示重试 |
| `execute_not_queued` | 已确认失败发生在 `mqttClient.publish(..., 'execute')` 调用前且原请求未曾进入 `execute` | `false` | 可安全清理本次 `pending` 并回滚乐观 UI |
| `execute_delivery_uncertain` | 一旦发起 `mqttClient.publish(..., 'execute')`（含已入队、PUBACK 回调前断线、ACK 超时、等待 `REQUEST_BODY_UNKNOWN` 或重置中断） | `true`（结果未知） | **必须保留 `pending` 与请求编号**，UI 展示“正在核对”，禁止回滚为未发生 |
| `terminal` | 收到设备明确最终 ACK（`applied` / `rejected`，不含 `REQUEST_BODY_UNKNOWN`） | 已终结 | 按终态清理 `pending`（若本地清理失败仍保留并提示核对） |

### 关键错误码矩阵

| 场景 | HTTP | 错误码 | `commandPublished` | 约束 |
| --- | --- | --- | --- | --- |
| 设备尚无状态或仅存在重启缓存（`retained`）快照 | `503` | `DEVICE_STATE_UNCONFIRMED` | `false` | 仅针对**新**请求；不挡住同 `requestId` 的 `completed` / `pending` 重放与冲突检查 |
| 设备离线（实测活跃快照 `> 90s`） | `503` | `DEVICE_OFFLINE` | `false` | 仅针对**新**请求；不挡住同 `requestId` 的 `completed` / `pending` 重放与冲突检查 |
| MQTT 未连接 / 队列已满 / 入队失败 | `503` | `MQTT_UNAVAILABLE` / `GATEWAY_BUSY` / `MQTT_PUBLISH_UNCONFIRMED` | `false`（`prepare` 期）/ `true`（`execute` 期） | 按阶段判定 |
| 已有他号请求在途 | `409` | `DEVICE_CONTROL_BUSY` | `false` | 未发给设备 |
| 同 `requestId` 不同正文（命中 `completed` 或 `pending`） | `409` | `REQUEST_ID_CONFLICT` | **`true`（且客户端强制忽略任何 `false`）** | 冲突请求未发送，但原请求可能已执行/在途，App 绝不得清除原 `pending` |
| 设备重置进行中拦截新请求 | `409` | `DEVICE_RESET_IN_PROGRESS` | `false` | 未发给设备 |
| 重置中断在途 `prepare` | `409` | `DEVICE_AUTH_RESET` | `false` | 可清理该次 `pending` |
| 重置中断在途 `execute` | `504` | `DEVICE_AUTH_RESET_RESULT_UNKNOWN` | `true` | 保留未知，交用户人工核对 |
| 网关重启或 `completed` 过期查询 | `404` | `UNKNOWN` | 不返回 `false` | App 保留 `unknown` 待人工核对；不重新发送控制 |

### 只读设备去重查询在第一批的决策

- 固件去重记录主存在 SPIFFS 双槽文件（`/wifi-requests-a.bin`、`/wifi-requests-b.bin`，仅旧版本迁移回退读取 NVS `mv-p4req`），容量为 32 槽 / 10 分钟保护窗口，不存储完整响应正文。
- 因当前无真机硬件验证新增 MQTT 有线查询路由，**第一批暂不在有线协议中新增跨端只读去重查询接口**，继续以“Gateway 缓存缺失即保持 `unknown` 并由用户核对后手动结束确认”作为安全基线；同时在 App `NasPendingRequestStore` 中升级持久化 `path` 与正文摘要 `bodyDigest`（兼容旧版仅存 `requestId` 的存量记录），为后续版本接入只读查询铺好数据结构。

## 3. 设备重置三阶段与崩溃恢复日志（`device_resets`）

1. **重置前置**：尽量读取最近结果后再发起重置；对同一设备并发重置返回 `409 RESET_IN_PROGRESS`。
2. **三阶段协议**：
   - 阶段 `started`（写入 SQLite `device_resets`）：阻塞新请求，按 `prepare` / `execute_delivery_uncertain` 两类分别拒绝 `pending` 与在途 `query`。
   - 阶段 `committed_db`（同一 SQLite `BEGIN IMMEDIATE` 事务）：删除 `app_credentials`、`app_invites`、`service_credentials`、`staged_service_credentials`、`read_grants`、`state_snapshots`，将未终结 `setup_sessions` 强制置 `failed`，并把 `device_resets.stage` 置为 `committed_db`。
   - **事务失败保护**：若阶段 2 失败，写入 `aborted` 并解除入口阻塞，向客户端返回 `500 RESET_FAILED`；**绝不重新执行已中断的在途命令，也不在下次重启时继续删除有效授权**。同进程内通过 `resettingUncertainRequests`（内存 Map，遵循 `completedTtlMs` 与容量上限淘汰）保护原授权期间的同 `requestId` 重试（返回 `504 DEVICE_AUTH_RESET_RESULT_UNKNOWN` 或 `409 REQUEST_ID_CONFLICT`）；**契约边界**：若重置失败后紧接着发生 Gateway 进程重启或内存缓存淘汰，该内存记录随进程/TTL 消失，后续查询 `/requests/:requestId` 返回 `404 UNKNOWN`；设备侧 SPIFFS 去重只有有限的时间/容量窗口（32 槽 / 10 分钟），且可能因存储异常不可用，**不能**把设备去重当成跨 Gateway 重启的“无限期防重发”保证，因此 App 在收到 `unknown` 时必须始终保留 `pending`、绝不自动重发并交由用户核对。
   - 阶段 `completed`：清理内存缓存与磁盘 `.json` 凭据文件并关闭日志。
3. **启动崩溃恢复**：Gateway 启动前扫描 `device_resets`：`started` 未提交即标记为 `aborted` 并保持原授权可用；`committed_db` 则幂等补完磁盘文件/快照/会话清理并置 `completed`。

4. **重置完成回执**：新 App 在清除设备授权前持久化随机请求编号、网关地址及指纹和原设备授权标识，先通过 `GET /api/v1/devices/{deviceId}/reset-receipts/{requestId}` 核对；旧网关不支持、网络失败或认证失败时禁止清除。设备授权仍匹配时，App 清除设备并在重置请求中带 `X-Reset-Request-Id`。Gateway 在删除授权的同一 SQLite 事务中保存回执和原手机凭据摘要，不保存手机凭据明文。只允许该手机的原凭据在 24 小时内查询；`completed` 返回完成，恢复中或请求结果未知不得当作成功。App 重启后重用同一编号，先查回执；若无回执且旧凭据有效，核对当前设备授权未更换后才重试。回执过期、凭据失效或网关配置改变时保留本机记录并要求人工核对。

## 4. `setup_sessions` 的 `failed` 阶段与 BLE 核验

- Gateway 允许 `'session_active'`、`'pending_device'`、`'device_committed'`、`'verified'` 迁入 `'failed'`；设备重置时未终结会话统一置 `failed`。
- App 恢复配网收到 `403 SETUP_SESSION_INVALID` 时，禁止仅凭 Gateway 会话失效而静默删除设备服务授权：
  1. 保留事务诊断信息（`setupId`、`transactionId`、本地断点阶段）；
  2. 通过 encrypted+bonded BLE 读取 `wifi.service.status`；
  3. 设备已处于 `unconfigured` 且无有效候选时清理失效断点；若仅残留对应 `transactionId` 的未确认候选，可引导/执行 `wifi.service.cancel`（不影响旧 `active` 服务）；若设备已 `active`/`confirmed`，明示当前有效服务凭据并提示用户核对或主动确认 `wifi.service.clear`。

## 5. MQTT 状态序号 `seq` 与离线新鲜度

- `WifiStateRevision` 与待发状态快照由同一互斥锁保护：先完成 `cJSON` 序列化与 `kMaxMessage`（1536 B）校验并生成完整字节，再进入 `esp_mqtt_client_enqueue(..., store=true)`。
- 同一 `(bootId, seq)` 永远对应完全一致的序列化载荷（含 `sampledUptimeMs`）：
  - `enqueue >= 0`（已进入 ESP-IDF outbox）后该 `seq` 永久消费，后续状态变化或新心跳封装必须分配新 `seq`；
  - `enqueue < 0` 失败时，仅在内容未变时可节流重发同一字节缓冲，内容一旦变化（含重新采样时间戳）必须递进新 `seq`。
- **统一限速、授权清理与存储退避**：`WifiStatePublishGate` 对首次发送、心跳与失败重试实施统一 1 秒限速，`heartbeatDue` 不绕过退避；`wifi.service.clear` 时立即销毁 MQTT 客户端；旧去重记录时间戳回填失败按 5 秒间隔退避；`nas`/`remote` 默认构建关闭 `MIMIVENT_BLE_PAIRING_PROBE=1`。
- **长活动校时保护**：`FanController` 在确认在场期间保持 `statisticsStoreSetActivityOngoing(true)`，直至活动结束调用 `statisticsStoreFinishActivity`，防止超过活动合并窗口的长活动期间被校时打断。
- **跨断电凭据迁移保护**：Gateway 凭据归一化前不移动或改写原文件，仅写持久化 `.migbak` 并随 SQLite 事务记录 `pending_file_migrations`，提交后再切换文件。

## 6. 统计与 PIR 边界

- **Schema 8 保持不变**：事件级与全局 `clockWentBackwards` 标志仅在真实时间回拨（`statisticsStoreSetClockFromSource` 回拨或同构时钟回跳）时触发，不因跨类型事件交叉或整数秒取整误亮；重启加载已清零旧未校时事件时间戳，首次校时仅回填本次开机内存期事件（重启前未校时记录无法恢复真实墙上时间）。已知监测边界：当主循环处于低频采样（轮询周期 `>= 1000 ms` 且无中间整秒锚点收紧）时，刚好跨越本地午夜的 1 秒回拨可能落在壁钟整秒取整的模糊区间内而不被 `StatisticsClockMonitor` 判为回拨。
- **跨午夜计算与 `uint16_t` 饱和**：保持“跨午夜活动整段归开始日、超出部分并入开始日第 23 小时桶”的既有口径；统一修复 `runtimeBuckets`（原误判 `UINT32_MAX`）、`statisticsActivityAccumulateDay` 与跨午夜第 23 小时桶的 `UINT16_MAX` 饱和与 `overflowFlags`/`metricCoverage` 联动。
- **开机 PIR**：`STARTUP_COOLDOWN` 内只记活动统计不驱动风机；上电初始 `HIGH` 须持续稳定满 100 ms 才计入首次有效触发。

## 7. 多设备授权 vs 双 Gateway 范围

- **第一批（BLE / NAS）**：支持并验收**单个 Gateway 管理多台设备**（`app_credentials` 联合主键 `(device_id, app_instance_id)`）；App 当前仅保留一组活跃 Gateway 配置。
- **第二批（Remote 收尾）**：NAS + Remote 双 Gateway 共存/切换恢复流程留待第二批范围决策；OTA 包格式升级留待 P4。
