#include "remote_logic.h"
#include "pin_policy.h"
#include "perf_policy.h"
#include <cassert>
#include <cstring>
int main(){
  // LED is off at every phase once IPv4 connectivity is ready.
  assert(remote::wifiLedOn(false,0));
  assert(remote::wifiLedOn(false,249));
  assert(!remote::wifiLedOn(false,250));
  assert(!remote::wifiLedOn(false,499));
  assert(remote::wifiLedOn(false,500));
  assert(!remote::wifiLedOn(true,0));
  assert(!remote::wifiLedOn(true,250));
  assert(!remote::wifiLedOn(true,500));
  assert(!remote::wifiLedOn(true,0xffffffff));

  // NTP accepts bare DNS hostnames and IPv4 addresses, with bounded input.
  assert(remote::validNtpHost("192.168.1.252"));
  assert(remote::validNtpHost("pool.ntp.org"));
  assert(remote::validNtpHost("docker2"));
  assert(remote::validNtpHost("ntp-1.example.net"));
  assert(!remote::validNtpHost(nullptr));
  assert(!remote::validNtpHost(""));
  assert(!remote::validNtpHost("192.168.1.256"));
  assert(!remote::validNtpHost("192.168.1"));
  assert(!remote::validNtpHost("192.168.1.252:123"));
  assert(!remote::validNtpHost("https://pool.ntp.org"));
  assert(!remote::validNtpHost("pool..ntp.org"));
  assert(!remote::validNtpHost("-ntp.example"));
  assert(!remote::validNtpHost("ntp-.example"));
  assert(!remote::validNtpHost("ntp example"));
  assert(!remote::validNtpHost("ntp\tother"));
  char longHost[129];memset(longHost,'a',128);longHost[128]=0;
  assert(!remote::validNtpHost(longHost));
  longHost[64]=0;assert(!remote::validNtpHost(longHost));
  longHost[63]=0;assert(remote::validNtpHost(longHost));
  // No secondary is implied by any primary server. It must be explicit.
  char defaultSecondary[remote::ntpHostCapacity]{};
  assert(remote::secondaryNtpHost(defaultSecondary)==nullptr);
  assert(remote::secondaryNtpHost("")==nullptr);
  assert(remote::secondaryNtpHost(nullptr)==nullptr);
  assert(remote::secondaryNtpHost("invalid host")==nullptr);
  assert(!strcmp(remote::secondaryNtpHost("192.168.1.249"),"192.168.1.249"));
  assert(!strcmp(remote::secondaryNtpHost("pool.ntp.org"),"pool.ntp.org"));

  // Native hold is opt-in and applies only to the four D-pad directions.
  for(int key=0;key<int(remote::count);++key){
    assert(!remote::nativeHoldForKey(false,key));
    assert(remote::nativeHoldForKey(true,key)==(key>=7&&key<=10));
  }
  assert(!remote::nativeHoldForKey(true,-1));
  assert(!remote::nativeHoldForKey(true,int(remote::count)));
  assert(remote::count==11);uint32_t masks=0;
  for(const auto& key:remote::keys){assert(key.mask && !(masks&key.mask));masks|=key.mask;assert(key.path[0]=='/');}
  assert(masks==0x1f9f); // All eleven Wii Remote buttons, no Nunchuk bits.
  assert(!strcmp(remote::keys[2].path,"/v1/media?action=play"));
  assert(!strcmp(remote::keys[7].path,"/v1/FireTV?action=dpad_up"));
  remote::Edges e;e.reset(8);assert(e.update(8)==0);assert(e.update(0)==0);assert(e.update(8)==8);assert(e.update(0)==8);
  e.reset(0);assert(e.update(0x108)==0x108);assert(e.update(8)==0x100);
  assert(remote::repeatAllowed(7,0x800,4999,0));assert(!remote::repeatAllowed(7,0x800,5000,0));
  assert(!remote::repeatAllowed(0,8,20,0));assert(!remote::repeatAllowed(7,0,20,0));
  assert(remote::elapsed(20,0xfffffff0,36));assert(!remote::elapsed(20,0xfffffff0,37));
  // DIAL is never periodic and never activated by a timeout or TLS failure.
  using remote::PortState;
  assert(!remote::mayActivate(false,PortState::Refused));
  assert(remote::mayActivate(true,PortState::Refused));
  assert(!remote::mayActivate(true,PortState::Open));
  assert(!remote::mayActivate(true,PortState::Unavailable));
  assert(remote::classifyPort(0)==PortState::Open);
  assert(remote::classifyPort(ECONNREFUSED)==PortState::Refused);
  assert(remote::classifyPort(ECONNRESET)==PortState::Reset);
  assert(remote::classifyPort(ETIMEDOUT)==PortState::Unavailable);
  assert(remote::classifyPort(EHOSTUNREACH)==PortState::Unavailable);
  assert(remote::classifyPort(ENETUNREACH)==PortState::Unavailable);
  // A truncated DIAL response can follow a successful server-side activation.
  using remote::DialOutcome;
  assert(remote::dialOutcome(false,false,-1)==DialOutcome::NotAttempted);
  assert(remote::dialOutcome(true,true,201)==DialOutcome::Accepted);
  assert(remote::dialOutcome(true,true,204)==DialOutcome::Accepted);
  assert(remote::dialOutcome(true,false,201)==DialOutcome::Uncertain);
  assert(remote::dialOutcome(true,false,-1)==DialOutcome::Uncertain);
  assert(remote::dialOutcome(true,true,403)==DialOutcome::Rejected);
  assert(remote::shouldCheckLightning(DialOutcome::Accepted));
  assert(remote::shouldCheckLightning(DialOutcome::Uncertain));
  assert(!remote::shouldCheckLightning(DialOutcome::Rejected));
  assert(!remote::shouldCheckLightning(DialOutcome::NotAttempted));
  assert(remote::dialProbeAttempts==6 && remote::dialProbeIntervalMs==200);
  assert(!remote::mayActivate(false,PortState::Reset));
  assert(remote::mayActivate(true,PortState::Reset));
  // A fresh raw TCP reset is eligible only before HTTP transmission.
  bool resetEligible=remote::mayActivate(true,remote::classifyPort(ECONNRESET));
  assert(perf::unsentRefusal(false,true,resetEligible,false,false));
  assert(!perf::unsentRefusal(true,true,resetEligible,false,false));
  assert(!perf::unsentRefusal(false,false,resetEligible,false,true));
  assert(!perf::unsentRefusal(false,true,resetEligible,true,false));
  assert(remote::freshDemand(499,0,1,1));
  assert(!remote::freshDemand(500,0,1,1));
  assert(!remote::freshDemand(1,0,1,2));
  assert(remote::freshDemand(20,0xfffffff0,1,1));
  remote::RecoveryBackoff recovery;
  assert(recovery.ready(0));
  recovery.failed(100);assert(!recovery.ready(1099));assert(recovery.ready(1100));
  recovery.failed(1100);assert(recovery.wait==2000);assert(!recovery.ready(3099));
  for(int n=0;n<10;++n)recovery.failed(3100);
  assert(recovery.wait==30000);assert(!recovery.ready(33099));assert(recovery.ready(33100));
  recovery.succeeded();assert(recovery.ready(3100));
  recovery.failed(0xffffff00);assert(!recovery.ready(20));assert(recovery.ready(744));
  // Disarm/rearm while held must suppress the previous press and release.
  e.reset(0x800);assert(e.update(0x800)==0);assert(e.update(0)==0);
  assert(e.update(0x800)==0x800);

  // A physical press survives a maintenance handshake or a short user throttle,
  // but cannot outlive the recovery window, a disconnect or a new generation.
  assert(remote::pendingDemand(true,2,1,1600,100,7,7));
  assert(remote::pendingDemand(true,2,1,4099,100,7,7));
  assert(!remote::pendingDemand(true,2,1,4100,100,7,7));
  assert(!remote::pendingDemand(false,2,1,200,100,7,7));
  assert(!remote::pendingDemand(true,2,2,200,100,7,7));
  assert(!remote::pendingDemand(true,2,1,200,100,7,8));
  assert(remote::pendingDemand(true,2,1,20,0xfffffff0,7,7));
  remote::DemandThrottle userThrottle;
  remote::RecoveryBackoff backgroundThrottle;
  for(int n=0;n<10;++n)backgroundThrottle.failed(100);
  assert(backgroundThrottle.wait==30000 && !backgroundThrottle.ready(101));
  assert(userThrottle.ready(101));
  userThrottle.failed(100);
  assert(!userThrottle.ready(1099) && userThrottle.ready(1100));
  userThrottle.failed(1100);
  assert(!userThrottle.ready(2099) && userThrottle.ready(2100));
  userThrottle.failed(0xffffff00);
  assert(!userThrottle.ready(20) && userThrottle.ready(744));
  userThrottle.succeeded();
  assert(userThrottle.ready(20));

  // An original unsent press may be taken exactly once after successful recovery.
  remote::RecoveryPress press{100,7,9,7};
  assert(press.take(1100,7,9,true,true));
  assert(!press.take(1101,7,9,true,true)); // No retry after any POST outcome.
  remote::RecoveryPress expired{100,7,9,7};
  assert(!expired.take(4100,7,9,true,true));
  remote::RecoveryPress nearDeadline{100,7,9,7};
  assert(nearDeadline.take(4099,7,9,true,true));
  remote::RecoveryPress superseded{100,7,9,7};
  assert(!superseded.take(200,7,10,true,true));
  remote::RecoveryPress newGeneration{100,7,9,7};
  assert(!newGeneration.take(200,8,9,true,true));
  remote::RecoveryPress disconnected{100,7,9,7};
  assert(!disconnected.take(200,7,9,false,true));
  remote::RecoveryPress rejected{100,7,9,7};
  assert(!rejected.take(200,7,9,true,false));
  assert(!rejected.take(201,7,9,true,true));
  remote::RecoveryPress invalid{100,7,9,99};
  assert(!invalid.take(200,7,9,true,true));
  remote::RecoveryPress passive{100,7,9,7,false};
  assert(!passive.take(200,7,9,true,true));
  remote::RecoveryPress rollover{0xffffff00,7,9,7};
  assert(rollover.take(20,7,9,true,true));

  // Only an exact terminal SHA-256 pin may substitute for a PKI trust anchor.
  constexpr uint32_t untrusted=8, expiredFlag=1, future=512, badUsage=2048;
  uint8_t expected[pin::digestSize]{}, actual[pin::digestSize]{};
  assert(pin::equalDigest(expected,actual));
  for(size_t n=0;n<pin::digestSize;++n){
    actual[n]=1;assert(!pin::equalDigest(expected,actual));actual[n]=0;
  }
  assert(!pin::equalDigest(nullptr,actual));
  assert(pin::accept(0,true,0,untrusted));
  assert(pin::accept(0,true,untrusted,untrusted));
  assert(!pin::accept(0,false,0,untrusted)); // Even a CA-valid different leaf fails.
  assert(!pin::accept(0,false,untrusted,untrusted));
  assert(!pin::accept(0,true,untrusted|expiredFlag,untrusted));
  assert(!pin::accept(0,true,future,untrusted));
  assert(!pin::accept(0,true,badUsage,untrusted));
  assert(pin::accept(1,false,untrusted,untrusted));
  assert(!pin::accept(1,false,expiredFlag,untrusted));
  assert(!pin::accept(-1,true,0,untrusted));

  // A fresh GET must not delete an absent Content-Type header. A reused
  // GET must also clear the preceding POST body without passing nullptr.
  auto freshGet=perf::payload(true,nullptr);
  assert(freshGet.data && freshGet.size==0 && freshGet.data[0]=='\0');
  auto afterPost=perf::payload(true,"previous body");
  assert(afterPost.data && afterPost.size==0 && afterPost.data[0]=='\0');
  auto emptyPost=perf::payload(false,nullptr);
  assert(emptyPost.data && emptyPost.size==0 && emptyPost.data[0]=='\0');
  auto nativePost=perf::payload(false,"{\"keyActionType\":\"keyDown\"}");
  assert(nativePost.data && nativePost.size==27);

  // A persistent client is retained only after a fully consumed successful response.
  assert(perf::keepHandle(true,true,true,false,false));
  assert(!perf::keepHandle(false,true,true,false,true));
  assert(!perf::keepHandle(true,false,true,false,true));
  assert(!perf::keepHandle(true,true,false,false,true));
  assert(!perf::keepHandle(true,true,true,true,false));
  assert(perf::keepHandle(true,true,true,true,true));
  assert(!perf::idleExpired(7999,0,8000));
  assert(perf::idleExpired(8000,0,8000));
  assert(!perf::idleExpired(100,0xffffff00,8000));
  assert(perf::idleExpired(8000,0xffffff00,8000));
  assert(!perf::idleExpired(7200000,0,perf::defaultIdleMs));
  assert(!perf::idleExpired(0xffffffff,0,0));
  assert(perf::defaultHeartbeat);
  assert(!perf::heartbeatDue(false,true,true,true,true,false,1000,0));
  assert(!perf::heartbeatDue(true,false,true,true,true,false,1000,0));
  assert(!perf::heartbeatDue(true,true,false,true,true,false,1000,0));
  assert(!perf::heartbeatDue(true,true,true,false,true,false,1000,0));
  assert(!perf::heartbeatDue(true,true,true,true,false,false,1000,0));
  assert(!perf::heartbeatDue(true,true,true,true,true,true,1000,0));
  assert(!perf::heartbeatDue(true,true,true,true,true,false,999,0));
  assert(perf::heartbeatDue(true,true,true,true,true,false,1000,0));
  assert(perf::heartbeatDue(true,true,true,true,true,false,1000,0xffffff00));
  assert(perf::warmDue(true,true,true,false,false,true));
  assert(!perf::warmDue(false,true,true,false,false,true));
  assert(!perf::warmDue(true,false,true,false,false,true));
  assert(!perf::warmDue(true,true,false,false,false,true));
  assert(!perf::warmDue(true,true,true,true,false,true));
  assert(!perf::warmDue(true,true,true,false,true,true));
  assert(!perf::warmDue(true,true,true,false,false,false));
  remote::RecoveryBackoff warmBackoff;
  warmBackoff.failed(100);
  assert(!perf::warmDue(true,true,true,false,false,warmBackoff.ready(1099)));
  assert(perf::warmDue(true,true,true,false,false,warmBackoff.ready(1100)));
  warmBackoff.failed(1100);
  assert(!perf::warmDue(true,true,true,false,false,warmBackoff.ready(3099)));
  warmBackoff.succeeded();
  assert(perf::warmDue(true,true,true,false,false,warmBackoff.ready(1101)));
  // A stale persistent socket or any write/read failure is never replayable.
  assert(perf::unsentRefusal(false,true,true,false,false));
  assert(!perf::unsentRefusal(true,true,true,false,false));
  assert(!perf::unsentRefusal(false,false,true,false,false));
  assert(!perf::unsentRefusal(false,true,false,false,false));
  assert(!perf::unsentRefusal(false,true,true,true,false));
  assert(!perf::unsentRefusal(false,true,true,false,true));
  assert(perf::duration(20,0xfffffff0,true)==36);
  assert(perf::duration(20,0xfffffff0,false)==-1);

}
