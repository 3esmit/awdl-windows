// SPDX-License-Identifier: GPL-2.0-only
// Modified 2026-12-19: check the selected router alongside a v2 station.
#pragma once
#include <atomic>
#include <chrono>
#include <functional>
#include <filesystem>
#include <iostream>
#include <mutex>
#include <thread>
#include "mt7925_codec.h"
#include "mt7925_station.h"
#include "pipe_server.h"
#include "frame_capture.h"
#include "mt7925_rx_diagnostics.h"

namespace mt7925 {
class StopRequested : public std::exception {
public:
  const char* what() const noexcept override {return "radio stop requested";}
};
inline bool stop_file_present(const std::filesystem::path& path) {
  return !path.empty() && std::filesystem::exists(path);
}
// std::this_thread::sleep_for(1 ms) can last a whole scheduler tick (~15.6 ms)
// on Windows, so every momentarily full TX ring stalled sending that long.
inline void backpressure_pause() {
  struct LocalTimer {
    HANDLE handle=CreateWaitableTimerExW(nullptr,nullptr,CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,TIMER_ALL_ACCESS);
    ~LocalTimer(){if(handle)CloseHandle(handle);}
  };
  thread_local LocalTimer local;
  auto timer=local.handle;
  LARGE_INTEGER due;due.QuadPart=-2500; // 250 us
  if(timer && SetWaitableTimer(timer,&due,0,nullptr,nullptr,FALSE) && WaitForSingleObject(timer,1000)==WAIT_OBJECT_0)return;
  std::this_thread::sleep_for(std::chrono::milliseconds(1));
}
// Keep one requested network in memory for this session only. A shared name or
// changing security declaration cannot identify one router for a later join.
class RouterCheck {
  Bytes ssid_;
  std::optional<RouterBeacon> first_;
  bool ambiguous_=false,off_channel_=false;
  uint64_t count_=0;
  int64_t signal_sum_=0,measurements_=0;
public:
  explicit RouterCheck(Bytes ssid):ssid_(std::move(ssid)) {
    if(ssid_.size()>32)throw std::runtime_error("router SSID exceeds 32 bytes");
  }
  bool enabled() const {return !ssid_.empty();}
  bool select(std::span<const uint8_t> packet,uint32_t channel) {
    first_=router_beacon(packet,channel,ssid_);
    return first_.has_value();
  }
  void fallback() {off_channel_=true;}
  void observe(std::span<const uint8_t> packet,uint32_t channel) {
    // A similarly named 2.4 GHz network is not the selected 5 GHz AP.
    if(off_channel_)return;
    const auto match=router_beacon(packet,channel,ssid_);
    if(!match)return;
    if(!first_)first_=match;
    if(first_->bssid!=match->bssid || first_->security!=match->security ||
       first_->interval!=match->interval || first_->dtim!=match->dtim)ambiguous_=true;
    if(match->signal_dbm) {
      signal_sum_+=*match->signal_dbm;
      ++measurements_;
    }
    ++count_;
  }
  void report(std::ostream& out) const {
    if(!enabled())return;
    const char* status=off_channel_ ? "off-channel" : !count_ ? "unseen" : ambiguous_ ? "ambiguous" : "matched";
    out<<"MT7925 router check "<<status<<" beacons="<<count_<<'\n';
    if(!count_ || ambiguous_)return;
    const auto& s=first_->security;
    out<<"MT7925 router profile interval="<<first_->interval<<" dtim=";
    if(first_->dtim)out<<unsigned(*first_->dtim);else out<<"unknown";
    out<<" dbm=";
    if(measurements_)out<<signal_sum_/measurements_;else out<<"unknown";
    out<<" privacy="<<int(s.privacy);
    if(s.rsn==RouterSecurity::Rsn::Version1) {
      const char* group=s.group==station::ccmp ? "ccmp" : s.group==station::tkip ? "tkip" : "other";
      out<<" rsn=1 group="<<group<<" pairwise-ccmp="<<int(s.ccmp)<<" psk="<<int(s.psk)
         <<" sae="<<int(s.sae)<<" pmf-capable="<<int(s.pmf_capable)<<" pmf-required="<<int(s.pmf_required);
    } else out<<" rsn="<<(s.rsn==RouterSecurity::Rsn::Absent?"absent":"other-version");
    out<<'\n';
  }
};

// The production Device and offline model share the exact bridge consumer.
// Only one command reader is allowed; POLL is serviced by a separate thread.
template<class Driver> class Bridge {
  Driver& driver_;
  std::mutex io_, policy_;
  uint32_t primary_;
  bool fixed_channel_;
  bool station_context_;
  bool check_awdl_pause_;
  bool station_first_;
  bool managed_station_;
  bool attached_=false;
  std::ostream& events_;
  std::array<uint8_t,6> source_{}, bssid_{};
  bool identity_=false;
  std::function<bool()> stopping_;
  std::chrono::milliseconds budget_;
  FrameCapture* capture_;
  RouterCheck router_;
  RxDiagnostics rx_;
  Reply call(uint32_t op,std::span<const uint8_t> p={}) {
    std::lock_guard lock(io_);return driver_.call(op,p);
  }
  static void healthy(const Reply& r) {
    if(!r.ready || r.error || r.stop_error)throw std::runtime_error(
      "radio not ready: stage="+std::to_string(r.stage)+" result="+std::to_string(r.result)+
      " error="+std::to_string(r.error)+" stop_error="+std::to_string(r.stop_error));
  }
  bool fixed_geometry(const Reply& r) const {
    return r.primary==primary_ && r.center==primary_ && r.width==20;
  }
  static void station_parked(const Reply& r) {
    if(r.result || r.ready || !r.attempted || r.stopped || r.error || r.stop_error ||
        !r.published || r.quiescent || r.stage!=12)
      throw std::runtime_error("MT7925 station did not start with the monitor disabled");
  }
  void station_prepared(const Reply& r) const {
    station_parked(r);
    if(!fixed_geometry(r))throw std::runtime_error("station channel differs from the fixed AWDL channel");
  }
  Reply command_while_parked(uint32_t op,const Bytes& input) {
    const auto deadline=std::chrono::steady_clock::now()+budget_;
    for(;;){
      if(stopping_())throw StopRequested();
      const auto r=call(op,input);
      if(!r.result)return r;
      if(r.result!=-3 || r.error || r.stop_error || r.stopped || std::chrono::steady_clock::now()>=deadline)
        throw std::runtime_error("radio operation failed with monitor parked: "+std::to_string(r.result));
      backpressure_pause();
    }
  }
  Reply retry(uint32_t op,const Bytes& input,int32_t pending) {
    const auto until=std::chrono::steady_clock::now()+budget_;
    for(;;) {
      if(stopping_())throw StopRequested();
      auto r=call(op,input);healthy(r);
      if(!r.result)return r;
      if(r.result!=pending)throw std::runtime_error("radio operation failed: "+std::to_string(r.result));
      if(std::chrono::steady_clock::now()>=until)throw std::runtime_error("radio backpressure timeout");
      backpressure_pause();
    }
  }
  void check_monitor_transition() {
    // Keep POLL out until the monitor is restored. The daemon has not yet
    // published its source address or queued a transmit in this trial.
    std::lock_guard lock(io_);
    const auto paused=driver_.call(AwdlMonitor,awdl_monitor_request(false));
    station_prepared(paused);
    const auto resumed=driver_.call(AwdlMonitor,awdl_monitor_request(true));
    healthy(resumed);
    if(resumed.result || !fixed_geometry(resumed))
      throw std::runtime_error("MT7925 AWDL monitor resume failed");
    events_<<"MT7925 AWDL monitor paused and resumed on the same station channel"<<std::endl;
  }
public:
  Bridge(Driver& driver,uint32_t primary,std::function<bool()> stopping,
         std::chrono::milliseconds budget=std::chrono::milliseconds(2000),bool fixed_channel=false,
         FrameCapture* capture=nullptr,bool station_context=false,std::ostream& events=std::cerr,
         Bytes router_ssid={},bool check_awdl_pause=false,bool station_first=false,bool managed_station=false):
    driver_(driver),primary_(primary),fixed_channel_(fixed_channel),station_context_(station_context),
    check_awdl_pause_(check_awdl_pause),station_first_(station_first),managed_station_(managed_station),events_(events),
    stopping_(std::move(stopping)),budget_(budget),capture_(capture),router_(std::move(router_ssid)){
    if(station_context_ && !fixed_channel_)throw std::runtime_error("--station-context requires --fixed-channel");
    if(router_.enabled() && !station_context_)throw std::runtime_error("--check-router requires --station-context");
    if(check_awdl_pause_ && !station_context_)throw std::runtime_error("--check-awdl-pause requires --station-context");
    if(station_first_ && !station_context_)throw std::runtime_error("--station-first requires --station-context");
    if(managed_station_ && (!station_first_ || router_.enabled() || check_awdl_pause_))
      throw std::runtime_error("managed station requires an existing fixed channel without radio trial controls");
  }
  Reply start(const Bytes& request) {
    if(managed_station_ && !request.empty())throw std::runtime_error("managed station already owns its firmware");
    auto r=call(managed_station_ ? AttachStation : station_first_ ? StartStation : Start,request);
    if(managed_station_ && !r.result)attached_=true;
    if(station_first_)station_prepared(r);
    else {
      healthy(r);
      if(r.result || !fixed_geometry(r))throw std::runtime_error("unexpected start result");
    }
    return r;
  }
  // Called once between START and serve, before the daemon or the station can
  // transmit. Listen only for the requested SSID and discard every packet.
  // A same-channel check still needs a fresh beacon after firmware setup.
  struct ChannelChoice {uint32_t router,awdl;};
  template<class Clock> ChannelChoice match_router_channel(Clock now) {
    if(station_first_ || identity_ || !router_.enabled() || primary_!=6)
      throw std::runtime_error("router channel selection requires an idle station with channel 6 fallback");
    auto tune=[&](uint32_t ch) {
      if(stopping_())throw StopRequested();
      const auto r=call(Channel,channel_request(ch,ch,20));healthy(r);
      if(r.result==-1)return false; // Outside this device's channel policy.
      if(r.result || r.primary!=ch || r.center!=ch || r.width!=20)
        throw std::runtime_error("router channel was not applied");
      return true;
    };
    uint32_t found=0;
    for(uint32_t ch:{149u,44u,36u,40u,48u,153u,157u,161u,165u}) {
      if(!tune(ch))continue;
      const auto until=now()+500;
      while(now()<until) {
        if(stopping_())throw StopRequested();
        const auto r=call(Poll);healthy(r);
        if(r.primary!=ch || r.center!=ch || r.width!=20)
          throw std::runtime_error("router channel changed while listening");
        if(r.result==-1 || r.result==-3 || (!r.result && r.record.empty())) {
          backpressure_pause();
          continue;
        }
        if(r.result)throw std::runtime_error("router channel check failed");
        if(router_.select(std::span<const uint8_t>(r.record).subspan(8),ch)) {
          found=ch;
          break;
        }
      }
      if(found)break;
    }
    // The daemon only supports these two 5 GHz channels. Never advertise
    // a different channel or change channels after creating the station.
    if(found==44 || found==149)primary_=found;
    else {
      router_.fallback();
      if(!tune(6))throw std::runtime_error("cannot restore AWDL fallback channel");
    }
    return {found,primary_};
  }
  bool attached() const noexcept {return attached_;}
  Reply stop(){
    if(!managed_station_)return call(Stop);
    const auto deadline=std::chrono::steady_clock::now()+budget_;
    for(;;){
      const auto parked=call(DetachStation);
      if(!parked.result) {
        attached_=false;
        station_parked(parked);
        return parked;
      }
      if(parked.result!=-3 || std::chrono::steady_clock::now()>=deadline)
        throw std::runtime_error("could not detach the AWDL monitor from the station");
      backpressure_pause();
    }
  }
  // Only inspect after the receive worker has joined (serve guarantees this).
  const RxDiagnostics& rx_diagnostics() const noexcept {return rx_;}
  void report_router(std::ostream& out) const {router_.report(out);}
  static uint32_t length(const radio_link_header& h) {
    if(h.reserved || h.length>RADIO_LINK_MAX_PAYLOAD ||
       !((h.type==RADIO_LINK_TX && h.length>=32) ||
         (h.type==RADIO_LINK_SET_CHANNEL && h.length==1) ||
         ((h.type==RADIO_LINK_SET_BSSID_FILTER || h.type==RADIO_LINK_SET_ADDRESS) && h.length==6)))
      throw std::runtime_error("invalid radio-link command envelope");
    return h.length;
  }
  void command(const radio_link_header& h,std::span<const uint8_t> p) {
    if(length(h)!=p.size())throw std::runtime_error("short radio-link command");
    if(h.type==RADIO_LINK_SET_ADDRESS) {
      const auto request=address_request(p,station_context_);
      Reply reply;
      if(station_first_ && !identity_) {
        if(stopping_())throw StopRequested();
        station_prepared(command_while_parked(Address,request));
        reply=command_while_parked(AwdlMonitor,awdl_monitor_request(true));
        healthy(reply);
        if(reply.result)throw std::runtime_error("MT7925 could not attach AWDL to the station");
      } else reply=retry(Address,request,-3);
      if(station_context_) {
        if(!fixed_geometry(reply))
          throw std::runtime_error("station channel differs from the fixed AWDL channel");
        if(check_awdl_pause_ && !identity_)check_monitor_transition();
        events_<<(managed_station_ ? "MT7925 AWDL monitor attached to Windows Wi-Fi" :
            "MT7925 station context ready (unassociated)")<<std::endl;
      }
      std::lock_guard lock(policy_);std::copy(p.begin(),p.end(),source_.begin());identity_=true;
      // Publish local identity only after the firmware command is acknowledged.
      // This does not prove that a peer observed an automatic receiver ACK.
    } else if(h.type==RADIO_LINK_SET_BSSID_FILTER) {
      std::lock_guard lock(policy_);std::copy(p.begin(),p.end(),bssid_.begin());
    } else if(h.type==RADIO_LINK_SET_CHANNEL) {
      const uint32_t ch=p[0];
      if(!ch || ch>165)throw std::runtime_error("invalid channel");
      if(fixed_channel_ && ch!=primary_)throw std::runtime_error("trial channel is fixed; channel change refused");
      if(station_first_ && !identity_) {
        station_prepared(call(Channel,channel_request(ch,ch,20)));
        return;
      }
      auto r=retry(Channel,channel_request(ch,ch,20),-3);
      if(r.primary!=ch || r.center!=ch || r.width!=20)throw std::runtime_error("channel was not applied");
      if(!fixed_channel_)primary_=ch;
    } else {
      auto input=tx_request(p,primary_);
      {
        std::lock_guard lock(policy_);
        if(!identity_ || !std::equal(source_.begin(),source_.end(),input.begin()+26))
          throw std::runtime_error("TX source differs from declared address");
      }
      auto r=retry(Tx,input,-2);
      if(r.primary!=primary_ || r.token>=256)throw std::runtime_error("invalid TX acceptance");
      if(capture_)capture_->transmitted(p);
    }
  }
  Bytes poll(bool* consumed_record=nullptr) {
    // An address acknowledgement can arrive between POLL and classification.
    // Only count reads begun after the station was published.
    bool check_station=false;
    if(station_first_ || router_.enabled()) {
      std::lock_guard lock(policy_);
      if(station_first_ && !identity_) {
        if(consumed_record) *consumed_record=false;
        return {};
      }
      check_station=identity_;
    }
    ++rx_.poll_calls;
    auto r=call(Poll);healthy(r);
    if(consumed_record) *consumed_record=!r.record.empty() || r.result==-1;
    // With a fixed valid POLL envelope and full-sized buffers, INVALID while
    // still healthy is a malformed on-air packet, not a failed transport.
    if((r.result==-3 || r.result==-1) && r.record.empty()){rx_.empty(r.result);return {};}
    if(r.result)throw std::runtime_error("radio polling failed");
    if(r.record.empty()){rx_.empty(0);return {};}
    auto p=std::span<const uint8_t>(r.record).subspan(8);
    const size_t rt=le16(p,2);
    std::lock_guard lock(policy_);
    auto dropped=[&](RxDiagnostics::Reason reason,std::span<const uint8_t> frame) {
      rx_.record(reason,frame,identity_,source_,bssid_);++rx_.normal_returns;return Bytes{};
    };
    if(rt>p.size() || p.size()-rt<24)
      return dropped(RxDiagnostics::ShortHeader,rt<=p.size()?p.subspan(rt):std::span<const uint8_t>{});
    auto frame=p.subspan(rt);
    // AWDL management/data frames use the three-address, non-DS form.
    if(frame[0]&3)return dropped(RxDiagnostics::ProtocolVersion,frame);
    if(frame[1]&3)return dropped(RxDiagnostics::DsForm,frame);
    if((frame[0]&12)==4 || (frame[0]&12)==12)return dropped(RxDiagnostics::FrameType,frame);
    // Infrastructure beacons belong to the station, even before OWL installs
    // its filter. Never forward them to the AWDL client or frame capture.
    if(router_.enabled() && frame[0]==0x80) {
      if(check_station && r.primary==primary_ && r.center==primary_ && r.width==20)
        router_.observe(p,primary_);
      return dropped(RxDiagnostics::Bssid,frame);
    }
    if(std::any_of(bssid_.begin(),bssid_.end(),[](auto b){return b!=0;}) &&
       !std::equal(bssid_.begin(),bssid_.end(),frame.begin()+16))return dropped(RxDiagnostics::Bssid,frame);
    rx_.record(RxDiagnostics::Passed,frame,identity_,source_,bssid_);
    // Do not capture unrelated traffic before the client installs its BSSID.
    if(capture_ && std::any_of(bssid_.begin(),bssid_.end(),[](auto b){return b!=0;})) {
      ++rx_.capture_submitted;capture_->radiotap_frame(p);
    }
    Bytes result(p.begin(),p.end());++rx_.normal_returns;++rx_.returned_frames;return result;
  }
};

// Windows Sleep(1) can take a full scheduler tick. Sleeping after every poll
// capped a busy monitor ring at ~64 packets/s, including discarded traffic.
// Drain bounded batches, then yield with a high-resolution 1 ms timer. A batch
// keeps going while frames keep coming (up to 256) and ends after a few empty
// polls, so a transfer is not held to 32 frames per millisecond and an idle
// ring costs fewer polls than before.
class PollPause {
  HANDLE timer_;
public:
  PollPause():timer_(CreateWaitableTimerExW(nullptr,nullptr,CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,TIMER_ALL_ACCESS)) {
    if(!timer_)throw std::runtime_error("cannot create receive pacing timer");
  }
  ~PollPause(){CloseHandle(timer_);}
  PollPause(const PollPause&)=delete;
  PollPause& operator=(const PollPause&)=delete;
  void operator()() {
    LARGE_INTEGER due;due.QuadPart=-10000;
    if(!SetWaitableTimer(timer_,&due,0,nullptr,nullptr,FALSE) || WaitForSingleObject(timer_,1000)!=WAIT_OBJECT_0)
      throw std::runtime_error("receive pacing timer failed");
  }
};
template<class Session,class Deliver,class Pause>
void receive_loop(Session& session,std::atomic<bool>& stopped,Deliver deliver,Pause& pause) {
  while(!stopped) {
    // Empty output includes filtered frames, so it cannot mean the ring is empty.
    unsigned empty=0;
    for(unsigned i=0;i<256 && !stopped && empty<4;++i) {
      bool consumed=false;
      auto rx=session.poll(&consumed);
      if(!consumed){++empty;continue;}
      empty=0;
      if(!rx.empty())deliver(rx);
    }
    if(!stopped)pause();
  }
}

// A probe that sends no complete command may reconnect. Once a client sends
// commands, departure ends this one hardware generation. No automatic restart.
template<class Session> void serve(PipeServer& pipe,Session& session,uint8_t primary,
                                  std::atomic<bool>& stopped) {
  std::mutex route;
  bool deliver=false;
  std::exception_ptr worker_error;
  std::thread worker([&] {
    try {
      PollPause pause;
      receive_loop(session,stopped,[&](const Bytes& rx) {
          std::lock_guard lock(route);
          if(deliver && !pipe.send(RADIO_LINK_RX,rx,500)) {
            if(!stopped)throw std::runtime_error("client RX pipe closed or stalled");
          }
      },pause);
    } catch(...) {worker_error=std::current_exception();stopped=true;}
  });
  std::exception_ptr reader_error;
  try {
    while(!stopped) {
      if(!pipe.wait_for_client()) {if(!stopped)throw std::runtime_error("pipe accept failed");break;}
      bool hello=false,active=false;
      {
        std::lock_guard lock(route);
        const radio_link_hello h{RADIO_LINK_VERSION,primary,20,{0,0}};
        hello=pipe.send(RADIO_LINK_HELLO,{reinterpret_cast<const uint8_t*>(&h),sizeof(h)},500);
      }
      while(hello && !stopped) {
        radio_link_header h{};
        if(!pipe.read_exact(&h,sizeof(h)))break;
        active=true;
        Bytes p(Session::length(h));
        if(!pipe.read_exact(p.data(),static_cast<DWORD>(p.size()))) {
          if(stopped)throw StopRequested();
          throw std::runtime_error("truncated client command");
        }
        session.command(h,p);
        std::lock_guard lock(route);deliver=true;
      }
      {std::lock_guard lock(route);deliver=false;pipe.drop_client();}
      if(active)break;
    }
  } catch(...) {reader_error=std::current_exception();}
  stopped=true;worker.join();
  if(worker_error)std::rethrow_exception(worker_error);
  if(reader_error)std::rethrow_exception(reader_error);
}
} // namespace mt7925
