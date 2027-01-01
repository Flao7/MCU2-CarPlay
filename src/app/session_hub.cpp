#include "app/session_hub.h"
#include "common/log.h"

#include <utility>

namespace carplay {

namespace {
constexpr const char* kTag = "hub";

const char* name(LinkKind k) {
    return k == LinkKind::Wired ? "wired" : k == LinkKind::Wireless ? "wireless" : "none";
}
} // namespace

bool SessionHub::admit_locked(LinkKind link) {
    if (closed_) return false;
    const LinkKind owner = owner_.load();
    if (owner == link) return true;
    if (owner != LinkKind::None) {
        if (session_.load() && link != LinkKind::Wired) {
            LOGW(kTag, "%s session ignored: the %s one is running", name(link), name(owner));
            return false;
        }
        LOGI(kTag, "%s takes over from %s", name(link), name(owner));
        end_locked();
    }
    owner_.store(link);
    return true;
}

void SessionHub::end_locked() {
    if (std::exchange(mic_, false) && app_.on_mic_stopped) app_.on_mic_stopped();
    for (int type : std::exchange(audio_, {})) {
        if (app_.on_audio_stopped) app_.on_audio_stopped(type);
    }
    if (session_.load()) {
        if (app_.on_session_state) app_.on_session_state(false, {});
        session_.store(false);
    }
    owner_.store(LinkKind::None);
}

// A connection that breaks off before the session is up only reports its streams' ends.
void SessionHub::release_if_idle_locked() {
    if (!session_.load() && !mic_ && audio_.empty()) owner_.store(LinkKind::None);
}

AirPlayCallbacks SessionHub::callbacks_for(LinkKind link) {
    AirPlayCallbacks c;
    c.on_session_state = [this, link](bool active, const SessionPhone& phone) {
        std::lock_guard<std::mutex> lk(app_mu_);
        if (active) {
            if (!admit_locked(link)) return;
            session_.store(true);
            if (app_.on_session_state) app_.on_session_state(true, phone);
        } else if (owns_locked(link)) {
            end_locked();
        }
    };
    c.on_video_config = [this, link](VideoCodec codec, const Bytes& extra) {
        std::lock_guard<std::mutex> lk(app_mu_);
        if (admit_locked(link) && app_.on_video_config) app_.on_video_config(codec, extra);
    };
    c.on_video_frame = [this, link](const Bytes& nalus) {
        std::lock_guard<std::mutex> lk(app_mu_);
        if (owns_locked(link) && app_.on_video_frame) app_.on_video_frame(nalus);
    };
    c.on_audio_started = [this, link](int type, const AudioFormat& fmt) {
        std::lock_guard<std::mutex> lk(app_mu_);
        if (!admit_locked(link)) return;
        audio_.insert(type);
        if (app_.on_audio_started) app_.on_audio_started(type, fmt);
    };
    c.on_audio_payload = [this, link](int type, const AudioFormat& fmt, const uint8_t* data, size_t len, uint16_t seq) {
        std::lock_guard<std::mutex> lk(app_mu_);
        if (owns_locked(link) && app_.on_audio_payload) app_.on_audio_payload(type, fmt, data, len, seq);
    };
    c.on_audio_stopped = [this, link](int type) {
        std::lock_guard<std::mutex> lk(app_mu_);
        if (!owns_locked(link)) return;
        audio_.erase(type);
        if (app_.on_audio_stopped) app_.on_audio_stopped(type);
        release_if_idle_locked();
    };
    c.on_mic_started = [this, link](const MicUplinkConfig& cfg) {
        std::lock_guard<std::mutex> lk(app_mu_);
        if (!admit_locked(link)) return;
        mic_ = true;
        if (app_.on_mic_started) app_.on_mic_started(cfg);
    };
    c.on_mic_stopped = [this, link]() {
        std::lock_guard<std::mutex> lk(app_mu_);
        if (!owns_locked(link)) return;
        mic_ = false;
        if (app_.on_mic_stopped) app_.on_mic_stopped();
        release_if_idle_locked();
    };
    c.on_host_ui = [this, link]() {
        std::lock_guard<std::mutex> lk(app_mu_);
        if (owns_locked(link) && app_.on_host_ui) app_.on_host_ui();
    };
    return c;
}

void SessionHub::attach(LinkKind link, AirPlayServer* server) {
    std::lock_guard<std::mutex> lk(servers_mu_);
    servers_[static_cast<size_t>(link)] = server;
}

void SessionHub::close() {
    std::lock_guard<std::mutex> lk(app_mu_);
    closed_ = true;
}

template <typename Fn>
void SessionHub::to_owner(Fn fn) {
    std::lock_guard<std::mutex> lk(servers_mu_);
    if (AirPlayServer* s = servers_[static_cast<size_t>(owner_.load())]) fn(*s);
}

void SessionHub::send_touch(const std::vector<HidTouchContact>& contacts) {
    to_owner([&](AirPlayServer& s) { s.send_touch(contacts); });
}

void SessionHub::send_media_key(HidMediaKey key) {
    to_owner([&](AirPlayServer& s) { s.send_media_key(key); });
}

void SessionHub::send_force_keyframe() {
    to_owner([](AirPlayServer& s) { s.send_force_keyframe(); });
}

void SessionHub::send_mic_packet(const Ip6Endpoint& dst, Bytes packet) {
    to_owner([&](AirPlayServer& s) { s.send_mic_packet(dst, std::move(packet)); });
}

void SessionHub::send_view_area(int index) {
    std::lock_guard<std::mutex> lk(servers_mu_);
    for (AirPlayServer* s : servers_) if (s) s->send_view_area(index);
}

void SessionHub::send_night_mode(bool night) {
    to_owner([&](AirPlayServer& s) { s.send_night_mode(night); });
}

} // namespace carplay
