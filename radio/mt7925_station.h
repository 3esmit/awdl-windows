// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "mt7925_codec.h"
#include <optional>

namespace mt7925 {
// Report what the router advertises. The PSK and CCMP selectors say nothing
// about mandatory management frame protection or the group cipher.
struct RouterSecurity {
  enum class Rsn { Absent, OtherVersion, Version1 };
  Rsn rsn=Rsn::Absent;
  uint32_t group=0;
  bool privacy=false,ccmp=false,psk=false,sae=false,pmf_capable=false,pmf_required=false;
  bool operator==(const RouterSecurity&) const = default;
};
struct RouterBeacon {
  std::array<uint8_t,6> bssid;
  RouterSecurity security;
  uint16_t interval;
  std::optional<uint8_t> dtim;
  std::optional<int> signal_dbm;
};

namespace station {
// IEEE selectors read little-endian. A transition network can advertise
// multiple alternatives, including both PSK and SAE.
constexpr uint32_t tkip=0x02ac0f00,ccmp=0x04ac0f00,psk=0x02ac0f00,sae=0x08ac0f00;
inline std::optional<RouterSecurity> rsn(std::span<const uint8_t> p,bool privacy) {
  if(p.size()<2)return std::nullopt;
  RouterSecurity info;
  info.privacy=privacy;
  info.rsn=RouterSecurity::Rsn::OtherVersion;
  if(le16(p,0)!=1)return info;
  if(p.size()<6)return std::nullopt;
  info.rsn=RouterSecurity::Rsn::Version1;
  info.group=le32(p,2);
  p=p.subspan(6);
  for(bool pairwise:{true,false}) {
    if(p.size()<2)return std::nullopt;
    const auto count=le16(p,0);
    p=p.subspan(2);
    if(!count || count>p.size()/4)return std::nullopt;
    for(uint32_t i=0;i<count;++i) {
      const auto selector=le32(p,4*i);
      if(pairwise)info.ccmp|=selector==ccmp;
      else {
        info.psk|=selector==psk;
        info.sae|=selector==sae;
      }
    }
    p=p.subspan(4*count);
  }
  if(!p.empty()) {
    if(p.size()<2)return std::nullopt;
    info.pmf_required=(le16(p,0)&0x40)!=0;
    info.pmf_capable=(le16(p,0)&0x80)!=0;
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
  return info;
}
}

// Only inspect the configured visible network on the station's channel.
// A beacon describes a possible access point and cannot authenticate it.
inline std::optional<RouterBeacon> router_beacon(std::span<const uint8_t> packet,uint32_t primary,
                                                 std::span<const uint8_t> ssid) {
  // raw_rx.c adds an optional antenna signal byte only for station beacons.
  if(packet.size()<14+36 || packet.size()>16384 || !primary || primary>165)return std::nullopt;
  const bool measured=le32(packet,4)==0x2a;
  const unsigned header=measured?15:14;
  if(packet.size()<header+36 || le32(packet,0)!=(header<<16) ||
     (!measured && le32(packet,4)!=10) || le16(packet,8)!=0)return std::nullopt;
  const auto frequency=primary==14?2484u:primary<14?2407+5*primary:5000+5*primary;
  if(le16(packet,10)!=frequency || le16(packet,12)!=(primary<=14?0x80u:0x100u))return std::nullopt;

  const auto f=packet.subspan(header);
  if(le16(f,0)!=0x80 || (f[22]&15) || (f[10]&1) ||
     !std::all_of(f.begin()+4,f.begin()+10,[](uint8_t b){return b==0xff;}) ||
     !std::equal(f.begin()+10,f.begin()+16,f.begin()+16))return std::nullopt;
  constexpr std::array<uint8_t,6> awdl={0,0x25,0,0xff,0x94,0x73};
  RouterBeacon result{};
  result.interval=uint16_t(le16(f,32));
  if(measured) {
    const int dbm=static_cast<int8_t>(packet[14]);
    if(dbm < -110 || dbm>0)return std::nullopt;
    result.signal_dbm=dbm;
  }
  std::copy_n(f.begin()+16,6,result.bssid.begin());
  const auto cap=le16(f,34);
  result.security.privacy=(cap&0x10)!=0;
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
    } else if(id==5) { // TIM, the count changes each beacon but the period is stable.
      if(result.dtim || value.size()<4 || value[0]>=value[1])return std::nullopt;
      result.dtim=value[1];
    } else if(id==61) { // HT Operation
      if(ht || value.size()!=22 || value[0]!=primary)return std::nullopt;
      ht=true;
    } else if(id==48) {
      if(result.security.rsn!=RouterSecurity::Rsn::Absent)return std::nullopt;
      const auto security=station::rsn(value,(cap&0x10)!=0);
      if(!security)return std::nullopt;
      result.security=*security;
    }
  }
  if(!matched || !(ds || ht))return std::nullopt;
  return result;
}
} // namespace mt7925
