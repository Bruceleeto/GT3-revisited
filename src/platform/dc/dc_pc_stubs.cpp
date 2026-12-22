// The Dreamcast build leaves out the PC's own screens and services (Makefile DC_PC_ONLY): the launcher, Settings and
// the developer tools, online play, the benchmark, video export, the device test, updates and Discord. What the game
// still names of them is here, doing nothing.
#include "app/app.h"
#include "app/benchmark.h"
#include "app/gles_probe.h"
#include "app/online_lobby.h"
#include "app/online_pickers.h"
#include "app/presence.h"
#include "app/screen_online.h"
#include "app/screen_registry.h"
#include "app/suspend_resume.h"
#include "app/updates.h"
#include "app/video_export.h"
#include "game/gt_save.h"
#include "menu/flow/game_flow.h"
#include "vfs/vfs.h"

#include <cstdio>
#include <cstdlib>
#include <exception>

namespace gt3r {

namespace {
// The PC's launcher under the game: here empty, the title menu again when the game backs out to it.
class BaseScreen final : public Screen {
public:
    void update(App& app, double) override { app.push_game_start(false); }
    void render(App&, Ui&) override {}
};
class NoScreen final : public Screen {
public:
    void update(App& app, double) override { app.pop(); }
    void render(App&, Ui&) override {}
};
} // namespace

std::vector<ScreenEntry>& screen_registry() {
    static std::vector<ScreenEntry> r;
    return r;
}
std::unique_ptr<Screen> make_hub_screen() { return std::make_unique<BaseScreen>(); }
std::unique_ptr<Screen> make_setup_screen() { return std::make_unique<BaseScreen>(); }
std::unique_ptr<Screen> make_developer_screen() { return std::make_unique<NoScreen>(); }
std::unique_ptr<Screen> make_browser_screen(const std::string&) { return std::make_unique<NoScreen>(); }
std::unique_ptr<Screen> make_file_browser_screen(platform::FileWindowRequest, platform::FileWindowAnswer) {
    return std::make_unique<NoScreen>();
}
std::unique_ptr<Screen> make_suspended_screen() { return std::make_unique<NoScreen>(); }
std::unique_ptr<Screen> make_settings_screen(int, bool, int) { return std::make_unique<NoScreen>(); }
std::unique_ptr<Screen> make_online_lobby_screen() { return std::make_unique<NoScreen>(); }

// Suspended races: none is ever saved.
race::suspend::SuspendSaves suspend_ux::suspend_saves(App& app) { return {game::user_data_dir(), app.vfs()->disc_key()}; }
bool suspend_ux::resumable(App&, const race::suspend::SuspendedRun&) { return false; }
std::string suspend_ux::resume_run(App&, const race::suspend::SuspendedRun&,
                                   const std::function<void(const menu::flow::GameRequest&)>&) {
    return "no suspended races";
}
void SuspendPrompt::open(race::suspend::SuspendedRun, std::string, std::string) {}
SuspendPrompt::Choice SuspendPrompt::update(App&) { return Choice::None; }
void SuspendPrompt::render(Ui&) {}

std::optional<bool> run_gles_probe(int, char**) { return std::nullopt; }
int course_field_size(const Vfs&, const std::string&) { return 0; }
bool read_launch_session(const std::vector<std::string>&, size_t&, LaunchSession&) { return false; }
void request_launch_session(LaunchSession) {}

// Benchmark: never parsed, so never made.
std::optional<BenchmarkSession::Config> BenchmarkSession::parse(const std::vector<std::string>&) { return std::nullopt; }
void BenchmarkSession::note_input_lock(bool, bool) {}
void BenchmarkSession::note_replay_settings(const benchmark::ReplaySettingsFacts&) {}
void BenchmarkSession::note_music_selection(const benchmark::MusicFacts&) {}
void BenchmarkSession::note_music_observed(std::string, std::string, std::string, bool) {}
void BenchmarkSession::note_playback_start(const benchmark::ReplayFacts&) {}
void BenchmarkSession::note_sim_ticks(int) {}
void BenchmarkSession::note_frame(std::uint64_t, std::uint64_t, double, double, double, double, float) {}
void BenchmarkSession::finish(std::optional<bool>, unsigned, std::optional<u64>) {}
void BenchmarkSession::fail(std::string) {}
bool BenchmarkSession::check_timeout(std::uint64_t) { return false; }
bool BenchmarkSession::valid() const { return false; }
bool BenchmarkSession::write_result(App&) const { return false; }

Updates& updates() {
    static Updates u;
    return u;
}
void Updates::startup(App&, bool) {}
void Updates::poll(App&) {}
void Updates::frame(App&, bool) {}
void Updates::dialog_update(App&) {}
void Updates::dialog_event(App&, const SDL_Event&) {}
void Updates::dialog_render(Ui&) {}

Presence& discord_status() {
    static Presence p;
    return p;
}
void Presence::startup(App&, bool) {}
void Presence::frame(App&, bool) {}
void Presence::shutdown() {}

// Video export: never started.
int VideoExportSettings::width() const { return 0; }
VideoExportSettings VideoExportSettings::load(const IniDocument&, const VideoExportSettings& d, std::span<const std::string>) {
    return d;
}
void VideoExportSettings::save(IniDocument&, std::span<const std::string>) const {}
void VideoExportSetup::open(const VideoExportSettings&) {}
VideoExportSetup::Result VideoExportSetup::update(VideoExportHost&, const MenuInput&, std::span<const PointerInput::Action>,
                                                  double) {
    return {};
}
void VideoExportSetup::render(VideoExportHost&, Ui&, std::optional<u64>, double) {}
bool VideoExport::start(const Start&) { return false; }
void VideoExport::stepped(AudioEngine&, bool) {}
bool VideoExport::stop_asked(const MenuInput&, std::span<const PointerInput::Action>) const { return false; }
std::string VideoExport::finish(bool) { return {}; }
std::string VideoExport::discard() { return {}; }
void VideoExport::render_panel(Ui&, bool) const {}
SDL_FRect VideoExport::preview_rect(const SDL_FRect& s) const { return s; }

// The device test: never run.
void App::start_device_test() {}
std::optional<std::string> App::device_value(const std::string&) const { return std::nullopt; }
bool App::car_reflections_on() const { return false; }
void App::device_test_ready(std::function<void()>) {}
race::RenderingPasses App::rendering_passes() const { return {}; }
bool SDLCALL App::on_device_test_event(void*, SDL_Event*) { return true; }
bool App::device_test_args(const std::vector<std::string>&) { return false; }
void App::device_test_setup() {}
void App::device_test_frame(double, double) {}
void App::device_test_scale(double, double) {}
void App::poll_device_test() {}
void App::load_device_result() {}

} // namespace gt3r

// std::terminate's message without libstdc++'s verbose handler (it brings the 62 KB demangler).
namespace __gnu_cxx {
void __verbose_terminate_handler() {
    try {
        if (std::exception_ptr e = std::current_exception()) std::rethrow_exception(e);
        std::printf("terminate called without an exception\n");
    } catch (const std::exception& e) {
        std::printf("terminate called after an exception: %s\n", e.what());
    } catch (...) {
        std::printf("terminate called after an exception\n");
    }
    std::abort();
}
} // namespace __gnu_cxx

// Online play (Makefile DC_PC_ONLY): never started on the Dreamcast, so a race is never online.
#include "app/screen_race_impl.h"
#include "net/join_link.h"
#include "net/session.h"
#include "net/update_check.h"

namespace gt3r {
namespace net {
Session& online() { std::abort(); } // (online_ is never set)
void Session::poll() {}
void Session::retire() {}
bool is_join_link(std::string_view) { return false; }
bool hand_over_join_link(const std::string&, int) { return false; }
JoinLinkInbox& join_links() { std::abort(); } // (is_join_link is never true)
void JoinLinkInbox::add(std::string) {}
VersionCheck::~VersionCheck() = default;
} // namespace net
namespace race_screen {
void RaceScreen::configure_online_field(race::FieldConfig&) {}
bool RaceScreen::online_update(App&, double) { return false; }
int RaceScreen::online_ticks(int n) { return n; }
void RaceScreen::online_before_step(double) {}
void RaceScreen::online_after_step() {}
int RaceScreen::online_finish_position() const { return 0; }
} // namespace race_screen
} // namespace gt3r
