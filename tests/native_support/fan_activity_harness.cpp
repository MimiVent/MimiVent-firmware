#include <cassert>
#include "Arduino.h"

constexpr int HIGH = 1, LOW = 0, INPUT = 0, OUTPUT = 1;
int pirInput = LOW;
int digitalRead(int) { return pirInput; }
void digitalWrite(int, int) {}
void pinMode(int, int) {}

#include "../../FanController.cpp"

TimingSettings timing{30000, 30000, 120000, 60000, 300000, 10000, 2};
int confirmed = 0;
int finished = 0;
bool ongoingReported = false;
TimingSettings settingsStoreGet(TimingProfile) { return timing; }
const char* settingsStoreProfileName(TimingProfile) { return "production"; }
void statisticsStoreSetActivityOngoing(bool ongoing) { ongoingReported = ongoing; }
void statisticsStoreRecordActivityAt(uint16_t, uint32_t) { ++confirmed; }
void statisticsStoreFinishActivity(uint32_t) { ++finished; }
void statisticsStoreFanStarted(uint8_t, unsigned long, uint16_t) {}
void statisticsStoreFanStopped(unsigned long, StatisticsEndReason) {}
void statisticsStoreRecordTimedPause(unsigned long) {}
void statisticsStoreRecordLockedOff() {}
void statisticsStoreRecordAutoResume() {}

void advance(uint32_t ms) {
  for (uint32_t i = 0; i < ms; i += 25) {
    fakeMillis += 25;
    fanControllerUpdate(fakeMillis);
  }
}

void pulse(uint32_t highMs, uint32_t lowMs) {
  pirInput = HIGH; advance(highMs);
  pirInput = LOW; advance(lowMs);
}

int main() {
  fanControllerBegin(); advance(31000);
  pulse(500, 31000);
  assert(confirmed == 0 && !fanControllerIsFanOn());
  pulse(500, 500); pirInput = HIGH; advance(500);
  assert(confirmed == 1 && !fanControllerIsFanOn());
  pirInput = LOW; advance(30150);
  assert(finished == 1 && fanControllerIsFanOn());
  pulse(500, 31000);
  assert(confirmed == 1 && fanControllerIsFanOn());
  pirInput = HIGH; advance(10150);
  assert(confirmed == 2 && !fanControllerIsFanOn());

  // 开机初始 HIGH：短脉冲（<100 ms）不得误计为触发；持续稳定 >=100 ms 才在冷静期记入 1 次触发，
  // 且冷静期结束前不驱动风机，冷静期结束时保持 OCCUPIED。
  timing = {30000, 30000, 120000, 60000, 300000, 10000, 1};
  confirmed = 0; finished = 0;
  pirInput = HIGH;
  fanControllerBegin();
  advance(50);
  pirInput = LOW;
  advance(200);
  assert(confirmed == 0 && !fanControllerIsFanOn());

  confirmed = 0; finished = 0;
  pirInput = HIGH;
  fanControllerBegin();
  advance(100);
  assert(confirmed == 1 && !fanControllerIsFanOn());
  advance(30100);
  assert(!fanControllerIsFanOn());
  assert(fanControllerGetStatus(fakeMillis).autoPhase == AutoPhase::OCCUPIED);
}
