#include "PortAudioProducer.h"

#include <algorithm>  // for min, max
#include <cstddef>    // for size_t
#include <iterator>   // for next
#include <string>     // for to_string, string

#include <glib.h>  // for g_message

#include "audio/AudioQueue.h"           // for AudioQueue
#include "audio/DeviceInfo.h"           // for DeviceInfo
#include "control/settings/Settings.h"  // for Settings
#include "util/safe_casts.h"            // for as_unsigned


constexpr auto FRAMES_PER_BUFFER{64U};

auto PortAudioProducer::findSelectedInputDevice() const -> PaDeviceIndex {
    auto const& name = this->settings.getAudioInputDeviceName();
    if (name.empty()) {
        return this->settings.getAudioInputDevice();
    }
    for (auto i = this->sys.devicesBegin(); i != this->sys.devicesEnd(); ++i) {
        if (i->maxInputChannels() > 0 && name == i->name()) {
            return i->index();
        }
    }
    g_warning("PortAudioProducer: Input device \"%s\" not found - using the default input device", name.c_str());
    return Settings::AUDIO_INPUT_SYSTEM_DEFAULT;
}

auto PortAudioProducer::getInputDevices() const -> std::vector<DeviceInfo> {
    auto devCount = as_unsigned(this->sys.deviceCount());
    std::vector<DeviceInfo> deviceList;
    deviceList.reserve(devCount);
    auto selectedIndex = findSelectedInputDevice();

    for (auto i = this->sys.devicesBegin(); i != sys.devicesEnd(); ++i) {

        if (i->isFullDuplexDevice() || i->isInputOnlyDevice()) {
            DeviceInfo deviceInfo(&(*i), selectedIndex == i->index());
            deviceList.push_back(deviceInfo);
        }
    }
    return deviceList;
}

auto PortAudioProducer::getSelectedInputDevice() const -> DeviceInfo {
    // deviceByIndex(-1) does not throw on this portaudiocpp version - it silently
    // returns a zeroed-out Device (0 channels, empty name) wrapping a null PaDeviceInfo,
    // instead of the PaException the catch below is meant to detect. AUDIO_INPUT_SYSTEM_DEFAULT
    // must therefore be special-cased explicitly rather than relying on the exception path.
    auto deviceIndex = findSelectedInputDevice();
    if (deviceIndex == Settings::AUDIO_INPUT_SYSTEM_DEFAULT) {
        return DeviceInfo(&sys.defaultInputDevice(), true);
    }
    try {
        return DeviceInfo(&sys.deviceByIndex(deviceIndex), true);
    } catch (const portaudio::PaException& e) {
        g_message(
                "PortAudioProducer: Selected input device not found - fallback to default input device\nCaused by: %s",
                e.what());
        return DeviceInfo(&sys.defaultInputDevice(), true);
    }
}

auto PortAudioProducer::isRecording() const -> bool { return this->inputStream && this->inputStream->isActive(); }

auto PortAudioProducer::startRecording() -> bool {
    // Check if there already is a recording
    if (this->inputStream) {
        return false;
    }

    // Get the device information of our input device
    portaudio::Device* device = nullptr;
    try {
        device = &sys.deviceByIndex(getSelectedInputDevice().getIndex());
    } catch (const portaudio::PaException&) {
        g_message("PortAudioProducer: Unable to find selected input device");
        return false;
    }

    // Settings saved before the name was stored: remember it from now on
    if (this->settings.getAudioInputDeviceName().empty() && device->index() == this->settings.getAudioInputDevice()) {
        this->settings.setAudioInputDevice(device->index(), device->name());
    }

    // Restrict recording channels to 2 as playback devices should have 2 channels at least
    this->inputChannels = std::min(2, device->maxInputChannels());
    portaudio::DirectionSpecificStreamParameters inParams(*device, this->inputChannels, portaudio::FLOAT32, true,
                                                          device->defaultLowInputLatency(), nullptr);
    portaudio::StreamParameters params(inParams, portaudio::DirectionSpecificStreamParameters::null(),
                                       this->settings.getAudioSampleRate(), FRAMES_PER_BUFFER, paNoFlag);

    this->audioQueue.setAudioAttributes(this->settings.getAudioSampleRate(),
                                        static_cast<unsigned int>(this->inputChannels));

    // Specify the callback used for buffering the recorded data
    try {
        this->inputStream = std::make_unique<portaudio::MemFunCallbackStream<PortAudioProducer>>(
                params, *this, &PortAudioProducer::recordCallback);
    } catch (const portaudio::PaException&) {
        g_message("PortAudioProducer: Unable to open stream");
        return false;
    }

    // Start the recording
    try {
        this->inputStream->start();
    } catch (const portaudio::PaException&) {
        g_message("PortAudioProducer: Unable to start stream");
        this->inputStream.reset();
        return false;
    }

    return true;
}

auto PortAudioProducer::recordCallback(const void* inputBuffer, void* /*outputBuffer*/, unsigned long framesPerBuffer,
                                       const PaStreamCallbackTimeInfo*, PaStreamCallbackFlags statusFlags) -> int {
    if (statusFlags) {
        g_message("PortAudioProducer: statusFlag: %s", std::to_string(statusFlags).c_str());
    }

    if (inputBuffer != nullptr) {
        size_t providedFrames = framesPerBuffer * as_unsigned(this->inputChannels);
        auto begI = static_cast<float const*>(inputBuffer);
        this->audioQueue.emplace(begI, std::next(begI, as_signed(providedFrames)));
    }
    return paContinue;
}

void PortAudioProducer::stopRecording() {
    // Stop the recording
    if (this->inputStream) {
        try {
            if (this->inputStream->isActive()) {
                // Not stop(): it waits for the device to deliver audio, which hangs the UI if it never does
                // (e.g. the monitor of a silent speaker)
                this->inputStream->abort();
            }
        } catch (const portaudio::PaException&) {
            g_message("PortAudioProducer: Closing stream failed");
        }
    }

    // Notify the consumer at the other side that there will be no more data
    this->audioQueue.signalEndOfStream();

    // Allow new recording by removing the old one
    this->inputStream.reset();
}
