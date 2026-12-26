import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


class RemoteReconnectTest(unittest.TestCase):
    def test_disconnect_interleaving_and_backoff(self):
        source = (ROOT / 'WifiMqttTransport.cpp').read_text()
        start = source.index('  if (connected) {', source.index('void wifiMqttUpdate() {'))
        end = source.index('  if (!client && configured &&', start)
        harness = r'''
#include <atomic>
#include <initializer_list>
#include <cassert>
#include <cstdint>
std::atomic<bool> reconnectRequested{false};
bool client=true;
std::atomic<bool> commandReady{true};
std::atomic<uint32_t> subscriptionStartedAt{0};
uint32_t now=100, reconnectDelayMs=32000, nextClientStartAt=0;
uint32_t millis(){return now;}
int destroys=0;
struct Log { void printf(const char*, unsigned long){} void println(const char*){} } Serial;
// Deliver DISCONNECTED immediately after the loop read true.
struct Connection {
  bool online=true, inject=false;
  operator bool(){
    const bool seen=online;
    if(inject){online=inject=false;reconnectRequested.store(true);}
    return seen;
  }
} connected;
void logRemotePhase(const char*){}
void destroyClient(){++destroys;client=false;}
#if 1
void tick(){
''' + source[start:end] + r'''
}
int main(){
  connected.inject=true; tick(); tick();
  assert(!client && destroys==1 && nextClientStartAt==1100);
  for(unsigned delay : {2000u,4000u,8000u,16000u,32000u,60000u,60000u}){
    client=true;reconnectRequested=true;tick();
    assert(!client && nextClientStartAt==now+delay);
  }
  client=true;connected.online=true;tick();
  assert(client && reconnectDelayMs==1000 && !nextClientStartAt);
  connected.online=false;reconnectRequested=true;tick();
  assert(!client && nextClientStartAt==1100);
  // No PUBACK to trigger a second subscribe: time out even across millis wrap.
  for(unsigned delay : {2000u,4000u,8000u}){
    client=true;connected.online=true;commandReady=false;
    subscriptionStartedAt=UINT32_MAX-5000u;
    now=subscriptionStartedAt+14999u;tick();assert(client);
    ++now;tick();assert(!client && nextClientStartAt==now+delay);
  }
  client=true;connected.online=true;subscriptionStartedAt=now;
  now+=14999;tick();commandReady=true;now+=60000;tick();
  assert(client && reconnectDelayMs==1000);
}
'''
        with tempfile.TemporaryDirectory() as directory:
            binary = Path(directory) / 'reconnect'
            subprocess.run(['c++', '-std=c++17', '-x', 'c++', '-', '-o', str(binary)],
                           input=harness, text=True, check=True)
            subprocess.run([str(binary)], check=True, cwd=directory)

    def test_stop_callback_cannot_repopulate_session(self):
        source = (ROOT / 'WifiMqttTransport.cpp').read_text()
        start = source.index('void destroyClient() {')
        end = source.index('bool startClient() {', start)
        harness = r'''
#include <atomic>
#include <cassert>
#include <string>
#include <utility>
#define MIMIVENT_TRANSPORT_TARGET 2
#define MIMIVENT_TRANSPORT_REMOTE 2
using String = std::string;
String pendingStatePayload;
int handle=1; int* client=&handle;
std::atomic<bool> reconnectRequested{false};
bool connected=true, commandReady=true, queryReady=true, timeReplySubscribed=true;
bool timeRequestInFlight=false, pending=false, locked=false, stopped=false;
int incomingLength=0,incomingExpected=0;
int queryReplyMutex=1,timeSyncMutex=2,statePublishMutex=3,pdTRUE=1,availabilityTopic=0;
int pdMS_TO_TICKS(int n){return n;}
bool xSemaphoreTake(int,int){assert(!locked);return locked=true;}
void xSemaphoreGive(int){assert(locked);locked=false;}
void publishText(int,const char*,int,bool){assert(!stopped);}
void resetPendingQueryReply(){pending=false;}
struct Gate { void recordSuccess(){} } statePublishGate;
void esp_mqtt_client_stop(int*){
  assert(!locked); stopped=true; pending=true; timeRequestInFlight=true;
  reconnectRequested=true;incomingLength=10;incomingExpected=12;
  pendingStatePayload="old";
}
void esp_mqtt_client_destroy(int*){assert(stopped && !locked);}
''' + source[start:end] + r'''
int main(){
  destroyClient();destroyClient();
  assert(!client && !locked && !pending && !timeRequestInFlight && !reconnectRequested);
  assert(!connected && !commandReady && !queryReady && !timeReplySubscribed);
  assert(!incomingLength && !incomingExpected && pendingStatePayload.empty());
}
'''
        with tempfile.TemporaryDirectory() as directory:
            binary = Path(directory) / 'destroy'
            subprocess.run(['c++', '-std=c++17', '-x', 'c++', '-', '-o', str(binary)],
                           input=harness, text=True, check=True)
            subprocess.run([str(binary)], check=True, cwd=directory)
