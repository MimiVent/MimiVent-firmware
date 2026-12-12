// PIR 优先停风的自动状态机，以及限时手动控制。
#include "FanController.h"

#include "AppConfig.h"
#include "StatisticsStore.h"

namespace {

ControlMode controlMode = ControlMode::AUTO;
AutoPhase autoPhase = AutoPhase::ARMED;
TimingProfile activeProfile = TimingProfile::PRODUCTION;
bool fanOn = false;
bool presenceDetected = false;
bool qualifiedPresenceDetected = false;
bool pirCandidateLevel = false;
unsigned long pirCandidateSinceMs = 0;
bool bootInitialHighPending = false;
unsigned long bootInitialHighSinceMs = 0;
bool activityCandidateActive = false;
unsigned long activityCandidateStartedMs = 0;
unsigned long activityHighStartedMs = 0;
unsigned long activityCandidateMinDurationMs = 10000UL;
uint8_t activityCandidateMinTriggers = 2;
uint8_t activityCandidateTriggers = 0;
constexpr unsigned long kPirDebounceMs = 100UL;
constexpr unsigned long kActivityTriggerWindowMs = 30000UL;
unsigned long lastPirPollMs = 0;
unsigned long phaseStartedMs = 0;
unsigned long phaseDurationMs = 0;
unsigned long clearCandidatePausedAtMs = 0;
bool clearCandidatePaused = false;
unsigned long fanStartedMs = 0;
unsigned long overrideStartedMs = 0;
unsigned long overrideDurationMs = 0;

uint8_t relayOnLevel() { return AppConfig::kRelayActiveLow ? LOW : HIGH; }

uint8_t relayOffLevel() { return AppConfig::kRelayActiveLow ? HIGH : LOW; }

void setFan(bool turnOn, unsigned long nowMs,
            StatisticsEndReason stopReason = StatisticsEndReason::COMPLETED) {
  if (fanOn == turnOn) return;
  if (turnOn) {
    uint8_t kind = 3;  // 临时排风
    if (controlMode == ControlMode::AUTO && autoPhase == AutoPhase::EXHAUSTING) kind = 2;
    else if (controlMode == ControlMode::FORCE_TEST) kind = 4;
    statisticsStoreFanStarted(kind, nowMs,
        kind == 2 ? static_cast<uint16_t>(phaseDurationMs / 1000UL) : 0);
  } else {
    statisticsStoreFanStopped(nowMs - fanStartedMs, stopReason);
  }
  fanOn = turnOn;
  fanStartedMs = fanOn ? nowMs : 0;
  digitalWrite(AppConfig::kRelayPin, fanOn ? relayOnLevel() : relayOffLevel());
  Serial.printf("[%lu ms] Fan: %s\n", nowMs, fanOn ? "ON" : "OFF");
}

void resetActivityCandidate() {
  activityCandidateActive = false;
  activityCandidateStartedMs = 0;
  activityHighStartedMs = 0;
  activityCandidateTriggers = 0;
}

void enterOccupied(unsigned long nowMs, const char* reason);

void qualifyActivity(unsigned long nowMs, const char* reason) {
  if (qualifiedPresenceDetected) return;
  const uint8_t triggerCount = activityCandidateTriggers;
  const uint32_t occurredAtMs = activityCandidateActive
      ? activityCandidateStartedMs
      : nowMs;
  const unsigned long highDurationMs = presenceDetected
      ? nowMs - activityHighStartedMs
      : 0;
  qualifiedPresenceDetected = true;
  resetActivityCandidate();

  const TimingSettings settings = settingsStoreGet(activeProfile);
  statisticsStoreSetActivityOngoing(true);
  statisticsStoreRecordActivityAt(
      static_cast<uint16_t>(settings.autoExhaustMs / 1000UL), occurredAtMs);
  Serial.printf("[%lu ms] Activity confirmed by %s; high=%lu ms triggers=%u\n",
                nowMs, reason, highDurationMs, triggerCount);

  // 启动冷静期内可以确认活动，但不推进自动风机状态。
  if (controlMode == ControlMode::AUTO && autoPhase == AutoPhase::STARTUP_COOLDOWN) return;
  if (controlMode == ControlMode::TIMED_ON) {
    controlMode = ControlMode::AUTO;
    overrideDurationMs = 0;
    enterOccupied(nowMs, "confirmed activity interrupted manual exhaust");
  } else if (controlMode == ControlMode::AUTO) {
    enterOccupied(nowMs, "confirmed activity");
  } else if (controlMode == ControlMode::TIMED_OFF) {
    autoPhase = AutoPhase::OCCUPIED;
    phaseStartedMs = nowMs;
  }
  // FORCE_TEST 期间仍记录确认活动，但不改变测试状态。
}

void beginActivityCandidate(unsigned long nowMs) {
  const TimingSettings settings = settingsStoreGet(activeProfile);
  activityCandidateActive = true;
  activityCandidateStartedMs = nowMs;
  activityHighStartedMs = nowMs;
  activityCandidateMinDurationMs = settings.activityMinDurationMs;
  activityCandidateMinTriggers = settings.activityMinTriggers;
  activityCandidateTriggers = 0;
}

void enterOccupied(unsigned long nowMs, const char* reason) {
  autoPhase = AutoPhase::OCCUPIED;
  phaseStartedMs = nowMs;
  phaseDurationMs = 0;
  setFan(false, nowMs, StatisticsEndReason::PIR_INTERRUPTED);
  Serial.printf("[%lu ms] Activity: %s; fan stopped, waiting for PIR LOW\n", nowMs,
                reason);
}

void enterClearConfirm(unsigned long nowMs, unsigned long leaveConfirmMs) {
  autoPhase = AutoPhase::CLEAR_CONFIRM;
  phaseStartedMs = nowMs;
  phaseDurationMs = leaveConfirmMs;
  clearCandidatePaused = false;
  setFan(false, nowMs);
  Serial.printf("[%lu ms] PIR clear; leave confirmation started for %lu ms\n", nowMs,
                leaveConfirmMs);
}

void returnToAutoAfterExhaust(unsigned long nowMs) {
  overrideDurationMs = 0;
  controlMode = ControlMode::AUTO;
  if (qualifiedPresenceDetected) {
    autoPhase = AutoPhase::OCCUPIED;
    phaseStartedMs = nowMs;
  } else {
    // 临时排风已完成本次换气，不再紧接着启动自动排风。
    autoPhase = AutoPhase::ARMED;
    phaseStartedMs = nowMs;
  }
  Serial.println("Timed exhaust complete; returned to automatic sensing");
}

void returnToAutoAfterPause(unsigned long nowMs) {
  overrideDurationMs = 0;
  controlMode = ControlMode::AUTO;
  if (qualifiedPresenceDetected) {
    autoPhase = AutoPhase::OCCUPIED;
    phaseStartedMs = nowMs;
  } else {
    const TimingSettings settings = settingsStoreGet(activeProfile);
    enterClearConfirm(nowMs, settings.leaveConfirmMs);
  }
  Serial.println("Timed pause complete; automatic sensing resumed");
}

// 强制操作优先于启动保护；结束冷静期并建立合理的自动感应起点。
void skipStartupCooldown(unsigned long nowMs) {
  if (autoPhase != AutoPhase::STARTUP_COOLDOWN) return;
  autoPhase = qualifiedPresenceDetected ? AutoPhase::OCCUPIED : AutoPhase::ARMED;
  phaseStartedMs = nowMs;
  phaseDurationMs = 0;
}

void updatePresence(unsigned long nowMs) {
  if (nowMs - lastPirPollMs < AppConfig::kPirPollIntervalMs) return;
  lastPirPollMs = nowMs;
  const bool sampledLevel = digitalRead(AppConfig::kPirPin) == HIGH;
  if (sampledLevel != presenceDetected) {
    if (!sampledLevel) bootInitialHighPending = false;
    if (sampledLevel != pirCandidateLevel) {
      pirCandidateLevel = sampledLevel;
      pirCandidateSinceMs = nowMs;
    } else if (nowMs - pirCandidateSinceMs >= kPirDebounceMs) {
      presenceDetected = sampledLevel;
      Serial.printf("[%lu ms] PIR: %s (debounced)\n", nowMs,
                    presenceDetected ? "HIGH" : "LOW");
      if (presenceDetected) {
        if (!qualifiedPresenceDetected) {
          if (!activityCandidateActive ||
              nowMs - activityCandidateStartedMs >= kActivityTriggerWindowMs) {
            beginActivityCandidate(nowMs);
          } else {
            activityHighStartedMs = nowMs;
          }
          if (activityCandidateTriggers < UINT8_MAX) ++activityCandidateTriggers;
          if (activityCandidateTriggers >= activityCandidateMinTriggers) {
            qualifyActivity(nowMs, "trigger count");
          }
        }
      } else if (qualifiedPresenceDetected) {
        statisticsStoreFinishActivity(nowMs);
        qualifiedPresenceDetected = false;
        resetActivityCandidate();
        if (controlMode == ControlMode::AUTO && autoPhase == AutoPhase::OCCUPIED) {
          const TimingSettings settings = settingsStoreGet(activeProfile);
          enterClearConfirm(nowMs, settings.leaveConfirmMs);
        }
      }
    }
  } else {
    pirCandidateLevel = sampledLevel;
    pirCandidateSinceMs = nowMs;
    // 上电初始即 HIGH 时没有上升沿，须持续稳定达到消抖阈值后才计入首次有效触发。
    if (bootInitialHighPending && presenceDetected && sampledLevel &&
        nowMs - bootInitialHighSinceMs >= kPirDebounceMs) {
      bootInitialHighPending = false;
      if (!qualifiedPresenceDetected) {
        if (!activityCandidateActive) beginActivityCandidate(nowMs);
        if (activityCandidateTriggers < UINT8_MAX) ++activityCandidateTriggers;
        if (activityCandidateTriggers >= activityCandidateMinTriggers) {
          qualifyActivity(nowMs, "initial PIR HIGH stabilized");
        }
      }
    }
  }

  if (!qualifiedPresenceDetected && activityCandidateActive) {
    if (activityCandidateTriggers >= activityCandidateMinTriggers) {
      qualifyActivity(nowMs, "trigger count");
    } else if (presenceDetected &&
        nowMs - activityHighStartedMs >= activityCandidateMinDurationMs) {
      qualifyActivity(nowMs, "continuous PIR HIGH");
    } else if (!presenceDetected &&
               nowMs - activityCandidateStartedMs >= kActivityTriggerWindowMs) {
      resetActivityCandidate();
    }
  }
}

void updateAutomatic(unsigned long nowMs) {
  const TimingSettings settings = settingsStoreGet(activeProfile);

  switch (autoPhase) {
    case AutoPhase::STARTUP_COOLDOWN:
      break;

    case AutoPhase::ARMED:
      setFan(false, nowMs);
      break;

    case AutoPhase::OCCUPIED:
      setFan(false, nowMs);
      if (!qualifiedPresenceDetected) enterClearConfirm(nowMs, settings.leaveConfirmMs);
      break;

    case AutoPhase::CLEAR_CONFIRM:
      setFan(false, nowMs);
      if (qualifiedPresenceDetected) {
        enterOccupied(nowMs, "confirmed activity during leave confirmation");
      } else if (activityCandidateActive) {
        // 候选活动未判定前暂停倒计时，保留已经经过的时间。
        if (!clearCandidatePaused) {
          clearCandidatePaused = true;
          clearCandidatePausedAtMs = nowMs;
        }
      } else {
        if (clearCandidatePaused) {
          phaseStartedMs += nowMs - clearCandidatePausedAtMs;
          clearCandidatePaused = false;
        }
        if (nowMs - phaseStartedMs < phaseDurationMs) break;
        autoPhase = AutoPhase::EXHAUSTING;
        phaseStartedMs = nowMs;
        phaseDurationMs = settings.autoExhaustMs;
        setFan(true, nowMs);
        Serial.printf("[%lu ms] Automatic exhaust started for %lu ms\n", nowMs,
                      phaseDurationMs);
      }
      break;

    case AutoPhase::EXHAUSTING:
      if (qualifiedPresenceDetected) {
        enterOccupied(nowMs, "confirmed activity during automatic exhaust");
      } else if (nowMs - phaseStartedMs >= phaseDurationMs) {
        setFan(false, nowMs);
        autoPhase = AutoPhase::ARMED;
        phaseStartedMs = nowMs;
        phaseDurationMs = 0;
        Serial.println("Automatic exhaust complete; waiting for next activity");
      }
      break;
  }
}

}  // namespace

void fanControllerBegin() {
  // 先设继电器关闭电平，再切换为输出，避免上电瞬间误吸合。
  digitalWrite(AppConfig::kRelayPin, relayOffLevel());
  pinMode(AppConfig::kRelayPin, OUTPUT);
  digitalWrite(AppConfig::kRelayPin, relayOffLevel());
  pinMode(AppConfig::kPirPin, INPUT);

  controlMode = ControlMode::AUTO;
  // 每次重启默认使用正式配置；DEV 仅由网页在运行期间显式切换。
  activeProfile = TimingProfile::PRODUCTION;
  fanOn = false;
  lastPirPollMs = millis() - AppConfig::kPirPollIntervalMs;
  presenceDetected = digitalRead(AppConfig::kPirPin) == HIGH;
  pirCandidateLevel = presenceDetected;
  pirCandidateSinceMs = millis();
  bootInitialHighPending = presenceDetected;
  bootInitialHighSinceMs = millis();
  qualifiedPresenceDetected = false;
  statisticsStoreSetActivityOngoing(false);
  resetActivityCandidate();
  if (presenceDetected) {
    beginActivityCandidate(millis());
  }
  phaseStartedMs = millis();
  phaseDurationMs = settingsStoreGet(activeProfile).startupCooldownMs;
  overrideStartedMs = 0;
  overrideDurationMs = 0;
  autoPhase = AutoPhase::STARTUP_COOLDOWN;

  Serial.printf("Fan controller ready; active profile: %s; startup cooldown: %lu ms\n",
                settingsStoreProfileName(activeProfile), phaseDurationMs);
}

void fanControllerUpdate(unsigned long nowMs) {
  updatePresence(nowMs);

  if (autoPhase == AutoPhase::STARTUP_COOLDOWN) {
    setFan(false, nowMs);
    if (nowMs - phaseStartedMs >= phaseDurationMs) {
      autoPhase = qualifiedPresenceDetected ? AutoPhase::OCCUPIED : AutoPhase::ARMED;
      phaseStartedMs = nowMs;
      phaseDurationMs = 0;
      Serial.println("Startup cooldown complete; automatic sensing enabled");
    }
    return;
  }

  if (controlMode == ControlMode::TIMED_ON || controlMode == ControlMode::TIMED_OFF ||
      controlMode == ControlMode::FORCE_TEST) {
    if (nowMs - overrideStartedMs >= overrideDurationMs) {
      if (controlMode == ControlMode::TIMED_OFF) {
        returnToAutoAfterPause(nowMs);
      } else {
        returnToAutoAfterExhaust(nowMs);
      }
    } else {
      setFan(controlMode == ControlMode::TIMED_ON || controlMode == ControlMode::FORCE_TEST,
             nowMs);
      return;
    }
  }

  if (controlMode == ControlMode::AUTO) updateAutomatic(nowMs);
  else setFan(false, nowMs);
}

FanControllerStatus fanControllerGetStatus(unsigned long nowMs) {
  FanControllerStatus status{};
  status.fanOn = fanOn;
  status.presenceDetected = presenceDetected;
  status.mode = controlMode;
  status.autoPhase = autoPhase;
  status.activeProfile = activeProfile;
  status.fanRunMs = fanOn ? nowMs - fanStartedMs : 0;
  status.overrideDurationMs = overrideDurationMs;
  status.phaseDurationMs = phaseDurationMs;

  if (autoPhase == AutoPhase::STARTUP_COOLDOWN) {
    const unsigned long elapsed = nowMs - phaseStartedMs;
    status.remainingMs = elapsed >= phaseDurationMs ? 0 : phaseDurationMs - elapsed;
  } else if (controlMode == ControlMode::TIMED_ON || controlMode == ControlMode::TIMED_OFF ||
      controlMode == ControlMode::FORCE_TEST) {
    const unsigned long elapsed = nowMs - overrideStartedMs;
    status.remainingMs = elapsed >= overrideDurationMs ? 0 : overrideDurationMs - elapsed;
  } else if (controlMode == ControlMode::AUTO &&
             (autoPhase == AutoPhase::CLEAR_CONFIRM || autoPhase == AutoPhase::EXHAUSTING)) {
    const unsigned long elapsed = nowMs - phaseStartedMs;
    status.remainingMs = elapsed >= phaseDurationMs ? 0 : phaseDurationMs - elapsed;
  }

  return status;
}

void fanControllerSetProfile(TimingProfile profile) {
  if (activeProfile == profile) return;
  activeProfile = profile;
  resetActivityCandidate();
  if (autoPhase == AutoPhase::STARTUP_COOLDOWN) {
    phaseStartedMs = millis();
    phaseDurationMs = settingsStoreGet(activeProfile).startupCooldownMs;
  } else if (controlMode == ControlMode::AUTO) {
    autoPhase = qualifiedPresenceDetected ? AutoPhase::OCCUPIED : AutoPhase::ARMED;
    phaseStartedMs = millis();
    phaseDurationMs = 0;
    setFan(false, phaseStartedMs);
  }
  Serial.printf("Active timing profile: %s\n", settingsStoreProfileName(activeProfile));
}

bool fanControllerStartTimedExhaust(unsigned long durationMs, unsigned long nowMs) {
  // 未达活动确认门槛的 PIR 脉冲不阻止手动排风。
  if (qualifiedPresenceDetected) {
    controlMode = ControlMode::AUTO;
    overrideDurationMs = 0;
    enterOccupied(nowMs, "manual exhaust refused during confirmed activity");
    return false;
  }
  controlMode = ControlMode::TIMED_ON;
  overrideStartedMs = nowMs;
  overrideDurationMs = durationMs;
  setFan(true, nowMs);
  Serial.printf("Timed exhaust started for %lu ms\n", durationMs);
  return true;
}

void fanControllerStartTimedPause(unsigned long durationMs, unsigned long nowMs) {
  controlMode = ControlMode::TIMED_OFF;
  overrideStartedMs = nowMs;
  overrideDurationMs = durationMs;
  setFan(false, nowMs, StatisticsEndReason::CANCELLED);
  statisticsStoreRecordTimedPause(durationMs);
  Serial.printf("Timed pause started for %lu ms\n", durationMs);
}

void fanControllerStartForceTest(unsigned long durationMs, unsigned long nowMs) {
  skipStartupCooldown(nowMs);
  controlMode = ControlMode::FORCE_TEST;
  overrideStartedMs = nowMs;
  overrideDurationMs = durationMs;
  setFan(false, nowMs, StatisticsEndReason::REPLACED);
  setFan(true, nowMs);
  Serial.printf("Force fan test started for %lu ms (PIR ignored)\n", durationMs);
}

void fanControllerSetAuto(unsigned long nowMs, FanControlSource source) {
  if (source == FanControlSource::USER &&
      (controlMode == ControlMode::LOCKED_OFF || controlMode == ControlMode::TIMED_OFF)) {
    statisticsStoreRecordAutoResume();
  }
  controlMode = ControlMode::AUTO;
  overrideDurationMs = 0;
  setFan(false, nowMs, StatisticsEndReason::CANCELLED);
  if (autoPhase == AutoPhase::STARTUP_COOLDOWN) {
    Serial.println("Control mode: automatic sensing (startup cooldown continues)");
    return;
  }
  autoPhase = qualifiedPresenceDetected ? AutoPhase::OCCUPIED : AutoPhase::ARMED;
  phaseStartedMs = nowMs;
  phaseDurationMs = 0;
  Serial.println("Control mode: automatic sensing");
}

void fanControllerSetLockedOff(unsigned long nowMs, FanControlSource source) {
  skipStartupCooldown(nowMs);
  controlMode = ControlMode::LOCKED_OFF;
  overrideDurationMs = 0;
  setFan(false, nowMs, StatisticsEndReason::CANCELLED);
  if (source == FanControlSource::USER) statisticsStoreRecordLockedOff();
  Serial.println("Control mode: locked off");
}

bool fanControllerHasInterruptibleTask() {
  if (controlMode == ControlMode::TIMED_ON || controlMode == ControlMode::TIMED_OFF ||
      controlMode == ControlMode::FORCE_TEST) {
    return true;
  }
  return controlMode == ControlMode::AUTO &&
         (autoPhase == AutoPhase::CLEAR_CONFIRM || autoPhase == AutoPhase::EXHAUSTING);
}

bool fanControllerIsStartupCoolingDown() {
  return autoPhase == AutoPhase::STARTUP_COOLDOWN;
}

bool fanControllerIsFanOn() { return fanOn; }

const char* fanControllerModeName() {
  switch (controlMode) {
    case ControlMode::TIMED_ON:
      return "timed_on";
    case ControlMode::TIMED_OFF:
      return "timed_off";
    case ControlMode::FORCE_TEST:
      return "force_test";
    case ControlMode::LOCKED_OFF:
      return "lock_off";
    default:
      return "auto";
  }
}

const char* fanControllerPhaseName() {
  switch (autoPhase) {
    case AutoPhase::STARTUP_COOLDOWN:
      return "startup_cooldown";
    case AutoPhase::OCCUPIED:
      return "occupied";
    case AutoPhase::CLEAR_CONFIRM:
      return "clear_confirm";
    case AutoPhase::EXHAUSTING:
      return "exhausting";
    default:
      return "armed";
  }
}
