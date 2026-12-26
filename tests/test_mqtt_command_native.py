"""原生执行真实两阶段处理和回执编码；用内存替身隔离网络、JSON 解码和设备。"""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class MqttCommandTest(unittest.TestCase):
    def test_receive_buffer_and_ack(self):
        source = (ROOT / 'WifiMqttTransport.cpp').read_text()
        valid = source[source.index('bool validQueryId('):source.index('bool publishText(')]
        ack = source[source.index('bool publishAck('):source.index('bool publishQueryChunk(')]
        command = source[source.index('bool freshnessProof('):source.index('void eventHandler(')]
        harness = r'''
#include <cassert>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
using String = std::string;
const String id="00000001-abcd-4000-8000-000000000abc", token(43,'t'), path="/api/timed";
const String body=String("mode=test\n&x=")+String(243,'b');
String digestInput, wire, proof, errorBody;
bool authorized=true, hashOk=true, released=false, serviceOk=true;
int calls=0, encoded=0, enqueueFailures=0;
uint32_t millis(){return UINT32_MAX;}
struct {void println(const char*){} void printf(const char*,...){} } Serial;
struct {int getFreeHeap(){return 0;}} ESP;
constexpr int MALLOC_CAP_8BIT=0, MBEDTLS_MD_SHA256=1;
int heap_caps_get_largest_free_block(int){return 0;}
uint8_t freshnessKey[32];
const int* mbedtls_md_info_from_type(int){return &MBEDTLS_MD_SHA256;}
int mbedtls_md_hmac(const int*,const uint8_t*,size_t,const uint8_t* src,size_t n,uint8_t* out){
  digestInput.assign(reinterpret_cast<const char*>(src),n);
  for(int i=0;i<32;++i)out[i]=i%2?0xef:0x01;
  return hashOk?0:-1;
}
// 输入字符串只属于请求树；删除后继续借用会触发地址检查。
struct cJSON {
  std::map<String,cJSON> fields; String text; const char* valuestring=nullptr;
  int valueint=0; double valuedouble=0; cJSON* child=nullptr;
  void put(const char* key,const String& s){auto& v=fields[key];v.text=s;v.valuestring=v.text.c_str();}
};
cJSON* incoming=nullptr;
cJSON* cJSON_ParseWithLength(const char* data,size_t n){
  if(*data=='@')return incoming;
  errorBody.assign(data,n);return new cJSON;
}
void cJSON_Delete(cJSON* p){
  if(!p)return;
  if(p==incoming){released=true;incoming=nullptr;}
  delete p->child;delete p;
}
cJSON* cJSON_GetObjectItemCaseSensitive(cJSON* p,const char* key){
  auto it=p->fields.find(key);return it==p->fields.end()?nullptr:&it->second;
}
bool cJSON_IsString(const cJSON* p){return p&&p->valuestring;}
bool cJSON_IsNumber(const cJSON* p){return p&&!p->valuestring;}
bool cJSON_IsObject(const cJSON* p){return p!=nullptr;}
cJSON* cJSON_CreateObject(){++encoded;return new cJSON;}
bool cJSON_AddNumberToObject(cJSON*,const char*,int){return true;}
bool cJSON_AddStringToObject(cJSON*,const char*,const char*){return true;}
bool cJSON_AddItemToObject(cJSON* p,const char*,cJSON* v){p->child=v;return true;}
char* cJSON_PrintUnformatted(cJSON*){return errorBody.data();}
void cJSON_free(char*){}
const char* ackTopic="ack";
bool publishText(const char* topic,const char* data,int qos,bool retain){
  assert(topic==ackTopic&&qos==1&&!retain);wire=data;return true;
}
struct Auth {bool valid,pending;};
Auth wifiBindingAuthorize(const char* t,uint32_t){assert(t==token);return {authorized,false};}
bool wifiControlServiceCommand(const char* t,const char* r,const char* p,const char* b,
                               uint32_t issued,uint16_t* status,String* response){
  assert(released&&t==token&&r==id&&p==path&&b==body&&issued==millis());
  ++calls;*status=200;*response=R"({"ok":true})";return serviceOk;
}
''' + valid + ack + command + r'''
void run(const char* phase,bool retained=false,size_t n=1536,double stamp=UINT32_MAX,
         const String& request=id){
  released=false;wire.clear();incoming=new cJSON;
  incoming->fields["version"].valueint=2;
  incoming->put("requestId",request);incoming->put("path",path);incoming->put("body",body);
  incoming->put("token",token);incoming->put("phase",phase);
  incoming->put("challenge",proof);incoming->fields["issuedAtMs"].valuedouble=stamp;
  String packet(n+1,'@');handleCommand(packet.data(),n,retained);
  assert(released&&packet[n+1]==0);
}
int main(){
  for(int i=0;i<16;++i)proof+="01ef";
  assert(body.size()==256);run("prepare");
  const String expected=id+"\n"+token+"\n"+path+"\n"+body+"\n4294967295";
  assert(!calls&&!encoded&&digestInput==expected);
  const String header=R"({"version":2,"requestId":")"+id+R"(","status":")";
  assert(wire==header+R"(ready","httpStatus":200,"body":{"issuedAtMs":4294967295,"challenge":")"+proof+R"("}})");
  run("execute",false,expected.size());
  assert(calls==1&&!encoded&&digestInput==expected);
  assert(wire==header+R"(applied","httpStatus":200,"body":{"ok":true}})");
  run("execute",true);assert(wire.find("INVALID_COMMAND")!=String::npos);
  run("execute",false,1536,0,"bad");assert(wire.find("INVALID_COMMAND")!=String::npos);
  run("execute",false,expected.size()-1);assert(wire.find("RESOURCE_BUSY")!=String::npos);
  for(double invalid:{-1.,1.5,4294967296.}){
    run("execute",false,1536,invalid);assert(wire.find("FRESHNESS_REQUIRED")!=String::npos);
  }
  proof[0]='1';run("execute");assert(wire.find("COMMAND_EXPIRED")!=String::npos);proof[0]='0';
  authorized=false;run("prepare");assert(wire.find("BINDING_INVALID")!=String::npos);
  hashOk=false;run("execute");assert(wire.find("RESOURCE_BUSY")!=String::npos&&calls==1);
  hashOk=true;serviceOk=false;run("execute");assert(wire.find("RESOURCE_BUSY")!=String::npos&&calls==2);
  proof[0]='"';assert(!publishAck(id.c_str(),200,nullptr,proof.c_str(),0)&&enqueueFailures==1);
}
'''
        compiler = shutil.which('clang++') or shutil.which('c++')
        if not compiler:
            self.skipTest('需要 C++ 编译器')
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory)
            (path / 'test.cpp').write_text(harness)
            subprocess.run([compiler, '-std=c++17', '-fsanitize=address,undefined',
                            str(path / 'test.cpp'), '-o', str(path / 'test')], check=True)
            subprocess.run([str(path / 'test')], check=True)
