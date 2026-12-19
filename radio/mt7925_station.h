// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "mt7925_codec.h"
#include <optional>

namespace mt7925 {
enum class RouterSecurity { Unknown, Unsupported, Wpa2Personal };
struct RouterBeacon {
  std::array<uint8_t,6> bssid;
  RouterSecurity security;
  uint16_t interval;
};

namespace station {
// RSN advertises alternatives. Require the exact IEEE selectors for both
// CCMP-128 ciphers and PSK, even on an AP offering additional suites.
inline std::optional<RouterSecurity> rsn(std::span<const uint8_t> p,bool privacy) {
  if(p.size()<2)return std::nullopt;
  if(le16(p,0)!=1)return RouterSecurity::Unsupported;
  if(p.size()<6)return std::nullopt;
  constexpr uint32_t ccmp=0x04ac0f00,psk=0x02ac0f00; // selectors read little-endian
  bool supported=privacy && le32(p,2)==ccmp;
  p=p.subspan(6);
  for(uint32_t selector:{ccmp,psk}) {
    if(p.size()<2)return std::nullopt;
    const auto count=le16(p,0);
    p=p.subspan(2);
    if(!count || count>p.size()/4)return std::nullopt;
    bool found=false;
    for(uint32_t i=0;i<count;++i)if(le32(p,4*i)==selector)found=true;
    supported=supported && found;
    p=p.subspan(4*count);
  }
  if(!p.empty()) {
    if(p.size()<2)return std::nullopt;
    if(le16(p,0)&0x40)supported=false; // Management frame protection required.
    p=p.subspan(2);
  }
  // Optional PMKID list and group management cipher must fit exactly.
  if(!p.empty()) {
    if(p.size()<2)return std::nullopt;
    const auto count=le16(p,0);
    p=p.subspan(2);
    if(count>p.size()/16)return std::nullopt;
    p=p.subspan(16*count);
    if(!p.empty() && p.size()!=4)return std::nullopt;
  }
  return supported?RouterSecurity::Wpa2Personal:RouterSecurity::Unsupported;
}
}

// Only inspect the configured visible network on the station's channel.
// A beacon describes a possible access point and cannot authenticate it.
inline std::optional<RouterBeacon> router_beacon(std::span<const uint8_t> packet,uint32_t primary,
                                                 std::span<const uint8_t> ssid) {
  // raw_rx.c supplies a fixed radiotap FLAGS + CHANNEL header without FCS.
  if(packet.size()<14+36 || packet.size()>16384 || le32(packet,0)!=(14u<<16) ||
     le32(packet,4)!=10 || le16(packet,8)!=0 || !primary || primary>165)return std::nullopt;
  const auto frequency=primary==14?2484u:primary<14?2407+5*primary:5000+5*primary;
  if(le16(packet,10)!=frequency || le16(packet,12)!=(primary<=14?0x80u:0x100u))return std::nullopt;

  const auto f=packet.subspan(14);
  if(le16(f,0)!=0x80 || (f[22]&15) || (f[10]&1) ||
     !std::all_of(f.begin()+4,f.begin()+10,[](uint8_t b){return b==0xff;}) ||
     !std::equal(f.begin()+10,f.begin()+16,f.begin()+16))return std::nullopt;
  constexpr std::array<uint8_t,6> awdl={0,0x25,0,0xff,0x94,0x73};
  RouterBeacon result{{},RouterSecurity::Unknown,uint16_t(le16(f,32))};
  std::copy_n(f.begin()+16,6,result.bssid.begin());
  const auto cap=le16(f,34);
  if(result.bssid==awdl || result.bssid==std::array<uint8_t,6>{} ||
     !result.interval || (cap&3)!=1)return std::nullopt; // Infrastructure ESS only.
  if(ssid.empty() || ssid.size()>32 ||
     std::all_of(ssid.begin(),ssid.end(),[](uint8_t b){return b==0;}))return std::nullopt;

  bool matched=false,ds=false,ht=false;
  auto ies=f.subspan(36);
  while(!ies.empty()) {
    if(ies.size()<2 || ies[1]>ies.size()-2)return std::nullopt;
    const auto id=ies[0];
    const auto value=ies.subspan(2,ies[1]);
    ies=ies.subspan(2+value.size());
    if(id==0) {
      if(matched || !std::equal(value.begin(),value.end(),ssid.begin(),ssid.end()))return std::nullopt;
      matched=true;
    } else if(id==3) { // DS Parameter Set
      if(ds || value.size()!=1 || value[0]!=primary)return std::nullopt;
      ds=true;
    } else if(id==61) { // HT Operation
      if(ht || value.size()!=22 || value[0]!=primary)return std::nullopt;
      ht=true;
    } else if(id==48) {
      if(result.security!=RouterSecurity::Unknown)return std::nullopt;
      const auto security=station::rsn(value,(cap&0x10)!=0);
      if(!security)return std::nullopt;
      result.security=*security;
    }
  }
  if(!matched || !(ds || ht))return std::nullopt;
  return result;
}
} // namespace mt7925
