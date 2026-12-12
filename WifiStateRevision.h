#pragma once

#include <stdint.h>

// 在单次启动内为业务状态分配 32 位序号；MQTT 心跳不推进序号。
class WifiStateRevision {
 public:
  explicit WifiStateRevision(uint32_t initialSequence = 0)
      : sequence_(initialSequence) {}

  bool observe(uint32_t fingerprint) {
    if (!initialized_) {
      initialized_ = true;
      fingerprint_ = fingerprint;
      return false;
    }
    if (fingerprint_ == fingerprint) return false;
    fingerprint_ = fingerprint;
    ++sequence_;
    return true;
  }

  // 生成新序列化信封（如心跳携带新 sampledUptimeMs）时推进序号，
  // 保证同一 bootId + seq 永不对应两份不同的信封字节。
  uint32_t advanceEnvelope() {
    if (!envelopeStarted_) {
      envelopeStarted_ = true;
      return sequence_;
    }
    ++sequence_;
    return sequence_;
  }

  void markEnvelopeStarted() { envelopeStarted_ = true; }

  uint32_t sequence() const { return sequence_; }

  // RFC 1982：半范围及更远的差值存在歧义，不视作更新。
  static bool isNewer(uint32_t incoming, uint32_t current) {
    const uint32_t distance = incoming - current;
    return distance != 0 && distance < 0x80000000u;
  }

 private:
  uint32_t sequence_;
  uint32_t fingerprint_ = 0;
  bool initialized_ = false;
  bool envelopeStarted_ = false;
};

// 对首次发送、心跳与入队失败重试执行统一 1 秒限速，
// 防止 heartbeatDue 在 enqueue 失败时绕过退避并频繁递增序号。
class WifiStatePublishGate {
 public:
  bool shouldEvaluate(uint32_t nowMs, bool snapshotRequested,
                      bool heartbeatDue, uint32_t stateCheckIntervalMs,
                      uint32_t retryCooldownMs,
                      uint32_t lastCheckAtMs) const {
    if (cooldownActive_) {
      return static_cast<uint32_t>(nowMs - lastAttemptAtMs_) >= retryCooldownMs;
    }
    if (snapshotRequested || heartbeatDue) return true;
    return static_cast<uint32_t>(nowMs - lastCheckAtMs) >= stateCheckIntervalMs;
  }

  bool canReuseCachedPayload(bool stateChanged) const {
    return hasPendingPayload_ && !stateChanged;
  }

  void recordRetryFailure(uint32_t nowMs, bool hasCachedPayload) {
    cooldownActive_ = true;
    hasPendingPayload_ = hasCachedPayload;
    lastAttemptAtMs_ = nowMs;
  }

  void recordSuccess() {
    cooldownActive_ = false;
    hasPendingPayload_ = false;
  }

  bool cooldownActive() const { return cooldownActive_; }
  bool hasPendingPayload() const { return hasPendingPayload_; }

 private:
  bool cooldownActive_ = false;
  bool hasPendingPayload_ = false;
  uint32_t lastAttemptAtMs_ = 0;
};

// 只有在设备存在有效服务授权/活跃候选，或处于显式配对配置窗口内时才允许运行 MQTT。
// wifi.service.clear 会立即清零预授权窗口，阻止无授权设备自动重连 Broker。
class WifiMqttAuthGate {
 public:
  static constexpr uint32_t kPreAuthWindowMs = 300000UL;

  void onBrokerConfigured(uint32_t nowMs) {
    preAuthActive_ = true;
    preAuthStartedAtMs_ = nowMs;
  }

  void onServiceCleared() {
    preAuthActive_ = false;
  }

  bool canConnect(bool bindingReady, bool hasServiceAuth, bool configTrial,
                  uint32_t nowMs) {
    if (!bindingReady) return false;
    if (hasServiceAuth) {
      preAuthActive_ = false;
      return true;
    }
    if (configTrial) return true;
    if (!preAuthActive_) return false;
    if (static_cast<uint32_t>(nowMs - preAuthStartedAtMs_) >= kPreAuthWindowMs) {
      preAuthActive_ = false;
      return false;
    }
    return true;
  }

  bool preAuthActive() const { return preAuthActive_; }

 private:
  bool preAuthActive_ = false;
  uint32_t preAuthStartedAtMs_ = 0;
};
