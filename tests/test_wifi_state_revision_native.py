"""验证 MQTT 状态序号只随业务状态变化，并按 RFC 1982 规则比较。"""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class WifiStateRevisionTest(unittest.TestCase):
    def test_state_change_sequence_and_wraparound(self):
        compiler = shutil.which('clang++') or shutil.which('c++')
        if not compiler:
            self.skipTest('需要 C++ 编译器')
        harness = r'''
#include <cassert>
#include <cstdint>
#include "WifiStateRevision.h"
int main() {
  WifiStateRevision revision;
  assert(revision.sequence() == 0);
  assert(!revision.observe(0x12345678));
  assert(revision.sequence() == 0);
  assert(!revision.observe(0x12345678));
  assert(revision.observe(0x12345679));
  assert(revision.sequence() == 1);
  assert(WifiStateRevision::isNewer(0, UINT32_MAX));
  assert(!WifiStateRevision::isNewer(UINT32_MAX, 0));
  assert(!WifiStateRevision::isNewer(7, 7));
  assert(!WifiStateRevision::isNewer(0x80000000u, 0));
  assert(!WifiStateRevision::isNewer(0, 0x80000000u));
  WifiStateRevision wrapping(UINT32_MAX);
  assert(!wrapping.observe(1));
  assert(wrapping.observe(2));
  wrapping.markEnvelopeStarted();
  assert(wrapping.sequence() == 0);
  assert(wrapping.advanceEnvelope() == 1);
  WifiStateRevision firstEnv(UINT32_MAX);
  assert(!firstEnv.observe(10));
  assert(firstEnv.advanceEnvelope() == UINT32_MAX);
  assert(firstEnv.advanceEnvelope() == 0);

  // 入队持续失败时，heartbeatDue 与 snapshotRequested 均受 1 秒统一限速，不推进 seq 且只重发同份缓存载荷。
  WifiStatePublishGate gate;
  uint32_t checkAt = 0;
  assert(gate.shouldEvaluate(5000, false, true, 1000, 1000, checkAt));
  gate.recordRetryFailure(5000, true);
  assert(!gate.shouldEvaluate(5001, true, true, 1000, 1000, checkAt));
  assert(!gate.shouldEvaluate(5999, false, true, 1000, 1000, checkAt));
  assert(gate.shouldEvaluate(6000, false, true, 1000, 1000, checkAt));
  assert(gate.canReuseCachedPayload(false));
  assert(!gate.canReuseCachedPayload(true));
  gate.recordRetryFailure(6000, true);
  assert(!gate.shouldEvaluate(6500, true, true, 1000, 1000, checkAt));
  assert(gate.shouldEvaluate(7000, false, true, 1000, 1000, checkAt));
  gate.recordSuccess();
  assert(!gate.cooldownActive());
  assert(!gate.hasPendingPayload());

  // MQTT 授权门控：wifi.service.clear 清除授权并关闭预授权窗口后，绝不允许无授权重连。
  WifiMqttAuthGate authGate;
  assert(!authGate.canConnect(true, false, false, 1000));
  authGate.onBrokerConfigured(1000);
  assert(authGate.canConnect(true, false, true, 1500));
  assert(authGate.canConnect(true, false, false, 2000));
  // 清除授权必须阻断重连，哪怕之后刚发生过网络恢复也一样
  authGate.onServiceCleared();
  assert(!authGate.canConnect(true, false, false, 2100));
  // 预授权窗口 5 分钟超时后自动关闭
  authGate.onBrokerConfigured(10000);
  assert(!authGate.canConnect(true, false, false, 10000 + WifiMqttAuthGate::kPreAuthWindowMs));
  // 已有有效服务授权或候选则始终允许，且重启后无授权默认阻断
  assert(authGate.canConnect(true, true, false, 1000));
  assert(!authGate.canConnect(false, true, false, 1000));
}
'''
        with tempfile.TemporaryDirectory() as directory:
            source = Path(directory) / 'test.cpp'
            binary = Path(directory) / 'test'
            source.write_text(harness)
            subprocess.run([
                compiler, '-std=c++17', '-fsanitize=address,undefined',
                '-I', str(ROOT), str(source), '-o', str(binary),
            ], check=True)
            subprocess.run([str(binary)], check=True)

    def test_mqtt_publishes_versioned_full_snapshot_with_heartbeat(self):
        source = (ROOT / 'WifiMqttTransport.cpp').read_text()
        self.assertIn('constexpr uint32_t kPublishIntervalMs = 5000;', source)
        self.assertIn('constexpr uint32_t kStateChangeCheckMs = 1000;', source)
        for field in ('"schemaVersion"', '"deviceId"', '"bootId"',
                      '"seq"', '"sampledUptimeMs"', '"state"'):
            self.assertIn(field, source)
        self.assertIn('"fanRunMs"', source)
        self.assertIn('"remainingMs"', source)
        self.assertIn('stateRevision.observe(fingerprint)', source)
        self.assertIn('statePublishMutex', source)
        self.assertIn('pendingStatePayload', source)
        self.assertIn('advanceEnvelope()', source)
        self.assertIn('statePublishGate.shouldEvaluate', source)
        self.assertIn('wifiMqttOnServiceCleared()', source)
        self.assertIn('mqttAuthGate.canConnect(wifiBindingReady(), wifiBindingHasServiceAuth()', source)
        binding_source = (ROOT / 'WifiBindingStore.cpp').read_text()
        self.assertIn('wifiMqttOnServiceCleared()', binding_source)
        self.assertIn('wifiBindingHasServiceAuth()', binding_source)
        ctrl_source = (ROOT / 'WifiControlService.cpp').read_text()
        self.assertIn('backfillFailed', ctrl_source)
        build_sh = (ROOT / 'scripts/build_firmware.sh').read_text()
        self.assertNotIn('MIMIVENT_BLE_PAIRING_PROBE=1', build_sh)


if __name__ == '__main__':
    unittest.main()
