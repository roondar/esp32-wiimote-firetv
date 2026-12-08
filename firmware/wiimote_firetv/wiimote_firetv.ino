#include <Arduino.h>
#include <WiFi.h>
#include <esp_wifi.h>
#include <Preferences.h>
#include <PubSubClient.h>
#include <ESP32Wiimote.h>
#include <esp_http_client.h>
#include <time.h>
#include <lwip/sockets.h>
#include <lwip/inet.h>
#include <fcntl.h>
#include <errno.h>
#include "remote_logic.h"
#include "pin_policy.h"
#include "perf_policy.h"
#include <esp_heap_caps.h>
#include <mbedtls/ssl.h>
#include <mbedtls/x509_crt.h>
#include <mbedtls/sha256.h>
#include <sdkconfig.h>

#if !defined(CONFIG_MBEDTLS_CERTIFICATE_BUNDLE) || !CONFIG_MBEDTLS_CERTIFICATE_BUNDLE
#error "Pinned TLS requires ESP-IDF's certificate configuration hook"
#endif

// Only the bedroom Fire TV is a command target. No HTTP server or ADB.
constexpr char target[]="https://192.168.1.56:8080";
constexpr char dialTarget[]="http://192.168.1.56:8009/apps/FireTVRemote";
constexpr uint32_t magic=0x57465431;
// Generic ESP32 boards often have an active-high user LED on GPIO2.
// Override for other board variants; a negative pin disables the indicator.
#ifndef WIFI_STATUS_LED_PIN
#define WIFI_STATUS_LED_PIN 2
#endif
#ifndef WIFI_STATUS_LED_ACTIVE_HIGH
#define WIFI_STATUS_LED_ACTIVE_HIGH 1
#endif
constexpr int wifiLedPin=WIFI_STATUS_LED_PIN;
constexpr bool wifiLedActiveHigh=WIFI_STATUS_LED_ACTIVE_HIGH!=0;
struct Config {
  uint32_t marker;
  char ssid[33], wifiPassword[65], token[513], cert[4097], ntp[128];
  char mqttHost[128], mqttUser[65], mqttPassword[129];
  uint16_t mqttPort;
  bool nativeHold, volume;
};
Config cfg{}, incoming{};
// Separate NVS key keeps the existing credential record binary-compatible.
constexpr char ntpSecondaryKey[]="ntp_secondary";
char ntpSecondary[remote::ntpHostCapacity]{};
constexpr char wifiFastKey[]="wifi_fast";
bool wifiFastConfigured=false, wifiFastActive=false;
Preferences prefs;
ESP32Wiimote wiimote;
QueueHandle_t edgesQueue=nullptr;
portMUX_TYPE lock=portMUX_INITIALIZER_UNLOCKED;
struct Shared { uint32_t generation=1, buttons=0, demand=0, demandAt=0, demandGeneration=0; int demandKey=-1; bool bt=false, ready=false,batteryValid=false, perfReuse=true, perfSleep=false, perfHeartbeat=perf::defaultHeartbeat, nativeHold=false; uint32_t perfIdleMs=perf::defaultIdleMs; uint8_t battery=0; };
Shared shared;
struct Edge {uint32_t generation, at; uint8_t index; bool down;};
// Keep these declarations after their types, before Arduino's generated prototypes.
Shared snapshot();
bool beginRecovery(const Edge& edge);
Shared snapshot(){portENTER_CRITICAL(&lock);Shared s=shared;portEXIT_CRITICAL(&lock);return s;}
void disarm(){portENTER_CRITICAL(&lock);shared.ready=false;++shared.generation;portEXIT_CRITICAL(&lock);}
void btState(bool connected){portENTER_CRITICAL(&lock);shared.bt=connected;shared.buttons=0;shared.batteryValid=false;shared.ready=false;++shared.generation;portEXIT_CRITICAL(&lock);}
void reportState(uint32_t bits,uint8_t battery){portENTER_CRITICAL(&lock);shared.buttons=bits;if(battery||shared.batteryValid){shared.batteryValid=true;shared.battery=battery;}portEXIT_CRITICAL(&lock);}
void recordDemand(uint32_t generation,uint32_t at,int key){
  portENTER_CRITICAL(&lock);
  if(shared.bt&&!shared.ready&&shared.generation==generation){
    ++shared.demand;shared.demandAt=at;shared.demandGeneration=generation;shared.demandKey=key;
  }
  portEXIT_CRITICAL(&lock);
}
// Transfer a fresh, unsent physical press into the recovery generation.
bool beginRecovery(const Edge& edge){
  portENTER_CRITICAL(&lock);
  bool ok=shared.bt&&shared.ready&&shared.generation==edge.generation;
  if(ok){
    shared.ready=false;++shared.generation;++shared.demand;
    shared.demandAt=edge.at;shared.demandGeneration=shared.generation;shared.demandKey=edge.index;
  }
  portEXIT_CRITICAL(&lock);
  return ok;
}
bool arm(uint32_t generation){portENTER_CRITICAL(&lock);bool ok=shared.generation==generation && shared.bt;if(ok)shared.ready=true;portEXIT_CRITICAL(&lock);return ok;}

// A single network task owns the HTTP handle and all transport diagnostics.
struct RequestTrace {
  uint32_t start=0, connectedAt=0, sentAt=0, headerAt=0, finishAt=0;
  bool connected=false, headersSent=false, header=false, finished=false, disconnected=false, leafSeen=false;
};
RequestTrace trace;
esp_http_client_handle_t http=nullptr;
bool socketOpen=false, activeReuse=true, activeSleep=false, lastConnectUnavailable=false;
uint32_t lastHttpUse=0, activeIdleMs=perf::defaultIdleMs;
bool activeHeartbeat=perf::defaultHeartbeat;
bool initialSleepApplied=false;
#if defined(CONFIG_ESP_TLS_CLIENT_SESSION_TICKETS) && CONFIG_ESP_TLS_CLIENT_SESSION_TICKETS
constexpr bool sessionCache=true;
#else
constexpr bool sessionCache=false;
#endif

esp_err_t traceHttp(esp_http_client_event_t* e){
  switch(e->event_id){
    case HTTP_EVENT_ON_CONNECTED: trace.connected=true;trace.connectedAt=millis();socketOpen=true;break;
    case HTTP_EVENT_HEADERS_SENT: trace.headersSent=true;trace.sentAt=millis();break;
    case HTTP_EVENT_ON_HEADER: if(!trace.header){trace.header=true;trace.headerAt=millis();}break;
    case HTTP_EVENT_ON_FINISH: trace.finished=true;trace.finishAt=millis();break;
    case HTTP_EVENT_DISCONNECTED: trace.disconnected=true;socketOpen=false;break;
    default: break;
  }
  return ESP_OK;
}
void closeHttp(){
  if(http){esp_http_client_cleanup(http);http=nullptr;}
  socketOpen=false;
}
void setIdle(uint32_t limit){
  portENTER_CRITICAL(&lock);shared.perfIdleMs=limit;portEXIT_CRITICAL(&lock);
}
void setHeartbeat(bool enabled){
  portENTER_CRITICAL(&lock);shared.perfHeartbeat=enabled;portEXIT_CRITICAL(&lock);
}
void setPerf(bool changeReuse,bool enabled){
  portENTER_CRITICAL(&lock);
  if(changeReuse)shared.perfReuse=enabled;else shared.perfSleep=enabled;
  portEXIT_CRITICAL(&lock);
}
bool pairingRejected=false, certificateRejected=false;
mbedtls_x509_crt pinnedCert;
uint8_t expectedPin[pin::digestSize]{};
bool pinReady=false;

// Parse the existing single PEM from NVS; no format or credential migration.
bool initPin(){
  mbedtls_x509_crt_init(&pinnedCert);
  size_t len=strnlen(cfg.cert,sizeof(cfg.cert));
  if(!len||len==sizeof(cfg.cert))return false;
  int ret=mbedtls_x509_crt_parse(&pinnedCert,
    reinterpret_cast<const unsigned char*>(cfg.cert),len+1);
  if(ret!=0||pinnedCert.next||!pinnedCert.raw.p||!pinnedCert.raw.len||
     mbedtls_sha256(pinnedCert.raw.p,pinnedCert.raw.len,expectedPin,0)!=0){
    mbedtls_x509_crt_free(&pinnedCert);return false;
  }
  Serial.println("TLS: provisioned leaf SHA-256 pin loaded");
  return true;
}

// The TLS stack still enforces proof of possession and certificate checks.
// A non-self-signed pinned leaf does not need a publicly trusted CA.
int verifyPinned(void*,mbedtls_x509_crt* cert,int depth,uint32_t* flags){
  if(!flags||!cert||!pinReady)return MBEDTLS_ERR_X509_FATAL_ERROR;
  bool matches=false;
  if(depth==0){
    trace.leafSeen=true;
    uint8_t digest[pin::digestSize]{};
    matches=cert->raw.p&&cert->raw.len&&
      mbedtls_sha256(cert->raw.p,cert->raw.len,digest,0)==0&&pin::equalDigest(expectedPin,digest);
  }
  uint32_t original=*flags;
  if(!pin::accept(depth,matches,original,MBEDTLS_X509_BADCERT_NOT_TRUSTED)){
    certificateRejected=true;
    Serial.printf("TLS pin verification rejected depth=%d flags=0x%08lx leaf_match=%d utc=%lld\n",
      depth,(unsigned long)original,int(matches),(long long)time(nullptr));
    return MBEDTLS_ERR_X509_FATAL_ERROR;
  }
  *flags=original&~uint32_t(MBEDTLS_X509_BADCERT_NOT_TRUSTED);
  return 0;
}

// ESP-IDF invokes this hook on every new TLS configuration. Keep REQUIRED,
// install a non-null CA pointer and our exact-leaf verification callback.
// No system certificate bundle, VERIFY_NONE or VERIFY_OPTIONAL fallback.
esp_err_t attachPin(void* config){
  if(!config||!pinReady)return ESP_FAIL;
  auto* ssl=static_cast<mbedtls_ssl_config*>(config);
  mbedtls_ssl_conf_authmode(ssl,MBEDTLS_SSL_VERIFY_REQUIRED);
  mbedtls_ssl_conf_ca_chain(ssl,&pinnedCert,nullptr);
  mbedtls_ssl_conf_verify(ssl,verifyPinned,nullptr);
  return ESP_OK;
}
bool success(int status){return status>=200&&status<300;}
bool openHttp(){
  esp_http_client_config_t options{};
  options.url=target;options.crt_bundle_attach=attachPin;
  options.skip_cert_common_name_check=true;
  options.timeout_ms=1200;options.keep_alive_enable=activeReuse;options.disable_auto_redirect=true;
  // TCP probes detect dead peers; they are not HTTP requests and cannot wake the TV.
  options.keep_alive_idle=15;options.keep_alive_interval=5;options.keep_alive_count=3;
  options.max_authorization_retries=-1;options.buffer_size=1024;options.buffer_size_tx=1024;
  options.event_handler=traceHttp;
#if defined(CONFIG_ESP_TLS_CLIENT_SESSION_TICKETS) && CONFIG_ESP_TLS_CLIENT_SESSION_TICKETS
  // Only resume a session held by this same pinned client, never across devices.
  options.save_client_session=activeReuse;
#endif
  http=esp_http_client_init(&options);
  if(!http)return false;
  if(esp_http_client_set_header(http,"X-Api-Key","0987654321")!=ESP_OK||
     esp_http_client_set_header(http,"X-Client-Token",cfg.token)!=ESP_OK){
    closeHttp();return false;
  }
  return true;
}
int request(const char* path,const char* body=nullptr,bool get=false,int32_t queueMs=-1){
  lastConnectUnavailable=false;
  if(WiFi.status()!=WL_CONNECTED || time(nullptr)<1700000000 ||
     pairingRejected || certificateRejected || !pinReady){closeHttp();return -1;}
  if(http&&(!activeReuse||perf::idleExpired(millis(),lastHttpUse,activeIdleMs)))closeHttp();
  trace=RequestTrace{};trace.start=millis();
  bool hadHandle=http!=nullptr,wasOpen=socketOpen;
  if(!http&&!openHttp()){Serial.println("ERROR HTTPS client allocation");return -1;}
  char url[128];snprintf(url,sizeof(url),"%s%s",target,path);
  // Reset the parser and body explicitly for the next request on a reused handle.
  auto checked=[](const char* step,esp_err_t result){
    if(result!=ESP_OK)Serial.printf("HTTP setup failed step=%s err=%s\n",step,esp_err_to_name(result));
    return result==ESP_OK;
  };
  perf::Payload payload=perf::payload(get,body);
  bool configured=checked("url",esp_http_client_set_url(http,url)) &&
    checked("prepare",esp_http_client_prepare(http)) &&
    checked("method",esp_http_client_set_method(http,get?HTTP_METHOD_GET:HTTP_METHOD_POST)) &&
    checked("connection",esp_http_client_set_header(http,"Connection",activeReuse?"keep-alive":"close")) &&
    checked("content-type",esp_http_client_set_header(http,"Content-Type","application/json; charset=utf-8")) &&
    checked("payload",esp_http_client_set_post_field(http,payload.data,payload.size));
  if(!configured){closeHttp();return -1;}
  esp_err_t err=esp_http_client_perform(http);
  int received=esp_http_client_get_status_code(http);
  int status=err==ESP_OK||((received==401||received==403)&&trace.header)?received:-1;
  bool complete=err==ESP_OK&&trace.finished&&esp_http_client_is_complete_data_received(http);
  if(err!=ESP_OK){
    int tlsError=0,tlsFlags=0;
    int socketError=esp_http_client_get_errno(http);
    esp_err_t tlsResult=esp_http_client_get_and_clear_last_tls_error(http,&tlsError,&tlsFlags);
    Serial.printf("HTTPS failure err=%s errno=%d tls_result=%d tls_error=%d tls_flags=0x%x\n",
      esp_err_to_name(err),socketError,int(tlsResult),tlsError,unsigned(tlsFlags));
    if(tlsFlags||tlsError==-MBEDTLS_ERR_X509_CERT_VERIFY_FAILED||
       tlsError==MBEDTLS_ERR_X509_CERT_VERIFY_FAILED||certificateRejected){
      certificateRejected=true;Serial.println("ERROR certificate verification failed; review clock and provisioned pin");
    }
    lastConnectUnavailable=!certificateRejected&&perf::unsentRefusal(wasOpen,err==ESP_ERR_HTTP_CONNECT,
      tlsError==0&&tlsFlags==0&&remote::mayActivate(true,remote::classifyPort(socketError)),
      trace.connected,trace.headersSent);
  }
  if(status==401||status==403){
    pairingRejected=true;Serial.println("ERROR pairing rejected; pair again using the PC tool");
  }
  uint32_t ended=millis();
  const char* mode=trace.connected?(trace.leafSeen?"full":"new-no-leaf"):
    (wasOpen&&trace.headersSent?"reused":"not-connected");
  int32_t connectMs=trace.connected?perf::duration(trace.connectedAt,trace.start,true):
    (wasOpen&&trace.headersSent?0:-1);
  int32_t sendMs=perf::duration(trace.sentAt,trace.connected?trace.connectedAt:trace.start,trace.headersSent);
  int32_t responseMs=perf::duration(trace.headerAt,trace.sentAt,trace.header&&trace.headersSent);
  int32_t bodyMs=perf::duration(trace.finishAt,trace.headerAt,trace.finished&&trace.header);
  bool retained=perf::keepHandle(activeReuse,success(status)&&!certificateRejected,complete,!socketOpen,sessionCache);
  if(!retained)closeHttp();else lastHttpUse=ended;
  Serial.printf("HTTP %s status=%d elapsed_ms=%lu mode=%s connect_ms=%ld send_ms=%ld response_ms=%ld body_ms=%ld queue_ms=%ld reused_handle=%d retained=%d heap=%u min_heap=%u largest=%u\n",
    path,status,(unsigned long)(ended-trace.start),mode,(long)connectMs,(long)sendMs,(long)responseMs,(long)bodyMs,
    (long)queueMs,int(hadHandle),int(retained),ESP.getFreeHeap(),ESP.getMinFreeHeap(),
    unsigned(heap_caps_get_largest_free_block(MALLOC_CAP_8BIT)));
  return status;
}

// A fresh TCP refusal or reset can authorize demand-only DIAL. A timeout cannot.
remote::PortState probePort(){
  int fd=socket(AF_INET,SOCK_STREAM,IPPROTO_TCP);
  if(fd<0)return remote::PortState::Unavailable;
  sockaddr_in address{};address.sin_family=AF_INET;address.sin_port=htons(8080);
  int error=0;
  if(inet_pton(AF_INET,"192.168.1.56",&address.sin_addr)!=1 ||
     fcntl(fd,F_SETFL,O_NONBLOCK)<0){close(fd);return remote::PortState::Unavailable;}
  if(connect(fd,reinterpret_cast<sockaddr*>(&address),sizeof(address))<0){
    error=errno;
    if(error==EINPROGRESS||error==EWOULDBLOCK){
      fd_set writable,exceptional;FD_ZERO(&writable);FD_ZERO(&exceptional);
      FD_SET(fd,&writable);FD_SET(fd,&exceptional);
      timeval timeout{0,250000};
      int result=select(fd+1,nullptr,&writable,&exceptional,&timeout);
      if(result>0){socklen_t size=sizeof(error);if(getsockopt(fd,SOL_SOCKET,SO_ERROR,&error,&size)<0)error=errno;}
      else error=result==0?ETIMEDOUT:errno;
    }
  }
  close(fd);
  if(error)Serial.printf("Lightning TCP probe errno=%d\n",error);
  return remote::classifyPort(error);
}

remote::DialOutcome activateDial(){
  if(WiFi.status()!=WL_CONNECTED)return remote::DialOutcome::NotAttempted;
  // Separate HTTP handle, fixed endpoint, no token, no API key, no redirects.
  esp_http_client_config_t options{};
  options.url=dialTarget;options.method=HTTP_METHOD_POST;options.timeout_ms=1000;
  options.disable_auto_redirect=true;options.max_authorization_retries=-1;
  options.buffer_size=512;options.buffer_size_tx=512;
  esp_http_client_handle_t client=esp_http_client_init(&options);
  if(!client)return remote::DialOutcome::NotAttempted;
  bool configured=esp_http_client_set_header(client,"Connection","close")==ESP_OK &&
    esp_http_client_set_post_field(client,"",0)==ESP_OK;
  esp_err_t err=configured?esp_http_client_perform(client):ESP_FAIL;
  int status=configured?esp_http_client_get_status_code(client):-1;
  auto outcome=remote::dialOutcome(configured,err==ESP_OK,status);
  esp_http_client_cleanup(client);
  Serial.printf("DIAL activation status=%d err=%s outcome=%s\n",status,esp_err_to_name(err),
    outcome==remote::DialOutcome::Accepted?"accepted":
    outcome==remote::DialOutcome::Uncertain?"uncertain":
    outcome==remote::DialOutcome::Rejected?"rejected":"not-attempted");
  return outcome;
}

bool recover(bool demand,uint32_t generation,uint32_t serial){
  if(demand){
    remote::PortState port=probePort();
    if(remote::mayActivate(demand,port)){
      Shared s=snapshot();
      if(!s.bt||s.generation!=generation||s.demand!=serial||s.demandGeneration!=generation||
         remote::elapsed(millis(),s.demandAt,remote::recoveryMaxAge)||WiFi.status()!=WL_CONNECTED)return false;
      Serial.printf("DIAL requested by physical press: tcp_%s\n",
        port==remote::PortState::Reset?"reset":"refused");
      auto outcome=activateDial();
      if(!remote::shouldCheckLightning(outcome))return false;
      // The response body may be incomplete after the server starts Lightning.
      // Poll the service, not the DIAL POST. Probe immediately, then at bounded
      // intervals; the subsequent pinned HTTPS status remains authoritative.
      uint32_t started=millis();
      bool open=false;
      for(int attempt=0;attempt<remote::dialProbeAttempts;++attempt){
        if(attempt)vTaskDelay(pdMS_TO_TICKS(remote::dialProbeIntervalMs));
        Shared current=snapshot();
        if(!current.bt||current.generation!=generation||WiFi.status()!=WL_CONNECTED)return false;
        if(probePort()==remote::PortState::Open){open=true;break;}
      }
      Serial.printf("DIAL verification port_open=%d elapsed_ms=%lu\n",int(open),(unsigned long)(millis()-started));
      if(!open)return false;
      if(outcome==remote::DialOutcome::Uncertain)
        Serial.println("DIAL response incomplete or unavailable; Lightning port reopened");
    }else if(port!=remote::PortState::Open)return false;
  }
  return success(request("/v1/FireTV/status",nullptr,true));
}
bool sendKey(int i,const char* body=nullptr,int32_t queueMs=-1){
  if(body)Serial.printf("HOLD event=%s key=%s\n",
    !strcmp(body,"{\"keyActionType\":\"keyDown\"}")?"keyDown":"keyUp",remote::keys[i].name);
  return success(request(remote::keys[i].path,body,false,queueMs));
}
// Diagnostic events only: never reconnect or change Wi-Fi settings here.
// The Arduino event task owns these callbacks; log copied event data only.
void wifiEvent(arduino_event_id_t event,arduino_event_info_t info){
  unsigned long at=millis();
  switch(event){
    case ARDUINO_EVENT_WIFI_STA_START:
      Serial.printf("WIFI event=sta_start uptime_ms=%lu\n",at);break;
    case ARDUINO_EVENT_WIFI_STA_CONNECTED:{
      const auto& ap=info.wifi_sta_connected;
      Serial.printf("WIFI event=associated uptime_ms=%lu bssid=%02x:%02x:%02x:%02x:%02x:%02x channel=%u auth=%d\n",
        at,unsigned(ap.bssid[0]),unsigned(ap.bssid[1]),unsigned(ap.bssid[2]),
        unsigned(ap.bssid[3]),unsigned(ap.bssid[4]),unsigned(ap.bssid[5]),
        unsigned(ap.channel),int(ap.authmode));break;
    }
    case ARDUINO_EVENT_WIFI_STA_DISCONNECTED:{
      const auto& d=info.wifi_sta_disconnected;
      Serial.printf("WIFI event=disconnected uptime_ms=%lu reason=%u bssid=%02x:%02x:%02x:%02x:%02x:%02x\n",
        at,unsigned(d.reason),unsigned(d.bssid[0]),unsigned(d.bssid[1]),
        unsigned(d.bssid[2]),unsigned(d.bssid[3]),unsigned(d.bssid[4]),unsigned(d.bssid[5]));break;
    }
    case ARDUINO_EVENT_WIFI_STA_GOT_IP:
      Serial.printf("WIFI event=got_ip uptime_ms=%lu ip=%s\n",
        at,IPAddress(info.got_ip.ip_info.ip.addr).toString().c_str());break;
    case ARDUINO_EVENT_WIFI_STA_LOST_IP:
      Serial.printf("WIFI event=lost_ip uptime_ms=%lu\n",at);break;
    case ARDUINO_EVENT_WIFI_STA_STOP:
      Serial.printf("WIFI event=sta_stop uptime_ms=%lu\n",at);break;
    default:break;
  }
}
void wifiStatus(){
  wifi_ap_record_t ap{};
  esp_err_t err=esp_wifi_sta_get_ap_info(&ap);
  if(err!=ESP_OK){
    Serial.printf("WIFI status=%d uptime_ms=%lu ap_info=%s\n",
      int(WiFi.status()),(unsigned long)millis(),esp_err_to_name(err));return;
  }
  Serial.printf("WIFI status=%d uptime_ms=%lu ip=%s rssi=%d channel=%u bssid=%02x:%02x:%02x:%02x:%02x:%02x auth=%d\n",
    int(WiFi.status()),(unsigned long)millis(),WiFi.localIP().toString().c_str(),
    int(ap.rssi),unsigned(ap.primary),unsigned(ap.bssid[0]),unsigned(ap.bssid[1]),
    unsigned(ap.bssid[2]),unsigned(ap.bssid[3]),unsigned(ap.bssid[4]),unsigned(ap.bssid[5]),int(ap.authmode));
}
void startNetwork(){
  WiFi.onEvent(wifiEvent);
  WiFi.persistent(false);WiFi.mode(WIFI_STA);WiFi.setAutoReconnect(true);
  initialSleepApplied=WiFi.setSleep(false);
  // Let the driver rank all matching APs by signal, without pinning a BSSID.
  // The Arduino default fast scan stops at the first matching AP.
  WiFi.setScanMethod(wifiFastActive?WIFI_FAST_SCAN:WIFI_ALL_CHANNEL_SCAN);
  WiFi.setSortMethod(WIFI_CONNECT_AP_BY_SIGNAL);
  Serial.printf("WIFI policy scan=%s sort=signal bssid_lock=none\n",
    wifiFastActive?"fast":"all_channels");
  Serial.printf("WIFI event=begin uptime_ms=%lu\n",(unsigned long)millis());
  WiFi.begin(cfg.ssid,cfg.wifiPassword);
  Serial.printf("BOOT wifi_start_ms=%lu\n",(unsigned long)millis());
}
void directTask(void*){
  activeReuse=true;activeSleep=false;
  bool sleepApplied=initialSleepApplied;
  Serial.printf("PERF reuse=%d wifi_sleep=%d sleep_applied=%d session_cache=%d idle_ms=%lu heartbeat=%d cpu_mhz=%u\n",
    int(activeReuse),int(activeSleep),int(sleepApplied),int(sessionCache),(unsigned long)activeIdleMs,
    int(activeHeartbeat),unsigned(getCpuFrequencyMhz()));
  pinReady=initPin();
  if(!pinReady){certificateRejected=true;Serial.println("ERROR invalid provisioned TLS certificate; refusing HTTPS");}
  uint32_t synced=0,lastWifi=millis(),holdStart=0,lastRepeat=0,consumedDemand=0;
  int held=-1,pendingRelease=-1;bool authorized=false,firstRepeat=true,passiveProbe=true;
  remote::DemandThrottle recovery;
  remote::RecoveryBackoff warmBackoff;
  bool clockLogged=false,wifiWasUp=false,ntpStarted=false,firstReady=false;
  for(;;){
    uint32_t now=millis(); Shared s=snapshot();
    if(s.perfReuse!=activeReuse||s.perfSleep!=activeSleep){
      closeHttp();activeReuse=s.perfReuse;warmBackoff.succeeded();
      if(s.perfSleep!=activeSleep){
        activeSleep=s.perfSleep;sleepApplied=WiFi.setSleep(activeSleep);
      }
      Serial.printf("PERF reuse=%d wifi_sleep=%d sleep_applied=%d session_cache=%d\n",
        int(activeReuse),int(activeSleep),int(sleepApplied),int(sessionCache&&activeReuse));
    }
    if(s.perfIdleMs!=activeIdleMs||s.perfHeartbeat!=activeHeartbeat){
      activeIdleMs=s.perfIdleMs;activeHeartbeat=s.perfHeartbeat;warmBackoff.succeeded();
      Serial.printf("PERF idle_ms=%lu heartbeat=%d\n",(unsigned long)activeIdleMs,int(activeHeartbeat));
    }
    if(http&&perf::idleExpired(now,lastHttpUse,activeIdleMs)){
      Serial.println("PERF closing client: local idle limit");closeHttp();
    }
    bool wifiUp=WiFi.status()==WL_CONNECTED;
    if(wifiUp&&!wifiWasUp){
      Serial.printf("BOOT wifi_ready_ms=%lu\n",(unsigned long)millis());
      wifiStatus();
      if(!ntpStarted||time(nullptr)<1700000000){
        configTime(0,0,cfg.ntp,remote::secondaryNtpHost(ntpSecondary));ntpStarted=true;
        Serial.printf("NTP primary=%s secondary=%s\n",cfg.ntp,ntpSecondary[0]?ntpSecondary:"none");
        Serial.printf("BOOT ntp_start_ms=%lu\n",(unsigned long)millis());
      }
      lastWifi=millis();
    }
    wifiWasUp=wifiUp;
    if(!wifiUp||time(nullptr)<1700000000){
      closeHttp();
      if(synced||authorized){disarm();synced=0;authorized=false;held=-1;}
      passiveProbe=true;warmBackoff.succeeded();
      // Keep newly captured physical demand until it expires, even while the
      // initial Wi-Fi connection or the clock is not ready.
      if(!wifiUp&&uint32_t(now-lastWifi)>=15000){
        Serial.printf("WIFI event=manual_retry uptime_ms=%lu status=%d\n",(unsigned long)millis(),int(WiFi.status()));
        bool accepted=WiFi.reconnect();lastWifi=now;
        Serial.printf("WIFI event=manual_retry_result uptime_ms=%lu accepted=%d\n",(unsigned long)millis(),int(accepted));
      }
      vTaskDelay(pdMS_TO_TICKS(20));continue;
    }
    if(!clockLogged){
      clockLogged=true;Serial.printf("TLS clock ready: utc=%lld\n",(long long)time(nullptr));
      Serial.printf("BOOT clock_ready_ms=%lu\n",(unsigned long)millis());
    }
    if(!authorized){
      // Re-read after network/clock setup; timestamp must follow the snapshot.
      s=snapshot();now=millis();
      // Queued edges from the previous disarmed generation cannot be sent.
      if(!s.ready)xQueueReset(edgesQueue);
      bool pending=remote::pendingDemand(s.bt,s.demand,consumedDemand,now,
        s.demandAt,s.demandGeneration,s.generation);
      if(!pending)consumedDemand=s.demand;
      if(pending&&!recovery.ready(now)){
        // A physical press wins over background work. Keep it until the short
        // physical throttle expires (or the bounded demand age is exceeded).
        vTaskDelay(pdMS_TO_TICKS(10));continue;
      }
      bool demand=pending;
      bool warm=!demand&&!passiveProbe&&perf::warmDue(activeHeartbeat,activeReuse,s.bt,
        http&&socketOpen,s.buttons!=0||pendingRelease>=0||uxQueueMessagesWaiting(edgesQueue)!=0,
        warmBackoff.ready(now));
      if(pairingRejected||certificateRejected||(!passiveProbe&&!demand&&!warm)){
        vTaskDelay(pdMS_TO_TICKS(10));continue;
      }
      passiveProbe=false;
      uint32_t startedGeneration=s.generation,startedSerial=s.demand;
      remote::RecoveryPress press{s.demandAt,s.demandGeneration,s.demand,s.demandKey,demand};
      if(demand){
        consumedDemand=s.demand;
        Serial.printf("RECOVERY physical key=%d age_ms=%lu\n",s.demandKey,(unsigned long)(now-s.demandAt));
      }
      // Background warming always uses a read-only status request; no DIAL.
      authorized=recover(demand,s.generation,s.demand);
      if(warm)Serial.printf("PERF warm ok=%d socket_open=%d\n",int(authorized),int(socketOpen));
      if(!authorized){
        if(demand)recovery.failed(millis());else warmBackoff.failed(millis());
        vTaskDelay(pdMS_TO_TICKS(10));continue;
      }
      recovery.succeeded();
      if(socketOpen)warmBackoff.succeeded();else warmBackoff.failed(millis());
      // A pending keyUp takes precedence. Never recover a possibly delivered keyDown.
      if(pendingRelease>=0){
        if(!sendKey(pendingRelease,"{\"keyActionType\":\"keyUp\"}")){
          authorized=false;disarm();recovery.failed(millis());continue;
        }
        pendingRelease=-1;
      }
      s=snapshot();
      // A physical press during a proactive handshake has not entered HTTP.
      // Keep at most the newest such press, bounded by the recovery age.
      if(s.generation==startedGeneration&&remote::pendingDemand(s.bt,s.demand,startedSerial,
         millis(),s.demandAt,s.demandGeneration,startedGeneration)){
        press=remote::RecoveryPress{s.demandAt,s.demandGeneration,s.demand,s.demandKey,true};
        consumedDemand=s.demand;
      }
      if(press.take(millis(),s.generation,s.demand,s.bt&&WiFi.status()==WL_CONNECTED,authorized)){
        // The original physical press has not entered the HTTP transport.
        // Consume before sending; a failure here is never retried.
        Serial.println("Lightning ready; sending recovered press once as a standard tap");
        if(!sendKey(press.key,nullptr,int32_t(millis()-press.at))){
          authorized=false;disarm();recovery.failed(millis());continue;
        }
      }
      s=snapshot();
    }
    // Never replay presses after a lost connection. A potentially delivered keyDown
    // must be released before accepting further presses (including after a timeout).
    if(s.generation!=synced || !s.bt){
      held=-1;xQueueReset(edgesQueue);synced=0;
      if(pendingRelease>=0){if(sendKey(pendingRelease,"{\"keyActionType\":\"keyUp\"}"))pendingRelease=-1;else{authorized=false;disarm();continue;}}
      if(!s.bt){
        if(http){Serial.println("PERF closing client: WiiMote disconnected");closeHttp();}
        vTaskDelay(pdMS_TO_TICKS(20));continue;
      }
      if(!arm(s.generation))continue;synced=s.generation;
      if(!firstReady){firstReady=true;Serial.printf("BOOT ready_ms=%lu\n",(unsigned long)millis());}
      else Serial.printf("BT ready generation=%lu uptime_ms=%lu\n",(unsigned long)synced,(unsigned long)millis());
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
        // Do not open an extra TCP socket for every key. An explicit connect-stage
        // refusal or reset may recover the same unsent press; write/read errors are ambiguous.
        Shared current=snapshot();
        if(!current.bt||!current.ready||current.generation!=e.generation||
           remote::elapsed(millis(),e.at,remote::maxAge)||WiFi.status()!=WL_CONNECTED){
          disarm();continue;
        }
        bool native=remote::nativeHoldForKey(current.nativeHold,i);
        // Record before sending: the server may accept a request whose response is lost.
        if(native)pendingRelease=i;
        bool ok=sendKey(i,native?"{\"keyActionType\":\"keyDown\"}":nullptr,int32_t(millis()-e.at));
        if(!ok){
          authorized=false;
          if(lastConnectUnavailable){
            if(native)pendingRelease=-1; // No keyDown was transmitted.
            if(beginRecovery(e))continue;
          }
          disarm();continue;
        }
        if(socketOpen)warmBackoff.succeeded();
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
    // Key edges, holds and releases take priority. Maintenance never starts DIAL.
    s=snapshot();now=millis();
    bool busy=held>=0||pendingRelease>=0||s.buttons!=0||uxQueueMessagesWaiting(edgesQueue)!=0;
    if(s.ready&&authorized&&s.generation==synced&&WiFi.status()==WL_CONNECTED&&
       !pairingRejected&&!certificateRejected){
      if(perf::heartbeatDue(activeHeartbeat,activeReuse,s.bt,true,
                            http&&socketOpen,busy,now,lastHttpUse)){
        bool ok=success(request("/v1/FireTV/status",nullptr,true));
        Serial.printf("PERF heartbeat ok=%d socket_open=%d\n",int(ok),int(socketOpen));
        if(ok&&socketOpen)warmBackoff.succeeded();
        else{
          if(!ok)closeHttp();
          warmBackoff.failed(millis());
          if(pairingRejected||certificateRejected){authorized=false;disarm();}
        }
      }else if(perf::warmDue(activeHeartbeat,activeReuse,s.bt,http&&socketOpen,
                             busy,warmBackoff.ready(now))){
        // Enter the existing demand-capture state for the next read-only warm-up.
        // The user can still send a key directly during the maintenance backoff.
        authorized=false;disarm();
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
// Modify the stored configuration, not the live one shared by network tasks.
void setNtpHost(const char* host){
  static_assert(sizeof(cfg.ntp)==remote::ntpHostCapacity,"NTP capacity mismatch");
  if(cfg.marker!=magic){Serial.println("ERROR NTP unconfigured; use provision.py");return;}
  if(!remote::validNtpHost(host)){Serial.println("ERROR NTP invalid hostname or IPv4 address");return;}
  if(!strcmp(cfg.ntp,host)){Serial.println("OK NTP unchanged");return;}
  incoming=cfg;
  memset(incoming.ntp,0,sizeof(incoming.ntp));
  copyField(incoming.ntp,sizeof(incoming.ntp),host);
  bool saved=prefs.putBytes("config",&incoming,sizeof(incoming))==sizeof(incoming);
  memset(&incoming,0,sizeof(incoming));
  if(!saved){Serial.println("ERROR NTP NVS write");return;}
  Serial.printf("OK NTP saved primary=%s; restarting\n",host);
  Serial.flush();delay(100);ESP.restart();
}
// An empty secondary is represented by an empty stored value, never a public default.
void setNtpSecondary(const char* host){
  if(cfg.marker!=magic){Serial.println("ERROR NTP unconfigured; use provision.py");return;}
  if(!host||(*host&&!remote::validNtpHost(host))){Serial.println("ERROR NTP invalid hostname or IPv4 address");return;}
  if(!strcmp(ntpSecondary,host)){Serial.println("OK NTP secondary unchanged");return;}
  char value[remote::ntpHostCapacity]{};
  copyField(value,sizeof(value),host);
  if(prefs.putBytes(ntpSecondaryKey,value,sizeof(value))!=sizeof(value)){
    Serial.println("ERROR NTP secondary NVS write");return;
  }
  Serial.printf("OK NTP saved secondary=%s; restarting\n",*host?host:"none");
  Serial.flush();delay(100);ESP.restart();
}
void loadNtpSecondary(){
  memset(ntpSecondary,0,sizeof(ntpSecondary));
  if(!prefs.isKey(ntpSecondaryKey))return;
  if(prefs.getBytesLength(ntpSecondaryKey)!=sizeof(ntpSecondary)||
     prefs.getBytes(ntpSecondaryKey,ntpSecondary,sizeof(ntpSecondary))!=sizeof(ntpSecondary)||
     !memchr(ntpSecondary,0,sizeof(ntpSecondary))||
     (ntpSecondary[0]&&!remote::validNtpHost(ntpSecondary))){
    memset(ntpSecondary,0,sizeof(ntpSecondary));
    Serial.println("WARN NTP invalid stored secondary; disabled");
  }
}
void ntpStatus(){
  if(cfg.marker!=magic){Serial.println("NTP configured=0");return;}
  time_t now=time(nullptr);
  Serial.printf("NTP primary=%s secondary=%s wifi=%d clock_ready=%d utc=%lld\n",
    cfg.ntp,ntpSecondary[0]?ntpSecondary:"none",
    int(WiFi.status()),int(now>=1700000000),(long long)now);
}
// Persist only the existing nativeHold field. The serial task owns cfg.nativeHold;
// the network task reads the synchronized Shared flag at each new press.
// A mode change never resets held keys, pendingRelease, or the HTTPS handle.
void holdStatus(){
  if(cfg.marker!=magic){Serial.println("HOLD configured=0");return;}
  Serial.printf("HOLD native=%s max_hold_ms=%lu\n",
    snapshot().nativeHold?"on":"off",(unsigned long)remote::maxHold);
}
void setNativeHold(bool enabled){
  if(cfg.marker!=magic){Serial.println("ERROR HOLD unconfigured; use provision.py");return;}
  if(cfg.nativeHold==enabled){Serial.printf("OK HOLD unchanged native=%s\n",enabled?"on":"off");return;}
  incoming=cfg;
  incoming.nativeHold=enabled;
  bool saved=prefs.putBytes("config",&incoming,sizeof(incoming))==sizeof(incoming);
  memset(&incoming,0,sizeof(incoming));
  if(!saved){Serial.println("ERROR HOLD NVS write");return;}
  cfg.nativeHold=enabled;
  portENTER_CRITICAL(&lock);shared.nativeHold=enabled;portEXIT_CRITICAL(&lock);
  Serial.printf("OK HOLD saved native=%s; applies to next press\n",enabled?"on":"off");
}
// Persist a boot policy; do not interrupt a native hold or restart Wi-Fi here.
void wifiModeStatus(){
  Serial.printf("WIFI mode configured=%s active=%s restart_required=%d\n",
    wifiFastConfigured?"fast":"auto",wifiFastActive?"fast":"auto",
    int(wifiFastConfigured!=wifiFastActive));
}
void setWifiMode(bool fast){
  if(cfg.marker!=magic){Serial.println("ERROR WIFI unconfigured; use provision.py");return;}
  if(wifiFastConfigured==fast){wifiModeStatus();return;}
  if(prefs.putBool(wifiFastKey,fast)!=1){Serial.println("ERROR WIFI mode NVS write");return;}
  wifiFastConfigured=fast;
  Serial.println("OK WIFI mode saved; applies after next reboot");
  wifiModeStatus();
}
void serialControl(){
  for(int i=0;i<128&&Serial.available();++i){char c=Serial.read();if(c=='\r')continue;if(c=='\n'){
    line[used]=0;if(overflow)Serial.println("ERROR line too long");else if(!strncmp(line,"SET\t",4))configure(line+4);else if(!strcmp(line,"PERF FRESH")){setPerf(true,false);Serial.println("OK PERF FRESH");}
    else if(!strcmp(line,"PERF REUSE")){setPerf(true,true);Serial.println("OK PERF REUSE");}
    else if(!strcmp(line,"PERF SLEEP ON")){setPerf(false,true);Serial.println("OK PERF SLEEP ON");}
    else if(!strcmp(line,"PERF SLEEP OFF")){setPerf(false,false);Serial.println("OK PERF SLEEP OFF");}
    else if(!strcmp(line,"PERF IDLE 0")){setIdle(0);Serial.println("OK PERF IDLE 0");}
    else if(!strcmp(line,"PERF IDLE 8")){setIdle(perf::comparisonIdleMs);Serial.println("OK PERF IDLE 8");}
    else if(!strcmp(line,"PERF HEARTBEAT ON")){setHeartbeat(true);Serial.println("OK PERF HEARTBEAT ON");}
    else if(!strcmp(line,"PERF HEARTBEAT OFF")){setHeartbeat(false);Serial.println("OK PERF HEARTBEAT OFF");}
    else if(!strcmp(line,"HOLD ON"))setNativeHold(true);
    else if(!strcmp(line,"HOLD OFF"))setNativeHold(false);
    else if(!strcmp(line,"HOLD STATUS"))holdStatus();
    else if(!strcmp(line,"WIFI MODE FAST"))setWifiMode(true);
    else if(!strcmp(line,"WIFI MODE AUTO"))setWifiMode(false);
    else if(!strcmp(line,"WIFI MODE STATUS"))wifiModeStatus();
    else if(!strcmp(line,"WIFI STATUS"))wifiStatus();
    else if(!strcmp(line,"NTP STATUS"))ntpStatus();
    else if(!strcmp(line,"NTP SECONDARY CLEAR"))setNtpSecondary("");
    else if(!strncmp(line,"NTP SECONDARY SET ",18)){
      if(line[18])setNtpSecondary(line+18);else Serial.println("ERROR usage: NTP SECONDARY SET <hostname-or-ipv4>");
    }
    else if(!strcmp(line,"NTP SECONDARY")||!strcmp(line,"NTP SECONDARY SET"))Serial.println("ERROR usage: NTP SECONDARY SET <hostname-or-ipv4> or NTP SECONDARY CLEAR");
    else if(!strncmp(line,"NTP SET ",8))setNtpHost(line+8);
    else if(!strcmp(line,"NTP SET"))Serial.println("ERROR usage: NTP SET <hostname-or-ipv4>");
    else if(!strcmp(line,"STATUS")){Shared s=snapshot();Serial.printf("STATUS configured=%d wifi=%d bt=%d ready=%d heap=%u min_heap=%u utc=%lld idle_ms=%lu heartbeat=%d reuse=%d wifi_sleep=%d\n",cfg.marker==magic,int(WiFi.status()),s.bt,s.ready,ESP.getFreeHeap(),ESP.getMinFreeHeap(),(long long)time(nullptr),(unsigned long)s.perfIdleMs,int(s.perfHeartbeat),int(s.perfReuse),int(s.perfSleep));}
    else if(used)Serial.println("ERROR unknown command");
    memset(line,0,sizeof(line));used=0;overflow=false;
  }else if(used<sizeof(line)-1)line[used++]=c;else overflow=true;}
}
void updateWifiLed(){
  if(wifiLedPin<0)return;
  bool on=remote::wifiLedOn(WiFi.status()==WL_CONNECTED,millis());
  static int previous=-1;
  int level=(on==wifiLedActiveHigh)?HIGH:LOW;
  if(level!=previous){digitalWrite(wifiLedPin,level);previous=level;}
}
void setup(){
  Serial.begin(115200);
  if(wifiLedPin>=0){pinMode(wifiLedPin,OUTPUT);digitalWrite(wifiLedPin,wifiLedActiveHigh?HIGH:LOW);}
  setCpuFrequencyMhz(240);if(!prefs.begin("wm-firetv",false)){Serial.println("ERROR NVS init");return;}
  if(prefs.getBytesLength("config")==sizeof(cfg))prefs.getBytes("config",&cfg,sizeof(cfg));
  if(cfg.marker!=magic){Serial.println("READY unconfigured; use provision.py");return;}
  loadNtpSecondary();
  wifiFastConfigured=prefs.getBool(wifiFastKey,false);wifiFastActive=wifiFastConfigured;
  shared.nativeHold=cfg.nativeHold;
  Serial.printf("BOOT nvs_ready_ms=%lu\n",(unsigned long)millis());
  // Wi-Fi association can progress while the Bluetooth controller initializes.
  startNetwork();
  Serial.printf("BOOT bt_init_start_ms=%lu\n",(unsigned long)millis());
  ESP32Wiimote::setLogLevel(kWiimoteLogWarning);if(!wiimote.init()){Serial.println("ERROR Bluetooth init");WiFi.disconnect(true);return;}
  Serial.printf("BOOT bt_init_done_ms=%lu\n",(unsigned long)millis());
  wiimote.addFilter(FilterAction::Ignore,kFilterAccel|kFilterNunchukStick);
  edgesQueue=xQueueCreate(32,sizeof(Edge));if(!edgesQueue||xTaskCreatePinnedToCore(directTask,"lightning",8192,nullptr,1,nullptr,0)!=pdPASS){Serial.println("ERROR direct task allocation");if(edgesQueue){vQueueDelete(edgesQueue);edgesQueue=nullptr;}return;}
  if(cfg.mqttHost[0]&&xTaskCreatePinnedToCore(mqttTask,"diagnostics",6144,nullptr,1,nullptr,0)!=pdPASS)Serial.println("WARN MQTT task allocation failed; direct control remains active");
  Serial.println("READY v0.2.3-dev13; press 1+2 to pair WiiMote");
  holdStatus();
}
void loop(){
  updateWifiLed();serialControl();if(!edgesQueue){delay(10);return;}wiimote.task();
  static bool connected=false,baseline=false,wasReady=false,hciLogged=false;static uint32_t localGeneration=0,lastBatteryRequest=0;static remote::Edges edges;
  if(!hciLogged&&wiimote.getBluetoothControllerState().started){
    hciLogged=true;Serial.printf("BOOT bt_hci_started_ms=%lu\n",(unsigned long)millis());
  }
  bool current=ESP32Wiimote::isConnected();
  if(current!=connected){
    connected=current;btState(current);baseline=false;
    Serial.printf("BT connected=%d uptime_ms=%lu\n",int(current),(unsigned long)millis());
    if(current){ESP32Wiimote::requestBatteryUpdate();lastBatteryRequest=millis();}
  }
  Shared observed=snapshot();if(baseline&&(observed.generation!=localGeneration||(observed.ready&&!wasReady)))edges.reset(edges.previous);
  localGeneration=observed.generation;wasReady=observed.ready;
  while(wiimote.available()>0){
    if(!connected)continue;uint32_t bits=static_cast<uint32_t>(wiimote.getButtonState());Shared s=snapshot();
    if(!baseline){edges.reset(bits);baseline=true;}else if(s.generation!=localGeneration||(s.ready&&!wasReady))edges.reset(edges.previous);
    localGeneration=s.generation;wasReady=s.ready;
    uint32_t changed=edges.update(bits);reportState(bits,ESP32Wiimote::getBatteryLevel());
    if(s.bt)for(uint8_t i=0;i<remote::count;++i)if(changed&remote::keys[i].mask){
      if((i==4||i==5)&&!cfg.volume)continue;
      bool down=(bits&remote::keys[i].mask)!=0;
      if(!s.ready){if(down)recordDemand(s.generation,millis(),i);continue;}
      Edge e{s.generation,millis(),i,down};
      if(xQueueSend(edgesQueue,&e,0)!=pdTRUE){disarm();break;}
    }
  }
  if(connected&&millis()-lastBatteryRequest>=30000){ESP32Wiimote::requestBatteryUpdate();lastBatteryRequest=millis();}
  delay(2);
}
