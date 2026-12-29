/*
 * Xournal++
 *
 * Class to save audio data in an opus file
 *
 * @author Xournal++ Team
 * https://github.com/xournalpp/xournalpp
 *
 * @license GNU GPLv2 or later
 */

#pragma once

#include <array>    // for array
#include <atomic>   // for atomic
#include <cstddef>  // for size_t
#include <thread>  // for thread

#include "filesystem.h"  // for path

class Settings;
template <typename T>
class AudioQueue;

class VorbisConsumer final {
public:
    explicit VorbisConsumer(Settings& settings, AudioQueue<float>& audioQueue):
            settings(settings), audioQueue(audioQueue) {}

public:
    bool start(fs::path const& file);
    void join();
    void stop();

    /// Loudest sample of the channel (0 or 1) since the last call (1.0 is full scale)
    float takePeakLevel(size_t channel) { return this->peakLevels[channel].exchange(0.0f); }

private:
    Settings& settings;
    AudioQueue<float>& audioQueue;

    std::thread consumerThread{};
    std::atomic<bool> stopConsumer{false};
    std::array<std::atomic<float>, 2> peakLevels{};  // recordings have at most 2 channels
};
