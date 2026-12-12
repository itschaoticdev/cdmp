#pragma once
// Push-to-talk voice through the game's own steam_api64.dll (ISteamUser voice:
// Steam records, compresses (Opus) and decodes; we only move the bytes) and
// GameEvent kind Voice (unreliable). Playback: waveOut on a thread of ours.
// Fails closed: no dll / export / exception = voice off, game untouched; no Steam user yet =
// retried every 2 s for 5 min (the game starts Steam after the mod loads).
// Steam calls only on the network thread (the one that ticks the session).

#include <windows.h>

#include <atomic>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <span>
#include <thread>
#include <vector>

#include "common/protocol.h"

namespace cdmp::net {

// Voice payload (GameEvent kind Voice = 14):
// u8 format (1) | u8 flags (bit0 = last packet of a talk spurt) | u16 seq | compressed Steam voice
inline constexpr uint8_t kVoiceFormat = 1;
inline constexpr size_t kVoiceHeader = 4;
inline constexpr size_t kMaxVoiceBytes = proto::kMaxEventPayload - kVoiceHeader;  // 1020

struct VoiceConfig {
    bool enabled = true;
    int ptt_vk = VK_XBUTTON1;      // [voice] ptt_key (virtual-key code; 5 = Mouse 4, 6 = Mouse 5)
    float volume = 1.0f;           // 0..2, software gain
    uint32_t prebuffer_ms = 100;   // jitter buffer before a spurt starts playing
    uint32_t max_buffer_ms = 400;  // above this, drop the oldest audio (latency cap)
};

class VoiceChat {
public:
    using SendFn = std::function<void(proto::GameEvent)>;

    explicit VoiceChat(const VoiceConfig& cfg);
    ~VoiceChat();  // stops recording, closes waveOut

    bool available() const { return state_ == State::On; }
    bool pending() const { return state_ == State::Waiting; }  // waiting for the game's Steam
    // Network thread, every loop: retries the Steam user every 2 s until it is there (5 min cap).
    void poll(uint32_t now_ms);
    bool talking() const { return recording_; }           // HUD: "talking"
    bool partner_talking() const { return playing_.load(); }  // HUD: "<name> talking"

    // Network thread, every loop (~5-20 ms): PTT edge, GetVoice, send.
    void tick(uint32_t now_ms, bool connected, bool game_in_front, const SendFn& send);
    // Network thread, from CoopLink::on_event for EventKind::Voice.
    void on_packet(std::span<const uint8_t> payload, uint32_t now_ms);
    // Disconnect / partner changed: drop the jitter buffer, stop recording.
    void reset();

private:
    enum class State { Off, Waiting, On, Failed };
    static constexpr uint32_t kWaitForSteamMs = 5 * 60 * 1000;
    struct Api;
    bool resolve_exports();
    bool resolve_user(const char*& why);
    void fail(const char* what);
    void stop_recording();
    void drain_capture(const SendFn& send);
    void decode_in_order(uint32_t now_ms);
    void push_pcm(const int16_t* s, size_t n, bool spurt_end);
    void player_main();  // waveOut thread

    VoiceConfig cfg_;
    std::unique_ptr<Api> api_;
    State state_ = State::Off;
    uint32_t rate_ = 24000;  // GetVoiceOptimalSampleRate
    uint32_t first_try_ms_ = 0, next_try_ms_ = 0;
    bool wait_logged_ = false;
    int refetches_ = 0;   // 0.5.81: Steam's user fetched again after a fault (max kMaxRefetch)
    static constexpr int kMaxRefetch = 3;

    // capture (network thread)
    bool ptt_down_ = false;
    bool recording_ = false;  // Start..until GetVoice says NotRecording
    bool stopping_ = false;
    uint16_t out_seq_ = 0;
    std::vector<uint8_t> cap_buf_ = std::vector<uint8_t>(8 * 1024);

    // receive (network thread): small reorder window, Steam's decoder is stateful
    struct Pending { std::vector<uint8_t> bytes; bool end; uint32_t at_ms; };
    std::map<uint16_t, Pending> reorder_;
    bool have_next_ = false;
    uint16_t next_seq_ = 0;
    std::vector<int16_t> pcm_tmp_ = std::vector<int16_t>(10 * 1024);

    // PCM jitter buffer (network thread -> player thread)
    std::mutex pcm_mutex_;
    std::deque<int16_t> pcm_;
    bool spurt_ended_ = false;
    std::atomic<bool> playing_{false};
    std::atomic<bool> quit_{false};
    std::thread player_;
};

}  // namespace cdmp::net
