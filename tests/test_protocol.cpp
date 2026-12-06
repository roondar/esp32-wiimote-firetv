#include "remote_logic.h"
#include <cassert>
#include <cstring>
int main(){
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
}
