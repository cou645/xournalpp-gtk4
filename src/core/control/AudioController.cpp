#include "AudioController.h"

#include <algorithm>  // for clamp, max
#include <array>      // for array
#include <cmath>      // for log10
#include <cstdio>     // for snprintf
#include <ctime>      // for tm, localtime, time
#include <string>     // for string, allocator

#include <glib.h>     // for g_get_monotonic_time
#include <gtk/gtk.h>  // for GtkLevelBar

#include "audio/AudioPlayer.h"                   // for AudioPlayer
#include "audio/AudioRecorder.h"                 // for AudioRecorder
#include "audio/DeviceInfo.h"                    // for DeviceInfo
#include "control/Control.h"                     // for Control
#include "control/actions/ActionDatabase.h"      // for ActionDatabase
#include "control/settings/Settings.h"           // for Settings
#include "gui/MainWindow.h"                      // for MainWindow
#include "gui/toolbarMenubar/ToolMenuHandler.h"  // for ToolMenuHandler
#include "util/XojMsgBox.h"                      // for XojMsgBox
#include "util/glib_casts.h"                     // for wrap_v
#include "util/i18n.h"                           // for _
#include "util/safe_casts.h"                     // for as_signed

using std::string;
using std::vector;

AudioController::AudioController(Settings* settings, Control* control):
        settings(*settings),
        control(*control),
        audioRecorder(std::make_unique<AudioRecorder>(*settings)),
        audioPlayer(std::make_unique<AudioPlayer>(*control, *settings)) {}

AudioController::~AudioController() = default;


auto AudioController::startRecording() -> bool {
    if (!this->isRecording()) {
        if (getAudioFolder().empty()) {
            return false;
        }

        this->timestamp = static_cast<size_t>(g_get_monotonic_time() / 1000);

        std::array<char, 50> buffer{};
        time_t secs = time(nullptr);
        tm* t = localtime(&secs);
        // This prints the date and time in ISO format.
        snprintf(buffer.data(), buffer.size(), "%04d-%02d-%02d_%02d-%02d-%02d", t->tm_year + 1900, t->tm_mon + 1,
                 t->tm_mday, t->tm_hour, t->tm_min, t->tm_sec);
        string data(buffer.data());
        data += ".ogg";

        audioFilename = data;

        g_message("Start recording");

        bool isRecording = this->audioRecorder->start(getAudioFolder() / data);

        if (!isRecording) {
            audioFilename = "";
            this->timestamp = 0;
        } else {
            showLevelMeter();
        }

        return isRecording;
    }
    return false;
}

constexpr guint LEVEL_INTERVAL_MS = 50;
constexpr int TOO_LOUD_TICKS = 2000 / LEVEL_INTERVAL_MS;
constexpr double LEVEL_RANGE_DB = 60;
constexpr double TOO_LOUD_DB = -1;
constexpr double LEVEL_FALL_PER_TICK = 0.03;

constexpr std::array LEVEL_BARS = {"audioLevelLeft", "audioLevelRight"};

void AudioController::showLevelMeter() {
    auto* win = this->control.getWindow();
    for (size_t i = 0; i < LEVEL_BARS.size(); i++) {
        this->audioRecorder->takePeakLevel(i);  // forget the previous recording
    }
    this->levels = {};
    gtk_widget_set_visible(win->get("audioLevelRight"), this->audioRecorder->getChannels() > 1);
    updateLevelMeter(this);
    gtk_widget_set_visible(win->get("audioLevelBox"), true);
    this->levelTimer = g_timeout_add(LEVEL_INTERVAL_MS, xoj::util::wrap_v<&AudioController::updateLevelMeter>, this);
}

void AudioController::hideLevelMeter() {
    this->levelTimer.cancel();
    gtk_widget_set_visible(this->control.getWindow()->get("audioLevelBox"), false);
}

auto AudioController::updateLevelMeter(AudioController* self) -> bool {
    auto* win = self->control.getWindow();
    bool anyTooLoud = false;
    for (size_t i = 0; i < LEVEL_BARS.size(); i++) {
        auto& level = self->levels[i];
        auto* bar = win->get(LEVEL_BARS[i]);
        double db = 20 * std::log10(std::max(self->audioRecorder->takePeakLevel(i), 1e-6f));
        level.shown = std::max(std::clamp(1 + db / LEVEL_RANGE_DB, 0.0, 1.0), level.shown - LEVEL_FALL_PER_TICK);
        gtk_level_bar_set_value(GTK_LEVEL_BAR(bar), level.shown);

        level.tooLoudTicks = db >= TOO_LOUD_DB ? TOO_LOUD_TICKS : std::max(level.tooLoudTicks - 1, 0);
        if (level.tooLoudTicks > 0) {
            gtk_widget_add_css_class(bar, "too-loud");
            anyTooLoud = true;
        } else {
            gtk_widget_remove_css_class(bar, "too-loud");
        }
    }
    gtk_label_set_text(GTK_LABEL(win->get("lbAudioLevel")), anyTooLoud ? _("Too loud") : _("Recording level"));
    return true;
}

auto AudioController::stopRecording() -> bool {
    hideLevelMeter();
    if (this->audioRecorder->isRecording()) {
        audioFilename = "";
        this->timestamp = 0;

        g_message("Stop recording");

        this->audioRecorder->stop();
    }
    return true;
}

auto AudioController::isRecording() -> bool { return this->audioRecorder->isRecording(); }

auto AudioController::isPlaying() -> bool { return this->audioPlayer->isPlaying(); }

auto AudioController::startPlayback(fs::path const& file, unsigned int timestamp) -> bool {
    this->audioPlayer->stop();
    bool status = this->audioPlayer->start(file, timestamp);
    if (status) {
        auto* actionDB = this->control.getActionDatabase();
        actionDB->enableAction(Action::AUDIO_PAUSE_PLAYBACK, true);
        actionDB->enableAction(Action::AUDIO_STOP_PLAYBACK, true);
        actionDB->enableAction(Action::AUDIO_SEEK_FORWARDS, true);
        actionDB->enableAction(Action::AUDIO_SEEK_BACKWARDS, true);
    }
    return status;
}

void AudioController::pausePlayback() {
    this->control.getActionDatabase()->setActionState(Action::AUDIO_PAUSE_PLAYBACK, true);

    this->audioPlayer->pause();
}

void AudioController::seekForwards() { this->audioPlayer->seek(as_signed(this->settings.getDefaultSeekTime())); }

void AudioController::seekBackwards() { this->audioPlayer->seek(-1 * as_signed(this->settings.getDefaultSeekTime())); }

void AudioController::continuePlayback() {
    this->control.getActionDatabase()->setActionState(Action::AUDIO_PAUSE_PLAYBACK, false);

    this->audioPlayer->play();
}

void AudioController::stopPlayback() { this->audioPlayer->stop(); }

auto AudioController::getAudioFilename() const -> fs::path const& { return this->audioFilename; }

auto AudioController::getAudioFolder() const -> fs::path {
    auto const& af = this->settings.getAudioFolder();

    if (!fs::is_directory(af)) {
        string msg = _("Audio folder not set or invalid! Recording won't work!\nPlease set the "
                       "recording folder under \"Preferences > Audio recording\"");
        XojMsgBox::showErrorToUser(this->control.getGtkWindow(), msg);
        return fs::path{};
    }
    return af;
}

auto AudioController::getStartTime() const -> size_t { return this->timestamp; }

auto AudioController::getOutputDevices() const -> vector<DeviceInfo> { return this->audioPlayer->getOutputDevices(); }

auto AudioController::getInputDevices() const -> vector<DeviceInfo> { return this->audioRecorder->getInputDevices(); }
