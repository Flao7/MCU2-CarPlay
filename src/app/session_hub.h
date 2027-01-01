#pragma once

#include "airplay/airplay_session.h"
#include "common/link_phase.h"

#include <array>
#include <atomic>
#include <mutex>
#include <set>
#include <string>

namespace carplay {

// Between the two AirPlay servers (cable, Wi-Fi) and the single picture, sound and touch screen.
//
// One link owns the CarPlay session at a time. What the other one delivers is dropped, except that the
// cable takes over from Wi-Fi: the app then sees the old session end properly before the new one
// starts. Everything that goes to the phone (touch, keys, microphone...) is sent to the owner.
class SessionHub {
public:
    explicit SessionHub(AirPlayCallbacks app) : app_(std::move(app)) {}

    // Callbacks for one link's server. Calls may come from any thread; the app sees one at a time.
    AirPlayCallbacks callbacks_for(LinkKind link);

    // The server that serves `link`, null before it goes away: no call into it is under way afterwards.
    void attach(LinkKind link, AirPlayServer* server);

    // The app hears nothing any more. For shutdown.
    void close();

    // Within an app callback: the link it is about, also while that session is ending.
    LinkKind active_link() const { return session_ ? owner_.load() : LinkKind::None; }

    // To the phone in use; nothing happens without one.
    void send_touch(const std::vector<HidTouchContact>& contacts);
    void send_media_key(HidMediaKey key);
    void send_force_keyframe();
    void send_mic_packet(const Ip6Endpoint& dst, Bytes packet);
    // To every server: one without a session keeps it for the next.
    void send_view_area(int index);
    // To the phone in use: follow the car's day/night appearance.
    void send_night_mode(bool night);

private:
    bool admit_locked(LinkKind link);  // something starts: may it, and does it take over?
    bool owns_locked(LinkKind link) const { return !closed_ && owner_.load() == link; }
    void end_locked();                 // tells the app that everything of the owner is over
    void release_if_idle_locked();
    template <typename Fn> void to_owner(Fn fn);

    const AirPlayCallbacks app_;

    // Held while the app is called. The app may join its microphone thread meanwhile, so nothing
    // that sends to the phone takes it.
    std::mutex app_mu_;
    bool closed_ = false;
    bool mic_ = false;
    std::set<int> audio_;

    std::atomic<LinkKind> owner_{LinkKind::None};
    std::atomic<bool> session_{false};

    std::mutex servers_mu_;
    std::array<AirPlayServer*, 3> servers_{};
};

} // namespace carplay
