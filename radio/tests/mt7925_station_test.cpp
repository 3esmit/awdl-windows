// SPDX-License-Identifier: GPL-2.0-only
#include "mt7925_station.h"
#include "mt7925_wlan.h"
#include <cstdio>

using namespace mt7925;
namespace {
int checks=0,failures=0;
void check(bool value,const char* name) {
  ++checks;
  if(!value){++failures;std::printf("FAIL %s\n",name);}
}
constexpr std::array<uint8_t,6> ap={2,3,4,5,6,7};
const Bytes name={'L','a','b'};
const Bytes personal={1,0,0,15,172,4,1,0,0,15,172,4,1,0,0,15,172,2,0,0};
void windows_authorization() {
  const mt_station_status state{MT_STATION_OBSERVATION_VERSION,0,115,7};
  WLAN_CONNECTION_ATTRIBUTES wlan{};
  auto& association=wlan.wlanAssociationAttributes;
  auto& security=wlan.wlanSecurityAttributes;
  wlan.isState=wlan_interface_state_connected;
  wlan.wlanConnectionMode=wlan_connection_mode_profile;
  association.dot11BssType=dot11_BSS_type_infrastructure;
  association.dot11Ssid.uSSIDLength=static_cast<ULONG>(name.size());
  std::copy(name.begin(),name.end(),association.dot11Ssid.ucSSID);
  std::copy(ap.begin(),ap.end(),association.dot11Bssid);
  security.bSecurityEnabled=TRUE;
  security.dot11AuthAlgorithm=DOT11_AUTH_ALGO_RSNA_PSK;
  security.dot11CipherAlgorithm=DOT11_CIPHER_ALGO_CCMP;
  auto observation=station_observation(state,wlan);
  auto matches=[&](const mt_station_observation& candidate) {
    return mt_station_observation_matches(&state,&candidate,ap.data(),name.data(),static_cast<uint32_t>(name.size()))!=0;
  };
  check(observation && matches(*observation),"reports the correct interface, generation, and access point");
  if(!observation)return;
  auto changed=*observation;
  ++changed.luid;check(!matches(changed),"rejects another interface");
  changed=*observation;++changed.generation;check(!matches(changed),"rejects another association generation");
  changed=*observation;changed.bssid[5]^=1;check(!matches(changed),"rejects another access point on the same SSID");
  changed=*observation;changed.ssid[2]^=1;check(!matches(changed),"rejects another network on the same access point");
  changed=*observation;++changed.reserved[1];check(!matches(changed),"rejects undefined observation fields");
  check(!station_observation(mt_station_status{1,0,115,0},wlan),"rejects a driver without committed station keys");
  wlan.isState=wlan_interface_state_authenticating;
  check(!station_observation(state,wlan),"rejects ongoing authentication");
  wlan.isState=wlan_interface_state_connected;
  wlan.wlanConnectionMode=wlan_connection_mode_discovery_secure;
  check(!station_observation(state,wlan),"requires a Windows profile");
  wlan.wlanConnectionMode=wlan_connection_mode_profile;
  security.bSecurityEnabled=FALSE;
  check(!station_observation(state,wlan),"rejects an unprotected connection");
  security.bSecurityEnabled=TRUE;security.bOneXEnabled=TRUE;
  check(!station_observation(state,wlan),"rejects unsupported enterprise mode");
  security.bOneXEnabled=FALSE;security.dot11CipherAlgorithm=DOT11_CIPHER_ALGO_TKIP;
  check(!station_observation(state,wlan),"rejects a different cipher");
  security.dot11CipherAlgorithm=DOT11_CIPHER_ALGO_CCMP;
  association.dot11Ssid.uSSIDLength=33;
  check(!station_observation(state,wlan),"rejects an oversized WLAN SSID");
}
void element(Bytes& p,uint8_t id,const Bytes& value) {
  p.push_back(id);
  p.push_back(uint8_t(value.size()));
  p.insert(p.end(),value.begin(),value.end());
}
Bytes beacon(uint8_t ch=6,const Bytes& network=name) {
  const int mhz=ch<=13?2407+5*ch:5000+5*ch;
  Bytes p(50);
  p[2]=14;p[4]=10;p[10]=uint8_t(mhz);p[11]=uint8_t(mhz>>8);
  if(ch<=13)p[12]=0x80;else p[13]=1;
  p[14]=0x80;
  std::fill_n(p.begin()+18,6,uint8_t(255));
  std::copy(ap.begin(),ap.end(),p.begin()+24);
  std::copy(ap.begin(),ap.end(),p.begin()+30);
  p[46]=100;p[48]=0x11;
  element(p,0,network);
  return p;
}
Bytes ds_beacon(const Bytes& network=name) {
  auto p=beacon(6,network);
  element(p,3,{6});
  return p;
}
Bytes secured(const Bytes& rsn=personal) {
  auto p=ds_beacon();
  element(p,48,rsn);
  return p;
}
bool personal_ccmp(const Bytes& p) {
  const auto r=router_beacon(p,6,name);
  return r && r->security.rsn==RouterSecurity::Rsn::Version1 && r->security.privacy &&
         r->security.group==station::ccmp && r->security.ccmp && r->security.psk &&
         r->interval==100 && r->bssid==ap;
}
}

int main() {
  const auto valid=secured();
  check(personal_ccmp(valid),"DS beacon and PSK");
  const auto bare=router_beacon(ds_beacon(),6,name);
  check(bare && bare->security.rsn==RouterSecurity::Rsn::Absent && !bare->signal_dbm && !bare->dtim,"no RSN or metadata");
  auto measured=valid;measured[2]=15;measured[4]=0x2a;measured.insert(measured.begin()+14,0xc9);
  element(measured,5,{1,2,0,0});
  auto observation=router_beacon(measured,6,name);
  check(observation && observation->signal_dbm==-55 && observation->dtim==2,"measured dBm and DTIM period");
  measured[14]=1;
  check(!router_beacon(measured,6,name),"invalid signal");
  measured[14]=0xc9;measured[4]=10;
  check(!router_beacon(measured,6,name),"unexpected header length");
  for(const auto& tim:{Bytes{0,0,0,0},Bytes{1,1,0,0},Bytes{0,1,0}}) {
    auto bad=valid;element(bad,5,tim);
    check(!router_beacon(bad,6,name),"invalid TIM");
  }
  check(!router_beacon(valid,6,Bytes{'l','a','b'}),"exact SSID");
  check(!router_beacon(valid,6,Bytes{'L','a'}),"no prefix match");
  check(!router_beacon(valid,44,name),"wrong primary");
  for(const auto& bad:{Bytes{},Bytes(3,0),Bytes(33,'a')})
    check(!router_beacon(ds_beacon(bad),6,bad),"hidden or oversized name");
  const Bytes binary(32,0xfe);
  check(router_beacon(ds_beacon(binary),6,binary).has_value(),"32-octet name");
  for(size_t n=0;n<valid.size();++n)
    check(router_beacon(std::span(valid).first(n),6,name).has_value()==(n==ds_beacon().size()),
          "all incomplete packet prefixes");
  for(size_t index:{0u,1u,2u,3u,4u,7u,8u,9u,10u,12u,14u,18u,25u,31u,36u,55u,57u}) {
    auto p=valid;p[index]^=1;
    check(!router_beacon(p,6,name),"radiotap or beacon field mismatch");
  }
  for(unsigned int flag:{1u,2u,4u,0x40u,0x80u}) {
    auto p=valid;p[15]=uint8_t(flag);
    check(!router_beacon(p,6,name),"invalid beacon flags");
  }
  for(const auto& address:std::array<std::array<uint8_t,6>,3>{{{},{1,2,3,4,5,6},{0,0x25,0,0xff,0x94,0x73}}}) {
    auto p=valid;
    std::copy(address.begin(),address.end(),p.begin()+24);
    std::copy(address.begin(),address.end(),p.begin()+30);
    check(!router_beacon(p,6,name),"zero, multicast or AWDL BSSID");
  }
  auto p=valid;p[8]=0x10;check(!router_beacon(p,6,name),"FCS not expected");
  p=valid;p[46]=0;check(!router_beacon(p,6,name),"zero interval");
  p=valid;p[48]=0x13;check(!router_beacon(p,6,name),"IBSS");
  p=valid;p[48]=1;check(!personal_ccmp(p),"no privacy");
  p=valid;p.push_back(221);check(!router_beacon(p,6,name),"incomplete trailing IE header");
  p=valid;p.insert(p.end(),{221,2,1});check(!router_beacon(p,6,name),"incomplete trailing IE");
  p=valid;element(p,0,name);check(!router_beacon(p,6,name),"duplicate SSID");
  p=valid;element(p,3,{6});check(!router_beacon(p,6,name),"duplicate DS");
  p=valid;element(p,48,personal);check(!router_beacon(p,6,name),"duplicate RSN");
  p=valid;element(p,221,{1,2,3});check(personal_ccmp(p),"vendor IE");
  for(const auto ch:Bytes{6,44,149}) {
    Bytes ht(22);ht[0]=ch;
    auto b=beacon(ch);
    check(!router_beacon(b,ch,name),"no primary IE");
    element(b,61,ht);check(router_beacon(b,ch,name).has_value(),"HT primary");
    element(b,3,{ch});check(router_beacon(b,ch,name).has_value(),"matching HT and DS");
    element(b,61,ht);check(!router_beacon(b,ch,name),"duplicate HT");
    b=beacon(ch);element(b,3,{ch});ht[0]=11;element(b,61,ht);
    check(!router_beacon(b,ch,name),"conflicting HT and DS");
    b=beacon(ch);element(b,61,{ch});check(!router_beacon(b,ch,name),"short HT");
  }
  for(size_t index:{0u,2u,5u,8u,11u,14u,17u}) {
    auto s=personal;s[index]^=1;
    check(!personal_ccmp(secured(s)) && router_beacon(secured(s),6,name),"wrong version, OUI or suite");
  }
  auto s=personal;s[5]=2;observation=router_beacon(secured(s),6,name);
  check(observation && observation->security.group==station::tkip && observation->security.ccmp,"TKIP group and CCMP pairwise");
  s=personal;s[18]=0xc0;observation=router_beacon(secured(s),6,name);
  check(personal_ccmp(secured(s)) && observation && observation->security.pmf_required,"mandatory PMF keeps PSK and CCMP");
  s=personal;s[18]=0x80;s.insert(s.end(),{0,0,0,15,172,6});
  observation=router_beacon(secured(s),6,name);
  check(observation && observation->security.pmf_capable && !observation->security.pmf_required,"optional PMF");
  s=personal;s[12]=2;s.insert(s.begin()+14,{0,15,172,8});
  s[6]=2;s.insert(s.begin()+8,{0,15,172,2});
  observation=router_beacon(secured(s),6,name);
  check(personal_ccmp(secured(s)) && observation && observation->security.sae,"multiple pairwise and AKM suites");
  s=personal;s.resize(18);check(personal_ccmp(secured(s)),"absent RSN capabilities");
  for(size_t index:{6u,12u}) {
    s=personal;s[index]=0;check(!router_beacon(secured(s),6,name),"zero suite count");
    s[index]=255;s[index+1]=255;check(!router_beacon(secured(s),6,name),"oversized suite count");
  }
  s=personal;s.pop_back();check(!router_beacon(secured(s),6,name),"short capabilities");
  s=personal;s.insert(s.end(),{1,0});check(!router_beacon(secured(s),6,name),"missing PMKID");
  s=personal;s.insert(s.end(),{0,0,0});check(!router_beacon(secured(s),6,name),"partial group management suite");
  windows_authorization();
  std::printf("%d checks, %d failures\n",checks,failures);
  return failures?1:0;
}
