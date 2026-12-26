#include "WifiMqttTransport.h"

#if MIMIVENT_ENABLE_WIFI && MIMIVENT_WIFI_READ_CONTROL
#include "ControlApi.h"
#include "ControlForm.h"
#include "OtaManager.h"
#include "StatisticsStore.h"
#include "WifiBindingStore.h"
#include "WifiDeviceIdentity.h"
#include "WifiControlService.h"
#include "WifiStateRevision.h"
#include <Preferences.h>
#include <WiFi.h>
#include <esp_crc.h>
#include <mqtt_client.h>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <atomic>
#include <utility>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <esp_random.h>
#include <esp_timer.h>
#include <mbedtls/md.h>
#if MIMIVENT_TRANSPORT_TARGET == MIMIVENT_TRANSPORT_REMOTE
#include <esp_sntp.h>
#include <time.h>
#endif

namespace {
#if MIMIVENT_TRANSPORT_TARGET == MIMIVENT_TRANSPORT_REMOTE
// 只信任 Let's Encrypt 的 ISRG Root X1，避免加载整套系统 CA bundle。
// ESP32-C3 的堆较紧；全量 bundle 在 TLS 握手中触发 MBEDTLS_ERR_X509_ALLOC_FAILED。
// 服务端应提供完整中间证书链，证书续期仍可继续使用同一根证书。
constexpr char kRemoteBrokerRootCa[] = R"pem(-----BEGIN CERTIFICATE-----
MIIFazCCA1OgAwIBAgIRAIIQz7DSQONZRGPgu2OCiwAwDQYJKoZIhvcNAQELBQAw
TzELMAkGA1UEBhMCVVMxKTAnBgNVBAoTIEludGVybmV0IFNlY3VyaXR5IFJlc2Vh
cmNoIEdyb3VwMRUwEwYDVQQDEwxJU1JHIFJvb3QgWDEwHhcNMTUwNjA0MTEwNDM4
WhcNMzUwNjA0MTEwNDM4WjBPMQswCQYDVQQGEwJVUzEpMCcGA1UEChMgSW50ZXJu
ZXQgU2VjdXJpdHkgUmVzZWFyY2ggR3JvdXAxFTATBgNVBAMTDElTUkcgUm9vdCBY
MTCCAiIwDQYJKoZIhvcNAQEBBQADggIPADCCAgoCggIBAK3oJHP0FDfzm54rVygc
h77ct984kIxuPOZXoHj3dcKi/vVqbvYATyjb3miGbESTtrFj/RQSa78f0uoxmyF+
0TM8ukj13Xnfs7j/EvEhmkvBioZxaUpmZmyPfjxwv60pIgbz5MDmgK7iS4+3mX6U
A5/TR5d8mUgjU+g4rk8Kb4Mu0UlXjIB0ttov0DiNewNwIRt18jA8+o+u3dpjq+sW
T8KOEUt+zwvo/7V3LvSye0rgTBIlDHCNAymg4VMk7BPZ7hm/ELNKjD+Jo2FR3qyH
B5T0Y3HsLuJvW5iB4YlcNHlsdu87kGJ55tukmi8mxdAQ4Q7e2RCOFvu396j3x+UC
B5iPNgiV5+I3lg02dZ77DnKxHZu8A/lJBdiB3QW0KtZB6awBdpUKD9jf1b0SHzUv
KBds0pjBqAlkd25HN7rOrFleaJ1/ctaJxQZBKT5ZPt0m9STJEadao0xAH0ahmbWn
OlFuhjuefXKnEgV4We0+UXgVCwOPjdAvBbI+e0ocS3MFEvzG6uBQE3xDk3SzynTn
jh8BCNAw1FtxNrQHusEwMFxIt4I7mKZ9YIqioymCzLq9gwQbooMDQaHWBfEbwrbw
qHyGO0aoSCqI3Haadr8faqU9GY/rOPNk3sgrDQoo//fb4hVC1CLQJ13hef4Y53CI
rU7m2Ys6xt0nUW7/vGT1M0NPAgMBAAGjQjBAMA4GA1UdDwEB/wQEAwIBBjAPBgNV
HRMBAf8EBTADAQH/MB0GA1UdDgQWBBR5tFnme7bl5AFzgAiIyBpY9umbbjANBgkq
hkiG9w0BAQsFAAOCAgEAVR9YqbyyqFDQDLHYGmkgJykIrGF1XIpu+ILlaS/V9lZL
ubhzEFnTIZd+50xx+7LSYK05qAvqFyFWhfFQDlnrzuBZ6brJFe+GnY+EgPbk6ZGQ
3BebYhtF8GaV0nxvwuo77x/Py9auJ/GpsMiu/X1+mvoiBOv/2X/qkSsisRcOj/KK
NFtY2PwByVS5uCbMiogziUwthDyC3+6WVwW6LLv3xLfHTjuCvjHIInNzktHCgKQ5
ORAzI4JMPJ+GslWYHb4phowim57iaztXOoJwTdwJx4nLCgdNbOhdjsnvzqvHu7Ur
TkXWStAmzOVyyghqpZXjFaH3pO3JLF+l+/+sKAIuvtd7u+Nxe5AW0wdeRlN8NwdC
jNPElpzVmbUq4JUagEiuTDkHzsxHpFKVK7q4+63SM1N95R1NbdWhscdCb+ZAJzVc
oyi3B43njTOQ5yOf+1CceWxG1bQVs5ZufpsMljq4Ui0/1lvh+wjChP4kqKOJ2qxq
4RgqsahDYVvTH9w7jXbyLeiNdd8XM2w9U/t7y0Ff/9yi0GE44Za4rF2LN9d11TPA
mRGunUHBcnWEvgJBQl9nJEiU0Zsnvgc/ubhPgXRR4Xq37Z0j4r7g1SgEEzwxA57d
emyPxgcYxn/eR44/KJ4EBs+lVDR3veyJm+kXQ99b21/+jh5Xos1AnX5iItreGCc=
-----END CERTIFICATE-----
)pem";
#endif
#if MIMIVENT_TRANSPORT_TARGET == MIMIVENT_TRANSPORT_REMOTE
constexpr char kNamespace[] = "mv-rmt-mqtt";
#else
constexpr char kNamespace[] = "mv-mqtt";
#endif
constexpr char kConfigKey[] = "broker";
// 新 Broker 先写入候选键，验证命令订阅成功后才替换 broker。
constexpr char kCandidateConfigKey[] = "brk-cand";
constexpr uint32_t kConfigMagic = 0x4D564D31;
constexpr uint32_t kConfigTrialTimeoutMs =
    MIMIVENT_TRANSPORT_TARGET == MIMIVENT_TRANSPORT_REMOTE ? 90000 : 12000;
// state 负载约 563 字节，command/ack 也远小于 1 KB；收到更大消息按越界丢弃。
// 单条消息上限。state 随字段增加已到 1015 B，加上 topic 与封装开销约 1076 B，
// 原来的 1024 会把状态发布整条丢弃（串口 "state message exceeds 1024 bytes"），
// NAS 收不到状态后就判设备离线、控制命令也无人接收。
constexpr size_t kMaxMessage = 1536;
// data 嵌套在 JSON 字符串中，引号/反斜杠会再次转义；不能只算原始字节。
// 为 queryId、分片编号等信封字段保留 192 B，切片时累计转义后的长度。
//
// 改动此值时务必同步同级 MimiVent-gateway/server.mjs 的 query-reply 两处上限
// （payload.length 与 reply.data 的字节检查）。gateway 侧超限会静默丢弃
// 整片且不回 ack，设备将无限重发直到 30 秒超时，表现为统计查询永久转圈。
#if MIMIVENT_TRANSPORT_TARGET == MIMIVENT_TRANSPORT_REMOTE
// TLS 与统计响应同时占用内部堆。缩小单片，让 outbox 还能容纳状态与回执。
constexpr size_t kQueryChunkBytes = 768;
constexpr size_t kQueryEncodedDataBudget = 896;
#else
constexpr size_t kQueryChunkBytes = 1280;
constexpr size_t kQueryEncodedDataBudget = kMaxMessage - 192;
#endif
constexpr uint32_t kQueryChunkPacingMs = 20;
constexpr uint32_t kQueryPublishRetryDelayMs = 150;
constexpr size_t kMaxQueryResponseBytes = 8192;
constexpr size_t kMaxQueryChunks = 72;
constexpr uint32_t kQueryReplyTimeoutMs = 30000;
// ESP-IDF MQTT 后台任务默认 poll_read 周期可达 1 秒；1200ms 极易把正常回执误判为丢包。
constexpr uint32_t kQueryAckTimeoutMs = 4000;
constexpr uint16_t kMaxQueryPublishFailures = 30;
constexpr uint32_t kTimeReplyTimeoutMs = 2000;
uint8_t freshnessKey[32]{};
bool freshnessKeyInitialized = false;
int commandSubscription = -1;
int querySubscription = -1;
int queryAckSubscription = -1;
int timeReplySubscription = -1;
std::atomic<bool> commandReady{false};
bool queryReady = false;
bool commandSubscribed = false;
bool querySubscribed = false;
bool queryAckSubscribed = false;
std::atomic<bool> timeReplySubscribed{false};
constexpr uint32_t kPublishIntervalMs = 5000;
// 状态变化检测周期。每轮都要跑一次 /api/status 序列化 + cJSON 解析 + 指纹，
// 250 ms 相当于每秒 4 轮分配 churn，是持续性的碎片来源。
// 心跳本身是 5 秒、App 侧轮询是 3 秒，1 秒的检测延迟对用户不可感知，
// 而 churn 直接降到原来的 1/4。
constexpr uint32_t kStateChangeCheckMs = 1000;
// outbox 需容纳一条大状态（约 1100 B）加 ACK/查询回执的余量。
constexpr size_t kOutboxLimitBytes = 3072;
// 状态负载上限是 1 KiB；队列预算还需容纳 topic 和 MQTT 包头。
// 留出 128 B 封装空间，同时给控制回执保留至少 768 B 的总队列余量。
constexpr size_t kTelemetryBudgetBytes = kMaxMessage + 128;
std::atomic<uint32_t> queueRejected{0};
std::atomic<uint32_t> enqueueFailures{0};

struct BrokerConfig {
  uint32_t magic;
  uint16_t port;
  char host[64];
  char username[33];
  char password[65];
  uint32_t checksum;
};

BrokerConfig config{};
bool configured = false;
BrokerConfig fallbackConfig{};
bool fallbackConfigured = false;
bool configTrial = false;
uint32_t configTrialStartedAt = 0;
std::atomic<bool> configTrialConnected{false};
// 候选配置只接受旧客户端已销毁之后建立的新连接回执。
std::atomic<bool> configTrialEligible{false};
WifiMqttAuthGate mqttAuthGate{};
const char* configState = "unconfigured";
std::atomic<bool> connected{false};
#if MIMIVENT_TRANSPORT_TARGET == MIMIVENT_TRANSPORT_REMOTE
std::atomic<bool> reconnectRequested{false};
std::atomic<uint32_t> subscriptionStartedAt{0};
uint32_t reconnectDelayMs = 1000;
uint32_t nextClientStartAt = 0;
bool sntpStartRequested = false;
bool remoteTimeSynchronized = false;
#endif
bool restartRequested = false;
uint32_t lastPublishAt = 0;
uint32_t lastStateCheckAt = 0;
std::atomic<bool> stateSnapshotRequested{true};
WifiStateRevision stateRevision;
WifiStatePublishGate statePublishGate;
SemaphoreHandle_t statePublishMutex = nullptr;
String pendingStatePayload;
Preferences preferences;
esp_mqtt_client_handle_t client = nullptr;
char brokerUri[96]{};
char clientId[48]{};
char commandTopic[96]{};
char queryTopic[96]{};
char stateTopic[96]{};
char availabilityTopic[96]{};
char ackTopic[96]{};
char queryReplyTopic[96]{};
char queryAckTopic[96]{};
char timeRequestTopic[96]{};
char timeReplyTopic[96]{};
char incomingTopic[96]{};
char incomingPayload[kMaxMessage + 1]{};
size_t incomingLength = 0;
size_t incomingExpected = 0;
bool incomingRetained = false;
SemaphoreHandle_t queryReplyMutex = nullptr;
String pendingQueryBody;
char pendingQueryId[37]{};
uint16_t pendingQueryStatus = 200;
uint16_t pendingQueryChunkIndex = 0;
uint16_t pendingQueryChunkCount = 0;
uint16_t pendingQueryPublishFailures = 0;
uint8_t pendingQueryAckRetries = 0;
size_t pendingQueryOffsets[kMaxQueryChunks + 1]{};
uint32_t pendingQueryStartedAt = 0;
uint32_t pendingQueryLastActionAt = 0;
bool pendingQueryReply = false;
bool pendingQueryAwaitingAck = false;
std::atomic<int32_t> acknowledgedQueryChunk{-1};
char pendingTimeNonce[33]{};
uint32_t pendingTimeRequestAt = 0;
uint32_t nextTimeRequestAt = 0;
SemaphoreHandle_t timeSyncMutex = nullptr;
bool timeRequestInFlight = false;
bool timeSyncCompleteThisSession = false;

uint32_t configChecksum(const BrokerConfig& value) {
  return esp_crc32_le(0, reinterpret_cast<const uint8_t*>(&value),
                      offsetof(BrokerConfig, checksum));
}

bool validConfig(const BrokerConfig& value) {
  return value.magic == kConfigMagic &&
      value.checksum == configChecksum(value) && value.port != 0 &&
      value.host[0] != '\0' && value.username[0] != '\0' &&
      value.password[0] != '\0';
}

bool readConfigKey(const char* key, BrokerConfig& value) {
  if (!preferences.begin(kNamespace, true)) return false;
  const size_t length = preferences.getBytesLength(key);
  const size_t read = length == sizeof(value)
      ? preferences.getBytes(key, &value, sizeof(value)) : 0;
  preferences.end();
  return read == sizeof(value) && validConfig(value);
}

bool writeConfigKey(const char* key, const BrokerConfig& source) {
  BrokerConfig value = source;
  value.magic = kConfigMagic;
  value.checksum = configChecksum(value);
  if (!preferences.begin(kNamespace, false)) return false;
  const size_t written = preferences.putBytes(key, &value, sizeof(value));
  preferences.end();
  if (written != sizeof(value)) return false;
  BrokerConfig check{};
  return readConfigKey(key, check) && memcmp(&check, &value, sizeof(value)) == 0;
}

bool removeConfigKey(const char* key) {
  if (!preferences.begin(kNamespace, false)) return false;
  const bool existed = preferences.isKey(key);
  const bool ok = !existed || preferences.remove(key);
  preferences.end();
  return ok;
}

bool readConfig() {
  BrokerConfig active{};
  const bool hasActive = readConfigKey(kConfigKey, active);
  // 上电时不自动采用未验证候选：有效 Broker 保持不变，首次配置中断则回到未配置态。
  // 候选只在当前会话内试连，避免断电后把设备锁在错误的 Broker 上。
  // 清理失败也不影响读取有效配置；启动时始终忽略候选键。
  removeConfigKey(kCandidateConfigKey);
  if (hasActive) {
    config = active;
    fallbackConfig = active;
    fallbackConfigured = true;
    configState = "active";
    return true;
  }
  config = {};
  fallbackConfig = {};
  fallbackConfigured = false;
  configState = "unconfigured";
  return false;
}

bool validPrivateHost(const char* host) {
  unsigned a = 0, b = 0, c = 0, d = 0;
  char tail = '\0';
  if (sscanf(host, "%u.%u.%u.%u%c", &a, &b, &c, &d, &tail) != 4 ||
      a > 255 || b > 255 || c > 255 || d > 255) return false;
  return a == 10 || (a == 172 && b >= 16 && b <= 31) ||
      (a == 192 && b == 168);
}

#if MIMIVENT_TRANSPORT_TARGET == MIMIVENT_TRANSPORT_REMOTE
bool validRemoteHost(const char* host) {
  if (!host || !*host || strlen(host) > 63 || strchr(host, ':') || strchr(host, '/')) return false;
  bool numericAddress = true;
  for (const char* p = host; *p; ++p) {
    if (!(isdigit(static_cast<unsigned char>(*p)) || *p == '.')) numericAddress = false;
  }
  if (numericAddress) return false;
  // Remote 固定使用域名和内置根 CA；拒绝 IP、单标签主机和本地域名，
  // 避免因证书主机名无法验证而退化成跳过校验。
  bool hasDot = false;
  size_t labelLength = 0;
  for (const unsigned char* p = reinterpret_cast<const unsigned char*>(host); *p; ++p) {
    if (*p == '.') {
      if (labelLength == 0 || labelLength > 63 || p[-1] == '-') return false;
      hasDot = true;
      labelLength = 0;
      continue;
    }
    if (!(isalnum(*p) || *p == '-')) return false;
    if (labelLength == 0 && *p == '-') return false;
    ++labelLength;
  }
  if (!hasDot || labelLength == 0 || labelLength > 63 || host[strlen(host) - 1] == '-') return false;
  return strcmp(host, "localhost") != 0 && strstr(host, ".local") == nullptr;
}

bool remoteClockReady() {
  if (!sntpStartRequested) {
    configTime(0, 0, "pool.ntp.org", "time.cloudflare.com");
    sntpStartRequested = true;
    Serial.println("[mqtt-tls] waiting for network time before verified TLS");
  }
  if (esp_sntp_get_sync_status() == SNTP_SYNC_STATUS_COMPLETED &&
      time(nullptr) >= 1700000000) {
    remoteTimeSynchronized = true;
    statisticsStoreObserveClock();
  }
  return remoteTimeSynchronized;
}
#endif

bool validText(const char* value, size_t minLength, size_t maxLength) {
  const size_t length = strnlen(value, maxLength + 1);
  if (length < minLength || length > maxLength) return false;
  for (size_t i = 0; i < length; ++i) {
    const uint8_t ch = static_cast<uint8_t>(value[i]);
    if (ch < 0x21 || ch > 0x7e) return false;
  }
  return true;
}

bool stageConfig(const BrokerConfig& source) {
  BrokerConfig value = source;
  value.magic = kConfigMagic;
  value.checksum = configChecksum(value);
  if (!writeConfigKey(kCandidateConfigKey, value)) return false;
  configTrialEligible.store(false);
  configTrialConnected.store(false);
  if (!configTrial) {
    fallbackConfig = config;
    fallbackConfigured = configured;
  }
  config = value;
  configured = true;
  configTrial = true;
  configTrialStartedAt = millis();
  mqttAuthGate.onBrokerConfigured(configTrialStartedAt);
  configState = "trial";
#if MIMIVENT_TRANSPORT_TARGET == MIMIVENT_TRANSPORT_REMOTE
  reconnectRequested.store(false, std::memory_order_release);
  reconnectDelayMs = 1000;
  nextClientStartAt = 0;
#endif
  restartRequested = true;
  return true;
}

bool promoteStagedConfig() {
  if (!configTrial || !validConfig(config)) return false;
  // 先持久化有效值，再删候选；若断电发生在两步之间，启动时有效值优先。
  if (!writeConfigKey(kConfigKey, config)) return false;
  removeConfigKey(kCandidateConfigKey);
  fallbackConfig = config;
  fallbackConfigured = true;
  configTrial = false;
  configTrialEligible.store(false);
  configState = "active";
  return true;
}

void rollbackStagedConfig() {
  if (!configTrial) return;
  removeConfigKey(kCandidateConfigKey);
  config = fallbackConfig;
  configured = fallbackConfigured;
  configTrial = false;
  configTrialConnected.store(false);
  configTrialEligible.store(false);
  configState = "rolled_back";
  restartRequested = true;
  Serial.printf("[mqtt] broker config trial failed; restored previous=%d\n",
                configured ? 1 : 0);
}

String errorJson(const char* error) {
  cJSON* root = cJSON_CreateObject();
  if (!root) return "{\"error\":\"OUT_OF_MEMORY\"}";
  cJSON_AddStringToObject(root, "error", error);
  char* raw = cJSON_PrintUnformatted(root);
  String result = raw ? raw : "{\"error\":\"OUT_OF_MEMORY\"}";
  cJSON_free(raw);
  cJSON_Delete(root);
  return result;
}

bool validQueryId(const char* value) {
  if (!value || strlen(value) != 36) return false;
  for (size_t i = 0; i < 36; ++i) {
    const bool dash = i == 8 || i == 13 || i == 18 || i == 23;
    if (dash ? value[i] != '-' : !isxdigit(static_cast<unsigned char>(value[i]))) {
      return false;
    }
  }
  return true;
}

bool publishText(const char* topic, const char* payload, int qos, bool retain) {
  if (!client || !connected) return false;
  // 由 MQTT 任务发送，避免 socket 超时阻塞 PIR/风机主循环。
  // 状态只用一半预算，给 ready/执行结果 ACK 保留空间；SDK 再执行并发硬上限。
  const size_t bytes=strlen(topic)+strlen(payload)+16;
  const int queued=esp_mqtt_client_get_outbox_size(client);
  const size_t budget=retain?kTelemetryBudgetBytes:kOutboxLimitBytes;
  if(queued<0||bytes>budget||static_cast<size_t>(queued)>budget-bytes){
    ++queueRejected;return false;
  }
  const int result=esp_mqtt_client_enqueue(client, topic, payload, 0, qos, retain, true);
  if(result<0){++enqueueFailures;return false;}
  return true;
}

bool publishAck(const char* requestId, uint16_t status, const char* body,
                const char* proof = nullptr, uint32_t issued = 0) {
  // 直接编码的字段只允许已验证的 UUID、本机生成的十六进制 challenge 和固定常量。
  const char* id = validQueryId(requestId) ? requestId : "";
  char raw[256];
  int n;
  if (proof) {
    if (!*id || strlen(proof) != 64 || strspn(proof, "0123456789abcdef") != 64) {
      ++enqueueFailures;
      return false;
    }
    n = snprintf(raw, sizeof(raw),
        R"({"version":2,"requestId":"%s","status":"ready","httpStatus":200,"body":{"issuedAtMs":%lu,"challenge":"%s"}})",
        id, static_cast<unsigned long>(issued), proof);
  } else if (status == 200 && body && !strcmp(body, R"({"ok":true})")) {
    n = snprintf(raw, sizeof(raw),
        R"({"version":2,"requestId":"%s","status":"applied","httpStatus":200,"body":{"ok":true}})", id);
  } else {
    // 其他回执保留完整 JSON 编码，不使用固定缓冲截断，也不拼接未校验的正文。
    cJSON* root = cJSON_CreateObject();
    cJSON* parsed = body ? cJSON_ParseWithLength(body, strlen(body)) : nullptr;
    const bool header = root && cJSON_AddNumberToObject(root, "version", 2) &&
        cJSON_AddStringToObject(root, "requestId", id) &&
        cJSON_AddStringToObject(root, "status", status < 400 ? "applied" : "rejected") &&
        cJSON_AddNumberToObject(root, "httpStatus", status);
    const bool attached = header && cJSON_IsObject(parsed) && cJSON_AddItemToObject(root, "body", parsed);
    if (!attached) cJSON_Delete(parsed);
    const bool complete = attached || (header && cJSON_AddStringToObject(root, "error", "INVALID_RESPONSE"));
    char* encoded = complete ? cJSON_PrintUnformatted(root) : nullptr;
    cJSON_Delete(root);
    if (!encoded) { ++enqueueFailures; return false; }
    const bool queued = publishText(ackTopic, encoded, 1, false);
    cJSON_free(encoded);
    return queued;
  }
  if (n <= 0 || static_cast<size_t>(n) >= sizeof(raw)) {
    ++enqueueFailures;
    return false;
  }
  return publishText(ackTopic, raw, 1, false);
}

bool requiredString(cJSON* root, const char* name, const char** value) {
  cJSON* item = cJSON_GetObjectItemCaseSensitive(root, name);
  if (!cJSON_IsString(item) || !item->valuestring) return false;
  *value = item->valuestring;
  return true;
}

bool publishQueryChunk(const char* queryId, uint16_t status, uint16_t index,
                       uint16_t count, const String& data) {
  cJSON* root = cJSON_CreateObject();
  if (!root) { ++enqueueFailures; return false; }
  cJSON_AddNumberToObject(root, "schemaVersion", 1);
  cJSON_AddStringToObject(root, "queryId", queryId);
  cJSON_AddNumberToObject(root, "statusCode", status);
  cJSON_AddNumberToObject(root, "chunkIndex", index);
  cJSON_AddNumberToObject(root, "chunkCount", count);
#if MIMIVENT_TRANSPORT_TARGET == MIMIVENT_TRANSPORT_REMOTE
  cJSON* dataField = cJSON_CreateStringReference(data.c_str());
  if (!dataField || !cJSON_AddItemToObject(root, "data", dataField)) {
    cJSON_Delete(dataField);
    cJSON_Delete(root);
    ++enqueueFailures;
    return false;
  }
  char raw[kQueryEncodedDataBudget + 192];
  const bool serialized = cJSON_PrintPreallocated(root, raw, sizeof(raw), false);
  cJSON_Delete(root);
  if (!serialized) { ++enqueueFailures; return false; }
  return publishText(queryReplyTopic, raw, 1, false);
#else
  cJSON_AddStringToObject(root, "data", data.c_str());
  char* raw = cJSON_PrintUnformatted(root);
  cJSON_Delete(root);
  if (!raw) { ++enqueueFailures; return false; }
  const size_t bytes = strlen(raw);
  const bool queued = bytes <= kMaxMessage &&
      publishText(queryReplyTopic, raw, 1, false);
  if (bytes > kMaxMessage) ++queueRejected;
  cJSON_free(raw);
  return queued;
#endif
}

bool publishStandaloneQueryReply(const char* queryId, uint16_t status,
                                 const char* error) {
  String body = "{\"error\":\"";
  body += error;
  body += "\"}";
  return publishQueryChunk(queryId, status, 0, 1, body);
}

void resetPendingQueryReply() {
  // 移动构造让旧缓冲随临时对象析构，赋空仍会保留最大查询的容量。
  { String released(std::move(pendingQueryBody)); }
  pendingQueryId[0] = '\0';
  pendingQueryChunkIndex = pendingQueryChunkCount = 0;
  pendingQueryPublishFailures = 0;
  pendingQueryAckRetries = 0;
  pendingQueryReply = pendingQueryAwaitingAck = false;
  acknowledgedQueryChunk.store(-1, std::memory_order_release);
}

bool publishQueryReply(const char* queryId, uint16_t status, String&& body) {
  if (!queryId || !validQueryId(queryId)) return false;
  size_t first = 0;
  size_t last = body.length();
  while (first < last && isspace(static_cast<unsigned char>(body[first]))) ++first;
  while (last > first && isspace(static_cast<unsigned char>(body[last - 1]))) --last;
  // ControlApi 已负责序列化；这里只做轻量外形检查，避免为大统计响应
  // 再构造一棵完整 cJSON 树抬高 ESP32 的瞬时内存峰值。
  const bool validBody = last - first >= 2 && body[first] == '{' && body[last - 1] == '}';
  if (!validBody) {
    status = 502;
    body = "{\"error\":\"INVALID_QUERY_RESPONSE\"}";
  } else if (body.length() > kMaxQueryResponseBytes) {
    status = 413;
    body = "{\"error\":\"QUERY_RESPONSE_TOO_LARGE\"}";
  }

  if (!queryReplyMutex || xSemaphoreTake(queryReplyMutex, pdMS_TO_TICKS(100)) != pdTRUE) {
    ++queueRejected;
    return publishStandaloneQueryReply(queryId, 429, "QUERY_BUSY");
  }
  if (pendingQueryReply) {
    xSemaphoreGive(queryReplyMutex);
    return publishStandaloneQueryReply(queryId, 429, "QUERY_BUSY");
  }

  pendingQueryBody = std::move(body);
  strlcpy(pendingQueryId, queryId, sizeof(pendingQueryId));
  pendingQueryStatus = status;
  pendingQueryChunkIndex = 0;
  pendingQueryChunkCount = 0;
  pendingQueryPublishFailures = 0;
  pendingQueryAckRetries = 0;
  size_t offset = 0;
  pendingQueryOffsets[0] = 0;
  while (offset < pendingQueryBody.length() &&
         pendingQueryChunkCount < kMaxQueryChunks) {
    size_t end = offset;
    size_t encodedBytes = 0;
    while (end < pendingQueryBody.length() && end - offset < kQueryChunkBytes) {
      const auto ch = static_cast<uint8_t>(pendingQueryBody[end]);
      const size_t escapedBytes = ch < 0x20 ? 6 : ((ch == '"' || ch == '\\') ? 2 : 1);
      if (encodedBytes + escapedBytes > kQueryEncodedDataBudget) break;
      encodedBytes += escapedBytes;
      ++end;
    }
    // 不在 UTF-8 多字节字符中间截断，保证每个 data 字段都是合法 UTF-8。
    while (end < pendingQueryBody.length() && end > offset &&
           (static_cast<uint8_t>(pendingQueryBody[end]) & 0xC0) == 0x80) --end;
    if (end == offset) break;
    offset = end;
    ++pendingQueryChunkCount;
    pendingQueryOffsets[pendingQueryChunkCount] = offset;
  }
  if (offset != pendingQueryBody.length() || pendingQueryChunkCount == 0) {
    resetPendingQueryReply();
    xSemaphoreGive(queryReplyMutex);
    return publishStandaloneQueryReply(queryId, 413, "QUERY_RESPONSE_TOO_LARGE");
  }
  pendingQueryStartedAt = pendingQueryLastActionAt = millis();
  pendingQueryReply = true;
  pendingQueryAwaitingAck = false;
  acknowledgedQueryChunk.store(-1, std::memory_order_release);
  xSemaphoreGive(queryReplyMutex);
  return true;
}

uint32_t hashStateValue(const cJSON* item, uint32_t hash) {
  const uint8_t type = static_cast<uint8_t>(item->type & 0xFF);
  hash = esp_crc32_le(hash, &type, sizeof(type));
  if (item->string) {
    hash = esp_crc32_le(hash, reinterpret_cast<const uint8_t*>(item->string), strlen(item->string));
  }
  if (cJSON_IsString(item) && item->valuestring) {
    hash = esp_crc32_le(hash, reinterpret_cast<const uint8_t*>(item->valuestring), strlen(item->valuestring));
  } else if (cJSON_IsNumber(item)) {
    hash = esp_crc32_le(hash, reinterpret_cast<const uint8_t*>(&item->valuedouble), sizeof(item->valuedouble));
  } else if (cJSON_IsObject(item) || cJSON_IsArray(item)) {
    for (const cJSON* child = item->child; child; child = child->next) {
      hash = hashStateValue(child, hash);
    }
  }
  return hash;
}

bool calculateStateFingerprint(const cJSON* root, uint32_t* fingerprint) {
  if (!root || !cJSON_IsObject(root) || !fingerprint) return false;
  uint32_t hash = 0;
  for (const cJSON* field = root->child; field; field = field->next) {
    // 运行计时会随采样推进，不属于状态版本；心跳仍带最新计时值。
    if (field->string && (!strcmp(field->string, "fanRunMs") ||
        !strcmp(field->string, "remainingMs") ||
        !strcmp(field->string, "durationMs") ||
        !strcmp(field->string, "phaseDurationMs"))) continue;
    hash = hashStateValue(field, hash);
  }
  *fingerprint = hash;
  return true;
}

void handleQueryAck(const char* payload, size_t length, bool retained) {
  if (retained) return;
  cJSON* root = cJSON_ParseWithLength(payload, length);
  if (!root) return;
  const char* queryId = nullptr;
  cJSON* schema = cJSON_GetObjectItemCaseSensitive(root, "schemaVersion");
  cJSON* chunkIndex = cJSON_GetObjectItemCaseSensitive(root, "chunkIndex");
  if (cJSON_IsNumber(schema) && schema->valueint == 1 &&
      requiredString(root, "queryId", &queryId) && validQueryId(queryId) &&
      cJSON_IsNumber(chunkIndex) && chunkIndex->valuedouble >= 0 &&
      chunkIndex->valuedouble <= UINT16_MAX &&
      chunkIndex->valuedouble == static_cast<uint16_t>(chunkIndex->valuedouble) &&
      queryReplyMutex && xSemaphoreTake(queryReplyMutex, pdMS_TO_TICKS(50)) == pdTRUE) {
    if (pendingQueryReply && pendingQueryAwaitingAck &&
        strcmp(queryId, pendingQueryId) == 0 &&
        static_cast<uint16_t>(chunkIndex->valueint) == pendingQueryChunkIndex) {
      // 最后一片确认到达时立即释放查询槽；网关随后可能在同一批数据里发来下一页。
      if (pendingQueryChunkIndex + 1 >= pendingQueryChunkCount) {
        resetPendingQueryReply();
      } else {
        acknowledgedQueryChunk.store(chunkIndex->valueint, std::memory_order_release);
      }
    }
    xSemaphoreGive(queryReplyMutex);
  }
  cJSON_Delete(root);
}

void updateTimeSync() {
  if (!commandReady || !timeReplySubscribed || !timeSyncMutex ||
      xSemaphoreTake(timeSyncMutex, 0) != pdTRUE) return;
  const uint32_t now = millis();
  if (timeRequestInFlight && uint32_t(now - pendingTimeRequestAt) > kTimeReplyTimeoutMs) {
    Serial.println("[mqtt-time] reply timeout");
    timeRequestInFlight = false;
    nextTimeRequestAt = now + 5000UL;
  }
  // 蓝牙手机可能在当前 MQTT 会话已完成 NAS 校时后再次校准设备时钟。
  // 来源变成 phone 表示 NAS 的会话内成功标记已过期，应重新向可信 NAS 取时。
  controlApiLock();
  const bool nasClockStillCurrent =
      strcmp(statisticsStoreClockSyncSource(), "nas") == 0;
  controlApiUnlock();
  if (timeSyncCompleteThisSession && !nasClockStillCurrent) {
    timeSyncCompleteThisSession = false;
    nextTimeRequestAt = now + 1000UL;
    Serial.println("[mqtt-time] phone sync superseded NAS; refreshing from NAS");
  }
  if (timeRequestInFlight || timeSyncCompleteThisSession ||
      static_cast<int32_t>(now - nextTimeRequestAt) < 0) {
    xSemaphoreGive(timeSyncMutex);
    return;
  }

  uint8_t nonce[16]{};
  esp_fill_random(nonce, sizeof(nonce));
  for (size_t i = 0; i < sizeof(nonce); ++i) snprintf(pendingTimeNonce + i * 2, 3, "%02x", nonce[i]);
  cJSON* root = cJSON_CreateObject();
  if (!root) {
    nextTimeRequestAt = now + 5000UL;
    ++enqueueFailures;
    xSemaphoreGive(timeSyncMutex);
    return;
  }
  cJSON_AddNumberToObject(root, "schemaVersion", 1);
  cJSON_AddStringToObject(root, "nonce", pendingTimeNonce);
  cJSON_AddNumberToObject(root, "sentUptimeMs", now);
  char* raw = cJSON_PrintUnformatted(root);
  cJSON_Delete(root);
  if (!raw) {
    nextTimeRequestAt = now + 5000UL;
    ++enqueueFailures;
    xSemaphoreGive(timeSyncMutex);
    return;
  }
  pendingTimeRequestAt = now;
  timeRequestInFlight = true;
  const bool queued = publishText(timeRequestTopic, raw, 1, false);
  cJSON_free(raw);
  if (!queued) {
    timeRequestInFlight = false;
    nextTimeRequestAt = now + 5000UL;
  }
  xSemaphoreGive(timeSyncMutex);
}

void handleTimeReply(const char* payload, size_t length, bool retained) {
  if (retained || !timeSyncMutex) return;
  cJSON* root = cJSON_ParseWithLength(payload, length);
  if (!root) return;
  const char* nonce = nullptr;
  cJSON* schema = cJSON_GetObjectItemCaseSensitive(root, "schemaVersion");
  cJSON* status = cJSON_GetObjectItemCaseSensitive(root, "status");
  cJSON* utcMs = cJSON_GetObjectItemCaseSensitive(root, "utcMs");
  cJSON* accuracy = cJSON_GetObjectItemCaseSensitive(root, "accuracyMs");
  const bool headerValid = cJSON_IsNumber(schema) && schema->valueint == 1 &&
      requiredString(root, "nonce", &nonce);
  if (!headerValid) { cJSON_Delete(root); return; }
  if (xSemaphoreTake(timeSyncMutex, pdMS_TO_TICKS(50)) != pdTRUE) {
    cJSON_Delete(root);
    return;
  }
  if (!timeRequestInFlight || strcmp(nonce, pendingTimeNonce) != 0) {
    xSemaphoreGive(timeSyncMutex);
    cJSON_Delete(root);
    return;
  }
  const uint32_t now = millis();
  const uint32_t roundTripMs = uint32_t(now - pendingTimeRequestAt);
  timeRequestInFlight = false;
  if (roundTripMs > kTimeReplyTimeoutMs) {
    Serial.printf("[mqtt-time] late reply rtt=%lu ms\n", static_cast<unsigned long>(roundTripMs));
    nextTimeRequestAt = now + 5000UL;
    xSemaphoreGive(timeSyncMutex);
    cJSON_Delete(root);
    return;
  }
  if (!cJSON_IsString(status) || strcmp(status->valuestring, "available") != 0 ||
      !cJSON_IsNumber(utcMs) || utcMs->valuedouble < 1700000000000.0 ||
      utcMs->valuedouble > static_cast<double>(UINT32_MAX) * 1000.0 ||
      utcMs->valuedouble != static_cast<uint64_t>(utcMs->valuedouble) ||
      !cJSON_IsNumber(accuracy) || accuracy->valuedouble < 0 || accuracy->valuedouble > 1000) {
    const cJSON* reason = cJSON_GetObjectItemCaseSensitive(root, "reason");
    Serial.printf("[mqtt-time] source unavailable reason=%s\n",
                  cJSON_IsString(reason) ? reason->valuestring : "quality_unknown");
    nextTimeRequestAt = now + 60000UL;
    xSemaphoreGive(timeSyncMutex);
    cJSON_Delete(root);
    return;
  }
  // Clock/StatisticsStore is shared with the main loop and BLE request dispatch.
  // Serialize all related reads and the clock mutation with their common API lock.
  controlApiLock();
  if (!statisticsStoreTimezoneInitialized()) {
    controlApiUnlock();
    Serial.println("[mqtt-time] valid sample deferred until BLE initializes the statistics timezone");
    nextTimeRequestAt = now + 5000UL;
    xSemaphoreGive(timeSyncMutex);
    cJSON_Delete(root);
    return;
  }
  if (!statisticsStoreClockSyncSafe()) {
    controlApiUnlock();
    Serial.println("[mqtt-time] valid sample deferred until active statistics segment ends");
    nextTimeRequestAt = now + 30000UL;
    xSemaphoreGive(timeSyncMutex);
    cJSON_Delete(root);
    return;
  }
  const uint64_t estimatedUtcMs = static_cast<uint64_t>(utcMs->valuedouble) + roundTripMs / 2;
  const uint32_t epochSeconds = static_cast<uint32_t>(estimatedUtcMs / 1000ULL);
  const int16_t timezoneOffset = static_cast<int16_t>(
      statisticsStoreTimezoneOffsetSeconds() / 60);
  const bool clockSet = statisticsStoreSetClockFromSource(
      epochSeconds, timezoneOffset, StatisticsClockSource::kNas);
  controlApiUnlock();
  if (!clockSet) {
    Serial.println("[mqtt-time] sample rejected by clock conflict/safety policy");
    nextTimeRequestAt = now + 30000UL;
    xSemaphoreGive(timeSyncMutex);
    cJSON_Delete(root);
    return;
  }
  timeSyncCompleteThisSession = true;
  Serial.printf("[mqtt-time] synchronized source=nas accuracy=%dms rtt=%lu ms\n",
                accuracy->valueint, static_cast<unsigned long>(roundTripMs));
  xSemaphoreGive(timeSyncMutex);
  cJSON_Delete(root);
}

void updateQueryReply() {
  if (!queryReplyMutex || xSemaphoreTake(queryReplyMutex, 0) != pdTRUE) return;
  if (!pendingQueryReply) {
    xSemaphoreGive(queryReplyMutex);
    return;
  }
  const uint32_t now = millis();
  if (uint32_t(now - pendingQueryStartedAt) >= kQueryReplyTimeoutMs) {
    Serial.printf("[mqtt] query reply timed out id=%s chunk=%u/%u\n", pendingQueryId,
                  static_cast<unsigned>(pendingQueryChunkIndex + 1),
                  static_cast<unsigned>(pendingQueryChunkCount));
    resetPendingQueryReply();
    xSemaphoreGive(queryReplyMutex);
    return;
  }
  const int32_t acked = acknowledgedQueryChunk.exchange(-1, std::memory_order_acq_rel);
  if (pendingQueryAwaitingAck && acked == pendingQueryChunkIndex) {
    pendingQueryAwaitingAck = false;
    pendingQueryAckRetries = 0;
    pendingQueryPublishFailures = 0;
    ++pendingQueryChunkIndex;
    if (pendingQueryChunkIndex >= pendingQueryChunkCount) {
      resetPendingQueryReply();
      xSemaphoreGive(queryReplyMutex);
      return;
    }
  }
  if (pendingQueryAwaitingAck &&
      uint32_t(now - pendingQueryLastActionAt) >= kQueryAckTimeoutMs) {
    if (pendingQueryAckRetries >= 2) {
      Serial.printf("[mqtt] query ack missing id=%s chunk=%u\n", pendingQueryId,
                    static_cast<unsigned>(pendingQueryChunkIndex));
      resetPendingQueryReply();
      xSemaphoreGive(queryReplyMutex);
      return;
    }
    ++pendingQueryAckRetries;
    pendingQueryAwaitingAck = false;
  }
  const uint32_t requiredDelay = pendingQueryPublishFailures > 0
      ? kQueryPublishRetryDelayMs
      : kQueryChunkPacingMs;
  if (!pendingQueryAwaitingAck &&
      uint32_t(now - pendingQueryLastActionAt) >= requiredDelay) {
    const size_t begin = pendingQueryOffsets[pendingQueryChunkIndex];
    const size_t end = pendingQueryOffsets[pendingQueryChunkIndex + 1];
    String part = pendingQueryBody.substring(begin, end);
    // 切片分配失败时绝不能发送空片；保留原正文，沿用入队失败重试。
    const bool completePart = part.length() == end - begin;
    char queryId[37];
    strlcpy(queryId, pendingQueryId, sizeof(queryId));
    const uint16_t status = pendingQueryStatus;
    const uint16_t index = pendingQueryChunkIndex;
    const uint16_t count = pendingQueryChunkCount;
    // 先登记等待状态，再放锁发送。SDK 可能同步分发 ACK；不能一边持有
    // 查询锁一边等待 MQTT 客户端锁，否则回调拿不到查询锁会丢掉 ACK。
    pendingQueryAwaitingAck = true;
    pendingQueryLastActionAt = now;
    xSemaphoreGive(queryReplyMutex);
    const bool queued = completePart && publishQueryChunk(queryId, status, index, count, part);
    if (xSemaphoreTake(queryReplyMutex, pdMS_TO_TICKS(50)) != pdTRUE) return;
    // 发送期间最后一片 ACK 可能已清槽并接收了下一条查询。
    if (pendingQueryReply && strcmp(queryId, pendingQueryId) == 0 &&
        index == pendingQueryChunkIndex) {
      // 只有末片之前的所有片均已确认，才可将当前切片转作重试缓冲。
      // 先移走大正文，避免 String 移动赋值复用原来的大容量。
      if (completePart && begin > 0 && index + 1 == count) {
        { String released(std::move(pendingQueryBody)); }
        pendingQueryBody = std::move(part);
        pendingQueryOffsets[index] = 0;
        pendingQueryOffsets[index + 1] = end - begin;
      }
      if (queued) {
        pendingQueryPublishFailures = 0;
      } else {
        pendingQueryAwaitingAck = false;
        if (++pendingQueryPublishFailures >= kMaxQueryPublishFailures) {
          Serial.printf("[mqtt] query chunk enqueue failed id=%s chunk=%u\n", pendingQueryId,
                        static_cast<unsigned>(pendingQueryChunkIndex));
          resetPendingQueryReply();
        }
      }
    }
  }
  xSemaphoreGive(queryReplyMutex);
}

#if MIMIVENT_TRANSPORT_TARGET == MIMIVENT_TRANSPORT_REMOTE
// 仅在连接边界和查询响应生成时采样，不在每秒状态检查中增加串口负载。
void logRemotePhase(const char* phase) {
  constexpr uint32_t caps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
  Serial.printf("[mqtt-phase] %s utc=%lld up_ms=%llu free=%u largest=%u\n", phase,
                static_cast<long long>(time(nullptr)),
                static_cast<unsigned long long>(esp_timer_get_time() / 1000),
                static_cast<unsigned>(heap_caps_get_free_size(caps)),
                static_cast<unsigned>(heap_caps_get_largest_free_block(caps)));
}
#endif

void handleQuery(const char* payload, size_t length, bool retained) {
  cJSON* root = cJSON_ParseWithLength(payload, length);
  if (!root) return;
  const char *queryId = nullptr, *tokenId = nullptr, *token = nullptr, *path = nullptr;
  cJSON* schemaVersion = cJSON_GetObjectItemCaseSensitive(root, "schemaVersion");
  if (retained || !cJSON_IsNumber(schemaVersion) || schemaVersion->valueint != 1 ||
      !requiredString(root, "queryId", &queryId) || !validQueryId(queryId) ||
      !requiredString(root, "tokenId", &tokenId) || strlen(tokenId) != 32 ||
      !requiredString(root, "token", &token) ||
      !requiredString(root, "path", &path) || strlen(path) > 180) {
    cJSON_Delete(root);
    return;
  }
  const auto auth = wifiBindingAuthorize(token, millis());
  if (!auth.valid || auth.pending || strcmp(auth.tokenId, tokenId)) {
    publishQueryReply(queryId, 401, "{\"error\":\"BINDING_INVALID\"}");
    cJSON_Delete(root);
    return;
  }

  char replyId[37];
  memcpy(replyId, queryId, sizeof(replyId));
  ControlApiRequest request;
  request.method = "GET";
  {
    const String fullPath(path);
    cJSON_Delete(root);
    const int queryAt = fullPath.indexOf('?');
    request.path = queryAt < 0 ? fullPath : fullPath.substring(0, queryAt);
    if (request.path != "/api/status" && request.path != "/api/settings" &&
        request.path != "/api/stats" && request.path != "/api/stats/range" &&
        request.path != "/api/events") {
      publishQueryReply(replyId, 404, "{\"error\":\"QUERY_PATH_NOT_ALLOWED\"}");
      return;
    }
    if (queryAt >= 0) {
      request.mode = formValue(fullPath, "mode", queryAt + 1);
      request.eventStart = formValue(fullPath, "start", queryAt + 1);
      request.eventEnd = formValue(fullPath, "end", queryAt + 1);
      request.eventKind = formValue(fullPath, "kind", queryAt + 1);
      request.eventOffset = formValue(fullPath, "offset", queryAt + 1);
      request.eventBeforeId = formValue(fullPath, "beforeId", queryAt + 1);
      request.eventDataEpoch = formValue(fullPath, "dataEpoch", queryAt + 1);
      request.eventLimit = formValue(fullPath, "limit", queryAt + 1);
      request.rangeFrom = formValue(fullPath, "from", queryAt + 1);
      request.rangeTo = formValue(fullPath, "to", queryAt + 1);
      request.rangeTz = formValue(fullPath, "tzOffsetSeconds", queryAt + 1);
    }
  }
  ControlApiResponse response = controlApiDispatch(request);
#if MIMIVENT_TRANSPORT_TARGET == MIMIVENT_TRANSPORT_REMOTE
  logRemotePhase("query");
#endif
  publishQueryReply(replyId, response.statusCode, std::move(response.body));
}

bool freshnessProof(const char* data, size_t length, char (&hex)[65]) {
  uint8_t hash[32];
  const auto* info=mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
  if(!info){
    Serial.println("[mqtt] hmac: sha256 info unavailable");
    return false;
  }
  const int rc=mbedtls_md_hmac(info,freshnessKey,sizeof(freshnessKey),
      reinterpret_cast<const uint8_t*>(data),length,hash);
  if(rc!=0){
    // mbedtls_md_hmac 内部会 malloc md context，内存紧张时失败。
    Serial.printf("[mqtt] hmac failed rc=%d heap=%u largest=%u\n",rc,
                  static_cast<unsigned>(ESP.getFreeHeap()),
                  static_cast<unsigned>(heap_caps_get_largest_free_block(MALLOC_CAP_8BIT)));
    return false;
  }
  constexpr char digits[] = "0123456789abcdef";
  for (size_t i = 0; i < sizeof(hash); ++i) {
    hex[2*i] = digits[hash[i] >> 4];
    hex[2*i+1] = digits[hash[i] & 15];
  }
  hex[64] = '\0';
  return true;
}

// 仅从 MQTT 收包回调同步调用。解析后字符串由 cJSON 持有，可复用接收区。
void handleCommand(char* payload, size_t length, bool retained) {
  cJSON* root = cJSON_ParseWithLength(payload, length);
  if (!root) {
    publishAck("", 400, "{\"error\":\"INVALID_JSON\"}");
    return;
  }
  const char *requestId = nullptr, *path = nullptr, *body = nullptr, *token = nullptr;
  cJSON* version = cJSON_GetObjectItemCaseSensitive(root, "version");
  if (retained || !cJSON_IsNumber(version) || version->valueint != 2 ||
      !requiredString(root, "requestId", &requestId) || !validQueryId(requestId) ||
      !requiredString(root, "path", &path) ||
      !requiredString(root, "body", &body) ||
      !requiredString(root, "token", &token)) {
    publishAck(requestId ? requestId : "", 400, "{\"error\":\"INVALID_COMMAND\"}");
    cJSON_Delete(root);
    return;
  }
  const char *phase = nullptr, *challenge = nullptr;
  requiredString(root, "phase", &phase);
  const bool prepare = phase && !strcmp(phase, "prepare");
  uint32_t issued;
  if (prepare) {
    const auto auth = wifiBindingAuthorize(token, millis());
    if (!auth.valid || auth.pending) {
      publishAck(requestId, 401, R"({"error":"BINDING_INVALID"})");
      cJSON_Delete(root);
      return;
    }
    issued = millis();
  } else {
    const auto* stamp = cJSON_GetObjectItemCaseSensitive(root, "issuedAtMs");
    if (!phase || strcmp(phase, "execute") || !requiredString(root, "challenge", &challenge) ||
        !cJSON_IsNumber(stamp) || stamp->valuedouble < 0 || stamp->valuedouble > UINT32_MAX ||
        stamp->valuedouble != static_cast<uint32_t>(stamp->valuedouble)) {
      publishAck(requestId, 400, R"({"error":"FRESHNESS_REQUIRED"})");
      cJSON_Delete(root);
      return;
    }
    issued = static_cast<uint32_t>(stamp->valuedouble);
  }

  // 保持原签名输入逐字节不变。只按已知字段长度还原分隔符，不按内容查找换行。
  const int n = snprintf(payload, length + 1, "%s\n%s\n%s\n%s\n%lu",
                         requestId, token, path, body, static_cast<unsigned long>(issued));
  char proof[65];
  if (n <= 0 || static_cast<size_t>(n) > length || !freshnessProof(payload, n, proof)) {
    publishAck(requestId, 503, R"({"error":"RESOURCE_BUSY"})");
    cJSON_Delete(root);
    return;
  }
  const size_t tokenAt = strlen(requestId) + 1;
  const size_t pathAt = tokenAt + strlen(token) + 1;
  const size_t bodyAt = pathAt + strlen(path) + 1;
  payload[tokenAt-1] = payload[pathAt-1] = payload[bodyAt-1] = payload[bodyAt+strlen(body)] = '\0';
  const bool valid = prepare || !strcmp(proof, challenge);
  cJSON_Delete(root);
  // 下方仅使用接收区内的字段；执行、落盘、回执都不再持有请求树。
  if (prepare) {
    publishAck(payload, 200, nullptr, proof, issued);
    return;
  }
  if (!valid) {
    publishAck(payload, 409, R"({"error":"COMMAND_EXPIRED"})");
    return;
  }
  uint16_t status = 500;
  String response;
  if (!wifiControlServiceCommand(payload + tokenAt, payload, payload + pathAt, payload + bodyAt,
                                 issued, &status, &response)) {
    publishAck(payload, 503, R"({"error":"RESOURCE_BUSY"})");
    return;
  }
  publishAck(payload, status, response.c_str());
}

void eventHandler(void*, esp_event_base_t, int32_t eventId, void* eventData) {
  auto* event = static_cast<esp_mqtt_event_handle_t>(eventData);
  if (!event) return;
  if (eventId == MQTT_EVENT_CONNECTED) {
    Serial.println("[mqtt] CONNECTED");
    commandReady=false;
#if MIMIVENT_TRANSPORT_TARGET == MIMIVENT_TRANSPORT_REMOTE
    subscriptionStartedAt = millis();
#endif
    connected = true;
    queryReady=false;
    commandSubscribed=false;
    querySubscribed=false;
    queryAckSubscribed=false;
    timeReplySubscribed=false;
    if (timeSyncMutex && xSemaphoreTake(timeSyncMutex, pdMS_TO_TICKS(50)) == pdTRUE) {
      timeRequestInFlight=false;
      timeSyncCompleteThisSession=false;
      nextTimeRequestAt=millis()+1000UL;
      xSemaphoreGive(timeSyncMutex);
    }
    commandSubscription=esp_mqtt_client_subscribe(client, commandTopic, 1);
    querySubscription=esp_mqtt_client_subscribe(client, queryTopic, 1);
    queryAckSubscription=esp_mqtt_client_subscribe(client, queryAckTopic, 1);
    timeReplySubscription=esp_mqtt_client_subscribe(client, timeReplyTopic, 1);
    if(commandSubscription<0)++enqueueFailures;
    if(querySubscription<0)++enqueueFailures;
    if(queryAckSubscription<0)++enqueueFailures;
    if(timeReplySubscription<0)++enqueueFailures;
  } else if(eventId==MQTT_EVENT_PUBLISHED&&connected&&
            (commandSubscription<0||querySubscription<0||queryAckSubscription<0||timeReplySubscription<0)) {
    // 重连时队列可能仍满；旧消息获确认释放空间后，在 MQTT 任务内重试订阅。
    if(commandSubscription<0){
      commandSubscription=esp_mqtt_client_subscribe(client,commandTopic,1);
      if(commandSubscription<0)++enqueueFailures;
    }
    if(querySubscription<0) {
      querySubscription=esp_mqtt_client_subscribe(client,queryTopic,1);
      if(querySubscription<0)++enqueueFailures;
    }
    if(queryAckSubscription<0) {
      queryAckSubscription=esp_mqtt_client_subscribe(client,queryAckTopic,1);
      if(queryAckSubscription<0)++enqueueFailures;
    }
    if(timeReplySubscription<0) {
      timeReplySubscription=esp_mqtt_client_subscribe(client,timeReplyTopic,1);
      if(timeReplySubscription<0)++enqueueFailures;
    }
  } else if(eventId==MQTT_EVENT_SUBSCRIBED&&event->msg_id==commandSubscription) {
    if(event->data_len!=1||!event->data||static_cast<uint8_t>(event->data[0])!=1)return;
    commandSubscribed=true;
    if(!commandReady){commandReady=true;publishText(availabilityTopic,"online",1,true);}
    stateSnapshotRequested.store(true);
  } else if(eventId==MQTT_EVENT_SUBSCRIBED&&event->msg_id==querySubscription) {
    if(event->data_len!=1||!event->data||static_cast<uint8_t>(event->data[0])!=1)return;
    querySubscribed=true;
    queryReady=queryAckSubscribed;
  } else if(eventId==MQTT_EVENT_SUBSCRIBED&&event->msg_id==queryAckSubscription) {
    if(event->data_len!=1||!event->data||static_cast<uint8_t>(event->data[0])!=1)return;
    queryAckSubscribed=true;
    queryReady=querySubscribed;
  } else if(eventId==MQTT_EVENT_SUBSCRIBED&&event->msg_id==timeReplySubscription) {
    if(event->data_len!=1||!event->data||static_cast<uint8_t>(event->data[0])!=1)return;
    timeReplySubscribed=true;
  } else if (eventId == MQTT_EVENT_DISCONNECTED) {
    if (connected) Serial.println("[mqtt] DISCONNECTED");
    connected = false;
    configTrialConnected.store(false);
#if MIMIVENT_TRANSPORT_TARGET == MIMIVENT_TRANSPORT_REMOTE
    reconnectRequested.store(true, std::memory_order_release);
#endif
    commandReady=false;
    queryReady=false;
    timeReplySubscribed=false;
    if (timeSyncMutex && xSemaphoreTake(timeSyncMutex, pdMS_TO_TICKS(50)) == pdTRUE) {
      timeRequestInFlight=false;
      xSemaphoreGive(timeSyncMutex);
    }
    if (statePublishMutex && xSemaphoreTake(statePublishMutex, pdMS_TO_TICKS(50)) == pdTRUE) {
      statePublishGate.recordSuccess();
      { String released(std::move(pendingStatePayload)); }
      xSemaphoreGive(statePublishMutex);
    }
    if (queryReplyMutex && xSemaphoreTake(queryReplyMutex, pdMS_TO_TICKS(50)) == pdTRUE) {
      resetPendingQueryReply();
      xSemaphoreGive(queryReplyMutex);
    }
  } else if (eventId == MQTT_EVENT_ERROR) {
    if (event->error_handle) {
      Serial.printf("[mqtt] ERROR type=%d sockErrno=%d connectReturn=%d\n",
                    static_cast<int>(event->error_handle->error_type),
                    event->error_handle->esp_transport_sock_errno,
                    event->error_handle->connect_return_code);
#if MIMIVENT_TRANSPORT_TARGET == MIMIVENT_TRANSPORT_REMOTE
      // 传输错误也可能出现在已建连后的关闭阶段，不能仅凭此行判定握手失败。
      const bool hasTlsDetail = event->error_handle->connect_return_code != 0 ||
          event->error_handle->esp_tls_last_esp_err != 0;
      constexpr uint32_t heapCaps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
      if (hasTlsDetail) Serial.printf("[mqtt-tls] esp=0x%x stack=%d verify=0x%x free=%u largest=%u\n",
                    static_cast<unsigned>(event->error_handle->esp_tls_last_esp_err),
                    event->error_handle->esp_tls_stack_err,
                    static_cast<unsigned>(event->error_handle->esp_tls_cert_verify_flags),
                    static_cast<unsigned>(heap_caps_get_free_size(heapCaps)),
                    static_cast<unsigned>(heap_caps_get_largest_free_block(heapCaps)));
#endif
    } else {
      Serial.println("[mqtt] ERROR (no handle)");
    }
  } else if (eventId == MQTT_EVENT_DATA) {
    if (event->current_data_offset == 0) {
      incomingLength = 0;
      incomingExpected = static_cast<size_t>(event->total_data_len);
      incomingRetained = event->retain;
      if (event->topic && event->topic_len > 0 &&
          static_cast<size_t>(event->topic_len) < sizeof(incomingTopic)) {
        memcpy(incomingTopic, event->topic, event->topic_len);
        incomingTopic[event->topic_len] = '\0';
      } else incomingTopic[0] = '\0';
    }
    if (incomingExpected > kMaxMessage || event->data_len < 0 ||
        incomingLength + static_cast<size_t>(event->data_len) > kMaxMessage) {
      incomingLength = incomingExpected = 0;
      return;
    }
    memcpy(incomingPayload + incomingLength, event->data, event->data_len);
    incomingLength += static_cast<size_t>(event->data_len);
    if (incomingLength == incomingExpected &&
        (strcmp(incomingTopic, commandTopic) == 0 ||
         strcmp(incomingTopic, queryTopic) == 0 ||
         strcmp(incomingTopic, queryAckTopic) == 0 ||
         strcmp(incomingTopic, timeReplyTopic) == 0)) {
      incomingPayload[incomingLength] = '\0';
      if (strcmp(incomingTopic, commandTopic) == 0 && commandReady)
        handleCommand(incomingPayload, incomingLength, incomingRetained);
      else if (strcmp(incomingTopic, queryTopic) == 0 && queryReady)
        handleQuery(incomingPayload, incomingLength, incomingRetained);
      else if (strcmp(incomingTopic, queryAckTopic) == 0 && queryReady)
        handleQueryAck(incomingPayload, incomingLength, incomingRetained);
      else if (strcmp(incomingTopic, timeReplyTopic) == 0 && timeReplySubscribed)
        handleTimeReply(incomingPayload, incomingLength, incomingRetained);
      incomingLength = incomingExpected = 0;
    }
  }
  // 候选 Broker 必须同时具备控制、查询和时间同步订阅，才能替换旧配置。
  if (eventId == MQTT_EVENT_SUBSCRIBED && configTrialEligible.load() &&
      commandSubscribed && querySubscribed && queryAckSubscribed && timeReplySubscribed) {
    configTrialConnected.store(true);
  }
}

void destroyClient() {
  if (!client) return;
  if (connected) publishText(availabilityTopic, "offline", 1, true);
  // 持锁前停止旧任务，避免末次回调在清理之后重新写入旧会话数据。
  esp_mqtt_client_stop(client);
  esp_mqtt_client_destroy(client);
  client = nullptr;
  incomingLength = incomingExpected = 0;
#if MIMIVENT_TRANSPORT_TARGET == MIMIVENT_TRANSPORT_REMOTE
  // 此时没有新客户端，停止期间产生的断线请求只属于旧会话。
  reconnectRequested.store(false, std::memory_order_release);
#endif
  if (queryReplyMutex && xSemaphoreTake(queryReplyMutex, pdMS_TO_TICKS(50)) == pdTRUE) {
    resetPendingQueryReply();
    xSemaphoreGive(queryReplyMutex);
  }
  connected = false;
  commandReady=false;
  queryReady=false;
  timeReplySubscribed=false;
  if (timeSyncMutex && xSemaphoreTake(timeSyncMutex, pdMS_TO_TICKS(50)) == pdTRUE) {
    timeRequestInFlight=false;
    xSemaphoreGive(timeSyncMutex);
  }
  if (statePublishMutex && xSemaphoreTake(statePublishMutex, pdMS_TO_TICKS(50)) == pdTRUE) {
    statePublishGate.recordSuccess();
    { String released(std::move(pendingStatePayload)); }
    xSemaphoreGive(statePublishMutex);
  }
}

bool startClient() {
  if (!configured || WiFi.status() != WL_CONNECTED || !wifiDeviceIdentityReady() ||
      !mqttAuthGate.canConnect(wifiBindingReady(), wifiBindingHasServiceAuth(),
                               configTrial, millis())) {
    return false;
  }
  // P2：MQTT 主题、clientId 与 state.service 统一使用硬件派生 deviceId。
  // 旧 wifiDeviceId() 由 NVS 证书派生，擦除配置后会改变，导致 Gateway 关联断裂。
  const char* device = wifiBindingDeviceId();
#if MIMIVENT_TRANSPORT_TARGET == MIMIVENT_TRANSPORT_REMOTE
  if (!remoteClockReady()) return false;
  logRemotePhase("start");
  snprintf(brokerUri, sizeof(brokerUri), "mqtts://%s:%u", config.host,
           static_cast<unsigned>(config.port));
#else
  snprintf(brokerUri, sizeof(brokerUri), "mqtt://%s:%u", config.host,
           static_cast<unsigned>(config.port));
#endif
  snprintf(clientId, sizeof(clientId), "mimivent-%s", device);
  snprintf(commandTopic, sizeof(commandTopic), "mimivent/v1/%s/command", device);
  snprintf(queryTopic, sizeof(queryTopic), "mimivent/v1/%s/query", device);
  snprintf(stateTopic, sizeof(stateTopic), "mimivent/v1/%s/state", device);
  snprintf(availabilityTopic, sizeof(availabilityTopic), "mimivent/v1/%s/availability", device);
  snprintf(ackTopic, sizeof(ackTopic), "mimivent/v1/%s/ack", device);
  snprintf(queryReplyTopic, sizeof(queryReplyTopic), "mimivent/v1/%s/query-reply", device);
  snprintf(queryAckTopic, sizeof(queryAckTopic), "mimivent/v1/%s/query-ack", device);
  snprintf(timeRequestTopic, sizeof(timeRequestTopic), "mimivent/v1/%s/time-request", device);
  snprintf(timeReplyTopic, sizeof(timeReplyTopic), "mimivent/v1/%s/time-reply", device);
  esp_mqtt_client_config_t mqtt{};
  mqtt.broker.address.uri = brokerUri;
#if MIMIVENT_TRANSPORT_TARGET == MIMIVENT_TRANSPORT_REMOTE
  mqtt.broker.verification.certificate = kRemoteBrokerRootCa;
#endif
  mqtt.credentials.username = config.username;
  mqtt.credentials.authentication.password = config.password;
  mqtt.credentials.client_id = clientId;
  mqtt.session.keepalive = 30;
  mqtt.session.last_will.topic = availabilityTopic;
  mqtt.session.last_will.msg = "offline";
  mqtt.session.last_will.msg_len = 7;
  mqtt.session.last_will.qos = 1;
  mqtt.session.last_will.retain = 1;
  // 重连退避由主循环在掉线事件后做指数调度，客户端内部不再进行固定频率重拨。
#if MIMIVENT_TRANSPORT_TARGET == MIMIVENT_TRANSPORT_REMOTE
  mqtt.network.disable_auto_reconnect = true;
  // 当前 ESP-MQTT 的停止操作可能等待重连轮询结束，保持 SDK 等待短，
  // 实际重拨间隔由主循环的指数退避决定。
  mqtt.network.reconnect_timeout_ms = 2000;
#else
  mqtt.network.reconnect_timeout_ms = 5000;
#endif
  mqtt.outbox.limit = kOutboxLimitBytes;
  // 显式收窄收发缓冲：设备堆只剩约 12 KB 连续块，而 TLS 握手要 16–18 KB，
  // 默认各 1024 字节的缓冲会把 WiFi 直连推到握手失败。
  // 收发缓冲需覆盖单条上限，否则大状态要靠 SDK 分片，超时时更容易整条丢。
  mqtt.buffer.size = 1536;
  mqtt.buffer.out_size = 1536;
  client = esp_mqtt_client_init(&mqtt);
  if (!client) return false;
  if (esp_mqtt_client_register_event(client, MQTT_EVENT_ANY, eventHandler, nullptr) != ESP_OK ||
      esp_mqtt_client_start(client) != ESP_OK) {
    esp_mqtt_client_destroy(client);
    client = nullptr;
    return false;
  }
  return true;
}
}

void wifiMqttBegin() {
  // 每次启动生成一次即可；重连期间必须保留，否则 prepare 与 execute
  // 落在不同 MQTT 会话时会被误判为 challenge 过期。
  if (!freshnessKeyInitialized) {
    esp_fill_random(freshnessKey, sizeof(freshnessKey));
    freshnessKeyInitialized = true;
  }
  if (!queryReplyMutex) queryReplyMutex = xSemaphoreCreateMutex();
  if (!timeSyncMutex) timeSyncMutex = xSemaphoreCreateMutex();
  if (!statePublishMutex) statePublishMutex = xSemaphoreCreateMutex();
  configured = readConfig();
#if MIMIVENT_TRANSPORT_TARGET == MIMIVENT_TRANSPORT_REMOTE
  // 远程固件可能覆盖从 NAS 固件保留下来的 NVS。不能把 NAS 私网地址和明文端口
  // 当成远程 TLS Broker 去握手；先保留旧记录用于回退，但按未配置状态等待扫码。
  if (configured && !validRemoteHost(config.host)) {
    fallbackConfig = config;
    fallbackConfigured = false;
    configured = false;
    configState = "unconfigured";
    Serial.println("[mqtt] ignored incompatible stored NAS broker in remote firmware; awaiting remote setup");
  }
#endif
}

void wifiMqttSuspendForOta() {
  // OTA 控制消息在 bluetoothManagerUpdate 主循环处理；与 wifiMqttUpdate
  // 同一执行上下文调用，避免并发销毁 ESP-MQTT 客户端。
  if (client) destroyClient();
}

void wifiMqttOnServiceCleared() {
  mqttAuthGate.onServiceCleared();
  configTrial = false;
  configTrialEligible.store(false);
  configTrialConnected.store(false);
  if (client) destroyClient();
}

void wifiMqttUpdate() {
  // Broker 试连超时必须在 WiFi/绑定/OTA 的早退判断之前处理；否则离线期间
  // 试连状态不会收敛，直到网络恢复或设备重启才回退。
  if (configTrial) {
    if (configTrialConnected.exchange(false)) {
      if (!promoteStagedConfig()) rollbackStagedConfig();
    } else if (uint32_t(millis() - configTrialStartedAt) >= kConfigTrialTimeoutMs) {
      rollbackStagedConfig();
    }
  }
  const uint32_t gateNowMs = millis();
  const bool authPermitted = mqttAuthGate.canConnect(
      wifiBindingReady(), wifiBindingHasServiceAuth(), configTrial, gateNowMs);
  if (otaManagerIsActive() || WiFi.status() != WL_CONNECTED || !authPermitted) {
    // 这几个条件原本完全静默，串口看不出 MQTT 到底卡在哪一环。
    static uint32_t lastIdleLogMs = 0;
    const uint32_t nowMs = millis();
    if (uint32_t(nowMs - lastIdleLogMs) >= 5000) {
      lastIdleLogMs = nowMs;
      Serial.printf("[mqtt] idle ota=%d wifi=%d binding=%d auth=%d configured=%d\n",
                    otaManagerIsActive() ? 1 : 0,
                    WiFi.status() == WL_CONNECTED ? 1 : 0,
                    wifiBindingReady() ? 1 : 0, authPermitted ? 1 : 0,
                    configured ? 1 : 0);
    }
    if (client && (otaManagerIsActive() || WiFi.status() != WL_CONNECTED ||
                   !authPermitted)) destroyClient();
    if (WiFi.status() != WL_CONNECTED) {
#if MIMIVENT_TRANSPORT_TARGET == MIMIVENT_TRANSPORT_REMOTE
      nextClientStartAt = 0;
      // 退避也必须归零：否则 Wi-Fi 恢复后仍要等上一次涨到的 32–60 秒。
      reconnectDelayMs = 1000;
      sntpStartRequested = false;
      remoteTimeSynchronized = false;
#endif
    }
    return;
  }
  if (restartRequested) {
    restartRequested = false;
    destroyClient();
    configTrialEligible.store(configTrial);
#if MIMIVENT_TRANSPORT_TARGET == MIMIVENT_TRANSPORT_REMOTE
    reconnectRequested.store(false, std::memory_order_release);
    reconnectDelayMs = 1000;
    nextClientStartAt = 0;
#endif
  }
#if MIMIVENT_TRANSPORT_TARGET == MIMIVENT_TRANSPORT_REMOTE
  if (connected) {
    // 命令订阅未成功时不会发布心跳，可能永远等不到触发重试的发布确认。
    // 只在控制通道可用后复位退避；不能清除并发到达的断线通知。
    constexpr uint32_t kCommandSubscribeTimeoutMs = 15000;
    if (commandReady) {
      reconnectDelayMs = 1000;
      nextClientStartAt = 0;
    } else if (uint32_t(millis() - subscriptionStartedAt) >= kCommandSubscribeTimeoutMs &&
               connected && !commandReady) {
      Serial.println("[mqtt] command subscription timeout");
      reconnectRequested.store(true, std::memory_order_release);
    }
  }
  if (reconnectRequested.exchange(false, std::memory_order_acq_rel) && client) {
    destroyClient();
    logRemotePhase("released");
    nextClientStartAt = millis() + reconnectDelayMs;
    Serial.printf("[mqtt] reconnect backoff=%lu ms\n", static_cast<unsigned long>(reconnectDelayMs));
    reconnectDelayMs = reconnectDelayMs >= 30000 ? 60000 : reconnectDelayMs * 2;
  }
#endif
  if (!client && configured &&
#if MIMIVENT_TRANSPORT_TARGET == MIMIVENT_TRANSPORT_REMOTE
      (nextClientStartAt == 0 || static_cast<int32_t>(millis() - nextClientStartAt) >= 0)) {
#else
      true) {
#endif
    const bool started = startClient();
    Serial.printf("[mqtt] start attempt -> %d\n", started ? 1 : 0);
    if (started) {
#if MIMIVENT_TRANSPORT_TARGET == MIMIVENT_TRANSPORT_REMOTE
      nextClientStartAt = 0;
#endif
    } else {
#if MIMIVENT_TRANSPORT_TARGET == MIMIVENT_TRANSPORT_REMOTE
      // 时钟未就绪（SNTP 未完成）不是连接失败：保持 1 秒短退避，
      // 否则等待 SNTP 的这几秒会把退避推到 32–60 秒，恢复时间被成倍放大。
      const bool clockNotReady = !remoteClockReady();
      if (clockNotReady) reconnectDelayMs = 1000;
      nextClientStartAt = millis() + reconnectDelayMs;
      Serial.printf("[mqtt] start retry backoff=%lu ms clock=%d\n",
                    static_cast<unsigned long>(reconnectDelayMs), clockNotReady ? 0 : 1);
      if (!clockNotReady) reconnectDelayMs = reconnectDelayMs >= 30000 ? 60000 : reconnectDelayMs * 2;
#endif
    }
  } else if (!client && !configured) {
    static uint32_t lastUnconfiguredLogMs = 0;
    const uint32_t nowMs = millis();
    if (uint32_t(nowMs - lastUnconfiguredLogMs) >= 5000) {
      lastUnconfiguredLogMs = nowMs;
      Serial.println("[mqtt] broker not configured (wifi.mqtt.configure never applied)");
    }
  }
  if (!connected || !client) return;
  updateTimeSync();
  updateQueryReply();
  if (!commandReady) return;
  const uint32_t now = millis();
  if (!statePublishMutex) statePublishMutex = xSemaphoreCreateMutex();
  if (!statePublishMutex || xSemaphoreTake(statePublishMutex, 0) != pdTRUE) return;
  const bool snapshotRequested = stateSnapshotRequested.exchange(false);
  const bool heartbeatDue = uint32_t(now - lastPublishAt) >= kPublishIntervalMs;
  if (!statePublishGate.shouldEvaluate(now, snapshotRequested, heartbeatDue,
                                       kStateChangeCheckMs, 1000UL,
                                       lastStateCheckAt)) {
    // 处于入队失败 1 秒冷却期时保留主动快照请求，避免被静默吞掉。
    if (snapshotRequested) stateSnapshotRequested.store(true);
    xSemaphoreGive(statePublishMutex);
    return;
  }
  lastStateCheckAt = now;
  ControlApiRequest request;request.method = "GET";request.path = "/api/status";
  auto status = controlApiDispatch(request);
  if(status.statusCode!=200) {
    if (snapshotRequested) stateSnapshotRequested.store(true);
    xSemaphoreGive(statePublishMutex);
    return;
  }
  cJSON* root=cJSON_ParseWithLength(status.body.c_str(),status.body.length());
  // cJSON 已复制字段，后续鉴权与封装不再依赖原始状态文本。
  { String released(std::move(status.body)); }
  uint32_t fingerprint = 0;
  if(!root||!cJSON_IsObject(root)||!calculateStateFingerprint(root, &fingerprint)){
    if(root)cJSON_Delete(root);
    ++enqueueFailures;
    statePublishGate.recordRetryFailure(now, statePublishGate.hasPendingPayload());
    Serial.println("[mqtt] state fingerprint failed");
    xSemaphoreGive(statePublishMutex);
    return;
  }
  const bool changed = stateRevision.observe(fingerprint);
  // 入队失败冷却到期后，只要业务状态未变化就重发完全相同的缓存字节（含原 seq/uptime），
  // 不因 heartbeatDue 或 snapshotRequested 重新构造信封并推进序号。
  if (statePublishGate.canReuseCachedPayload(changed)) {
    cJSON_Delete(root);
    if (publishText(stateTopic, pendingStatePayload.c_str(), 1, true)) {
      statePublishGate.recordSuccess();
      { String released(std::move(pendingStatePayload)); }
      lastPublishAt = now;
    } else {
      statePublishGate.recordRetryFailure(now, true);
    }
    xSemaphoreGive(statePublishMutex);
    return;
  }
  if (!snapshotRequested && !heartbeatDue && !changed && !statePublishGate.cooldownActive()) {
    cJSON_Delete(root);
    xSemaphoreGive(statePublishMutex);
    return;
  }

  // 已排除原样重试，先释放旧信封，再分配鉴权字段和新载荷。
  { String released(std::move(pendingStatePayload)); }
  // Gateway 用绑定 token 的哈希签发/续期只读缓存授权；绝不把明文 token 放入状态。
  if (!wifiBindingAddAuthTokens(root)) {
    cJSON_Delete(root);
    ++enqueueFailures;
    statePublishGate.recordRetryFailure(now, false);
    Serial.println("[mqtt] state auth snapshot failed");
    xSemaphoreGive(statePublishMutex);
    return;
  }
  // 业务状态变化时 observe() 已递增 sequence_；若状态指纹未变（如心跳新采样），
  // 通过 advanceEnvelope() 递增序号，避免同一 bootId + seq 出现不同序列化载荷。
  const uint32_t envelopeSeq = changed
      ? (stateRevision.markEnvelopeStarted(), stateRevision.sequence())
      : stateRevision.advanceEnvelope();
  cJSON* envelope = cJSON_CreateObject();
  const char* deviceId = wifiBindingDeviceId();
  const char* bootId = statisticsStoreBootId();
  const uint64_t sampledUptimeMs = static_cast<uint64_t>(esp_timer_get_time()) / 1000ULL;
  const bool metadataReady = envelope && deviceId && deviceId[0] && bootId && bootId[0] &&
      cJSON_AddNumberToObject(envelope, "schemaVersion", 1) &&
      cJSON_AddStringToObject(envelope, "deviceId", deviceId) &&
      cJSON_AddStringToObject(envelope, "bootId", bootId) &&
      cJSON_AddNumberToObject(envelope, "seq", envelopeSeq) &&
      cJSON_AddNumberToObject(envelope, "sampledUptimeMs", static_cast<double>(sampledUptimeMs));
  if (!metadataReady) {
    if (envelope) cJSON_Delete(envelope);
    cJSON_Delete(root);
    ++enqueueFailures;
    statePublishGate.recordRetryFailure(now, false);
    Serial.println("[mqtt] state envelope allocation failed");
    xSemaphoreGive(statePublishMutex);
    return;
  }
  if (!cJSON_AddItemToObject(envelope, "state", root)) {
    cJSON_Delete(envelope);
    cJSON_Delete(root);
    ++enqueueFailures;
    statePublishGate.recordRetryFailure(now, false);
    Serial.println("[mqtt] state envelope allocation failed");
    xSemaphoreGive(statePublishMutex);
    return;
  }
  char* payload=cJSON_PrintUnformatted(envelope);
  // root 已移入 envelope；后续统一由 envelope 释放整棵 JSON 树。
  cJSON_Delete(envelope);
  if(payload){
    const size_t payloadLength = strlen(payload);
    if (payloadLength <= kMaxMessage) {
      if (publishText(stateTopic, payload, 1, true)) {
        statePublishGate.recordSuccess();
        lastPublishAt = now;
      } else {
        // 只有入队失败才需要缓存。复制失败时禁止用空载荷覆盖 retained 状态。
        pendingStatePayload = payload;
        statePublishGate.recordRetryFailure(now, pendingStatePayload.length() == payloadLength);
      }
    } else {
      statePublishGate.recordRetryFailure(now, false);
      ++enqueueFailures;
      Serial.printf("[mqtt] state message exceeds %u bytes\n", static_cast<unsigned>(kMaxMessage));
    }
    cJSON_free(payload);
  }else {
    statePublishGate.recordRetryFailure(now, false);
    ++enqueueFailures;
  }
  xSemaphoreGive(statePublishMutex);
}

bool wifiMqttConfigured() { return configured; }
bool wifiMqttConnected() { return commandReady; }

String wifiMqttHandleRequest(cJSON* root, const char* owner) {
  const char* op = nullptr;
  if (!requiredString(root, "op", &op)) return errorJson("INVALID_REQUEST");
  if (!strcmp(op, "wifi.mqtt.status")) {
    cJSON* result = cJSON_CreateObject();
    if (!result) return errorJson("OUT_OF_MEMORY");
    cJSON_AddBoolToObject(result, "configured", configured);
    cJSON_AddBoolToObject(result, "connected", commandReady);
    cJSON_AddBoolToObject(result, "serviceAuthRequired",
                          configured && !wifiBindingHasServiceAuth() &&
                              !mqttAuthGate.preAuthActive());
    cJSON_AddStringToObject(result, "transport", MIMIVENT_TRANSPORT_NAME);
    cJSON_AddStringToObject(result, "configurationState", configState);
    cJSON_AddNumberToObject(result,"outboxBytes",client?esp_mqtt_client_get_outbox_size(client):0);
    cJSON_AddNumberToObject(result,"queueRejected",queueRejected.load());
    cJSON_AddNumberToObject(result,"enqueueFailures",enqueueFailures.load());
    if (configured) {
      cJSON_AddStringToObject(result, "host", config.host);
      cJSON_AddNumberToObject(result, "port", config.port);
    }
    char* raw = cJSON_PrintUnformatted(result);
    String output = raw ? raw : "{\"error\":\"OUT_OF_MEMORY\"}";
    cJSON_free(raw);cJSON_Delete(result);return output;
  }
  if (!strcmp(op, "wifi.mqtt.clear")) {
    if (!wifiBindingOwnerAllowed(owner)) return errorJson("PERMISSION_DENIED");
    if (!preferences.begin(kNamespace, false)) return errorJson("STORAGE_UNAVAILABLE");
    const bool activeOk = !preferences.isKey(kConfigKey) || preferences.remove(kConfigKey);
    const bool candidateOk = !preferences.isKey(kCandidateConfigKey) || preferences.remove(kCandidateConfigKey);
    const bool ok = activeOk && candidateOk;
    preferences.end();
    if (!ok) return errorJson("STORAGE_UNAVAILABLE");
    mqttAuthGate.onServiceCleared();
    configured = false;configTrial = false;fallbackConfigured = false;
    configTrialEligible.store(false);configTrialConnected.store(false);
    config = {};fallbackConfig = {};configState = "unconfigured";restartRequested = true;
    return "{\"configured\":false}";
  }
  if (strcmp(op, "wifi.mqtt.configure") != 0) return errorJson("UNSUPPORTED_OPERATION");
  if (!wifiBindingOwnerAllowed(owner)) return errorJson("PERMISSION_DENIED");
  cJSON* payload = cJSON_GetObjectItemCaseSensitive(root, "payload");
  const char *host = nullptr, *username = nullptr, *password = nullptr;
  cJSON* port = cJSON_GetObjectItemCaseSensitive(payload, "port");
  if (!requiredString(payload, "host", &host) ||
      !requiredString(payload, "username", &username) ||
      !requiredString(payload, "password", &password) || !cJSON_IsNumber(port) ||
      port->valueint < 1 || port->valueint > 65535 ||
#if MIMIVENT_TRANSPORT_TARGET == MIMIVENT_TRANSPORT_REMOTE
      !validRemoteHost(host) ||
#else
      !validPrivateHost(host) ||
#endif
      !validText(username, 1, 32) || !validText(password, 8, 64)) {
    return errorJson("INVALID_BROKER_CONFIG");
  }
  BrokerConfig candidate{};candidate.port = static_cast<uint16_t>(port->valueint);
  strncpy(candidate.host, host, sizeof(candidate.host) - 1);
  strncpy(candidate.username, username, sizeof(candidate.username) - 1);
  strncpy(candidate.password, password, sizeof(candidate.password) - 1);
  if (!stageConfig(candidate)) return errorJson("STORAGE_UNAVAILABLE");
  return "{\"configured\":true,\"connected\":false}";
}
#endif
