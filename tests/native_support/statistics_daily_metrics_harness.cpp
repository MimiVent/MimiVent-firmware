// 每日活动/入厕指标写入验证：跨午夜切分、段数归属、覆盖位。
#include <ctime>
#include <sys/time.h>
#include <cassert>
#include <cstring>
#include "Arduino.h"
inline time_t fakeNow = 1793287800;  // UTC+8 2026-10-29 23:30
inline time_t testTime(time_t* out) { if (out) *out = fakeNow; return fakeNow; }
inline int testSetTime(const timeval* value, const void*) { fakeNow = value->tv_sec; return 0; }
#define time testTime
#define settimeofday testSetTime
#include "../../SettingsStore.h"
TimingSettings settingsStoreGet(TimingProfile) { return {30000, 30000, 120000, 60000, 300000}; }
#include "../../StatisticsStore.cpp"
#undef time
#undef settimeofday

static DailyRecord* dayFor(uint32_t dayKey) {
  const size_t index = findDaily(dayKey);
  return index < kDailyCapacity ? &daily[index] : nullptr;
}

int main() {
  Preferences preferences;
  preferences.begin("MimiVent", false);
  preferences.putBool("statsv3", true);
  preferences.putShort("tzoffset", 480);

  statisticsStoreBegin();
  assert(statisticsStoreSetClock(static_cast<uint32_t>(fakeNow), 480));

  // 单次持续活动达到门槛后，结束时应记录完整跨度并计入一次如厕样本。
  const uint32_t startedMs = fakeMillis;
  fakeNow += 10;
  fakeMillis += 10000;
  statisticsStoreRecordActivityAt(120, startedMs);
  fakeNow += 10;
  fakeMillis += 10000;
  statisticsStoreFinishActivity(fakeMillis);
  assert(lastActivitySpanSeconds == 20);
  statisticsStoreFanStarted(kAutomatic, fakeMillis, 120);
  fakeNow += 120;
  fakeMillis += 120000;
  statisticsStoreFanStopped(120000);
  DailyRecord* singleActivityDay = dayFor(20261029);
  assert(singleActivityDay && singleActivityDay->toiletSampleCount == 1);
  assert(singleActivityDay->toiletDurationSeconds == 20);

  // 以下原有跨午夜场景使用独立数据，避免互相影响。
  memset(daily, 0, sizeof(daily));
  memset(events, 0, sizeof(events));
  dailyCount = eventCount = 0;
  activeActivityId = 0;
  lastActivitySpanSeconds = 0;
  lastActivityStartEpoch = 0;

  // ---- 自动排风：设定 600 秒，实际跑 300 秒（正好一半）----
  // 本场景没有前置感应活动：入厕时长取活动跨度，拿不到就不计样本
  // （用排风时长冒充会让平均值系统性偏大）。
  statisticsStoreFanStarted(kAutomatic, fakeMillis, 600);
  fakeNow += 300;
  fakeMillis += 300000;
  statisticsStoreFanStopped(300000);

  // ---- 活动段跨午夜：23:59 触发，00:01 再触发（间隔 120 秒 = 合并窗口）----
  fakeNow = 1793289540;  // 23:59:00
  fakeMillis += 6000;
  statisticsStoreRecordActivity(120);
  fakeNow = 1793289660;  // 次日 00:01:00
  fakeMillis += 120000;
  statisticsStoreRecordActivity(120);
  statisticsStoreTick();

  DailyRecord* day29 = dayFor(20261029);
  DailyRecord* day30 = dayFor(20261030);
  assert(day29 && day30);
  const DailyRecord orig29 = *day29;
  const DailyRecord orig30 = *day30;

  // ---- 测试运行时小时桶与跨午夜第 23 小时桶的 uint16_t 饱和标记，以及 kPause 不误报时钟回拨 ----
  statisticsStoreRecordTimedPause(300000);
  fakeNow += 5;
  fakeMillis += 5000;
  statisticsStoreRecordActivity(120);
  const bool noFalseRollbackAfterPause =
      (persistentFlags & kHeaderFlagClockWentBackwards) == 0 &&
      (events[eventCount - 1].flags & kEventFlagClockWentBackwards) == 0;

  // 同一个本地小时（23:00）多次累计超过 UINT16_MAX，再写其他小时不能恢复覆盖位。
  for (int i = 0; i < 20; ++i) addRuntimeToDaily(1793286000, 3500);
  addRuntimeToDaily(1793282400, 10);     // 22:00 少量写入不能重新把覆盖位恢复为完整
  addActivitySpanToDaily(1793289540, 1793289540 + 70000);  // 跨午夜尾部溢出 uint16_t
  DailyRecord* day29Sat = dayFor(20261029);
  const bool runtimeOverflowed = day29Sat &&
      day29Sat->runtimeBuckets[23] == UINT16_MAX &&
      (day29Sat->overflowFlags & kMetricRuntime) != 0 &&
      (day29Sat->metricCoverage & kMetricRuntime) == 0;
  const bool spanBucketOverflowed = day29Sat &&
      day29Sat->activitySpanBuckets[23] == UINT16_MAX &&
      (day29Sat->overflowFlags & kMetricActivitySpanBuckets) != 0 &&
      (day29Sat->metricCoverage & kMetricActivitySpanBuckets) == 0;

  fakeNow += 130;
  fakeMillis += 130000;
  assert(statisticsStoreSetClock(static_cast<uint32_t>(fakeNow) - 120, 480));
  statisticsStoreRecordActivity(120);
  const bool realRollbackDetected =
      (persistentFlags & kHeaderFlagClockWentBackwards) != 0 &&
      (events[eventCount - 1].flags & kEventFlagClockWentBackwards) != 0;

  std::cout << "{\"toiletCount\":" << orig29.toiletSampleCount
            << ",\"toiletDuration\":" << orig29.toiletDurationSeconds
            << ",\"toiletCoverage\":" << ((orig29.metricCoverage & kMetricToilet) ? 1 : 0)
            << ",\"seg29\":" << orig29.activitySegmentCount
            << ",\"seg30\":" << orig30.activitySegmentCount
            << ",\"trig29_23\":" << orig29.activityTriggerBuckets[23]
            << ",\"trig30_0\":" << orig30.activityTriggerBuckets[0]
            << ",\"segBucket29_23\":" << orig29.activitySegmentBuckets[23]
            << ",\"segBucket30_0\":" << orig30.activitySegmentBuckets[0]
            << ",\"span29\":" << orig29.activitySpanSeconds
            << ",\"span30\":" << orig30.activitySpanSeconds
            << ",\"spanBucket29_23\":" << orig29.activitySpanBuckets[23]
            << ",\"spanBucket30_0\":" << orig30.activitySpanBuckets[0]
            << ",\"runtime29\":" << orig29.runtimeBuckets[23]
            << ",\"cov29\":" << int(orig29.metricCoverage)
            << ",\"cov30\":" << int(orig30.metricCoverage)
            << ",\"noFalseRollbackAfterPause\":" << (noFalseRollbackAfterPause ? "true" : "false")
            << ",\"runtimeOverflowed\":" << (runtimeOverflowed ? "true" : "false")
            << ",\"spanBucketOverflowed\":" << (spanBucketOverflowed ? "true" : "false")
            << ",\"realRollbackDetected\":" << (realRollbackDetected ? "true" : "false")
            << "}" << std::endl;
  return 0;
}
