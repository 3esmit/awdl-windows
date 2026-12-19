// SPDX-License-Identifier: GPL-2.0-only
// Modified 2026-12-19: optional router check on the unassociated station.
#include <iostream>
#include <memory>
#include "mt7925_device.h"
#include "mt7925_bridge.h"
#include "mt7925_shutdown.h"
#include "mt7925_wlan.h"

namespace {
std::atomic<bool> stop_requested{false};
BOOL WINAPI interrupted(DWORD event) {
  if(event==CTRL_C_EVENT || event==CTRL_BREAK_EVENT || event==CTRL_CLOSE_EVENT) {stop_requested=true;return TRUE;}
  return FALSE;
}
int number(const std::wstring& s) {
  size_t end=0;int n=std::stoi(s,&end);
  if(end!=s.size())throw std::runtime_error("invalid numeric argument");return n;
}
mt7925::Bytes selected_ssid() {
  // The controller supplies one network name without putting it in the
  // command line, radio diagnostics or a temporary file.
  wchar_t name[33]{};
  const DWORD n=GetEnvironmentVariableW(L"AWDL_ROUTER_SSID",name,33);
  SetEnvironmentVariableW(L"AWDL_ROUTER_SSID",nullptr);
  mt7925::Bytes ssid(32);
  const int size=n && n<=32 ? WideCharToMultiByte(CP_UTF8,WC_ERR_INVALID_CHARS,name,int(n),
      reinterpret_cast<char*>(ssid.data()),32,nullptr,nullptr) : 0;
  if(!size)throw std::runtime_error("--check-router requires AWDL_ROUTER_SSID (1..32 UTF-8 bytes)");
  ssid.resize(size);
  return ssid;
}
}
int wmain(int argc,wchar_t** argv) {
  if(argc==1 || (argc==2 && std::wstring(argv[1])==L"--help")) {
    std::cout<<"MT7925 native radio-link v3 backend (experimental)\n"
      "--run --firmware DIR --country XX --channel N --power-half-dbm N\n"
      "--run --managed-station --channel 44|149 [--seconds N]\n"
      "--watch-windows-station --seconds 1..600 [--stop-file PATH]\n"
      "Optional: --environment 0|1|2, --seconds 1..600, --fixed-channel (bounded trial). Legacy OFDM, 20 MHz.\n"
      "--station-context requires --fixed-channel, --seconds and a v2 driver. Adds an unassociated station beside the monitor.\n"
      "--check-router requires --station-context and AWDL_ROUTER_SSID. Only checks for matching beacons, never joins.\n"
      "--check-awdl-pause requires --station-context and the experimental pause-capable driver.\n"
      "--station-first boots the unassociated station and waits for an AWDL client to enable the monitor.\n"
      "--match-5ghz listens for that router before station setup. Uses 149 or 44 if matched, otherwise stays on channel 6.\n"
      "--stop-file PATH permits the trial supervisor to request a graceful STOP.\n"
      "--capture PATH records filtered frame headers (32 MiB maximum); TX is local acceptance only.\n"
      "--run starts firmware/monitor and allows client RF transmission. Never installs or elevates.\n"
      "Own MAC is programmed on SET_ADDRESS; actual peer ACK/AirDrop are unverified.\n";
    return 0;
  }
  try {
    if(std::wstring(argv[1])==L"--watch-windows-station") {
      if((argc!=4 && argc!=6) || std::wstring(argv[2])!=L"--seconds" ||
          (argc==6 && std::wstring(argv[4])!=L"--stop-file"))
        throw std::runtime_error("--watch-windows-station requires --seconds 1..600 and optionally --stop-file");
      const int seconds=number(argv[3]);
      if(seconds<1 || seconds>600)
        throw std::runtime_error("--watch-windows-station requires --seconds 1..600");
      const std::filesystem::path stop_file=argc==6 ? std::filesystem::path(argv[5]) : std::filesystem::path{};
      if(argc==6 && (!stop_file.is_absolute() || mt7925::stop_file_present(stop_file)))
        throw std::runtime_error("stop file requires an absent absolute path");
      if(!SetConsoleCtrlHandler(interrupted,TRUE))throw mt7925::win_error("register stop handler");
      const auto deadline=GetTickCount64()+uint64_t(seconds)*1000;
      mt7925::watch_station([deadline,stop_file]{
        return stop_requested.load() || GetTickCount64()>=deadline || mt7925::stop_file_present(stop_file);
      },std::cerr);
      return 0;
    }
    mt7925::Config c{{'0','0'},0,0,0,20,0,0};
    std::filesystem::path folder,stop_file,capture_file;bool run=false,country=false,channel=false,power=false,env=false;
    int seconds=0;bool fixed_channel=false,station_context=false,check_router=false,match_5ghz=false;
    bool check_awdl_pause=false,station_first=false,managed_station=false;
    for(int i=1;i<argc;++i) {
      const std::wstring key=argv[i];
      if(key==L"--run" && !run){run=true;continue;}
      if(key==L"--fixed-channel" && !fixed_channel){fixed_channel=true;continue;}
      if(key==L"--match-5ghz" && !match_5ghz){match_5ghz=true;continue;}
      if(key==L"--check-awdl-pause" && !check_awdl_pause){check_awdl_pause=true;continue;}
      if(key==L"--station-first" && !station_first){station_first=true;continue;}
      if(key==L"--managed-station" && !managed_station){managed_station=true;continue;}
      if(key==L"--check-router") {
        if(check_router)throw std::runtime_error("duplicate --check-router");
        check_router=true;continue;
      }
      if(key==L"--station-context") {
        if(station_context)throw std::runtime_error("duplicate --station-context");
        station_context=true;continue;
      }
      if(i+1>=argc)throw std::runtime_error("missing argument value");
      const std::wstring value=argv[++i];
      if(key==L"--firmware" && folder.empty())folder=value;
      else if(key==L"--stop-file" && stop_file.empty())stop_file=value;
      else if(key==L"--capture" && capture_file.empty())capture_file=value;
      else if(key==L"--country" && !country && value.size()==2 && value[0]<=127 && value[1]<=127) {
        c.country={uint8_t(value[0]),uint8_t(value[1])};country=true;
      } else if(key==L"--channel" && !channel) {c.primary=c.center=uint32_t(number(value));channel=true;}
      else if(key==L"--power-half-dbm" && !power) {c.power=number(value);power=true;}
      else if(key==L"--environment" && !env) {c.environment=uint32_t(number(value));env=true;}
      else if(key==L"--seconds" && !seconds) {
        seconds=number(value);
        if(seconds<1 || seconds>600)throw std::runtime_error("trial seconds must be 1..600");
      }
      else throw std::runtime_error("unknown or duplicate option");
    }
    if(station_context && !fixed_channel)throw std::runtime_error("--station-context requires --fixed-channel");
    if(station_context && !seconds)throw std::runtime_error("--station-context requires --seconds");
    if(check_router && !station_context)throw std::runtime_error("--check-router requires --station-context");
    if(check_awdl_pause && !station_context)throw std::runtime_error("--check-awdl-pause requires --station-context");
    if(station_first && (!station_context || match_5ghz))
      throw std::runtime_error("--station-first requires --station-context on an explicitly selected channel");
    if(match_5ghz && (!check_router || c.primary!=6))throw std::runtime_error("--match-5ghz requires --check-router and --channel 6");
    auto ssid=check_router ? selected_ssid() : mt7925::Bytes{};
    if(managed_station) {
      if(!run || !channel || (c.primary!=44 && c.primary!=149) || !folder.empty() || country || power || env ||
          station_context || station_first || check_awdl_pause || check_router || match_5ghz)
        throw std::runtime_error("--managed-station requires --run and channel 44 or 149 on the installed managed driver");
      station_context=station_first=fixed_channel=true;
    } else if(!run || folder.empty() || !country || !channel || !power) {
      throw std::runtime_error("explicit --run and required configuration missing");
    }
    if(!stop_file.empty() && (!stop_file.is_absolute() || !seconds || mt7925::stop_file_present(stop_file)))
      throw std::runtime_error("stop file requires an absent absolute path and a bounded runtime");
    std::unique_ptr<FrameCapture> capture;
    if(!capture_file.empty()) {
      if(!capture_file.is_absolute() || !seconds || std::filesystem::exists(capture_file))
        throw std::runtime_error("capture requires an absent absolute path and a bounded runtime");
      capture=std::make_unique<FrameCapture>(capture_file.string());
      if(!capture->is_open())throw std::runtime_error("cannot create capture file");
    }
    auto request=managed_station ? mt7925::Bytes{} : mt7925::start_request(mt7925::firmware_bundle(folder),c);
    const auto deadline=seconds?GetTickCount64()+uint64_t(seconds)*1000:0;
    auto stopping=[deadline,stop_file]{
      if(deadline && GetTickCount64()>=deadline)stop_requested=true;
      if(mt7925::stop_file_present(stop_file))stop_requested=true;
      return stop_requested.load();
    };
    PipeServer pipe(RADIO_LINK_PIPE_NAME,stopping);
    if(!pipe.valid())throw std::runtime_error("radio pipe unavailable (another backend may be running)");
    if(!SetConsoleCtrlHandler(interrupted,TRUE))throw mt7925::win_error("register stop handler");
    mt7925::Device driver(managed_station);
    mt7925::Bridge session(driver,c.primary,stopping,std::chrono::milliseconds(2000),fixed_channel,capture.get(),station_context,
                            std::cerr,std::move(ssid),check_awdl_pause,station_first,managed_station);
    std::exception_ptr failure;
    try {
      session.start(request);
      if(station_first && !managed_station)std::cerr<<"MT7925 station booted with the AWDL monitor off"<<std::endl;
      if(match_5ghz) {
        const auto choice=session.match_router_channel([]{return GetTickCount64();});
        c.primary=choice.awdl;
        std::cout<<"MT7925 router primary "<<choice.router<<std::endl;
        std::cout<<"MT7925 fixed channel "<<c.primary<<std::endl;
      }
      std::cout<<"Local radio initialized; waiting for AWDL client. Hardware peer ACK/transfer unverified."<<std::endl;
      std::cerr<<"SET_ADDRESS waits for firmware OMAC update before accepting the client's source.\n";
      mt7925::serve(pipe,session,uint8_t(c.primary),stop_requested);
    } catch(const mt7925::StopRequested&) {
      std::cout<<"Radio runtime limit reached or stop requested."<<std::endl;
    } catch(...) {failure=std::current_exception();}
    stop_requested=true;
    // serve has joined the polling worker; this report does not call the driver.
    try {
      session.report_router(std::cerr);
      std::cerr<<"Native RX diagnostics JSON: ";session.rx_diagnostics().write_json(std::cerr);std::cerr<<'\n';
    }
    catch(...) {std::cerr<<"Native RX diagnostics output failed.\n";}
    // Also attempted after a failed START. Kernel handle cleanup is a fallback,
    // not a substitute for reporting a failed explicit stop.
    if(managed_station && !session.attached()) {
      if(failure)std::rethrow_exception(failure);
    } else mt7925::finish_session(session,driver,failure,bool(capture),std::cout,std::cerr,managed_station);
    return 0;
  } catch(const std::exception& e) {std::cerr<<e.what()<<'\n';return 1;}
}
