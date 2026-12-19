// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <winsock2.h>
#include <iphlpapi.h>
#include <wlanapi.h>
#include <optional>

#include "mt7925_device.h"

namespace mt7925 {
inline std::optional<mt_station_observation> station_observation(
    const mt_station_status& state,const WLAN_CONNECTION_ATTRIBUTES& current) {
  const auto& association=current.wlanAssociationAttributes;
  const auto& security=current.wlanSecurityAttributes;
  const auto size=association.dot11Ssid.uSSIDLength;
  if(!state.generation || current.isState!=wlan_interface_state_connected ||
     current.wlanConnectionMode!=wlan_connection_mode_profile ||
     association.dot11BssType!=dot11_BSS_type_infrastructure ||
     !security.bSecurityEnabled || security.bOneXEnabled ||
     security.dot11AuthAlgorithm!=DOT11_AUTH_ALGO_RSNA_PSK ||
     security.dot11CipherAlgorithm!=DOT11_CIPHER_ALGO_CCMP || !size || size>DOT11_SSID_MAX_LENGTH)
    return std::nullopt;
  mt_station_observation seen{};
  seen.version=MT_STATION_OBSERVATION_VERSION;
  seen.luid=state.luid;
  seen.generation=state.generation;
  seen.ssid_size=size;
  std::copy_n(association.dot11Ssid.ucSSID,size,seen.ssid);
  std::copy_n(association.dot11Bssid,6,seen.bssid);
  return seen;
}

class WlanConnection {
  HANDLE handle_=nullptr;
  const GUID guid_;
public:
  explicit WlanConnection(uint64_t value):guid_([value]{
    NET_LUID luid{};luid.Value=value;
    GUID guid{};
    if(ConvertInterfaceLuidToGuid(&luid,&guid)!=NO_ERROR)
      throw std::runtime_error("Windows did not expose the MT7925 WLAN interface");
    return guid;
  }()) {
    DWORD version=0;
    const DWORD result=WlanOpenHandle(2,nullptr,&version,&handle_);
    if(result!=ERROR_SUCCESS)throw std::runtime_error("WLAN AutoConfig is unavailable (Windows "+std::to_string(result)+")");
  }
  ~WlanConnection(){WlanCloseHandle(handle_,nullptr);}
  WlanConnection(const WlanConnection&)=delete;
  WlanConnection& operator=(const WlanConnection&)=delete;

  auto observe(const mt_station_status& state) const -> std::optional<mt_station_observation> {
    if(!state.generation)return std::nullopt;
    void* data=nullptr;DWORD size=0;
    const DWORD result=WlanQueryInterface(handle_,&guid_,wlan_intf_opcode_current_connection,
        nullptr,&size,&data,nullptr);
    struct WlanData {void* data; ~WlanData(){if(data)WlanFreeMemory(data);}} cleanup{data};
    if(result==ERROR_INVALID_STATE || result==ERROR_INVALID_PARAMETER || result==ERROR_NOT_FOUND)return std::nullopt;
    if(result==ERROR_ACCESS_DENIED)
      throw std::runtime_error("Windows denied WLAN connection details. The station port remains closed.");
    if(result!=ERROR_SUCCESS || !data || size<sizeof(WLAN_CONNECTION_ATTRIBUTES))
      throw std::runtime_error("WLAN AutoConfig connection status unavailable (Windows "+std::to_string(result)+")");
    return station_observation(state,*static_cast<const WLAN_CONNECTION_ATTRIBUTES*>(data));
  }
};

template<class Stopping>
void watch_station(Stopping stopping,std::ostream& events) {
  Device driver(true);
  const auto luid=driver.station_status().luid;
  WlanConnection connection(luid);
  bool granted=false;
  events<<"Watching Windows authorization for the installed MT7925"<<std::endl;
  while(!stopping()) {
    const auto state=driver.station_status();
    if(luid!=state.luid)throw std::runtime_error("The MT7925 Windows interface changed");
    auto observation=connection.observe(state);
    const bool accepted=observation && driver.observe_station(&*observation);
    if(accepted!=granted) {
      if(!accepted)driver.observe_station(nullptr);
      granted=accepted;
      events<<(granted ? "Windows authorized the MT7925 station" : "MT7925 station authorization closed")<<std::endl;
    }
    Sleep(250);
  }
  if(granted)driver.observe_station(nullptr);
}
}
