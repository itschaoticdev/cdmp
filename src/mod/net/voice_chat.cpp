#include "mod/net/voice_chat.h"

#include <mmsystem.h>

#include <algorithm>
#include <cstring>

#include "mod/log.h"

#pragma comment(lib, "winmm.lib")  // or: target_link_libraries(cdmp_mod ... winmm)

namespace cdmp::net {
namespace {

// EVoiceResult (steamclientpublic.h)
enum : int { kVoiceOK = 0, kNotInit = 1, kNotRecording = 2, kNoData = 3, kTooSmall = 4,
             kCorrupted = 5, kRestricted = 6 };

// Same SEH guards as steam_transport.cpp (move both to a shared steam_call.h).
template <class R, class... P, class... A>
bool call(R& out, R (*fn)(P...), A... args) {
    if (!fn) return false;
    __try { out = fn(args...); return true; } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
template <class... P, class... A>
bool call_void(void (*fn)(P...), A... args) {
    if (!fn) return false;
    __try { fn(args...); return true; } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

constexpr uint32_t kReorderWaitMs = 60;  // a missing seq is given up after this
constexpr int kBlocks = 4;               // waveOut: 4 x 20 ms in flight
constexpr uint32_t kBlockMs = 20;

}  // namespace

struct VoiceChat::Api {
    void* (*user_accessor)() = nullptr;  // SteamAPI_SteamUser_v023
    bool (*logged_on)(void*) = nullptr;
    void (*start)(void*) = nullptr;
    void (*stop)(void*) = nullptr;
    int (*available)(void*, uint32_t*, uint32_t*, uint32_t) = nullptr;
    int (*get_voice)(void*, bool, void*, uint32_t, uint32_t*, bool, void*, uint32_t, uint32_t*, uint32_t) = nullptr;
    int (*decompress)(void*, const void*, uint32_t, void*, uint32_t, uint32_t*, uint32_t) = nullptr;
    uint32_t (*optimal_rate)(void*) = nullptr;
    void* usr = nullptr;
};

VoiceChat::VoiceChat(const VoiceConfig& cfg) : cfg_(cfg), api_(std::make_unique<Api>()) {
    if (!cfg_.enabled) return;
    // The mod loads before the game starts Steam (Andrew 12-11: "no ISteamUser" 0.05 s after
    // load, steam_api64 initialised ~20 s later), so a user that is not there yet is waited for.
    if (!resolve_exports()) { state_ = State::Failed; return; }
    state_ = State::Waiting;
    poll(0);
}

void VoiceChat::poll(uint32_t now_ms) {
    // now_ms 0 = the constructor's first try (no clock yet): no timing.
    if (state_ != State::Waiting || (now_ms != 0 && now_ms < next_try_ms_)) return;
    if (first_try_ms_ == 0 && now_ms != 0) first_try_ms_ = now_ms;
    const char* why = nullptr;
    if (!resolve_user(why)) {
        if (first_try_ms_ != 0 && now_ms - first_try_ms_ > kWaitForSteamMs) {
            log::warn("Voice: {} after {} s; voice off", why, kWaitForSteamMs / 1000);
            state_ = State::Failed;
            return;
        }
        if (!wait_logged_) log::info("Voice: {} yet; waiting for the game to start Steam", why);
        wait_logged_ = true;
        if (now_ms != 0) next_try_ms_ = now_ms + 2000;
        return;
    }
    state_ = State::On;
    if (player_.joinable()) {   // back after a fault: the player thread runs on
        log::info("Voice: ready again ({} Hz)", rate_);
        return;
    }
    player_ = std::thread([this] { player_main(); });
    log::info("Voice: ready, {} Hz, push-to-talk VK 0x{:02X}", rate_, cfg_.ptt_vk);
}

VoiceChat::~VoiceChat() {
    if (state_ == State::On && recording_) call_void(api_->stop, api_->usr);
    quit_ = true;
    if (player_.joinable()) player_.join();
}

bool VoiceChat::resolve_exports() {
    HMODULE dll = GetModuleHandleW(L"steam_api64.dll");  // the game's copy; never LoadLibrary
    if (!dll) { log::warn("Voice: steam_api64.dll not loaded; voice off"); return false; }
    Api& a = *api_;
    int missing = 0;
    auto get = [&](auto& fn, const char* name) {
        fn = reinterpret_cast<std::remove_reference_t<decltype(fn)>>(GetProcAddress(dll, name));
        if (!fn) { log::warn("Voice: export {} not found; voice off", name); ++missing; }
    };
    get(a.user_accessor, "SteamAPI_SteamUser_v023");
    get(a.logged_on, "SteamAPI_ISteamUser_BLoggedOn");
    get(a.start, "SteamAPI_ISteamUser_StartVoiceRecording");
    get(a.stop, "SteamAPI_ISteamUser_StopVoiceRecording");
    get(a.available, "SteamAPI_ISteamUser_GetAvailableVoice");
    get(a.get_voice, "SteamAPI_ISteamUser_GetVoice");
    get(a.decompress, "SteamAPI_ISteamUser_DecompressVoice");
    get(a.optimal_rate, "SteamAPI_ISteamUser_GetVoiceOptimalSampleRate");
    return missing == 0;
}

bool VoiceChat::resolve_user(const char*& why) {
    Api& a = *api_;
    bool on = false;
    uint32_t rate = 0;
    if (!call(a.usr, a.user_accessor) || !a.usr) { why = "no ISteamUser"; return false; }
    if (!call(on, a.logged_on, a.usr) || !on) { why = "Steam not logged on"; return false; }
    if (!call(rate, a.optimal_rate, a.usr)) { why = "no voice sample rate"; return false; }
    // after a refetch the playback thread already runs at the first rate: keep it
    if (!player_.joinable()) rate_ = std::clamp<uint32_t>(rate ? rate : 24000, 11025, 48000);  // decoder takes 11025..48000
    return true;
}

void VoiceChat::fail(const char* what) {
    recording_ = stopping_ = false;
    reset();
    // 0.5.81 (12-12, 0.5.79 guest: "ready" 2 s after start at the title screen, first push-to-talk 8 min
    // later faulted in steam_api64 reading -1): the ISteamUser we kept was no longer valid. Fetch it again.
    if (refetches_ < kMaxRefetch) {
        ++refetches_;
        log::warn("Voice: exception in {}; getting Steam's user again (try {} of {})", what, refetches_, kMaxRefetch);
        api_->usr = nullptr;
        state_ = State::Waiting;
        first_try_ms_ = next_try_ms_ = 0;
        wait_logged_ = true;
        return;
    }
    log::error("Voice: exception in {}; voice disabled", what);
    state_ = State::Failed;
}

void VoiceChat::tick(uint32_t now_ms, bool connected, bool game_in_front, const SendFn& send) {
    if (state_ != State::On) return;
    const bool want = connected && game_in_front && (GetAsyncKeyState(cfg_.ptt_vk) & 0x8000) != 0;
    if (want && !ptt_down_) {
        // 0.5.81: Steam's own accessor each time we start (cheap): the pointer from start-up can go stale.
        void* usr = nullptr;
        if (call(usr, api_->user_accessor) && usr) api_->usr = usr;
        if (!call_void(api_->start, api_->usr)) return fail("StartVoiceRecording");
        recording_ = true;
        stopping_ = false;
    } else if (!want && ptt_down_) {
        stop_recording();  // Steam keeps a short tail: drain until NotRecording
    }
    ptt_down_ = want;
    if (recording_ && state_ == State::On) drain_capture(send);
    if (state_ == State::On) decode_in_order(now_ms);  // give up on lost seqs
}

void VoiceChat::stop_recording() {
    if (!recording_) return;
    if (!call_void(api_->stop, api_->usr)) return fail("StopVoiceRecording");
    stopping_ = true;
}

void VoiceChat::drain_capture(const SendFn& send) {
    auto packet = [&](const uint8_t* data, uint32_t n, bool end) {
        proto::GameEvent ev{proto::EventKind::Voice, {}};  // Voice = 14 (new)
        ev.payload.reserve(kVoiceHeader + n);
        ev.payload.push_back(kVoiceFormat);
        ev.payload.push_back(end ? 1 : 0);
        ev.payload.push_back(static_cast<uint8_t>(out_seq_));
        ev.payload.push_back(static_cast<uint8_t>(out_seq_ >> 8));
        ev.payload.insert(ev.payload.end(), data, data + n);
        ++out_seq_;
        send(std::move(ev));
    };
    uint32_t avail = 0;
    int r = 0;
    if (!call(r, api_->available, api_->usr, &avail, static_cast<uint32_t*>(nullptr), 0u))
        return fail("GetAvailableVoice");
    if (r == kNotRecording || (r == kNotInit)) {
        if (stopping_) packet(nullptr, 0, /*end=*/true);  // tell the receiver to flush its buffer
        recording_ = stopping_ = false;
        return;
    }
    if (r == kRestricted) { log::warn("Voice: this Steam account may not use voice"); stop_recording(); return; }
    if (r != kVoiceOK || avail == 0) return;
    if (avail > cap_buf_.size()) cap_buf_.resize(avail);
    uint32_t written = 0;
    if (!call(r, api_->get_voice, api_->usr, true, static_cast<void*>(cap_buf_.data()),
              static_cast<uint32_t>(cap_buf_.size()), &written, false, static_cast<void*>(nullptr), 0u,
              static_cast<uint32_t*>(nullptr), 0u))
        return fail("GetVoice");
    if (r != kVoiceOK || written == 0) return;
    if (written > kMaxVoiceBytes) return;  // only after a long loop stall: drop, never fragment
    packet(cap_buf_.data(), written, false);
}

void VoiceChat::on_packet(std::span<const uint8_t> p, uint32_t now_ms) {
    if (state_ != State::On || p.size() < kVoiceHeader || p[0] != kVoiceFormat) return;
    const bool end = (p[1] & 1) != 0;
    const uint16_t seq = static_cast<uint16_t>(p[2] | (p[3] << 8));
    if (!have_next_) { next_seq_ = seq; have_next_ = true; }
    if (static_cast<int16_t>(seq - next_seq_) < 0) return;  // late duplicate / already skipped
    if (reorder_.size() >= 32) reorder_.clear(), next_seq_ = seq;  // runaway: resync
    reorder_[seq] = Pending{{p.begin() + kVoiceHeader, p.end()}, end, now_ms};
    decode_in_order(now_ms);
}

void VoiceChat::decode_in_order(uint32_t now_ms) {
    while (!reorder_.empty()) {
        auto it = reorder_.find(next_seq_);
        if (it == reorder_.end()) {
            // Missing: wait a little for it, then jump to the oldest one we have.
            auto oldest = std::min_element(reorder_.begin(), reorder_.end(), [&](auto& a, auto& b) {
                return static_cast<int16_t>(a.first - next_seq_) < static_cast<int16_t>(b.first - next_seq_);
            });
            if (now_ms - oldest->second.at_ms < kReorderWaitMs) return;
            next_seq_ = oldest->first;
            it = oldest;
        }
        Pending pk = std::move(it->second);
        reorder_.erase(it);
        ++next_seq_;
        if (pk.bytes.empty()) { push_pcm(nullptr, 0, pk.end); continue; }
        uint32_t written = 0;
        int r = 0;
        auto dec = [&] {
            return call(r, api_->decompress, api_->usr, static_cast<const void*>(pk.bytes.data()),
                        static_cast<uint32_t>(pk.bytes.size()), static_cast<void*>(pcm_tmp_.data()),
                        static_cast<uint32_t>(pcm_tmp_.size() * 2), &written, rate_);
        };
        if (!dec()) return fail("DecompressVoice");
        if (r == kTooSmall && written / 2 <= 256 * 1024) {
            pcm_tmp_.resize(written / 2 + 1);
            if (!dec()) return fail("DecompressVoice");
        }
        if (r == kVoiceOK) push_pcm(pcm_tmp_.data(), written / 2, pk.end);
    }
}

void VoiceChat::push_pcm(const int16_t* s, size_t n, bool spurt_end) {
    std::lock_guard lock(pcm_mutex_);
    for (size_t i = 0; i < n; ++i) {
        const float v = s[i] * cfg_.volume;
        pcm_.push_back(static_cast<int16_t>(std::clamp(v, -32768.0f, 32767.0f)));
    }
    const size_t cap = size_t(rate_) * cfg_.max_buffer_ms / 1000;
    const size_t keep = size_t(rate_) * cfg_.prebuffer_ms / 1000;
    if (pcm_.size() > cap) pcm_.erase(pcm_.begin(), pcm_.end() - keep);  // latency cap
    if (spurt_end) spurt_ended_ = true;
}

void VoiceChat::reset() {
    reorder_.clear();
    have_next_ = false;
    if (state_ == State::On && recording_) stop_recording();
    std::lock_guard lock(pcm_mutex_);
    pcm_.clear();
    spurt_ended_ = false;
}

// Player thread: no Steam, no game memory; only winmm and our buffer.
void VoiceChat::player_main() {
    WAVEFORMATEX wf{};
    wf.wFormatTag = WAVE_FORMAT_PCM;
    wf.nChannels = 1;
    wf.nSamplesPerSec = rate_;
    wf.wBitsPerSample = 16;
    wf.nBlockAlign = 2;
    wf.nAvgBytesPerSec = rate_ * 2;
    HANDLE evt = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    HWAVEOUT wo = nullptr;
    if (!evt || waveOutOpen(&wo, WAVE_MAPPER, &wf, reinterpret_cast<DWORD_PTR>(evt), 0, CALLBACK_EVENT) !=
                    MMSYSERR_NOERROR) {
        log::warn("Voice: no audio output device; playback off");
        if (evt) CloseHandle(evt);
        return;
    }
    const size_t per_block = rate_ * kBlockMs / 1000;
    std::vector<int16_t> mem(per_block * kBlocks);
    WAVEHDR hdr[kBlocks]{};
    for (int i = 0; i < kBlocks; ++i) {
        hdr[i].lpData = reinterpret_cast<LPSTR>(&mem[i * per_block]);
        hdr[i].dwBufferLength = static_cast<DWORD>(per_block * 2);
        waveOutPrepareHeader(wo, &hdr[i], sizeof(WAVEHDR));
        hdr[i].dwFlags |= WHDR_DONE;  // "free": filled below
    }
    const size_t prebuffer = size_t(rate_) * cfg_.prebuffer_ms / 1000;
    while (!quit_) {
        WaitForSingleObject(evt, 50);
        for (auto& h : hdr) {
            if (!(h.dwFlags & WHDR_DONE)) continue;
            auto* out = reinterpret_cast<int16_t*>(h.lpData);
            size_t got = 0;
            {
                std::lock_guard lock(pcm_mutex_);
                if (!playing_ && !pcm_.empty() && (pcm_.size() >= prebuffer || spurt_ended_)) playing_ = true;
                if (playing_) {
                    got = std::min(per_block, pcm_.size());
                    std::copy_n(pcm_.begin(), got, out);
                    pcm_.erase(pcm_.begin(), pcm_.begin() + got);
                    if (pcm_.empty()) { playing_ = false; spurt_ended_ = false; }  // re-buffer next spurt
                }
            }
            std::fill(out + got, out + per_block, int16_t{0});  // silence keeps the device warm
            waveOutWrite(wo, &h, sizeof(WAVEHDR));
        }
    }
    waveOutReset(wo);
    for (auto& h : hdr) waveOutUnprepareHeader(wo, &h, sizeof(WAVEHDR));
    waveOutClose(wo);
    CloseHandle(evt);
}

}  // namespace cdmp::net
