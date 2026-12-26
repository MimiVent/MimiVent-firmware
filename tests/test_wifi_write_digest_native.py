"""验证实际去重记录的正文摘要、重启恢复和两个旧版布局迁移。"""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class WriteDigestTest(unittest.TestCase):
    def test_digest_persistence_legacy_and_rollback(self):
        source = (ROOT / 'WifiControlService.cpp').read_text()
        records = source[source.index('constexpr size_t kWriteCapacity='):source.index('bool uuidValid(')]
        lookup = source[source.index('int findWrite('):source.index('int beginWrite(')]
        writes = source[source.index('int beginWrite('):source.index('\n}\n\nvoid wifiControlServiceBegin()')]
        harness = r'''
#include "Arduino.h"
#include "ControlForm.h"
#include "SPIFFS.h"
#include <cassert>
#include <map>
#include <vector>
#include <memory>
#include <new>
#include <ctime>
using nvs_handle_t=int;
using esp_err_t=int;
const char* esp_err_to_name(int code){return code==0?"ESP_OK":"MOCK_FAILURE";}
constexpr int ESP_OK=0,NVS_READWRITE=1;
std::map<std::string,std::vector<uint8_t>> blobs;
bool failCommit=false;
time_t fakeUtc=1700000001;
time_t time(time_t* out){if(out)*out=fakeUtc;return fakeUtc;}
int nvs_open(const char*,int,nvs_handle_t* out){*out=1;return 0;}
int nvs_get_blob(int,const char* key,void* out,size_t* length){
 auto found=blobs.find(key);if(found==blobs.end())return -1;
 const auto& bytes=found->second;
 if(!out){*length=bytes.size();return 0;}
 if(*length<bytes.size())return -1;
 memcpy(out,bytes.data(),bytes.size());*length=bytes.size();return 0;
}
int nvs_set_blob(int,const char* key,const void* data,size_t length){
 if(failCommit)return -1;
 const auto* bytes=static_cast<const uint8_t*>(data);blobs[key]={bytes,bytes+length};return 0;
}
int nvs_commit(int){return failCommit?-1:0;}
int nvs_erase_key(int,const char* key){blobs.erase(key);return 0;}
void nvs_close(int){}
''' + records + lookup + writes + r'''
const char* phone="0123456789abcdef0123456789abcdef";
const char* firstId="00000001-ABCD-4000-8000-000000000ABC";
const char* secondId="00000002-0000-4000-8000-000000000000";
void reboot(){
 memset(writes,0,sizeof(writes));persistLoaded=false;persistOpen=false;persistSeq=0;
 loadWrites();
}
template<size_t N> void installLegacy(){
 LegacyPersistSlot<N> old{};old.seq=19;
 auto& record=old.items[0];strcpy(record.id,firstId);strcpy(record.token,phone);
 strcpy(record.path,"/api/timed");record.code=200;record.used=1;
 uint32_t hash=2166136261u;auto* bytes=reinterpret_cast<uint8_t*>(&old);
 for(size_t i=0;i<sizeof(old);++i){hash^=bytes[i];hash*=16777619u;}
 old.checksum=hash;blobs.clear();files.clear();blobs["req-a"]={bytes,bytes+sizeof(old)};
}
void installPrevious(){
 PreviousPersistSlot old{};old.seq=23;
 auto& record=old.items[0];assert(packId(firstId,record.id,true));
 assert(packId(phone,record.token,false));strcpy(record.path,"/api/timed");
 record.code=200;record.used=1;record.bodyHash[0]=7;record.hasBodyHash=1;
 old.checksum=checksumOf(old);files.clear();blobs.clear();
 auto* bytes=reinterpret_cast<uint8_t*>(&old);
 files["/wifi-requests-b.bin"]={bytes,bytes+sizeof(old)};
}
int main(){
 static_assert(sizeof(PersistSlot)==2824, "unexpected on-disk layout");
 static_assert(sizeof(writeSlot)+sizeof(writeRuntime)<3200, "unexpected resident cost");
 assert(formValue("&modeExtra=no&mode=first=x&mode=last&", "mode")=="first=x");
 assert(formValue("x=abc&mode=&mode=val", "mode").length()==0);
 assert(formValue("x=1&mode&stage=3", "mode").length()==0);
 assert(formValue("x=1&mode&stage=3", "stage")=="3");
 assert(formValue("/api/events?start=50&end=200", "start", 12)=="50");
 assert(formValue("/api/events?start=50&end=200", "end", 12)=="200");
 uint8_t onHash[32]{},offHash[32]{};onHash[0]=1;offHash[0]=2;
 int slot=-1;
 installPrevious();reboot();
 assert(writes[0].used&&writes[0].code==200&&findWrite("00000001-abcd-4000-8000-000000000abc",phone)==0);
 assert(findWrite(firstId,"1123456789abcdef0123456789abcdef")==-1);
 assert(findWrite(firstId,"short")==-1);
 assert(writes[0].createdAtUtc==0&&writes[0].hasBodyHash&&writes[0].bodyHash[0]==7);
 slot=beginWrite(secondId,phone,"/api/timed",onHash,100);assert(slot==1);
 PersistSlot migrated{};assert(readSlot("req-a",migrated)&&migrated.items[0].createdAtUtc==fakeUtc);
 reboot();assert(writes[0].createdAtUtc==fakeUtc&&writes[1].createdAtUtc==fakeUtc);
 files.clear();blobs.clear();
 reboot();slot=beginWrite(firstId,phone,"/api/timed",onHash,100);
 assert(slot==0&&writeRuntime[slot].currentBoot);
 assert(!needsBackfill&&persistSeq==1);
 completeWrite(slot,200);assert(persistSeq==2);
 assert(verifyWrites("/wifi-requests-a.bin"));
 auto& disk=files["/wifi-requests-a.bin"];
 for(size_t idx:{size_t(0),size_t(128),disk.size()-1}){
  disk[idx]^=1;assert(!verifyWrites("/wifi-requests-a.bin"));disk[idx]^=1;
 }
 disk.pop_back();assert(!verifyWrites("/wifi-requests-a.bin"));
 reboot();assert(findWrite(firstId,phone)==0&&writes[0].code==0&&!writeRuntime[0].currentBoot);
 completeWrite(0,200);
 assert(writeConflict(writes[0],"/api/timed",onHash)==nullptr);
 assert(!strcmp(writeConflict(writes[0],"/api/timed",offHash),"REQUEST_ID_CONFLICT"));
 assert(!strcmp(writeConflict(writes[0],"/api/auto",onHash),"REQUEST_ID_CONFLICT"));
 reboot();assert(writes[0].hasBodyHash&&writes[0].code==200);
 assert(findWrite(firstId,phone)==0);
 assert(findWrite("00000001-abcd-4000-8000-000000000abc",phone)==0);
 assert(writeConflict(writes[0],"/api/timed",onHash)==nullptr);
 assert(!strcmp(writeConflict(writes[0],"/api/timed",offHash),"REQUEST_ID_CONFLICT"));
 PersistSlot damaged{};assert(readSlot("req-a",damaged)||readSlot("req-b",damaged));
 auto saved=files;for(auto& item:files)item.second.back()^=1;
 assert(!readSlot("req-a",damaged)&&!readSlot("req-b",damaged));files=saved;
 installLegacy<8>();reboot();assert(writes[0].used&&writes[0].code==200&&!writes[0].hasBodyHash);
 assert(!strcmp(writeConflict(writes[0],"/api/timed",onHash),"REQUEST_BODY_UNKNOWN"));
 failCommit=true;assert(saveWrites());failCommit=false;
 assert(blobs.empty());reboot();assert(writes[0].used&&!writes[0].hasBodyHash);
 installLegacy<32>();reboot();assert(writes[0].used&&writes[0].code==200&&!writes[0].hasBodyHash);
 slot=beginWrite(secondId,phone,"/api/timed",onHash,100);assert(slot==1);
 completeWrite(slot,200);reboot();
 assert(!writes[0].hasBodyHash&&writes[1].hasBodyHash);
 assert(writeConflict(writes[1],"/api/timed",onHash)==nullptr);
 for(size_t i=2;i<kWriteCapacity;++i){char id[37];snprintf(id,sizeof(id),"%08x-0000-4000-8000-000000000000",unsigned(i+10));
  assert(beginWrite(id,phone,"/api/timed",onHash,100)==int(i));}
 const char* nextId="ffffffff-0000-4000-8000-000000000000";
 // 满表内含终态也不能提前淘汰：App 可能在 ACK 丢失后用原编号重试。
 auto protectedWrites=files;
 assert(beginWrite(nextId,phone,"/api/timed",offHash,100)==-2);
 assert(files==protectedWrites);assert(findWrite(firstId,phone)==0);
 fakeMillis=1234;reboot();
 assert(writeRuntime[0].at==1234&&findWrite(firstId,phone)==0);
 // UTC age, not millis from the latest boot, governs persisted records.
 fakeUtc+=599;assert(beginWrite(nextId,phone,"/api/timed",offHash,1234+kWriteRetentionMs*2)==-2);
 assert(findWrite(firstId,phone)==0);
 // Multiple reboots do not restart a valid persisted retention clock.
 fakeMillis=3;reboot();
 assert(beginWrite(nextId,phone,"/api/timed",offHash,4)==-2);
 fakeUtc+=1;
 const auto previous=writes[0];spiffsWriteFailure=true;
 const auto previousSeq=persistSeq;
 assert(beginWrite(nextId,phone,"/api/timed",offHash,700000)==-1);
 assert(previousSeq==persistSeq&&writeRuntime[0].at==3&&!writeRuntime[0].currentBoot);
 assert(!memcmp(&previous,&writes[0],sizeof(previous)));spiffsWriteFailure=false;
 // At the actual UTC retention boundary the oldest record becomes reusable.
 assert(beginWrite(nextId,phone,"/api/timed",offHash,700000)==0);
 assert(writeConflict(writes[0],"/api/timed",offHash)==nullptr);
 uint8_t packed[16]{};
 const uint8_t expected[16]={0,0,0,1,0xab,0xcd,0x40,0,0x80,0,0,0,0,0,0xa,0xbc};
 assert(packId(firstId,packed,true)&&!memcmp(packed,expected,sizeof(expected)));
 assert(!packId("bad",packed,true));
 assert(sizeof(PersistSlot)<=sizeof(LegacyPersistSlot<32>));
 // Persisted UTC survives a restart and is copied into the recovered record.
 reboot();assert(writes[0].createdAtUtc==fakeUtc&&writes[1].createdAtUtc==fakeUtc-600);
 // If wall time is unavailable, retain the bounded monotonic startup grace.
 fakeUtc=0;fakeMillis=10;files.clear();blobs.clear();reboot();
 for(size_t i=0;i<kWriteCapacity;++i){char id[37];snprintf(id,sizeof(id),"%08x-0000-4000-8000-000000000000",unsigned(i+100));
  assert(beginWrite(id,phone,"/api/timed",onHash,fakeMillis)==int(i));}
 fakeMillis=20;reboot();
 assert(beginWrite(nextId,phone,"/api/timed",offHash,fakeMillis)==-2);
 fakeMillis+=kWriteRetentionMs+1;
 assert(beginWrite(nextId,phone,"/api/timed",offHash,fakeMillis)==0);
}
'''
        compiler = shutil.which('clang++') or shutil.which('c++')
        if not compiler:
            self.skipTest('需要 C++ 编译器')
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory)
            (path / 'test.cpp').write_text(harness)
            subprocess.run([compiler, '-std=c++17', '-fsanitize=address,undefined',
                            '-I', str(ROOT / 'tests/native_support'), '-I', str(ROOT), str(path / 'test.cpp'),
                            '-o', str(path / 'test')], check=True)
            subprocess.run([str(path / 'test')], check=True)
