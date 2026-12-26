#include "WifiControlService.h"

#if MIMIVENT_ENABLE_WIFI && MIMIVENT_WIFI_READ_CONTROL
#include "ControlApi.h"
#include "ControlForm.h"
#include "OtaManager.h"
#include "WifiBindingStore.h"
#include "WifiControlLease.h"
#include "WifiDeviceIdentity.h"
#include <time.h>
#include <SPIFFS.h>
#include <nvs.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <mbedtls/sha256.h>
#include <memory>
#include <new>
#include <utility>
#include <cstring>

namespace {
SemaphoreHandle_t commandMutex = nullptr;
portMUX_TYPE rateMux = portMUX_INITIALIZER_UNLOCKED;
class CommandGuard {
 public:
  CommandGuard() : valid(commandMutex &&
      xSemaphoreTake(commandMutex, portMAX_DELAY) == pdTRUE) {}
  ~CommandGuard() { if (valid) xSemaphoreGive(commandMutex); }
  bool valid;
};
struct Rate { char id[33]; uint32_t at; bool used; };
Rate rates[3]{};
bool rateAllowed(const char* id,uint32_t now){
 portENTER_CRITICAL(&rateMux);
 Rate* selected=nullptr;
 for(auto& r:rates)if(r.used&&!strcmp(r.id,id)){selected=&r;break;}
 if(selected&&uint32_t(now-selected->at)<500){portEXIT_CRITICAL(&rateMux);return false;}
 if(!selected){selected=&rates[0];for(auto& r:rates)if(!r.used||uint32_t(now-r.at)>uint32_t(now-selected->at))selected=&r;}
 strcpy(selected->id,id);selected->used=true;selected->at=now;portEXIT_CRITICAL(&rateMux);return true;
}

constexpr size_t kWriteCapacity=32;
constexpr uint32_t kWriteRetentionMs=600000UL;
struct PersistRecord {
 uint8_t id[16]; uint8_t token[16]; char path[16]; uint16_t code; uint8_t used;
 uint8_t bodyHash[32]; uint8_t hasBodyHash; uint32_t createdAtUtc;
};
struct PreviousPersistRecord {
 uint8_t id[16]; uint8_t token[16]; char path[16]; uint16_t code; uint8_t used;
 uint8_t bodyHash[32]; uint8_t hasBodyHash;
};
struct PreviousPersistSlot {
 uint32_t seq; uint32_t checksum; PreviousPersistRecord items[kWriteCapacity];
};
struct LegacyPersistRecord {
 char id[37]; char token[33]; char path[16]; uint16_t code; uint8_t used;
};
struct PersistSlot {
 uint32_t seq; uint32_t checksum; PersistRecord items[kWriteCapacity];
};
template<size_t N> struct LegacyPersistSlot {uint32_t seq;uint32_t checksum;LegacyPersistRecord items[N];};
static_assert(sizeof(PersistSlot)<=sizeof(LegacyPersistSlot<32>),"request digest storage must fit the previous NVS budget");
static_assert(sizeof(PersistRecord)==sizeof(PreviousPersistRecord)+sizeof(uint32_t),
              "request UTC timestamp layout changed; old slots require migration");
nvs_handle_t persistHandle=0;
bool persistOpen=false,persistLoaded=false;
// 内存与磁盘共用同一份紧凑记录。启动时间只在本次运行有效，不写入旧版文件。
PersistSlot writeSlot{};
auto& writes=writeSlot.items;
struct WriteRuntime { uint32_t at; bool currentBoot; };
WriteRuntime writeRuntime[kWriteCapacity]{};
bool needsBackfill=false;
uint32_t persistSeq=0;
uint32_t trustedUtcNow(){
 const time_t now=time(nullptr);
 return now>1700000000?static_cast<uint32_t>(now):0;
}
bool writeExpired(size_t index,uint32_t nowMs,uint32_t nowUtc){
 const auto& record=writes[index];
 if(!record.used)return false;
 if(record.createdAtUtc&&nowUtc){
  const uint32_t age=uint32_t(nowUtc-record.createdAtUtc);
  // Signed range check treats a backwards clock adjustment as not expired.
  if(static_cast<int32_t>(age)>=0&&age>=kWriteRetentionMs/1000UL)return true;
  return false;
 }
 // Without trustworthy wall time, retain the existing conservative startup
 // grace period. It can restart after another reboot, but will not deadlock
 // control indefinitely while the time source is unavailable.
 return uint32_t(nowMs-writeRuntime[index].at)>kWriteRetentionMs;
}
bool packId(const char* text,uint8_t* out,bool uuid){
 const size_t length=uuid?36:32;
 if(strnlen(text,length+1)!=length)return false;
 size_t digit=0;memset(out,0,16);
 for(size_t i=0;i<length;++i){
  if(uuid&&(i==8||i==13||i==18||i==23)){if(text[i]!='-')return false;continue;}
  const char c=text[i];int n=c>='0'&&c<='9'?c-'0':c>='a'&&c<='f'?c-'a'+10:c>='A'&&c<='F'?c-'A'+10:-1;
  if(n<0)return false;
  out[digit/2]|=static_cast<uint8_t>(n<<(digit%2?0:4));++digit;
 }
 return digit==32;
}
template<typename T> uint32_t checksumOf(const T& slot){
 const uint8_t* p=reinterpret_cast<const uint8_t*>(&slot);uint32_t hash=2166136261u;
 for(size_t i=0;i<sizeof(slot);++i){hash^=p[i];hash*=16777619u;}
 return hash;
}
bool convertPreviousSlot(PreviousPersistSlot& old,PersistSlot& slot){
 const uint32_t expected=old.checksum;old.checksum=0;
 if(checksumOf(old)!=expected)return false;
 slot={};slot.seq=old.seq;
 for(size_t i=0;i<kWriteCapacity;++i){
  const auto& source=old.items[i];auto& target=slot.items[i];
  target.used=source.used;target.code=source.code;
  memcpy(target.id,source.id,sizeof(target.id));memcpy(target.token,source.token,sizeof(target.token));
  memcpy(target.path,source.path,sizeof(target.path));memcpy(target.bodyHash,source.bodyHash,sizeof(target.bodyHash));
  target.hasBodyHash=source.hasBodyHash;
 }
 slot.checksum=checksumOf(slot);return true;
}
template<size_t N> bool readLegacySlot(const char* key,PersistSlot& slot,size_t length){
 std::unique_ptr<LegacyPersistSlot<N>> storage(new(std::nothrow) LegacyPersistSlot<N>{});
 if(!storage||nvs_get_blob(persistHandle,key,storage.get(),&length)!=ESP_OK)return false;
 auto& old=*storage;const uint32_t expected=old.checksum;old.checksum=0;uint32_t hash=2166136261u;
 const auto* bytes=reinterpret_cast<const uint8_t*>(&old);
 for(size_t i=0;i<sizeof(old);++i){hash^=bytes[i];hash*=16777619u;}
 if(hash!=expected)return false;
 slot={};slot.seq=old.seq;
 for(size_t i=0;i<N;++i){
  const auto& p=old.items[i];auto& target=slot.items[i];
  if(!p.used)continue;
  if(!packId(p.id,target.id,true)||!packId(p.token,target.token,false))return false;
  memcpy(target.path,p.path,sizeof(p.path));target.code=p.code;target.used=p.used;
 }
 slot.checksum=checksumOf(slot);return true;
}
bool readSlot(const char* key,PersistSlot& slot){
 const char* path=!strcmp(key,"req-a")?"/wifi-requests-a.bin":"/wifi-requests-b.bin";
 File file=SPIFFS.open(path,FILE_READ);
 if(file){
  const size_t size=file.size();
  if(size==sizeof(PreviousPersistSlot)){
   PreviousPersistSlot previous{};
   const bool read=file.read(reinterpret_cast<uint8_t*>(&previous),sizeof(previous))==sizeof(previous);
   file.close();return read&&convertPreviousSlot(previous,slot);
  }
  const bool read=size==sizeof(slot)&&file.read(reinterpret_cast<uint8_t*>(&slot),sizeof(slot))==sizeof(slot);
  file.close();if(!read)return false;
  const uint32_t expected=slot.checksum;slot.checksum=0;
  const bool valid=expected==checksumOf(slot);slot.checksum=expected;return valid;
 }
 if(!persistOpen)return false;
 size_t length=0;
 if(nvs_get_blob(persistHandle,key,nullptr,&length)!=ESP_OK)return false;
 if(length==sizeof(PreviousPersistSlot)){
  PreviousPersistSlot previous{};
  if(nvs_get_blob(persistHandle,key,&previous,&length)!=ESP_OK)return false;
  return convertPreviousSlot(previous,slot);
 }
 if(length==sizeof(LegacyPersistSlot<8>))return readLegacySlot<8>(key,slot,length);
 if(length==sizeof(LegacyPersistSlot<32>))return readLegacySlot<32>(key,slot,length);
 if(length!=sizeof(slot)||nvs_get_blob(persistHandle,key,&slot,&length)!=ESP_OK)return false;
 const uint32_t expected=slot.checksum;slot.checksum=0;
 const bool valid=expected==checksumOf(slot);slot.checksum=expected;return valid;
}
// 临时缓冲只在恢复期间存在，避免常驻占用通信所需堆内存。
void loadWrites(){
 if(persistLoaded)return;
 // 只在恢复时申请一个比较槽，不能因分配失败把未知历史当成空记录。
 std::unique_ptr<PersistSlot> other(new(std::nothrow) PersistSlot{});
 if(!other){Serial.println("[wifi-write] load skipped: low heap");return;}
 persistOpen=nvs_open("mv-p4req",NVS_READWRITE,&persistHandle)==ESP_OK;
 const bool hasA=readSlot("req-a",writeSlot),hasB=readSlot("req-b",*other);
 if(hasB&&(!hasA||other->seq>writeSlot.seq))writeSlot=*other;
 else if(!hasA)memset(&writeSlot,0,sizeof(writeSlot));
 persistSeq=writeSlot.seq;
 const uint32_t now=millis();
 needsBackfill=false;
 size_t restored=0;
 for(size_t i=0;i<kWriteCapacity;++i){
  writeRuntime[i]={now,false};
  if(!writes[i].used)continue;
  writes[i].path[sizeof(writes[i].path)-1]='\0';
  if(!writes[i].createdAtUtc)needsBackfill=true;
  ++restored;
 }
 persistLoaded=true;
 Serial.printf("[wifi-write] restored %u request records seq=%lu\n",
               static_cast<unsigned>(restored),static_cast<unsigned long>(persistSeq));
}
// 逐块比对写入内容，避免额外的整槽堆分配，也不让回读失败破坏内存记录。
bool verifyWrites(const char* path){
 File file=SPIFFS.open(path,FILE_READ);
 if(!file||file.size()!=sizeof(writeSlot))return false;
 const auto* bytes=reinterpret_cast<const uint8_t*>(&writeSlot);
 uint8_t chunk[128];
 for(size_t at=0;at<sizeof(writeSlot);at+=sizeof(chunk)){
  const size_t left=sizeof(writeSlot)-at;
  const size_t n=left<sizeof(chunk)?left:sizeof(chunk);
  if(file.read(chunk,n)!=n||memcmp(chunk,bytes+at,n))return false;
 }
 return true;
}
bool saveWrites(){
 // 恢复失败时不能覆盖未知历史；等待启动流程重试恢复。
 if(!persistLoaded)return false;
 PersistSlot& slot=writeSlot;
 slot.seq=persistSeq+1;
 slot.checksum=0;
 slot.checksum=checksumOf(slot);
 // 与统计快照使用不同文件名；只覆盖非当前槽，断电时保留上一份完整记录。
 const char* path=(slot.seq&1)?"/wifi-requests-b.bin":"/wifi-requests-a.bin";
 File file=SPIFFS.open(path,FILE_WRITE);
 if(!file){Serial.println("[wifi-write] request file open failed");return false;}
 const bool written=file.write(reinterpret_cast<const uint8_t*>(&slot),sizeof(slot))==sizeof(slot);
 file.flush();file.close();
 if(!written||!verifyWrites(path)){
  Serial.println("[wifi-write] request file write/verify failed");
  return false;
 }
 persistSeq=slot.seq;
 // 仅在文件写入并读回验证后迁移，保留设备身份、绑定及 MQTT 配置。
 if(persistOpen){
  nvs_erase_key(persistHandle,"req-a");nvs_erase_key(persistHandle,"req-b");nvs_commit(persistHandle);
  nvs_close(persistHandle);persistHandle=0;persistOpen=false;
 }
 return true;
}
bool backfillMissingWriteTimes(uint32_t nowUtc){
 if(!needsBackfill||!nowUtc)return true;
 bool changed=false;bool updated[kWriteCapacity]{};
 for(size_t i=0;i<kWriteCapacity;++i)if(writes[i].used&&!writes[i].createdAtUtc){
  writes[i].createdAtUtc=nowUtc;updated[i]=true;changed=true;
 }
 if(!changed||saveWrites()){needsBackfill=false;return true;}
 for(size_t i=0;i<kWriteCapacity;++i)if(updated[i])writes[i].createdAtUtc=0;
 Serial.println("[wifi-write] legacy timestamp migration failed");
 return false;
}

bool uuidValid(const char* s){
 if(strlen(s)!=36)return false;
 for(size_t i=0;i<36;++i){bool dash=i==8||i==13||i==18||i==23;
  if(dash?(s[i]!='-'):(!isxdigit((unsigned char)s[i])))return false;}
 return true;
}

int findWrite(const char* id,const char* token){
 uint8_t packedId[16],service[16];
 if(!packId(id,packedId,true)||!packId(token,service,false))return -1;
 for(size_t i=0;i<kWriteCapacity;++i)
  if(writes[i].used&&!memcmp(writes[i].id,packedId,16)&&!memcmp(writes[i].token,service,16))return i;
 return -1;
}
const char* writeConflict(const PersistRecord& record,const char* path,const uint8_t* digest){
 if(strcmp(record.path,path))return "REQUEST_ID_CONFLICT";
 // 旧记录没有摘要，只能查询历史结果，不能把任意参数复用误报成成功。
 if(record.hasBodyHash!=1)return "REQUEST_BODY_UNKNOWN";
 return memcmp(record.bodyHash,digest,32)?"REQUEST_ID_CONFLICT":nullptr;
}
int beginWrite(const char* id,const char* token,const char* path,const uint8_t* digest,uint32_t now){
 const uint32_t nowUtc=trustedUtcNow();
 // Older snapshots have no UTC field and therefore need a conservative one-time
 // migration. Starting their retention clock when trusted time first becomes
 // available preserves one full retry window without resetting it on every boot.
 if(!backfillMissingWriteTimes(nowUtc))return -1;
 int slot=-1;
 for(size_t i=0;i<kWriteCapacity;++i)if(!writes[i].used){slot=i;break;}
 if(slot<0){
  // 恢复记录仍可能对应 App 保存的待确认请求；重启后至少保留完整去重窗口，
  // 不因 boot=0 就立即覆盖，避免已执行命令被相同 requestId 再次执行。
  for(size_t i=0;i<kWriteCapacity;++i)
   if(!writeRuntime[i].currentBoot&&writeExpired(i,now,nowUtc)){slot=i;break;}
 }
 if(slot<0){
  for(size_t i=0;i<kWriteCapacity;++i)if(writeExpired(i,now,nowUtc)){slot=i;break;}
 }
 // 终态也可能丢失 ACK，不能在保护期内提前淘汰；否则同编号重试会重复执行。
 if(slot<0)return -2;
 PersistRecord next{};
 if(!packId(id,next.id,true)||!packId(token,next.token,false))return -1;
 strncpy(next.path,path,sizeof(next.path)-1);next.createdAtUtc=nowUtc;next.used=1;
 memcpy(next.bodyHash,digest,sizeof(next.bodyHash));next.hasBodyHash=1;
 const auto previous=writes[slot];
 writes[slot]=next;
 if(!saveWrites()){writes[slot]=previous;return -1;}
 writeRuntime[slot]={now,true};
 if(!nowUtc)needsBackfill=true;
 return slot;
}
void completeWrite(int slot,uint16_t code){
 if(slot<0||size_t(slot)>=kWriteCapacity)return;
 writes[slot].code=code;
 saveWrites();
}
}

void wifiControlServiceBegin() {
  if (!commandMutex) commandMutex = xSemaphoreCreateMutex();
  if (!commandMutex) {
    Serial.println("[wifi-control] command mutex create failed");
    return;
  }
  loadWrites();
  Serial.printf("[wifi-control] command channel ready mutex=%p persistenceLoaded=%d\n",
                static_cast<void*>(commandMutex), persistLoaded ? 1 : 0);
}

void wifiControlServiceUpdate() {
  if (otaManagerIsActive()) return;
  wifiBindingUpdate();
  static uint32_t lastMutexAttempt = 0;
  const uint32_t now = millis();
  if (!commandMutex && uint32_t(now - lastMutexAttempt) >= 5000UL) {
    lastMutexAttempt = now;
    commandMutex = xSemaphoreCreateMutex();
    if (commandMutex) Serial.println("[wifi-control] command mutex recovered");
  }
  if (persistLoaded) {
    static uint32_t lastBackfillAttempt = 0;
    static bool backfillFailed = false;
    if ((!backfillFailed || uint32_t(now - lastBackfillAttempt) >= 5000UL) &&
        commandMutex && xSemaphoreTake(commandMutex, 0) == pdTRUE) {
      if (!needsBackfill || backfillMissingWriteTimes(trustedUtcNow())) {
        backfillFailed = false;
      } else {
        backfillFailed = true;
        lastBackfillAttempt = now;
      }
      xSemaphoreGive(commandMutex);
    }
    return;
  }
  static uint32_t lastRestoreAttempt = 0;
  if (uint32_t(now - lastRestoreAttempt) < 5000UL) return;
  lastRestoreAttempt = now;
  if (commandMutex && xSemaphoreTake(commandMutex, 0) == pdTRUE) {
    loadWrites();
    xSemaphoreGive(commandMutex);
  }
}

bool wifiControlServiceCommand(const char* token,const char* requestId,const char* path,const char* body,uint32_t issuedAtMs,uint16_t* statusCode,String* responseBody){
 if(!statusCode||!responseBody||!commandMutex){
  Serial.printf("[mqtt-cmd] precheck failed status=%d body=%d mutex=%p\n",
                statusCode?1:0,responseBody?1:0,(void*)commandMutex);
  return false;
 }
 CommandGuard commandGuard;if(!commandGuard.valid)return false;
 if(!persistLoaded){*statusCode=503;*responseBody="{\"error\":\"DEDUP_UNAVAILABLE\"}";return true;}
 const uint32_t now=millis();
 const auto auth=wifiBindingAuthorize(token,now);
 if(!auth.valid||auth.pending){*statusCode=401;*responseBody="{\"error\":\"BINDING_INVALID\"}";return true;}
 if(!uuidValid(requestId)){*statusCode=400;*responseBody="{\"error\":\"INVALID_REQUEST_ID\"}";return true;}
 const bool controlPath=!strcmp(path,"/api/auto")||!strcmp(path,"/api/timed")||!strcmp(path,"/api/test-fan")||!strcmp(path,"/api/lockoff");
 const bool settingsPath=!strcmp(path,"/api/settings");
 const bool leaseReleasePath=!strcmp(path,"/api/lease");
 if((!controlPath&&!settingsPath&&!leaseReleasePath)||!body||strlen(body)>256){*statusCode=400;*responseBody="{\"error\":\"INVALID_REQUEST\"}";return true;}
 uint8_t digest[32];
 if(mbedtls_sha256(reinterpret_cast<const uint8_t*>(body),strlen(body),digest,0)!=0){*statusCode=503;*responseBody="{\"error\":\"DEDUP_UNAVAILABLE\"}";return true;}
 // 去重身份使用 serviceId：凭据轮换后 requestId 保护不丢失。
 const int existing=findWrite(requestId,auth.serviceId);
 if(existing>=0){
  const char* conflict=writeConflict(writes[existing],path,digest);
  if(conflict){*statusCode=409;*responseBody=String("{\"error\":\"")+conflict+"\"}";return true;}
  if(writes[existing].code==0){*statusCode=409;*responseBody=writeRuntime[existing].currentBoot?"{\"error\":\"REQUEST_IN_PROGRESS\"}":"{\"error\":\"REQUEST_UNKNOWN\"}";return true;}
  if(writes[existing].code<400){*statusCode=200;*responseBody="{\"ok\":true,\"duplicate\":true}";return true;}
  *statusCode=writes[existing].code;*responseBody="{\"error\":\"DUPLICATE\"}";return true;
 }
 // 两阶段握手（prepare→execute）要走两次 App↔gateway↔MQTT↔设备 往返，
 // 实测单次 400-800 ms。原来 1 秒窗口装不下这个往返，导致 COMMAND_EXPIRED
 // 频繁出现，表现为"点了没反应/闪烁/重试"。防重放仍由 requestId 去重
 // （10 分钟窗口）与 HMAC freshnessProof 保证，放宽时限不影响安全性。
 if(uint32_t(now-issuedAtMs)>3000){*statusCode=409;*responseBody="{\"error\":\"COMMAND_EXPIRED\"}";return true;}
 if(otaManagerIsActive()){*statusCode=423;*responseBody="{\"error\":\"OTA_BUSY\"}";return true;}
 if(!leaseReleasePath&&!wifiControlLeaseAcquire(auth.tokenId,now)){*statusCode=423;*responseBody="{\"error\":\"WIFI_IN_USE\"}";return true;}
 if(!rateAllowed(auth.tokenId,now)){*statusCode=429;*responseBody="{\"error\":\"RATE_LIMITED\"}";return true;}
 const int pendingSlot=beginWrite(requestId,auth.serviceId,path,digest,now);
 if(pendingSlot==-2){*statusCode=429;*responseBody="{\"error\":\"DEDUP_WINDOW_FULL\"}";return true;}
 if(pendingSlot<0){*statusCode=503;*responseBody="{\"error\":\"DEDUP_UNAVAILABLE\"}";return true;}
 if(leaseReleasePath){
  if(strcmp(body,"action=release")){completeWrite(pendingSlot,400);*statusCode=400;*responseBody="{\"error\":\"INVALID_LEASE_ACTION\"}";return true;}
  wifiControlLeaseRelease(auth.tokenId);
  completeWrite(pendingSlot,200);
  *statusCode=200;*responseBody="{\"released\":true}";return true;
 }
 ControlApiRequest request;request.method="POST";request.path=path;request.body=body;
 const String& bodyText=request.body;
 if(bodyText.length()!=strlen(body)){completeWrite(pendingSlot,503);*statusCode=503;*responseBody="{\"error\":\"RESOURCE_BUSY\"}";return true;}
 const String profile=formValue(bodyText,"profile");
 if(profile.length()&&!settingsStoreParseProfile(profile,&request.profile)){
  completeWrite(pendingSlot,400);*statusCode=400;*responseBody="{\"error\":\"INVALID_PROFILE\"}";return true;
 }
 request.hasDeadline=true;request.issuedAtMs=issuedAtMs;request.maxAgeMs=3000;
 request.mode=formValue(bodyText,"mode");request.stage=formValue(bodyText,"stage");
 request.replace=formValue(bodyText,"replace")=="1";request.switchProfile=formValue(bodyText,"switchProfile")=="1";
 if(settingsPath){
  request.hasSettings=true;
  request.settings=settingsStoreGet(request.profile);
  const bool valid=controlApiParseTimeValue(formValue(bodyText,"startupCooldownMs"),false,&request.settings.startupCooldownMs)&&
   controlApiParseTimeValue(formValue(bodyText,"leaveConfirmMs"),true,&request.settings.leaveConfirmMs)&&
   controlApiParseTimeValue(formValue(bodyText,"autoExhaustMs"),false,&request.settings.autoExhaustMs)&&
   controlApiParseTimeValue(formValue(bodyText,"manualExhaustMs"),false,&request.settings.manualExhaustMs)&&
   controlApiParseTimeValue(formValue(bodyText,"pauseMs"),false,&request.settings.pauseMs);
  const String activityDuration=formValue(bodyText,"activityMinDurationMs");
  const String activityTriggers=formValue(bodyText,"activityMinTriggers");
  const bool activityValid=(activityDuration.length()==0||controlApiParseTimeValue(activityDuration,false,&request.settings.activityMinDurationMs))&&
   (activityTriggers.length()==0||controlApiParseActivityTriggerCount(activityTriggers,&request.settings.activityMinTriggers));
  if(!valid||!activityValid){completeWrite(pendingSlot,400);*statusCode=400;*responseBody="{\"error\":\"INVALID_SETTINGS\"}";return true;}
 }
 auto result=controlApiDispatch(request);
 completeWrite(pendingSlot,result.statusCode);
 *statusCode=result.statusCode;*responseBody=std::move(result.body);
 return true;
}
#endif
