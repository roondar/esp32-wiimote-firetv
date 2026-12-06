#include <Arduino.h>
#include <WiFi.h>
#include <Preferences.h>
#include <PubSubClient.h>
#include <ESP32Wiimote.h>
#include <esp_http_client.h>
#include <time.h>
#include "remote_logic.h"

// Only the bedroom Fire TV is a command target. No HTTP server or ADB.
constexpr char target[]="https://192.168.1.56:8080";
constexpr uint32_t magic=0x57465431;
struct Config {
  uint32_t marker;
  char ssid[33], wifiPassword[65], token[513], cert[4097], ntp[128];
  char mqttHost[128], mqttUser[65], mqttPassword[129];
  uint16_t mqttPort;
  bool nativeHold, volume;
};
Config cfg{}, incoming{};
Preferences prefs;
ESP32Wiimote wiimote;
QueueHandle_t edgesQueue=nullptr;
portMUX_TYPE lock=portMUX_INITIALIZER_UNLOCKED;
struct Shared { uint32_t generation=1, buttons=0; bool bt=false, ready=false,batteryValid=false; uint8_t battery=0; };
Shared shared;
struct Edge {uint32_t generation, at; uint8_t index; bool down;};
Shared snapshot(){portENTER_CRITICAL(&lock);Shared s=shared;portEXIT_CRITICAL(&lock);return s;}
void disarm(){portENTER_CRITICAL(&lock);shared.ready=false;++shared.generation;portEXIT_CRITICAL(&lock);}
void btState(bool connected){portENTER_CRITICAL(&lock);shared.bt=connected;shared.buttons=0;shared.batteryValid=false;shared.ready=false;++shared.generation;portEXIT_CRITICAL(&lock);}
void reportState(uint32_t bits,uint8_t battery){portENTER_CRITICAL(&lock);shared.buttons=bits;if(battery||shared.batteryValid){shared.batteryValid=true;shared.battery=battery;}portEXIT_CRITICAL(&lock);}
bool arm(uint32_t generation){portENTER_CRITICAL(&lock);bool ok=shared.generation==generation && shared.bt;if(ok)shared.ready=true;portEXIT_CRITICAL(&lock);return ok;}

// A single task owns the TLS connection. No Bluetooth work waits for HTTPS.
esp_http_client_handle_t client=nullptr;
bool startHttp(){
  esp_http_client_config_t c{};
  c.url=target;c.cert_pem=cfg.cert;c.skip_cert_common_name_check=true; // Explicit device certificate trust, fixed target IP.
  c.timeout_ms=1200;c.keep_alive_enable=true;c.disable_auto_redirect=true;
  c.buffer_size=1024;c.buffer_size_tx=1024;
  client=esp_http_client_init(&c);
  return client!=nullptr;
}
void closeHttp(){if(client){esp_http_client_cleanup(client);client=nullptr;}}
int request(const char* path,const char* body=nullptr,bool get=false){
  if(WiFi.status()!=WL_CONNECTED || time(nullptr)<1700000000) return -1;
  if(!client&&!startHttp())return -1;
  char url[128];snprintf(url,sizeof(url),"%s%s",target,path);
  esp_http_client_set_url(client,url);
  esp_http_client_set_method(client,get?HTTP_METHOD_GET:HTTP_METHOD_POST);
  esp_http_client_set_header(client,"X-Api-Key","0987654321");
  esp_http_client_set_header(client,"X-Client-Token",cfg.token);
  esp_http_client_set_header(client,"Content-Type","application/json; charset=utf-8");
  esp_http_client_set_post_field(client,body?body:"",body?strlen(body):0);
  uint32_t start=millis();esp_err_t err=esp_http_client_perform(client);
  int status=err==ESP_OK?esp_http_client_get_status_code(client):-1;
  Serial.printf("HTTP %s status=%d elapsed_ms=%lu heap=%u\n",path,status,(unsigned long)(millis()-start),ESP.getFreeHeap());
  if(err!=ESP_OK){closeHttp();}
  return status;
}
bool success(int status){return status>=200&&status<300;}
bool sendKey(int i,const char* body=nullptr){return success(request(remote::keys[i].path,body));}
void directTask(void*){
  WiFi.persistent(false);WiFi.mode(WIFI_STA);WiFi.setAutoReconnect(true);WiFi.begin(cfg.ssid,cfg.wifiPassword);
  configTime(0,0,cfg.ntp);
  uint32_t synced=0,lastProbe=millis()-3000,lastWifi=millis(),holdStart=0,lastRepeat=0;
  int held=-1,pendingRelease=-1;bool authorized=false,firstRepeat=true,authRejected=false;
  for(;;){
    uint32_t now=millis(); Shared s=snapshot();
    if(WiFi.status()!=WL_CONNECTED || time(nullptr)<1700000000){
      if(synced||authorized){disarm();synced=0;authorized=false;held=-1;closeHttp();}
      if(now-lastWifi>=15000&&WiFi.status()!=WL_CONNECTED){WiFi.reconnect();lastWifi=now;}
      vTaskDelay(pdMS_TO_TICKS(50));continue;
    }
    if(!authorized){
      if(now-lastProbe<3000){vTaskDelay(pdMS_TO_TICKS(20));continue;}
      lastProbe=now;
      int status=request("/v1/FireTV/status",nullptr,true);
      if(status==401||status==403){if(!authRejected)Serial.println("ERROR pairing rejected; pair again using the PC tool");authRejected=true;}
      authorized=success(status);if(!authorized){vTaskDelay(pdMS_TO_TICKS(20));continue;}authRejected=false;
    }
    // Never replay presses after a lost connection. A potentially delivered keyDown
    // must be released before accepting further presses (including after a timeout).
    if(s.generation!=synced || !s.bt){
      held=-1;xQueueReset(edgesQueue);synced=0;
      if(pendingRelease>=0){if(sendKey(pendingRelease,"{\"keyActionType\":\"keyUp\"}"))pendingRelease=-1;else{authorized=false;disarm();continue;}}
      if(!s.bt){vTaskDelay(pdMS_TO_TICKS(20));continue;}
      if(!arm(s.generation))continue;synced=s.generation;
    }
    Edge e;
    if(xQueueReceive(edgesQueue,&e,0)==pdTRUE){
      s=snapshot();now=millis();
      if(e.generation!=synced||s.generation!=synced||!s.bt||!s.ready)continue;
      if(remote::elapsed(now,e.at,remote::maxAge)){disarm();continue;}
      int i=e.index;if(i<0||size_t(i)>=remote::count)continue;
      if(!e.down){
        if(i==held)held=-1;
        if(i==pendingRelease){if(sendKey(i,"{\"keyActionType\":\"keyUp\"}"))pendingRelease=-1;else{authorized=false;disarm();}}
      } else {
        if((i==4||i==5)&&!cfg.volume)continue;
        if(pendingRelease>=0){if(!sendKey(pendingRelease,"{\"keyActionType\":\"keyUp\"}")){authorized=false;disarm();continue;}pendingRelease=-1;}
        held=-1;
        bool native=cfg.nativeHold&&remote::keys[i].nativeHold;
        // Record before sending: the server may accept a request whose response is lost.
        if(native)pendingRelease=i;
        bool ok=sendKey(i,native?"{\"keyActionType\":\"keyDown\"}":nullptr);
        if(!ok){authorized=false;disarm();continue;}
        if(remote::keys[i].repeat){held=i;holdStart=e.at;lastRepeat=millis();firstRepeat=true;}
      }
    }
    s=snapshot();now=millis();
    if(held>=0){
      if(!s.bt||s.generation!=synced||!remote::repeatAllowed(held,s.buttons,now,holdStart)){
        held=-1;
        if(pendingRelease>=0){if(sendKey(pendingRelease,"{\"keyActionType\":\"keyUp\"}"))pendingRelease=-1;else{authorized=false;disarm();}}
      }else if(pendingRelease<0&&remote::elapsed(now,lastRepeat,firstRepeat?remote::initialDelay:remote::repeatDelay)){
        lastRepeat=now;firstRepeat=false;
        if(!sendKey(held)){held=-1;authorized=false;disarm();}
      }
    }
    vTaskDelay(1);
  }
}

// Optional diagnostic-only MQTT: separate task and namespace, no button commands.
void mqttTask(void*){
  WiFiClient tcp; PubSubClient mqtt(tcp);tcp.setConnectionTimeout(1000);
  mqtt.setServer(cfg.mqttHost,cfg.mqttPort);mqtt.setKeepAlive(10);mqtt.setSocketTimeout(1);mqtt.setBufferSize(768);
  const char* connected="wiimote_direct/1/status/connected";
  const char* battery="wiimote_direct/1/status/battery";
  char id[40];snprintf(id,sizeof(id),"wiimote-direct-%012llx",(unsigned long long)ESP.getEfuseMac());
  uint32_t last=millis()-3000,published=0;int lastBattery=-1;bool lastBt=false,initial=true;
  for(;;){
    uint32_t now=millis();
    if(WiFi.status()!=WL_CONNECTED){tcp.stop();initial=true;vTaskDelay(pdMS_TO_TICKS(100));continue;}
    if(!mqtt.connected()){
      if(now-last>=3000){last=now;
        if(mqtt.connect(id,cfg.mqttUser[0]?cfg.mqttUser:nullptr,cfg.mqttUser[0]?cfg.mqttPassword:nullptr,connected,0,true,"false",true)){
          bool ok=mqtt.publish("homeassistant/binary_sensor/wiimote_direct/connected/config","{\"name\":\"Connected\",\"unique_id\":\"wiimote_direct_connected\",\"state_topic\":\"wiimote_direct/1/status/connected\",\"payload_on\":\"true\",\"payload_off\":\"false\",\"device_class\":\"connectivity\",\"device\":{\"identifiers\":[\"wiimote_direct\"],\"name\":\"WiiMote Direct\"}}",true);
          ok=ok&&mqtt.publish("homeassistant/sensor/wiimote_direct/battery/config","{\"name\":\"Battery\",\"unique_id\":\"wiimote_direct_battery\",\"state_topic\":\"wiimote_direct/1/status/battery\",\"unit_of_measurement\":\"%\",\"device_class\":\"battery\",\"device\":{\"identifiers\":[\"wiimote_direct\"],\"name\":\"WiiMote Direct\"}}",true);
          if(!ok)tcp.stop();initial=true;
        }
      }vTaskDelay(pdMS_TO_TICKS(30));continue;
    }
    if(!mqtt.loop()){tcp.stop();initial=true;continue;}
    Shared s=snapshot();bool ok=true;
    if(initial||lastBt!=s.bt||now-published>=5000){ok=mqtt.publish(connected,s.bt?"true":"false",true);lastBt=s.bt;published=now;}
    if(s.batteryValid&&(initial||lastBattery!=s.battery)){char n[5];snprintf(n,sizeof(n),"%u",unsigned(s.battery));ok=ok&&mqtt.publish(battery,n,true);lastBattery=s.battery;}
    if(!s.bt)lastBattery=-1;
    initial=false;if(!ok){tcp.stop();initial=true;}vTaskDelay(pdMS_TO_TICKS(50));
  }
}

// Physical USB provisioning only. Single NVS record, credentials never echoed.
char line[6144];size_t used=0;bool overflow=false;
bool copyField(char* dst,size_t n,const char* src){size_t len=strlen(src);if(len>=n)return false;memcpy(dst,src,len+1);return true;}
bool flag(const char* s){return !strcmp(s,"0")||!strcmp(s,"1");}
void configure(char* input){
  char* f[11];char* p=input;
  for(int i=0;i<11;++i){f[i]=p;char* next=strchr(p,'\t');if(i<10){if(!next){Serial.println("ERROR field count");return;}*next=0;p=next+1;}else if(next){Serial.println("ERROR field count");return;}}
  memset(&incoming,0,sizeof(incoming));char* end=nullptr;long port=strtol(f[7],&end,10);
  if(!f[0][0]||!f[2][0]||!f[3][0]||!f[4][0]||!f[7][0]||*end||port<1||port>65535||!flag(f[9])||!flag(f[10])||(!f[6][0]&&f[8][0])||
     !copyField(incoming.ssid,sizeof(incoming.ssid),f[0])||!copyField(incoming.wifiPassword,sizeof(incoming.wifiPassword),f[1])||!copyField(incoming.token,sizeof(incoming.token),f[2])||!copyField(incoming.cert,sizeof(incoming.cert),f[3])||!copyField(incoming.ntp,sizeof(incoming.ntp),f[4])||!copyField(incoming.mqttHost,sizeof(incoming.mqttHost),f[5])||!copyField(incoming.mqttUser,sizeof(incoming.mqttUser),f[6])||!copyField(incoming.mqttPassword,sizeof(incoming.mqttPassword),f[8])){Serial.println("ERROR invalid configuration");return;}
  for(char* q=incoming.cert;*q;++q)if(*q=='|')*q='\n';
  if(strncmp(incoming.cert,"-----BEGIN CERTIFICATE-----",27)||!strstr(incoming.cert,"-----END CERTIFICATE-----")){Serial.println("ERROR certificate");return;}
  incoming.marker=magic;incoming.mqttPort=port;incoming.nativeHold=f[9][0]=='1';incoming.volume=f[10][0]=='1';
  if(prefs.putBytes("config",&incoming,sizeof(incoming))!=sizeof(incoming)){Serial.println("ERROR NVS write");return;}
  memset(&incoming,0,sizeof(incoming));Serial.println("OK configuration saved; restarting");Serial.flush();delay(100);ESP.restart();
}
void serialControl(){
  for(int i=0;i<128&&Serial.available();++i){char c=Serial.read();if(c=='\r')continue;if(c=='\n'){
    line[used]=0;if(overflow)Serial.println("ERROR line too long");else if(!strncmp(line,"SET\t",4))configure(line+4);else if(!strcmp(line,"STATUS")){Shared s=snapshot();Serial.printf("STATUS configured=%d wifi=%d bt=%d ready=%d heap=%u min_heap=%u\n",cfg.marker==magic,int(WiFi.status()),s.bt,s.ready,ESP.getFreeHeap(),ESP.getMinFreeHeap());}
    memset(line,0,sizeof(line));used=0;overflow=false;
  }else if(used<sizeof(line)-1)line[used++]=c;else overflow=true;}
}
void setup(){
  Serial.begin(115200);if(!prefs.begin("wm-firetv",false)){Serial.println("ERROR NVS init");return;}
  if(prefs.getBytesLength("config")==sizeof(cfg))prefs.getBytes("config",&cfg,sizeof(cfg));
  if(cfg.marker!=magic){Serial.println("READY unconfigured; use provision.py");return;}
  ESP32Wiimote::setLogLevel(kWiimoteLogWarning);if(!wiimote.init()){Serial.println("ERROR Bluetooth init");return;}
  wiimote.addFilter(FilterAction::Ignore,kFilterAccel|kFilterNunchukStick);
  edgesQueue=xQueueCreate(32,sizeof(Edge));if(!edgesQueue||xTaskCreatePinnedToCore(directTask,"lightning",8192,nullptr,1,nullptr,0)!=pdPASS){Serial.println("ERROR direct task allocation");if(edgesQueue){vQueueDelete(edgesQueue);edgesQueue=nullptr;}return;}
  if(cfg.mqttHost[0]&&xTaskCreatePinnedToCore(mqttTask,"diagnostics",6144,nullptr,1,nullptr,0)!=pdPASS)Serial.println("WARN MQTT task allocation failed; direct control remains active");
  Serial.println("READY; press 1+2 to pair WiiMote");
}
void loop(){
  serialControl();if(!edgesQueue){delay(10);return;}wiimote.task();
  static bool connected=false,baseline=false,wasReady=false;static uint32_t localGeneration=0,lastBatteryRequest=0;static remote::Edges edges;
  bool current=ESP32Wiimote::isConnected();
  if(current!=connected){connected=current;btState(current);baseline=false;if(current){ESP32Wiimote::requestBatteryUpdate();lastBatteryRequest=millis();}}
  Shared observed=snapshot();if(baseline&&(observed.generation!=localGeneration||(observed.ready&&!wasReady)))edges.reset(edges.previous);
  localGeneration=observed.generation;wasReady=observed.ready;
  while(wiimote.available()>0){
    if(!connected)continue;uint32_t bits=static_cast<uint32_t>(wiimote.getButtonState());Shared s=snapshot();
    if(!baseline){edges.reset(bits);baseline=true;}else if(s.generation!=localGeneration||(s.ready&&!wasReady))edges.reset(edges.previous);
    localGeneration=s.generation;wasReady=s.ready;
    uint32_t changed=edges.update(bits);reportState(bits,ESP32Wiimote::getBatteryLevel());
    if(s.bt&&s.ready)for(uint8_t i=0;i<remote::count;++i)if(changed&remote::keys[i].mask){Edge e{s.generation,millis(),i,(bits&remote::keys[i].mask)!=0};if(xQueueSend(edgesQueue,&e,0)!=pdTRUE){disarm();break;}}
  }
  if(connected&&millis()-lastBatteryRequest>=30000){ESP32Wiimote::requestBatteryUpdate();lastBatteryRequest=millis();}
  delay(2);
}
