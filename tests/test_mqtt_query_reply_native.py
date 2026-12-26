"""执行实际分片发送函数，覆盖同步回调、锁顺序与发送失败恢复。"""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class QueryReplySenderTest(unittest.TestCase):
    def test_query_ack_and_publish_retry_budgets(self):
        source = (ROOT / 'WifiMqttTransport.cpp').read_text()
        self.assertIn('constexpr uint32_t kQueryAckTimeoutMs = 4000;', source)
        self.assertIn('constexpr uint32_t kQueryPublishRetryDelayMs = 150;', source)
        self.assertIn('constexpr uint16_t kMaxQueryPublishFailures = 30;', source)

    def test_enqueue_runs_without_query_lock_and_preserves_callback_state(self):
        source = (ROOT / 'WifiMqttTransport.cpp').read_text()
        start = source.index('void updateQueryReply() {')
        sender = source[start:source.index('\n}', start) + 2]
        harness = r'''
#include <cassert>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <cstdio>
#include <string>
bool failSlice=false;
struct String:std::string {
 using std::string::operator=;
 String substring(size_t a,size_t b){String out;if(!failSlice)out=substr(a,b-a);return out;}
 size_t length()const{return size();}
} pendingQueryBody;
constexpr int pdTRUE=1; int mutexObject;void* queryReplyMutex=&mutexObject;
bool locked=false;uint32_t nowMs=100;
int xSemaphoreTake(void*,int){if(locked)return 0;locked=true;return pdTRUE;}
void xSemaphoreGive(void*){assert(locked);locked=false;}
int pdMS_TO_TICKS(int x){return x;}
uint32_t millis(){return nowMs;}
struct Logger {template<class... T> void printf(const char*,T...){} } Serial;
constexpr uint32_t kQueryReplyTimeoutMs=30000,kQueryAckTimeoutMs=4000,kQueryChunkPacingMs=20,kQueryPublishRetryDelayMs=150;
constexpr uint16_t kMaxQueryPublishFailures=30;
bool pendingQueryReply=true,pendingQueryAwaitingAck=false;
uint32_t pendingQueryStartedAt=0,pendingQueryLastActionAt=0;
uint16_t pendingQueryChunkIndex=0,pendingQueryChunkCount=1,pendingQueryStatus=200;
unsigned pendingQueryAckRetries=0,pendingQueryPublishFailures=0;
size_t pendingQueryOffsets[3]={0,7,0};char pendingQueryId[37]="old-query";
std::atomic<int32_t> acknowledgedQueryChunk{-1};
void resetPendingQueryReply(){pendingQueryReply=false;pendingQueryAwaitingAck=false;acknowledgedQueryChunk=-1;}
#define strlcpy test_strlcpy
void test_strlcpy(char* out,const char* in,size_t n){std::snprintf(out,n,"%s",in);}
int mode=0,calls=0;
bool publishQueryChunk(const char*,uint16_t,uint16_t,uint16_t,const String& part){
 assert(!locked);assert(pendingQueryAwaitingAck);assert(part=="payload");++calls;
 if(mode==1) resetPendingQueryReply();
 if(mode==2){resetPendingQueryReply();pendingQueryReply=true;strlcpy(pendingQueryId,"new-query",37);pendingQueryPublishFailures=7;}
 return mode!=3;
}
''' + sender + r'''
void prepare(int selectedMode){
 assert(!locked);mode=selectedMode;pendingQueryBody="payload";
 pendingQueryReply=true;pendingQueryAwaitingAck=false;pendingQueryChunkIndex=0;
 pendingQueryStartedAt=0;pendingQueryLastActionAt=0;pendingQueryAckRetries=0;
 pendingQueryPublishFailures=0;acknowledgedQueryChunk=-1;strlcpy(pendingQueryId,"old-query",37);
}
int main(){
 prepare(0);updateQueryReply();assert(!locked&&pendingQueryAwaitingAck);
 prepare(1);updateQueryReply();assert(!locked&&!pendingQueryReply);
 prepare(2);updateQueryReply();assert(!locked&&pendingQueryReply&&!pendingQueryAwaitingAck);
 assert(!strcmp(pendingQueryId,"new-query")&&pendingQueryPublishFailures==7);
 prepare(3);updateQueryReply();assert(!locked&&!pendingQueryAwaitingAck&&pendingQueryPublishFailures==1);
 // 20ms 时仍在等待 150ms 退避，不急于消耗重试次数。
 nowMs+=20;updateQueryReply();assert(!locked&&pendingQueryPublishFailures==1);
 nowMs+=130;mode=0;updateQueryReply();assert(!locked&&pendingQueryAwaitingAck&&pendingQueryPublishFailures==0);
 // 已确认首片；模拟末片切片失败、入队失败、丢 ACK 重发，再确认。
 prepare(3);pendingQueryBody=std::string(768,'a')+"payload";
 pendingQueryChunkCount=2;pendingQueryOffsets[1]=768;pendingQueryOffsets[2]=775;
 pendingQueryAwaitingAck=true;acknowledgedQueryChunk=0;
 const int prior=calls;failSlice=true;updateQueryReply();
 assert(!locked&&calls==prior&&pendingQueryBody.size()==775&&!pendingQueryAwaitingAck);
 assert(pendingQueryChunkIndex==1&&pendingQueryOffsets[1]==768);
 failSlice=false;nowMs+=150;updateQueryReply();
 assert(!locked&&!pendingQueryAwaitingAck&&pendingQueryBody=="payload");
 assert(pendingQueryOffsets[1]==0&&pendingQueryOffsets[2]==7);
 mode=0;nowMs+=150;updateQueryReply();assert(pendingQueryAwaitingAck);
 nowMs+=4000;updateQueryReply();assert(pendingQueryAckRetries==1&&calls==prior+3);
 acknowledgedQueryChunk=1;updateQueryReply();assert(!locked&&!pendingQueryReply);
}
'''
        compiler = shutil.which('clang++') or shutil.which('c++')
        if not compiler:
            self.skipTest('需要 C++ 编译器')
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root / 'test.cpp').write_text(harness)
            subprocess.run([compiler, '-std=c++17', '-fsanitize=address,undefined',
                            str(root / 'test.cpp'), '-o', str(root / 'test')], check=True)
            subprocess.run([str(root / 'test')], check=True)

    def test_remote_releases_large_reply_buffers(self):
        mqtt = (ROOT / 'WifiMqttTransport.cpp').read_text()
        ble = (ROOT / 'BluetoothManager.cpp').read_text()
        reset = mqtt[mqtt.index('void resetPendingQueryReply() {'):mqtt.index('bool publishQueryReply(')]
        clear = ble[ble.index('void clearQueuedResponse() {'):ble.index('void queueResponse(')]
        harness = r'''
#include <cassert>
#include <atomic>
#include <utility>
#define MIMIVENT_TRANSPORT_TARGET 2
#define MIMIVENT_TRANSPORT_REMOTE 2
// 模拟 ESP32 String 赋空保留容量，移动构造转交堆所有权。
struct String {
  unsigned size=0, capacity=0;
  String()=default;
  String(String&& from):size(std::exchange(from.size,0)),capacity(std::exchange(from.capacity,0)){}
  void operator=(const char*){size=0;}
  void operator=(String&&){size=0;}
  unsigned length()const{return size;}
} queuedResponse,pendingQueryBody;
bool clientConnected=true,responseBufferReserved=true;
char pendingQueryId[37]="id";
unsigned pendingQueryChunkIndex=1,pendingQueryChunkCount=4,pendingQueryPublishFailures=2,pendingQueryAckRetries=3;
bool pendingQueryReply=true,pendingQueryAwaitingAck=true;
std::atomic<int> acknowledgedQueryChunk{0};
''' + reset + clear + r'''
int main(){
  pendingQueryBody.size=pendingQueryBody.capacity=8192;
  resetPendingQueryReply();
  assert(!pendingQueryBody.capacity&&!pendingQueryReply&&!pendingQueryAwaitingAck);
  queuedResponse.size=600;queuedResponse.capacity=1280;
  clearQueuedResponse();
  assert(!queuedResponse.size&&queuedResponse.capacity==1280&&responseBufferReserved);
  queuedResponse.size=queuedResponse.capacity=4096;
  clearQueuedResponse();
  assert(!queuedResponse.capacity&&!responseBufferReserved);
  clientConnected=false;queuedResponse.capacity=1280;
  clearQueuedResponse();
  assert(!queuedResponse.capacity);
}
'''
        with tempfile.TemporaryDirectory() as directory:
            binary = Path(directory) / 'buffers'
            subprocess.run(['c++', '-std=c++17', '-x', 'c++', '-', '-o', str(binary)],
                           input=harness, text=True, check=True)
            subprocess.run([str(binary)], check=True)
