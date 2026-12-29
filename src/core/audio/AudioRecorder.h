/*
 * Xournal++
 *
 * Class to record audio and store it as MP3-file
 *
 * @author Xournal++ Team
 * https://github.com/xournalpp/xournalpp
 *
 * @license GNU GPLv2 or later
 */

#pragma once

#include <cstddef>  // for size_t
#include <memory>   // for make_unique, unique_ptr
#include <vector>   // for vector

#include "filesystem.h"  // for path

template <typename T>
class AudioQueue;
class DeviceInfo;
class PortAudioProducer;
class Settings;
class VorbisConsumer;

class AudioRecorder final {
public:
    explicit AudioRecorder(Settings& settings);
    AudioRecorder(AudioRecorder const&) = delete;
    AudioRecorder(AudioRecorder&&) = delete;
    auto operator=(AudioRecorder const&) -> AudioRecorder& = delete;
    auto operator=(AudioRecorder&&) -> AudioRecorder& = delete;
    ~AudioRecorder();

    bool start(fs::path const& file);
    void stop();
    [[nodiscard]] bool isRecording() const;
    [[nodiscard]] int getChannels() const;
    /// Loudest sample of the channel (0 or 1) since the last call (1.0 is full scale)
    float takePeakLevel(size_t channel);
    std::vector<DeviceInfo> getInputDevices() const;

private:
    std::unique_ptr<AudioQueue<float>> audioQueue;
    std::unique_ptr<PortAudioProducer> portAudioProducer;
    std::unique_ptr<VorbisConsumer> vorbisConsumer;
};
