#pragma once

#include <stdint.h>
#include <limits.h>

// 不依赖时钟或持久化，调用方负责结束后的保存、校时与断电恢复。
struct StatisticsActivitySegment {
  uint32_t first = 0;
  uint32_t last = 0;
  uint32_t count = 0;
  uint32_t gapSeconds = 0;
  bool active = false;
};

enum class StatisticsActivityResult { kStarted, kExtended, kNewSegment, kInvalid };

// 间隔恰好达到阈值仍属于同一段；时间回退则结束旧段并开启新段。
inline StatisticsActivityResult statisticsActivityAdd(
    StatisticsActivitySegment* segment, uint32_t timestamp, uint32_t gapSeconds,
    StatisticsActivitySegment* completed) {
  if (!segment || !completed || segment == completed || timestamp == 0 || gapSeconds == 0)
    return StatisticsActivityResult::kInvalid;
  *completed = {};
  if (!segment->active) {
    *segment = {timestamp, timestamp, 1, gapSeconds, true};
    return StatisticsActivityResult::kStarted;
  }
  if (timestamp >= segment->last && timestamp - segment->last <= segment->gapSeconds &&
      segment->count < UINT32_MAX) {
    segment->last = timestamp;
    ++segment->count;
    return StatisticsActivityResult::kExtended;
  }
  *completed = *segment;
  completed->active = false;
  *segment = {timestamp, timestamp, 1, gapSeconds, true};
  return StatisticsActivityResult::kNewSegment;
}

// 桶使用左闭右开时间窗口；返回本桶内实际覆盖的秒数。
inline uint32_t statisticsActivityOverlap(uint32_t first, uint32_t last,
                                          uint32_t start, uint32_t end) {
  if (last < first || end <= start) return 0;
  const uint32_t clippedStart = first > start ? first : start;
  const uint32_t clippedEnd = last < end ? last : end;
  return clippedEnd > clippedStart ? clippedEnd - clippedStart : 0;
}

// 将已观察到的跨度切入指定自然日的小时桶；调用方负责持久化和防止重复入账。
// 使用 64 位中间值，避免临近 uint32 时间上限时小时边界溢出。
inline bool statisticsActivityAccumulateDay(const StatisticsActivitySegment& segment,
                                             uint32_t dayStart,
                                             uint32_t* buckets,
                                             unsigned bucketCount) {
  if (!buckets || bucketCount != 24 || !segment.first || segment.last < segment.first)
    return false;
  const uint64_t dayBegin = dayStart;
  for (unsigned hour = 0; hour < 24; ++hour) {
    const uint64_t begin = dayBegin + static_cast<uint64_t>(hour) * 3600;
    const uint64_t end = begin + 3600;
    const uint64_t from = segment.first > begin ? segment.first : begin;
    const uint64_t to = segment.last < end ? segment.last : end;
    if (to <= from) continue;
    const uint64_t updated = static_cast<uint64_t>(buckets[hour]) + to - from;
    buckets[hour] = updated > UINT32_MAX ? UINT32_MAX : static_cast<uint32_t>(updated);
  }
  return true;
}

// schema 8 起逐小时桶为 uint16_t。单小时最多 3600 秒，正常数据不会超限；
// 异常计时超限时饱和到 UINT16_MAX，避免回绕成小值，并通过 saturated 回传溢出状态。
inline bool statisticsActivityAccumulateDay(const StatisticsActivitySegment& segment,
                                            uint32_t dayStart,
                                            uint16_t* buckets,
                                            unsigned bucketCount,
                                            bool* saturated = nullptr) {
  if (saturated) *saturated = false;
  if (!buckets || bucketCount != 24 || !segment.first || segment.last < segment.first)
    return false;
  const uint64_t dayBegin = dayStart;
  for (unsigned hour = 0; hour < 24; ++hour) {
    const uint64_t begin = dayBegin + static_cast<uint64_t>(hour) * 3600;
    const uint64_t end = begin + 3600;
    const uint64_t from = segment.first > begin ? segment.first : begin;
    const uint64_t to = segment.last < end ? segment.last : end;
    if (to <= from) continue;
    const uint64_t updated = static_cast<uint64_t>(buckets[hour]) + to - from;
    if (updated > UINT16_MAX) {
      buckets[hour] = static_cast<uint16_t>(UINT16_MAX);
      if (saturated) *saturated = true;
    } else {
      buckets[hour] = static_cast<uint16_t>(updated);
    }
  }
  return true;
}

// 利用单调时间补偿检测墙上时钟回拨：即使两次事件间隔长达数小时，
// 也能识破 SNTP 或校时导致的数分钟回拨（允许正常晶体误差内的小幅偏置）。
class StatisticsClockMonitor {
 public:
  static constexpr uint32_t kRollbackToleranceSeconds = 5;
  static constexpr uint64_t kMidnightJitterMs = 50ULL;

  void reset() {
    hasWallBaseline_ = false;
    lastWallEpoch_ = 0;
    anchorWallMs_ = 0;
    anchorMonoMs_ = 0;
    hasMonotonic_ = false;
    lastRawMillis_ = 0;
    monotonicHighOffset_ = 0;
  }

  uint64_t monotonicMs(uint32_t rawMs) {
    if (hasMonotonic_ && rawMs < lastRawMillis_) {
      monotonicHighOffset_ += 0x100000000ULL;
    }
    lastRawMillis_ = rawMs;
    hasMonotonic_ = true;
    return monotonicHighOffset_ + rawMs;
  }

  static int64_t localDayIndex(uint64_t epochSec, int32_t tzOffsetSeconds) {
    const int64_t local = static_cast<int64_t>(epochSec) + tzOffsetSeconds;
    return local >= 0 ? (local / 86400LL) : ((local - 86399LL) / 86400LL);
  }

  bool observe(uint32_t unixEpoch, uint32_t sampleRawMs,
               int32_t tzOffsetSeconds = 0, bool tzValid = false) {
    const uint64_t nowMonoMs = monotonicMs(sampleRawMs);
    if (unixEpoch == 0) return false;
    const uint64_t observedMinMs = static_cast<uint64_t>(unixEpoch) * 1000ULL;
    const uint64_t observedMaxMs = observedMinMs + 999ULL;
    if (!hasWallBaseline_) {
      hasWallBaseline_ = true;
      lastWallEpoch_ = unixEpoch;
      anchorWallMs_ = observedMinMs;
      anchorMonoMs_ = nowMonoMs;
      return false;
    }

    const uint64_t elapsedSinceAnchorMs = nowMonoMs - anchorMonoMs_;
    const uint64_t projectedLowerMs = anchorWallMs_ + elapsedSinceAnchorMs;
    const uint64_t crystalSlackMs = kMidnightJitterMs + elapsedSinceAnchorMs / 10000ULL;

    // 锚定毫秒投影可消除高频采样整秒截断归零的问题；只要跨过本地午夜且壁钟滞后超过抖动容差即检出回拨。
    const bool crossedMidnightBackwards =
        tzValid &&
        observedMaxMs + crystalSlackMs < projectedLowerMs &&
        localDayIndex(unixEpoch, tzOffsetSeconds) <
            localDayIndex(projectedLowerMs / 1000ULL, tzOffsetSeconds);
    const bool rolledBack =
        unixEpoch < lastWallEpoch_ ||
        observedMaxMs + static_cast<uint64_t>(kRollbackToleranceSeconds) * 1000ULL <
            projectedLowerMs ||
        crossedMidnightBackwards;

    lastWallEpoch_ = unixEpoch;
    if (rolledBack) {
      anchorWallMs_ = observedMinMs;
      anchorMonoMs_ = nowMonoMs;
    } else if (observedMinMs > projectedLowerMs) {
      // 仅在壁钟进入更高整秒下界时收紧锚点；高频轮询绝不会把未满 1 秒的单调增量清零。
      anchorWallMs_ = observedMinMs;
      anchorMonoMs_ = nowMonoMs;
    }
    return rolledBack;
  }

 private:
  bool hasWallBaseline_ = false;
  uint32_t lastWallEpoch_ = 0;
  uint64_t anchorWallMs_ = 0;
  uint64_t anchorMonoMs_ = 0;
  bool hasMonotonic_ = false;
  uint32_t lastRawMillis_ = 0;
  uint64_t monotonicHighOffset_ = 0;
};
