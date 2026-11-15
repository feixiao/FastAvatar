#pragma once

#include <cstddef>
#include <functional>

namespace avatar_harness {

/**
 * @brief 平台音频硬件设备抽象接口
 */
class IAudioDevice {
public:
    using AudioCaptureCallback = std::function<void(const float* pcm_data, size_t frame_count)>;

    virtual ~IAudioDevice() = default;

    virtual bool StartCapture(AudioCaptureCallback callback) = 0;
    virtual void StopCapture() = 0;

    virtual bool StartPlayback(int sample_rate = 24000) = 0;
    virtual void StopPlayback() = 0;
    virtual size_t WritePlaybackPcm(const float* data, size_t frame_count) = 0;
};

} // namespace avatar_harness
