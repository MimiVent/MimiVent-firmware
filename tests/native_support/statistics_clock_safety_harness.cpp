#include <ctime>
#include <sys/time.h>
#include <cassert>
#include <cstdint>

inline time_t fakeNow = 0;
inline time_t testTime(time_t* out) { if (out) *out = fakeNow; return fakeNow; }
inline int testSetTime(const timeval* value, const void*) { fakeNow = value->tv_sec; return 0; }
#define time testTime
#define settimeofday testSetTime
#include "../../SettingsStore.h"
TimingSettings settingsStoreGet(TimingProfile) { return {30000, 30000, 120000, 60000, 300000}; }
#include "../../StatisticsStore.cpp"
#undef time
#undef settimeofday

int main() {
  Preferences preferences;
  preferences.begin("MimiVent", false);
  preferences.putBool("statsv3", true);
  statisticsStoreBegin();

  assert(!statisticsStoreTimezoneInitialized());
  assert(!statisticsStoreSetClockFromSource(1800000000UL, 480,
                                            StatisticsClockSource::kNas));
  assert(!statisticsStoreHasClock());
  assert(!statisticsStoreTimezoneInitialized());
  const String unsyncedStats = statisticsStoreBuildJson("today", false, 0);
  assert(unsyncedStats.indexOf("\"timeSyncSource\":\"none\"") >= 0);

  // 组合场景：延迟确认（10s 候选→确认）+ 期间插入非活动事件 + 首次校时 + 跨本地午夜，之后再持续 20s 结束。
  // 真实时间设想：候选起点于 23:59:50，确认于 00:00:00（10s），期间 00:00:05 插入手动排风，00:00:10 首次校时，00:00:20 结束（共 30s）。
  const uint32_t candidateStartMs = 5000;
  fakeMillis = candidateStartMs;
  statisticsStoreSetActivityOngoing(true);
  fakeMillis += 10000;  // 15000 ms 时确认，延迟确认 10s
  statisticsStoreRecordActivityAt(120, candidateStartMs);
  const uint32_t preSyncActivityId = activeActivityId;
  assert(preSyncActivityId != 0);
  assert(events[0].durationSeconds == 10);
  fakeMillis += 5000;   // 20000 ms 穿插阻塞与手动事件
  statisticsStoreRecordTimedPause(60000);
  statisticsStoreFanStarted(kManual, fakeMillis, 0);
  assert(activeActivityId == preSyncActivityId);
  assert(events[eventCount - 1].id != preSyncActivityId);
  fakeMillis += 5000;   // 25000 ms 时首次校时到 UTC+8 2026-10-30 00:00:10

  // BLE/授权初始化先固定手机时区；之后 NAS 只能校 UTC，不能改变偏移。
  assert(statisticsStoreSetClockFromSource(1793289610UL, 480,
                                           StatisticsClockSource::kPhone));
  assert(activeActivityId == preSyncActivityId);
  assert(ongoingActivityPresent);
  assert(eventCount == 3);
  assert(events[0].id == preSyncActivityId);
  assert(events[0].unixSeconds == 1793289590UL);  // 2026-10-29 23:59:50
  assert(events[0].durationSeconds == 10);
  assert(!eventIsUnsynced(events[0]));
  fakeNow += 10;
  fakeMillis += 10000;  // 35000 ms（候选起点后 30 秒 / 确认后 20 秒）结束
  statisticsStoreFinishActivity(fakeMillis);
  statisticsStoreFanStopped(15000);
  assert(!ongoingActivityPresent);
  assert(events[0].durationSeconds == 30);
  const size_t dayIdx29 = findDaily(20261029);
  assert(dayIdx29 < kDailyCapacity);
  assert(daily[dayIdx29].activitySpanSeconds == 30);
  assert(daily[dayIdx29].activitySpanBuckets[23] == 30);
  assert(daily[dayIdx29].activityCount == 1);
  const size_t dayIdx30 = findDaily(20261030);
  assert(dayIdx30 == kDailyCapacity || daily[dayIdx30].activitySpanSeconds == 0);
  fakeMillis += 120000;
  fakeNow += 120;
  assert(statisticsStoreTimezoneInitialized());
  assert(statisticsStoreTimezoneOffsetSeconds() == 480 * 60);
  const String phoneStats = statisticsStoreBuildJson("today", false, 0);
  assert(phoneStats.indexOf("\"timeSyncSource\":\"phone\"") >= 0);
  uint8_t rangeError = 0xFF;
  const uint32_t todayStart = localDayStartOfEpoch(static_cast<uint32_t>(fakeNow));
  const String phoneRange = statisticsStoreBuildRangeJson(
      todayStart, static_cast<uint32_t>(fakeNow + 1),
      statisticsStoreTimezoneOffsetSeconds(), &rangeError);
  assert(rangeError == 0);
  assert(phoneRange.indexOf("\"timeSyncSource\":\"phone\"") >= 0);
  assert(statisticsStoreSetClockFromSource(static_cast<uint32_t>(fakeNow + 1), -300,
                                           StatisticsClockSource::kNas));
  assert(statisticsStoreTimezoneOffsetSeconds() == 480 * 60);
  const String nasStats = statisticsStoreBuildJson("today", false, 0);
  assert(nasStats.indexOf("\"timeSyncSource\":\"nas\"") >= 0);
  const String nasRange = statisticsStoreBuildRangeJson(
      todayStart, static_cast<uint32_t>(fakeNow + 1),
      statisticsStoreTimezoneOffsetSeconds(), &rangeError);
  assert(rangeError == 0);
  assert(nasRange.indexOf("\"timeSyncSource\":\"nas\"") >= 0);
  assert(statisticsStoreClockSyncSafe());

  // 已有时钟时，排风仍运行不能跳变 UTC。
  statisticsStoreFanStarted(kAutomatic, fakeMillis, 180);
  assert(!statisticsStoreClockSyncSafe());
  assert(!statisticsStoreSetClockFromSource(static_cast<uint32_t>(fakeNow + 30), 480,
                                            StatisticsClockSource::kNas));
  statisticsStoreFanStopped(30000);
  assert(statisticsStoreClockSyncSafe());

  // 最近可信 NAS 样本优先：不同的手机时间不得覆盖。
  assert(!statisticsStoreSetClockFromSource(static_cast<uint32_t>(fakeNow + 30), 480,
                                            StatisticsClockSource::kPhone));

  // 运行 60 秒后允许手机作为备用源；后续回拨在事件上标记 bit2。
  fakeMillis += 60000;
  assert(statisticsStoreSetClockFromSource(static_cast<uint32_t>(fakeNow + 1), 480,
                                           StatisticsClockSource::kPhone));
  statisticsStoreRecordLockedOff();
  const uint32_t previous = static_cast<uint32_t>(fakeNow);
  assert(statisticsStoreSetClockFromSource(previous - 10, 480,
                                           StatisticsClockSource::kNas));
  statisticsStoreRecordAutoResume();
  assert((events[eventCount - 1].flags & kEventFlagClockWentBackwards) != 0);
  assert((persistentFlags & kHeaderFlagClockWentBackwards) != 0);

  // 活动期间即使墙上时钟发生回拨，也按 monotonic 合并并保留单调跨度。
  fakeNow = 1800000000;
  fakeMillis += 10000;
  statisticsStoreRecordActivity(120);
  const size_t activityCountBeforeExtension = eventCount;
  fakeMillis += 30000;
  fakeNow -= 300;
  statisticsStoreRecordActivity(120);
  assert(eventCount == activityCountBeforeExtension);
  assert(events[eventCount - 1].reserved == 2);
  assert(events[eventCount - 1].durationSeconds == 30);
  assert((events[eventCount - 1].flags & kEventFlagClockWentBackwards) != 0);
  assert(!statisticsStoreClockSyncSafe());

  // 长活动进行中：超过合并窗口（300 秒 > 120 秒）但仍持续感应在场，校时仍必须延后且不能清空 activeActivityId。
  statisticsStoreSetActivityOngoing(true);
  fakeMillis += 300000;
  assert(!statisticsStoreClockSyncSafe());
  assert(!statisticsStoreSetClockFromSource(static_cast<uint32_t>(fakeNow + 400), 480,
                                            StatisticsClockSource::kNas));
  assert(activeActivityId != 0);
  statisticsStoreFinishActivity(fakeMillis);
  assert(!statisticsStoreClockSyncSafe());
  fakeMillis += 120000;
  assert(statisticsStoreClockSyncSafe());

  // 长间隔期间发生 5 分钟时钟回拨（新 epoch 仍大于旧 epoch），必须通过单调时间补偿检出回拨。
  // 先把墙上时间对齐前面测试增加的 420s 单调增量，重采样基线。
  fakeNow += 420;
  statisticsStoreObserveClock();
  persistentFlags &= static_cast<uint16_t>(~kHeaderFlagClockWentBackwards);
  clockRollbackFlagPending = false;
  statisticsStoreRecordLockedOff();
  assert((events[eventCount - 1].flags & kEventFlagClockWentBackwards) == 0);
  fakeMillis += 3600000;
  fakeNow += 3300;  // 单调流逝 3600 秒，但墙上时间只前进 3300 秒（等效回拨 300 秒）
  statisticsStoreRecordAutoResume();
  assert((events[eventCount - 1].flags & kEventFlagClockWentBackwards) != 0);
  assert((persistentFlags & kHeaderFlagClockWentBackwards) != 0);

  // Remote SNTP/主循环采样通过 statisticsStoreObserveClock 也能立即捕获相对单调时钟的回拨。
  persistentFlags &= static_cast<uint16_t>(~kHeaderFlagClockWentBackwards);
  fakeMillis += 1000000;
  fakeNow += 880;  // 净回拨 120 秒
  statisticsStoreObserveClock();
  assert((persistentFlags & kHeaderFlagClockWentBackwards) != 0);
  statisticsStoreRecordLockedOff();
  assert((events[eventCount - 1].flags & kEventFlagClockWentBackwards) != 0);

  // 跨本地午夜小回拨（仅 4 秒，小于 5 秒通用容差），且无任何后续事件直接重启：必须检出并持久化回拨标志。
  fakeNow = 1793289598;  // UTC+8 2026-10-29 23:59:58
  statisticsStoreObserveClock();
  persistentFlags &= static_cast<uint16_t>(~kHeaderFlagClockWentBackwards);
  clockRollbackFlagPending = false;
  persist();
  fakeMillis += 5000;     // 单调期望时间 00:00:03（次日）
  fakeNow = 1793289599;   // 实际墙上时间 23:59:59（仍在前一日，回拨 4 秒）
  statisticsStoreObserveClock();
  assert((persistentFlags & kHeaderFlagClockWentBackwards) != 0);
  // 参数化覆盖跨本地午夜回拨（1～5 秒）与不同采样周期/亚秒相位：
  // 1) 无回拨时（即使伴随 10ms~5s 高低频轮询、任意亚秒相位与 +10ms 轻微抖动）绝不误报；
  // 2) 2～5 秒跨午夜回拨在所有轮询间隔与亚秒相位下必检出；
  // 3) 1 秒跨午夜回拨在亚秒锚点收紧（如 10/100/500ms 高频采样或跨过整秒边界后）必检出。
  const uint32_t pollIntervals[] = {10, 100, 500, 1000, 5000};
  const uint32_t subSecPhases[] = {0, 250, 500, 750, 900};
  const int32_t tzSec = 480 * 60;
  const uint64_t midnightWallMs = 1793289600ULL * 1000ULL;  // UTC+8 2026-10-30 00:00:00
  for (uint32_t dtMs : pollIntervals) {
    for (uint32_t phaseMs : subSecPhases) {
      // 基线控制：0 秒回拨，正常走过午夜 8 秒（含高频采样与跨日，无任何误报）
      {
        StatisticsClockMonitor m;
        const uint64_t startWallMs = midnightWallMs - 2000ULL + phaseMs;
        uint32_t t = 0;
        assert(!m.observe(static_cast<uint32_t>(startWallMs / 1000ULL), t, tzSec, true));
        for (uint32_t elapsed = dtMs; elapsed <= 8000; elapsed += dtMs) {
          const uint64_t wallMs = startWallMs + elapsed;
          assert(!m.observe(static_cast<uint32_t>(wallMs / 1000ULL), elapsed, tzSec, true));
        }
      }
      // 1～5 秒跨本地午夜回拨：确保每组参数下预期壁钟刚越过午夜，回拨后确实回落到前一日 23:59:xx
      for (uint32_t rollbackSec = 1; rollbackSec <= 5; ++rollbackSec) {
        StatisticsClockMonitor m;
        const uint64_t overshootMs = rollbackSec == 1 ? 200ULL : 500ULL;
        const uint64_t stepElapsedMs =
            dtMs >= 2000ULL ? dtMs : (((2000ULL + dtMs - 1) / dtMs) * dtMs);
        const uint64_t startWallMs = midnightWallMs + overshootMs + phaseMs - stepElapsedMs;
        assert(!m.observe(static_cast<uint32_t>(startWallMs / 1000ULL), 0, tzSec, true));
        const uint64_t horizon = stepElapsedMs + (dtMs <= 500 ? 1000ULL : dtMs);
        bool detected = false;
        for (uint32_t elapsed = dtMs; elapsed <= horizon; elapsed += dtMs) {
          const uint64_t rawWallMs = startWallMs + elapsed;
          // 等采样刚越过(或接近越过)午夜后施加 rollbackSec 秒回拨；若 phase+overshoot>=1000ms，则回拨后仍在当天不算跨午夜
          const bool crossesMidnight =
              (startWallMs + elapsed - static_cast<uint64_t>(rollbackSec) * 1000ULL) < midnightWallMs;
          const uint64_t wallMs = elapsed >= stepElapsedMs
              ? (rawWallMs - static_cast<uint64_t>(rollbackSec) * 1000ULL)
              : rawWallMs;
          (void)crossesMidnight;
          if (m.observe(static_cast<uint32_t>(wallMs / 1000ULL), elapsed, tzSec, true)) {
            detected = true;
            break;
          }
        }
        const bool wallReallyLandedYesterday =
            (startWallMs + stepElapsedMs - static_cast<uint64_t>(rollbackSec) * 1000ULL) < midnightWallMs;
        if (wallReallyLandedYesterday && (rollbackSec >= 2 || dtMs <= 500)) {
          assert(detected);
        }
      }
    }
  }

  // millis() 32 位回绕（约 49.7 天）测试：候选开始于回绕前、确认与合并发生于回绕后，延迟确认与合并跨度绝不能被置 0。
  {
    const uint32_t preWrapCandMs = 0xFFFFD8F0UL;  // UINT32_MAX + 1 - 10000
    fakeMillis = preWrapCandMs;
    fakeNow = 1793300000;
    statisticsStoreSetActivityOngoing(true);
    fakeNow += 15;
    fakeMillis = 5000;  // 跨越 UINT32_MAX 回绕后过去 15 秒才确认（10s before wrap + 5s after）
    statisticsStoreRecordActivityAt(120, preWrapCandMs);
    EventRecord* wrapActivity = findActiveActivityEvent();
    assert(wrapActivity != nullptr);
    assert(wrapActivity->durationSeconds == 15);
    assert(wrapActivity->unixSeconds == 1793300000UL);
    fakeNow += 10;
    fakeMillis = 15000;
    statisticsStoreFinishActivity(fakeMillis);
    assert(wrapActivity->durationSeconds == 25);

    // 再次跨越回绕前后合并触发：previousActivityAtMs 在回绕前，下一次候选在回绕后（间隔 20s <= 120s）
    lastActivityAtMs = 0xFFFFEB70UL;  // wrap 前 ~5.26s
    const uint32_t secondCandAfterWrapMs = 15000UL;
    fakeNow += 15;
    fakeMillis = 25000UL;  // 确认耗时 10s
    statisticsStoreRecordActivityAt(120, secondCandAfterWrapMs);
    assert(wrapActivity->reserved == 2);
    assert(wrapActivity->durationSeconds >= 35);
    statisticsStoreFinishActivity(fakeMillis);
    statisticsStoreSetActivityOngoing(false);
  }

  // 模拟无后续事件直接断电重启，重启加载必须保留持久化回拨标志
  persistentFlags = 0;
  clockRollbackFlagPending = false;
  statisticsStoreBegin();
  assert((persistentFlags & kHeaderFlagClockWentBackwards) != 0);
  return 0;
}
