#include "airplay/airplay_session.h"
#include "airplay/hap_crypto.h"
#include "app/link_arbiter.h"
#include "app/phone_link.h"
#include "app/self_check.h"
#include "app/session_hub.h"
#include "app/updater.h"
#include "app/wireless_link.h"
#include "apple/lockdown.h"
#include "apple/mfi_auth.h"
#include "audio/audio_engine.h"
#include "common/display_layout.h"
#include "common/log.h"
#include "config/phone_book.h"
#include "config/settings.h"
#include "input/touch_input.h"
#include "input/touch_router.h"
#include "net/lwip_stack.h"
#include "oem_icon.h" // generated from assets/icon_settings.png
#include "tesla/day_mode.h"
#include "tesla/factory_bluetooth.h"
#include "tesla/media_panel.h"
#include "tesla/car_location.h"
#include "tesla/reverse_watch.h"
#include "ui/app_ui.h"
#include "usb/usb_host.h"
#include "video/egl_renderer.h"
#include "video/vaapi_decoder.h"

#include <atomic>
#include <cmath>
#include <csignal>
#include <cstring>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <sys/resource.h>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>

namespace {

constexpr const char* kTag = "main";
std::atomic<bool> g_stop{false};

void on_signal(int sig) {
    (void)sig;
    g_stop.store(true);
}

void print_usage(const char* argv0) {
    std::fprintf(stderr,
        "Tesla MCU2 Native CarPlay Daemon (carplayd): cable, optionally also wireless\n"
        "Usage: %s [options]\n"
        "  --mfi-dir DIR       Directory with certificate.p7b & identity.pk8 (default: /run/thirdparty/carplay/mfi)\n"
        "  --state-dir DIR     Persistent state/pairings dir (default: /home/thirdparty/carplay/state)\n"
        "  --geom-file PATH    QtCar i2v geometry file (default: /opt/games/run/i2v/chromium.touch-WebApp.tesla.carplay-cid.geometry)\n"
        "  --shell-sock PATH   carplay-shell control socket for direct composite (default: /run/thirdparty/carplay/shell.sock)\n"
        "  --overlay-window    Use legacy floating TeslaTest overlay instead of direct WebApp.tesla.carplay composite\n"
        "  --touch-dev PATH    Touch evdev node (default: /dev/input/event1)\n"
        "  --audio-mode MODE   media1 (default) or media0\n"
        "  --font PATH         UI font with Chinese glyphs (default: search the system fonts)\n"
        "  --hevc              Start with H.265 regardless of the saved setting\n"
        "  --no-hevc           Start with H.264 regardless of the saved setting\n"
        "  --no-mic            Disable microphone uplink\n"
        "  --no-media-panel    Disable ChromiumAdapter media panel sync\n"
        "  --wireless          Start with wireless as the fallback for the cable, regardless of the saved setting\n"
        "  --no-wireless       Start with the cable only, regardless of the saved setting\n"
        "  --bt-mac MAC        Only ever connect this phone wirelessly (default: any paired one)\n"
        "  --bt-overlay PATH   bsa-dg-overlay.sh, applied before Bluetooth is first used (default: none)\n"
        "  --feedback-script PATH  send-feedback.sh; without it the settings offer no feedback\n"
        "  --update-script PATH    update.sh; without it no new versions are looked for\n"
        "  --headless          Run without X11/EGL/touch (protocol/audio bench mode)\n"
        "  --debug             Enable verbose logging\n"
        "  --quiet             Log warnings and errors only\n",
        argv0);
}

} // namespace

int main(int argc, char** argv) {
    using namespace carplay;

    std::string mfi_dir = "/run/thirdparty/carplay/mfi";
    std::string state_dir = "/home/thirdparty/carplay/state";
    std::string geom_file = "/opt/games/run/i2v/chromium.touch-WebApp.tesla.carplay-cid.geometry";
    std::string shell_sock = "/run/thirdparty/carplay/shell.sock";
    std::string touch_dev = "/dev/input/event1";
    AudioMode audio_mode = AudioMode::Media1;
    std::string font_path;
    int hevc_override = -1; // -1 = use the saved setting
    bool use_mic = true;
    bool use_media_panel = true;
    bool headless = false;
    int wireless_override = -1; // -1 = use the saved setting
    std::string wireless_bt_mac;
    std::string bt_overlay_script;
    std::string feedback_script;
    std::string update_script;

    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "--mfi-dir" && i + 1 < argc) mfi_dir = argv[++i];
        else if (arg == "--state-dir" && i + 1 < argc) state_dir = argv[++i];
        else if (arg == "--geom-file" && i + 1 < argc) geom_file = argv[++i];
        else if (arg == "--shell-sock" && i + 1 < argc) shell_sock = argv[++i];
        else if (arg == "--overlay-window") shell_sock.clear();
        else if (arg == "--touch-dev" && i + 1 < argc) touch_dev = argv[++i];
        else if (arg == "--audio-mode" && i + 1 < argc) {
            std::string m = argv[++i];
            if (m == "media0") audio_mode = AudioMode::Media0;
            else if (m == "media1") audio_mode = AudioMode::Media1;
            else { print_usage(argv[0]); return 2; }
        } else if (arg == "--font" && i + 1 < argc) font_path = argv[++i];
        else if (arg == "--hevc") hevc_override = 1;
        else if (arg == "--no-hevc") hevc_override = 0;
        else if (arg == "--no-mic") use_mic = false;
        else if (arg == "--no-media-panel") use_media_panel = false;
        else if (arg == "--wireless") wireless_override = 1;
        else if (arg == "--no-wireless") wireless_override = 0;
        else if (arg == "--bt-overlay" && i + 1 < argc) bt_overlay_script = argv[++i];
        else if (arg == "--feedback-script" && i + 1 < argc) feedback_script = argv[++i];
        else if (arg == "--update-script" && i + 1 < argc) update_script = argv[++i];
        else if (arg == "--bt-mac" && i + 1 < argc) wireless_bt_mac = argv[++i];
        else if (arg == "--headless") headless = true;
        else if (arg == "--debug") set_log_level(LogLevel::Debug);
        else if (arg == "--quiet") set_log_level(LogLevel::Warn);
        else if (arg == "--help" || arg == "-h") { print_usage(argv[0]); return 0; }
        else { print_usage(argv[0]); return 2; }
    }

    set_log_limit(4 * 1024 * 1024);
    std::signal(SIGPIPE, SIG_IGN);
    // Reset any inherited low priority (e.g. nice=+10 from sshd) so worker threads start at NI=0
    ::setpriority(PRIO_PROCESS, 0, 0);
    struct sigaction sa{};
    sa.sa_handler = on_signal;
    sigaction(SIGINT, &sa, nullptr);
    sigaction(SIGTERM, &sa, nullptr);

    ::mkdir(state_dir.c_str(), 0700);
    std::string pairings_dir = state_dir + "/pairings";
    ::mkdir(pairings_dir.c_str(), 0700);

    const std::string settings_path = state_dir + "/settings.properties";
    std::mutex settings_mu;
    Settings settings = load_settings(settings_path);
    if (hevc_override >= 0) settings.hevc = hevc_override == 1;
    if (wireless_override >= 0) {
        settings.connection = wireless_override == 1 ? ConnectionMode::PreferWired : ConnectionMode::WiredOnly;
    }
    PhoneBook phone_book(state_dir);

    LOGI(kTag, "carplayd " CARPLAY_VERSION);
    LOGI(kTag, "Starting carplayd (audio=%s wireless=%d size=%d dock=%d fps=%d hevc=%d bg_render=%d full=%d media_panel=%d mic=%d panel=%d headless=%d)",
         audio_mode == AudioMode::Media1 ? "media1" : "media0",
         settings.connection == ConnectionMode::PreferWired ? 1 : 0,
         settings.size_level, static_cast<int>(settings.dock), settings.fps, settings.hevc ? 1 : 0,
         settings.bg_render ? 1 : 0, settings.fullscreen ? 1 : 0, settings.media_panel ? 1 : 0,
         use_mic ? 1 : 0, use_media_panel ? 1 : 0, headless ? 1 : 0);

    // 1. What keeps CarPlay from working whatever the phone does; then the offline MFi 3.0 credentials.
    // If something blocks, only the page that says so runs: no USB, no wireless.
    SelfCheck::Setup check_setup;
    check_setup.mfi_dir = mfi_dir;
    SelfCheck self_check(std::move(check_setup));
    const std::vector<Problem> found = self_check.run();
    const bool blocked = any_blocks(found);
    if (blocked && headless) return 1; // nobody would see the page; the log has it
    MfiAuth mfi;
    if (!blocked && !mfi.load(mfi_dir + "/certificate.p7b", mfi_dir + "/identity.pk8")) {
        LOGE(kTag, "No usable MFi credentials (certificate.p7b + identity.pk8) in %s; see README", mfi_dir.c_str());
        return 1;
    }

    // 2. Load/create persistent AirPlay HAP Ed25519 identity
    AirPlayPairingStore hap_store;
    if (!hap_store.load_or_create(state_dir + "/airplay_identity.properties")) {
        LOGE(kTag, "Failed to initialize AirPlay identity store");
        return 1;
    }

    // Written on the USB thread, read by others: the phone that is plugged in now.
    std::mutex phone_mu;
    std::string cable_phone_id;
    std::string cable_bt_address; // of a phone that was turned away, see PhoneLink::Params::admit
    const FactoryBluetooth factory_bt;
    // What the last connection over each link was made with: its server is set up on one thread and
    // reports its session on another.
    std::atomic<int> wired_fps{60}, wireless_fps{60};
    std::atomic<bool> in_call{false}; // over CarPlay

    // The car's position and speed for the phone's maps, over either link.
    CarLocation car_location;
    CarMotionSource car_motion;
    if (CarLocation::available()) {
        car_location.start();
        car_motion = [&](CarMotion& m) { return car_location.latest(m); };
    }

    UsbHost usb;
    LinkArbiter arbiter;
    arbiter.set_wireless_enabled(settings.connection == ConnectionMode::PreferWired);
    std::unique_ptr<WirelessLink> wireless; // created below, lives until the end
    std::atomic<LinkKind> session_link{LinkKind::None};

    // 3. UI (waiting page + settings drawer) + Video Decoder + EGL Renderer + Passive Touch
    std::unique_ptr<AppUi> ui;
    FeedbackSender feedback(feedback_script, [&](const FeedbackResult& r) { ui->feedback_done(r); });
    Updater updater({headless ? "" : update_script, CARPLAY_VERSION, state_dir, "/run/thirdparty/carplay/update.log",
                     "/run/thirdparty/carplay/update/package.tar.gz"},
                    {[&](const UpdateState& s) { ui->set_update(s); },
                     [&](Updater::News news, const std::string& v) {
                         ui->show_alert(news == Updater::News::Available ? "有新版本 " + v + "，可以在“投屏设置 → 更多”里更新"
                                      : news == Updater::News::Updated ? "已更新到 " + v
                                      : v + " 没能正常启动，已退回原来的版本");
                     },
                     [&] { return in_call.load(); }});
    VaapiDecoder decoder;
    std::unique_ptr<EglRenderer> renderer;
    std::unique_ptr<TouchRouter> touch_router;
    std::unique_ptr<TouchInput> touch;
    // Frames still in the decoder when a session ends must not bring the old picture back.
    std::atomic<bool> video_live{false};
    auto show_frame = [&](std::shared_ptr<DecodedVideoFrame> frame) {
        if (video_live.load()) renderer->push_frame(std::move(frame));
    };

    auto refresh_phones = [&]() {
        if (!ui) return;
        std::vector<PairedPhone> phones = phone_book.list(wireless ? wireless->phones() : std::vector<PairedPhone>());
        const std::string wireless_id = wireless ? wireless->current_phone_id() : std::string();
        std::lock_guard<std::mutex> lk(phone_mu);
        ui->set_phones(std::move(phones), cable_phone_id, wireless_id);
    };

    std::unique_ptr<MediaPanelBridge> media_panel;
    if (use_media_panel) {
        media_panel = std::make_unique<MediaPanelBridge>(18777, 9001);
        media_panel->set_enabled(settings.media_panel);
        media_panel->start();
    }

    // Reverse gear closes CarPlay; this opens it again. Before the renderer, which reports to it.
    ReverseWatch reverse([&] { if (renderer) renderer->reopen(); });
    reverse.set_enabled(settings.reverse_restore);

    if (!headless) {
        UiActions actions;
        actions.apply = [&](const Settings& s) {
            if (!save_settings(settings_path, s)) return ApplyResult::Failed;
            bool need_reconnect = false;
            {
                std::lock_guard<std::mutex> lk(settings_mu);
                need_reconnect = s.needs_reconnect(settings);
                settings = s;
            }
            if (renderer) renderer->set_bg_render(s.bg_render);
            if (media_panel) media_panel->set_enabled(s.media_panel);
            reverse.set_enabled(s.reverse_restore);
            arbiter.set_wireless_enabled(s.connection == ConnectionMode::PreferWired);
            LOGI(kTag, "settings saved: wireless=%d size=%d dock=%d fps=%d hevc=%d bg_render=%d media_panel=%d (reconnect=%d)",
                 s.connection == ConnectionMode::PreferWired ? 1 : 0,
                 s.size_level, static_cast<int>(s.dock), s.fps, s.hevc ? 1 : 0, s.bg_render ? 1 : 0, s.media_panel ? 1 : 0,
                 need_reconnect ? 1 : 0);
            if (!need_reconnect) return ApplyResult::Applied;
            // /info is only read at session start.
            if (!wireless->current_phone_id().empty()) {
                wireless->restart_session();
                if (session_link.load() == LinkKind::Wireless) {
                    return s.connection == ConnectionMode::PreferWired ? ApplyResult::Restarting : ApplyResult::Saved;
                }
            }
            if (!usb.is_connected()) return ApplyResult::Saved;
            arbiter.cable_restarting(now_ms());
            usb.request_restart();
            return ApplyResult::Restarting;
        };
        actions.forget_phone = [&](const std::string& wired_id, const std::string& wireless_id) {
            bool wired = !wired_id.empty();
            {
                std::lock_guard<std::mutex> lk(phone_mu);
                if (wired_id == cable_phone_id) wired = false; // plugged in meanwhile
            }
            if (wired) phone_book.forget(wired_id);
            if (!wireless_id.empty() && wireless_id != wireless->current_phone_id()) {
                wireless->forget(wireless_id);
                phone_book.forget(wireless_id);
            }
            refresh_phones();
        };
        actions.pair_wireless = [&](bool on) { wireless->set_pairing(on); };
        actions.connect_wireless = [&] { wireless->connect_now(); };
        actions.switch_wifi_on = [&] { wireless->switch_wifi_on(); };
        const auto save_window_mode = [&](bool allowed, bool full) {
            std::lock_guard<std::mutex> lk(settings_mu);
            settings.fullscreen_on = allowed;
            settings.fullscreen = full;
            save_settings(settings_path, settings);
            LOGI(kTag, "window mode: %s (full screen %s)", full ? "full screen" : "card", allowed ? "on" : "off");
        };
        actions.set_fullscreen = [&, save_window_mode](bool allowed, bool full) {
            save_window_mode(allowed, full);
            if (touch) touch->set_swipes(allowed);
            renderer->set_fullscreen(full);
        };
        if (!feedback_script.empty()) actions.send_feedback = [&](const std::string& kind) {
            const LinkKind link = session_link.load();
            feedback.send(kind, link == LinkKind::Wired ? "wired" : link == LinkKind::Wireless ? "wireless" : "none");
        };
        if (!update_script.empty()) {
            actions.install_update = [&] { updater.install(); };
            actions.check_update = [&] { updater.check(); };
        }
        ui = std::make_unique<AppUi>(font_path, std::move(actions));
        ui->set_saved_settings(settings);
        ui->set_problems(found);

        renderer = std::make_unique<EglRenderer>(geom_file, *ui, shell_sock);
        renderer->set_bg_render(settings.bg_render);
        renderer->set_fullscreen(settings.fullscreen);
        renderer->set_mode_callbacks(
            [&, save_window_mode](bool full) {
                save_window_mode(true, full);
                ui->set_fullscreen(full);
            },
            [&] { ui->show_alert("没有切换成功，请再试一次"); });
        decoder.set_callbacks(show_frame, nullptr);
        decoder.start();
        renderer->start();
    }

    // 4. Audio Engine (media1 or media0 output + on-demand mic)
    AudioEngine audio(audio_mode);
    audio.start();

    // 6. USB Host + Userspace lwIP IPv6 (fe80::2) + AirPlay2 Server
    LwipStack lwip;
    lwip.set_io(
        [&](const uint8_t* frame, size_t len) { return usb.send_ncm_frame(frame, len); },
        [&]() { usb.wake(); });

    AirPlayServerConfig ap_cfg;
    ap_cfg.microphone = use_mic;
    if (!headless) {
        ap_cfg.oem_icon_label = "投屏设置";
        ap_cfg.oem_icon_png.assign(kOemIconPng, kOemIconPng + sizeof(kOemIconPng));
    }

    // The app's side of a CarPlay session, whichever link it runs over (see SessionHub).
    SessionHub* hub_ptr = nullptr;
    AirPlayCallbacks ap_cbs;
    ap_cbs.on_session_state = [&](bool active, const SessionPhone& phone) {
        const LinkKind link = hub_ptr->active_link();
        const bool on_air = link == LinkKind::Wireless;
        LOGI(kTag, "%s CarPlay session %s", on_air ? "Wireless" : "Wired", active ? "ACTIVE" : "ENDED");
        session_link.store(active ? link : LinkKind::None);
        if (!on_air) arbiter.cable_session(active, now_ms());
        if (active) {
            std::string id;
            if (on_air) {
                id = wireless->current_phone_id();
            } else {
                std::lock_guard<std::mutex> lk(phone_mu);
                id = cable_phone_id;
            }
            phone_book.remember(id, phone.name, phone.controller_id, phone.device_id);
        }
        if (ui) {
            ui->set_session(active, phone.name, on_air ? wireless_fps.load() : wired_fps.load(), link);
            if (!active && !on_air) ui->set_phase(usb.is_connected() ? LinkPhase::Connecting : LinkPhase::WaitingUsb);
            refresh_phones();
        }
        if (!active) {
            video_live.store(false);
            if (renderer) renderer->clear_video();
            decoder.reset();
            if (media_panel) media_panel->clear();
        }
    };
    ap_cbs.on_video_config = [&](VideoCodec codec, const Bytes& extra) {
        if (headless) return;
        video_live.store(true);
        ui->set_video_info(codec == VideoCodec::H265 ? "H.265" : "H.264");
        decoder.push_config(codec, extra);
    };
    ap_cbs.on_video_frame = [&](const Bytes& nalus) {
        if (!headless) decoder.push_packet(nalus);
    };
    ap_cbs.on_audio_started = [&](int stype, const AudioFormat& fmt) {
        audio.on_audio_started(stype, fmt);
        if (stype == 100) in_call.store(fmt.audio_type == "telephony");
        if (ui && stype == 100) ui->set_in_call(in_call.load());
        if (media_panel && (stype == 100 || stype == 102) && fmt.audio_type == "media") {
            media_panel->on_media_audio_started();
        }
    };
    ap_cbs.on_audio_payload = [&](int stype, const AudioFormat& fmt, const uint8_t* data, size_t len, uint16_t seq) {
        audio.on_audio_payload(stype, fmt, data, len, seq);
    };
    ap_cbs.on_audio_stopped = [&](int stype) {
        audio.on_audio_stopped(stype);
        if (stype == 100) in_call.store(false);
        if (ui && stype == 100) ui->set_in_call(false);
    };
    ap_cbs.on_mic_started = [&](const MicUplinkConfig& cfg) {
        audio.start_mic(cfg);
    };
    ap_cbs.on_mic_stopped = [&]() {
        audio.stop_mic();
    };

    ap_cbs.on_host_ui = [&]() {
        if (!ui) return;
        LOGI(kTag, "settings opened from the CarPlay home screen");
        ui->open_panel();
        touch_router->ui_opened();
    };

    SessionHub hub(std::move(ap_cbs));
    hub_ptr = &hub;
    AirPlayServer airplay(lwip, mfi, hap_store, ap_cfg, hub.callbacks_for(LinkKind::Wired));
    hub.attach(LinkKind::Wired, &airplay);

    // Wire cross-module callbacks
    audio.set_mic_callback([&](const Ip6Endpoint& dst, Bytes pkt) { hub.send_mic_packet(dst, std::move(pkt)); });
    if (media_panel) media_panel->set_callback([&](HidMediaKey key) { hub.send_media_key(key); });

    // Wireless CarPlay, on its own thread; does nothing while the setting is off or the cable is in use.
    {
        WirelessLink::Params wp;
        wp.state_dir = state_dir;
        wp.bt_mac = wireless_bt_mac;
        wp.bt_overlay_script = bt_overlay_script;
        wp.factory = &factory_bt;
        WirelessLink::Hooks wh;
        wh.motion = car_motion;
        wh.permit = [&]() { return arbiter.wireless(now_ms()); };
        wh.display = [&]() {
            std::lock_guard<std::mutex> lk(settings_mu);
            wireless_fps.store(settings.fps);
            return WirelessLink::Display{display_size_mm(settings.size_level), settings.fps, settings.hevc, settings.dock};
        };
        wh.session = hub.callbacks_for(LinkKind::Wireless);
        wh.on_server = [&](AirPlayServer* server) {
            hub.attach(LinkKind::Wireless, server);
            // A session starts in the card layout; a window that is already maximized must say so.
            if (!server || !renderer) return;
            const int area = renderer->live_state().active_view_area;
            if (area != ap_cfg.initial_view_area) server->send_view_area(area);
        };
        wh.on_status = [&](const WirelessStatus& st) {
            if (!ui) return;
            if (st.issue == WirelessIssue::FactoryPairing) ui->set_car_name(factory_bt.own_name());
            ui->set_wireless(st);
            refresh_phones();
        };
        wh.on_pairing_done = [&](bool added) {
            refresh_phones();
            if (ui) ui->show_notice(added ? "手机已添加，正在连接" : "没有手机完成配对，可以再试一次");
        };
        wh.in_call = [&] { return in_call.load(); };
        wh.on_back_to_5ghz = [&] { if (ui) ui->show_alert("2.4G Wi-Fi 已断开，正在把 CarPlay 切回 5G，稍等几秒"); };
        wh.on_wifi_stays_off = [&] { if (ui) ui->wifi_stays_off(); };
        wh.on_no_answer = [&] { if (ui) ui->call_unanswered(); };
        wh.on_slow_wifi = [&](int time) { if (ui) ui->set_slow_wifi(time); };
        wh.on_unblocked = [&](const std::string& id) {
            phone_book.forget(id);
            refresh_phones();
            if (ui) ui->show_notice("已从车机蓝牙移除，现在可以重新添加无线手机");
        };
        // A phone that is only being charged may play music as well.
        wh.on_now_playing = [&](const NowPlayingInfo& np) {
            if (media_panel && session_link.load() == LinkKind::Wireless) media_panel->update_now_playing(np);
        };
        wh.on_artwork = [&](const Bytes& jpg) {
            if (media_panel && session_link.load() == LinkKind::Wireless) media_panel->update_artwork(jpg);
        };
        wireless = std::make_unique<WirelessLink>(mfi, hap_store, ap_cfg, std::move(wp), std::move(wh));
    }
    refresh_phones();

    if (!headless && renderer) {
        decoder.set_callbacks(
            show_frame,
            [&]() { hub.send_force_keyframe(); });
        renderer->set_callbacks(
            [&](int area_idx) { hub.send_view_area(area_idx); },
            [&](bool visible) {
                if (visible && session_link.load() != LinkKind::None) hub.send_force_keyframe();
                // The user may have solved one meanwhile. Not one that blocks: that takes a new start.
                if (visible && !blocked) ui->set_problems(self_check.run());
                if (visible) wireless->call_now();
                if (visible) updater.look();
                if (!visible) ui->close_panel();
                reverse.window_visible(visible);
            });
        reverse.start();
        touch_router = std::make_unique<TouchRouter>(
            [&]() { return ui->wants_touch(); },
            [&](const std::vector<HidTouchContact>& contacts) { hub.send_touch(contacts); },
            [&](const std::vector<HidTouchContact>& contacts) { ui->on_touch(contacts); },
            [&](const HidTouchContact& c) { return ui->on_note(c); });
        touch = std::make_unique<TouchInput>(touch_dev, *renderer,
            [&](const std::vector<HidTouchContact>& contacts) { touch_router->route(contacts); },
            [&](bool left) {
                if (left && !ui->can_go_fullscreen()) {
                    ui->show_alert("重启一次中控屏后才能使用全屏");
                    return;
                }
                {
                    std::lock_guard<std::mutex> lk(settings_mu);
                    if (settings.fullscreen == left) return;
                    settings.fullscreen = left;
                    save_settings(settings_path, settings);
                }
                LOGI(kTag, "three fingers: %s", left ? "full screen" : "card");
                ui->set_fullscreen(left);
                renderer->set_fullscreen(left);
            });
        {
            std::lock_guard<std::mutex> lk(settings_mu);
            touch->set_swipes(settings.fullscreen_on);
        }
        touch->start();
    }

    // 7. Apple USBMUX + Lockdown + iAP2 control session (per USB attachment)
    PhoneLink phone_link(mfi, [&](const uint8_t* data, size_t len) {
        return usb.send_mux_packet(data, len);
    });
    phone_link.set_callbacks(
        [&](LinkPhase p) {
            arbiter.cable_phase(p, now_ms());
            if (ui) ui->set_phase(p);
        },
        [&](const NowPlayingInfo& np) {
            if (media_panel && session_link.load() != LinkKind::Wireless) media_panel->update_now_playing(np);
        },
        [&](const Bytes& jpg) {
            if (media_panel && session_link.load() != LinkKind::Wireless) media_panel->update_artwork(jpg);
        });

    usb.set_callbacks(
        // on_ready (runs on USB/lwIP thread)
        [&](const UsbDeviceInfo& info) {
            phone_link.stop();
            arbiter.cable_attached(now_ms()); // from here on a wireless session winds up

            lwip.bring_up(info.ncm_mac);
            airplay.update_device_id(info.ncm_mac_str);
            const std::string car_bt = factory_bt.own_address();
            airplay.update_bluetooth_id(car_bt);
            if (car_bt.empty()) LOGW(kTag, "phone on the cable; the car's Bluetooth address cannot be read, the phone is not told it");
            else LOGI(kTag, "phone on the cable; it is told the car's Bluetooth address %s", mask_bt_address(car_bt).c_str());
            Settings now_settings;
            {
                std::lock_guard<std::mutex> lk(settings_mu);
                now_settings = settings;
            }
            wired_fps.store(now_settings.fps);
            airplay.configure_display(display_size_mm(now_settings.size_level), now_settings.fps, now_settings.hevc,
                                      now_settings.dock);
            airplay.start_listening();
            // A session starts in the card layout; a window that is already maximized must say so.
            if (renderer) {
                const int area = renderer->live_state().active_view_area;
                if (area != ap_cfg.initial_view_area) airplay.send_view_area(area);
            }
            if (ui) {
                {
                    std::lock_guard<std::mutex> lk(phone_mu);
                    cable_phone_id = lockdown_phone_id(info.serial);
                }
                refresh_phones();
                ui->set_phase(LinkPhase::Connecting);
            }

            PhoneLink::Params params;
            params.pairings_dir = pairings_dir;
            params.ipv6_address = lwip.local_ipv6();
            params.airplay_port = ap_cfg.port;
            params.airplay_pubkey_hex = hap_store.identity().public_key_hex();
            params.airplay_source_version = ap_cfg.source_version;
            params.carplay_active = [&]() { return airplay.is_session_active(); };
            params.motion = car_motion;
            // A phone still in a wireless session may ignore the cable's invitation.
            params.before_start = [&]() {
                if (!wireless->wait_closed(5000)) LOGW(kTag, "the wireless session is still not closed");
            };
            // A phone that is also paired with the car's own Bluetooth may put its calls there: no CarPlay
            // until that pairing is gone. If either address cannot be read, CarPlay goes ahead.
            params.admit = [&, id = lockdown_phone_id(info.serial)](const std::string& told) {
                std::string address = normalize_bt_address(told);
                const bool from_phone = !address.empty();
                if (!from_phone) address = phone_book.bluetooth_address(id);
                const auto listed = factory_bt.paired(address);
                LOGI(kTag, "phone on the cable: Bluetooth address %s (%s), in the car's own Bluetooth list: %s",
                     mask_bt_address(address).c_str(),
                     from_phone ? "from the phone" : address.empty() ? "not known" : "from an earlier session",
                     listed_text(listed));
                if (listed != FactoryBluetooth::Listed::Yes) return true;
                std::string name;
                for (const auto& p : factory_bt.phones()) if (p.address == address) name = p.name;
                {
                    std::lock_guard<std::mutex> lk(phone_mu);
                    cable_bt_address = address;
                }
                if (ui) {
                    ui->set_car_name(factory_bt.own_name());
                    ui->set_blocked_phone(name);
                }
                LOGW(kTag, "CarPlay is held back until that phone is removed from the car's own Bluetooth");
                return false;
            };
            const auto blocked_address = [&]() {
                std::lock_guard<std::mutex> lk(phone_mu);
                return cable_bt_address;
            };
            params.still_blocked = [&, blocked_address]() {
                return factory_bt.paired(blocked_address()) != FactoryBluetooth::Listed::No;
            };
            // The user was told to remove the car on the phone too, and with it our wireless pairing.
            params.on_unblocked = [&, blocked_address]() {
                const std::string air = kWirelessIdPrefix + blocked_address();
                wireless->forget(air);
                phone_book.forget(air);
                refresh_phones();
            };
            phone_link.start(info, std::move(params));
        },
        // on_disconnect (runs on USB/lwIP thread)
        [&](const std::string& reason) {
            LOGI(kTag, "USB disconnected (%s); tearing down AirPlay + lwIP + iAP2", reason.c_str());
            airplay.stop_listening();
            lwip.bring_down();
            phone_link.cancel();
            arbiter.cable_detached(now_ms());
            if (ui) {
                {
                    std::lock_guard<std::mutex> lk(phone_mu);
                    cable_phone_id.clear();
                }
                refresh_phones();
                ui->set_phase(LinkPhase::WaitingUsb);
            }
            // Not when it was only charging next to a wireless session: that one goes on.
            if (session_link.load() != LinkKind::Wireless) {
                if (media_panel) media_panel->clear();
                video_live.store(false);
                if (renderer) renderer->clear_video();
            }
        },
        // on_ncm_rx (runs on USB/lwIP thread)
        [&](const uint8_t* frame, size_t len) {
            lwip.input_ethernet(frame, len);
        },
        // on_mux_rx (runs on USB/lwIP thread)
        [&](const uint8_t* data, size_t len) { phone_link.on_usb_rx(data, len); },
        // on_tick (runs on USB/lwIP thread every <=5ms)
        [&]() {
            lwip.poll();
            airplay.poll_timers(now_ms());
        });

    if (!blocked) {
        usb.start();
        wireless->start();
    }

    LOGI(kTag, "carplayd running (press Ctrl-C or SIGTERM to stop cleanly)");

    // Watches over calls: is there a microphone signal, and does the car's own hands-free have the call?
    bool mic_warned = false, factory_call = false;
    uint64_t next_mic_log = 0, next_call_check = 0, last_mic_ms = 0;
    std::optional<bool> night_cached; // last sent car appearance; empty = not applied yet
    uint64_t next_night_check = 0;
    const auto db = [](double v) { return v > 0 ? 20.0 * std::log10(v / 32768.0) : -120.0; };
    while (!g_stop.load()) {
        ::usleep(100000);
        const uint64_t now = now_ms();
        updater.poll(now);
        if (now >= next_mic_log) {
            next_mic_log = now + 1000;
            static int seconds = 0;
            // mic_report() starts a new measuring interval, so it is only taken when it is due.
            if (++seconds % 5 == 0) {
                const AudioEngine::MicReport mic = audio.mic_report();
                if (!mic.running || mic.ms < last_mic_ms) mic_warned = false; // over, or another one
                last_mic_ms = mic.running ? mic.ms : 0;
                if (mic.running) {
                    LOGI(kTag, "microphone (%s) %llu s: level peak %.0f dB rms %.0f dB, sent %.0f dB, "
                         "%llu packets, %llu read errors%s",
                         mic.audio_type.c_str(), static_cast<unsigned long long>(mic.ms / 1000), db(mic.recent_peak),
                         db(mic.recent_rms), mic.echo.after_db, static_cast<unsigned long long>(mic.packets),
                         static_cast<unsigned long long>(mic.errors), mic.failed ? ", NOT OPEN" : "");
                    if (mic.ms >= 4000 && mic.silent() && !mic_warned) {
                        mic_warned = true;
                        LOGE(kTag, "NO MICROPHONE SIGNAL after %llu ms (%s)", static_cast<unsigned long long>(mic.ms),
                             mic.failed ? "cannot be opened" : mic.frames ? "only zeros" : "no data at all");
                        if (ui) ui->show_alert("没有收到麦克风声音，对方可能听不见你说话");
                    }
                }
            }
        }
        if (now >= next_call_check) {
            next_call_check = now + 5000;
            const bool call = session_link.load() != LinkKind::None && factory_call_active();
            if (call != factory_call) {
                factory_call = call;
                LOGW(kTag, "the car's own Bluetooth %s a call during CarPlay", call ? "HAS TAKEN" : "no longer has");
                if (call && ui) ui->show_alert("电话正在使用车机蓝牙，不是 CarPlay。请在手机通话界面点“音频”，选择 CarPlay");
            }
        }
        if (now >= next_night_check) {
            next_night_check = now + 2000;
            if (session_link.load() == LinkKind::None) {
                night_cached.reset(); // re-apply the current appearance when the next session comes up
            } else if (const auto night = read_car_night_mode()) {
                if (!night_cached || *night_cached != *night) {
                    hub.send_night_mode(*night);
                    night_cached = night;
                    LOGI(kTag, "CarPlay appearance -> %s", *night ? "night (dark)" : "day (light)");
                }
            }
        }
    }

    LOGI(kTag, "Shutting down carplayd...");
    wireless->request_stop(); // winds up while the rest does; waited for last
    usb.stop();
    phone_link.stop();
    if (touch) touch->stop();
    hub.close(); // nothing may start sound or picture again
    reverse.stop();
    if (renderer) renderer->stop();
    decoder.stop();
    audio.stop();
    wireless->stop();
    if (media_panel) media_panel->stop();
    LOGI(kTag, "carplayd exited cleanly");
    return 0;
}
