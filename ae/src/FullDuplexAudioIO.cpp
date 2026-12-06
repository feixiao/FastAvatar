#include "FullDuplexAudioIO.hpp"
#include <algorithm>
#include <thread>
#include <chrono>
#include <cmath>
#include <cstdio>

namespace audio_agent {

/**
 * @brief 构造函数：注入麦克风与扬声器的无锁单生产者单消费者（SPSC）环形缓冲区
 */
FullDuplexAudioIO::FullDuplexAudioIO(
    std::shared_ptr<LockFreeSPSCRingBuffer<float>> mic_ring_buffer,
    std::shared_ptr<LockFreeSPSCRingBuffer<float>> spk_ring_buffer,
    int32_t mic_sample_rate,
    int32_t spk_sample_rate
) : mic_ring_buffer_(std::move(mic_ring_buffer)),
    spk_ring_buffer_(std::move(spk_ring_buffer)),
    mic_sample_rate_(mic_sample_rate),
    spk_sample_rate_(spk_sample_rate) {}

FullDuplexAudioIO::~FullDuplexAudioIO() {
    StopStreams();
}

/**
 * @brief 启动底层 Oboe 全双工音频流（录音流 + 放音流并行启动）
 * 
 * 核心配置考量：
 * 1. 录音流（Input Stream）：
 *    - SampleRate: 16kHz（语音识别 ASR 与 VAD 的黄金标准采样率，免去实时重采样损耗）；
 *    - InputPreset: VoiceCommunication（硬核激活高通/联发科 DSP 芯片级硬件 AEC 回声消除、降噪 NS 和自动增益 AGC）；
 *    - PerformanceMode: LowLatency（请求 AAudio 硬件快速路径，绕过系统软混音器）。
 * 2. 播音流（Output Stream）：
 *    - SampleRate: 24kHz（现代端侧 TTS 常见高质量采样率）；
 *    - Usage: VoiceCommunication（必须与 InputPreset 配合使用，让音频驱动将播音音频精准回路输入给硬件 AEC 模块作为参考信号 Ref-signal）；
 *    - SharingMode: Exclusive（独占模式，直通音频硬件降低抖动）。
 */
#if defined(__APPLE__)
static void MacAudioInputCallback(
    void* inUserData,
    AudioQueueRef inAQ,
    AudioQueueBufferRef inBuffer,
    const AudioTimeStamp* /*inStartTime*/,
    UInt32 /*inNumPackets*/,
    const AudioStreamPacketDescription* /*inPacketDesc*/
) {
    auto* self = static_cast<FullDuplexAudioIO*>(inUserData);
    if (!self) return;
    const float* samples = static_cast<const float*>(inBuffer->mAudioData);
    uint32_t count = inBuffer->mAudioDataByteSize / sizeof(float);
    if (count > 0) {
        self->ProcessMockInputFrames(samples, count);
    }
    if (self->IsRunning()) {
        AudioQueueEnqueueBuffer(inAQ, inBuffer, 0, nullptr);
    }
}

static void MacAudioOutputCallback(
    void* inUserData,
    AudioQueueRef inAQ,
    AudioQueueBufferRef inBuffer
) {
    auto* self = static_cast<FullDuplexAudioIO*>(inUserData);
    if (!self) return;
    float* samples = static_cast<float*>(inBuffer->mAudioData);
    uint32_t capacity_samples = inBuffer->mAudioDataBytesCapacity / sizeof(float);
    self->ProcessMockOutputFrames(samples, capacity_samples);
    inBuffer->mAudioDataByteSize = capacity_samples * sizeof(float);
    if (self->IsRunning()) {
        AudioQueueEnqueueBuffer(inAQ, inBuffer, 0, nullptr);
    }
}

OSStatus FullDuplexAudioIO::MacVpInputCallback(
    void* inRefCon,
    AudioUnitRenderActionFlags* ioActionFlags,
    const AudioTimeStamp* inTimeStamp,
    UInt32 inBusNumber,
    UInt32 inNumberFrames,
    AudioBufferList* /*ioData*/
) {
    auto* self = static_cast<FullDuplexAudioIO*>(inRefCon);
    if (!self || !self->vp_unit_ || !self->IsRunning() || inNumberFrames == 0) {
        return noErr;
    }
    UInt32 frames = inNumberFrames;
    if (frames > static_cast<UInt32>(self->vp_input_scratch_.size())) {
        frames = static_cast<UInt32>(self->vp_input_scratch_.size());
    }
    AudioBufferList bufList{};
    bufList.mNumberBuffers = 1;
    bufList.mBuffers[0].mNumberChannels = 1;
    bufList.mBuffers[0].mDataByteSize = frames * sizeof(float);
    bufList.mBuffers[0].mData = self->vp_input_scratch_.data();

    OSStatus st = AudioUnitRender(self->vp_unit_, ioActionFlags, inTimeStamp, inBusNumber, frames, &bufList);
    if (st == noErr && frames > 0) {
        self->ProcessMockInputFrames(self->vp_input_scratch_.data(), static_cast<int32_t>(frames));
    }
    return st;
}

OSStatus FullDuplexAudioIO::MacVpOutputCallback(
    void* inRefCon,
    AudioUnitRenderActionFlags* /*ioActionFlags*/,
    const AudioTimeStamp* /*inTimeStamp*/,
    UInt32 /*inBusNumber*/,
    UInt32 inNumberFrames,
    AudioBufferList* ioData
) {
    auto* self = static_cast<FullDuplexAudioIO*>(inRefCon);
    if (!ioData || ioData->mNumberBuffers == 0) {
        return noErr;
    }
    auto* out = static_cast<float*>(ioData->mBuffers[0].mData);
    if (!out) return noErr;
    if (!self || !self->IsRunning()) {
        std::fill_n(out, inNumberFrames, 0.0f);
        return noErr;
    }

    if (self->spk_sample_rate_ == self->mic_sample_rate_) {
        self->ProcessMockOutputFrames(out, static_cast<int32_t>(inNumberFrames));
    } else {
        // VoiceProcessingIO runs both buses at mic_sample_rate_ (16kHz) for phase-locked AEC;
        // linearly resample TTS PCM from spk_sample_rate_ (24kHz) into out with zero heap allocation.
        const double ratio = static_cast<double>(self->spk_sample_rate_) / static_cast<double>(self->mic_sample_rate_);
        size_t src_frames = static_cast<size_t>(std::ceil(static_cast<double>(inNumberFrames) * ratio));
        if (src_frames > self->vp_output_scratch_.size()) {
            src_frames = self->vp_output_scratch_.size();
        }
        self->ProcessMockOutputFrames(self->vp_output_scratch_.data(), static_cast<int32_t>(src_frames));
        if (src_frames > 0) {
            for (UInt32 i = 0; i < inNumberFrames; ++i) {
                double pos = static_cast<double>(i) * ratio;
                size_t idx = static_cast<size_t>(pos);
                if (idx >= src_frames) idx = src_frames - 1;
                size_t next = (idx + 1 < src_frames) ? (idx + 1) : idx;
                float frac = static_cast<float>(pos - static_cast<double>(idx));
                out[i] = self->vp_output_scratch_[idx] * (1.0f - frac) + self->vp_output_scratch_[next] * frac;
            }
        } else {
            std::fill_n(out, inNumberFrames, 0.0f);
        }
    }

    for (UInt32 b = 1; b < ioData->mNumberBuffers; ++b) {
        if (ioData->mBuffers[b].mData && ioData->mBuffers[b].mDataByteSize >= inNumberFrames * sizeof(float)) {
            std::copy_n(out, inNumberFrames, static_cast<float*>(ioData->mBuffers[b].mData));
        }
    }
    return noErr;
}

bool FullDuplexAudioIO::StartMacVoiceProcessingIO() {
    AudioComponentDescription desc{};
    desc.componentType = kAudioUnitType_Output;
    desc.componentSubType = kAudioUnitSubType_VoiceProcessingIO;
    desc.componentManufacturer = kAudioUnitManufacturer_Apple;

    AudioComponent comp = AudioComponentFindNext(nullptr, &desc);
    if (!comp) return false;

    if (AudioComponentInstanceNew(comp, &vp_unit_) != noErr || !vp_unit_) {
        vp_unit_ = nullptr;
        return false;
    }

    // Enable Bus 1 Input (mic) & Bus 0 Output (speaker) on the same VoiceProcessingIO unit
    // so CoreAudio hardware/DSP AEC uses Bus 0 playback as exact echo reference.
    UInt32 enableIO = 1;
    OSStatus st = AudioUnitSetProperty(vp_unit_, kAudioOutputUnitProperty_EnableIO,
                                       kAudioUnitScope_Input, 1, &enableIO, sizeof(enableIO));
    if (st != noErr) {
        std::fprintf(stderr, "[FullDuplexAudioIO] VoiceProcessingIO EnableIO(in) failed: %d\n", static_cast<int>(st));
        StopMacVoiceProcessingIO();
        return false;
    }
    st = AudioUnitSetProperty(vp_unit_, kAudioOutputUnitProperty_EnableIO,
                              kAudioUnitScope_Output, 0, &enableIO, sizeof(enableIO));
    if (st != noErr) {
        std::fprintf(stderr, "[FullDuplexAudioIO] VoiceProcessingIO EnableIO(out) failed: %d\n", static_cast<int>(st));
        StopMacVoiceProcessingIO();
        return false;
    }

    // Explicitly ensure voice processing (AEC/NS/AGC) is NOT bypassed
    UInt32 bypassVP = 0;
    AudioUnitSetProperty(vp_unit_, kAUVoiceIOProperty_BypassVoiceProcessing,
                         kAudioUnitScope_Global, 0, &bypassVP, sizeof(bypassVP));

    AudioStreamBasicDescription inFmt{};
    inFmt.mSampleRate = mic_sample_rate_;
    inFmt.mFormatID = kAudioFormatLinearPCM;
    inFmt.mFormatFlags = kAudioFormatFlagIsFloat | kAudioFormatFlagIsPacked | kAudioFormatFlagIsNonInterleaved;
    inFmt.mFramesPerPacket = 1;
    inFmt.mChannelsPerFrame = 1;
    inFmt.mBitsPerChannel = 32;
    inFmt.mBytesPerPacket = sizeof(float);
    inFmt.mBytesPerFrame = sizeof(float);

    // macOS VoiceProcessingIO requires matching client sample rate on both buses for AEC alignment.
    AudioStreamBasicDescription outFmt = inFmt;

    // Client side of Bus 1 output = mic frames delivered to our input callback
    // Client side of Bus 0 input = speaker frames provided by our render callback
    st = AudioUnitSetProperty(vp_unit_, kAudioUnitProperty_StreamFormat,
                              kAudioUnitScope_Output, 1, &inFmt, sizeof(inFmt));
    if (st != noErr) {
        std::fprintf(stderr, "[FullDuplexAudioIO] VoiceProcessingIO StreamFormat(in) failed: %d\n", static_cast<int>(st));
        StopMacVoiceProcessingIO();
        return false;
    }
    st = AudioUnitSetProperty(vp_unit_, kAudioUnitProperty_StreamFormat,
                              kAudioUnitScope_Input, 0, &outFmt, sizeof(outFmt));
    if (st != noErr) {
        std::fprintf(stderr, "[FullDuplexAudioIO] VoiceProcessingIO StreamFormat(out) failed: %d\n", static_cast<int>(st));
        StopMacVoiceProcessingIO();
        return false;
    }

    vp_input_scratch_.assign(4096, 0.0f);
    vp_output_scratch_.assign(8192, 0.0f);

    // On macOS VoiceProcessingIO / AUHAL, SetInputCallback lives on Global scope, element 0
    AURenderCallbackStruct inCb{};
    inCb.inputProc = MacVpInputCallback;
    inCb.inputProcRefCon = this;
    st = AudioUnitSetProperty(vp_unit_, kAudioOutputUnitProperty_SetInputCallback,
                              kAudioUnitScope_Global, 0, &inCb, sizeof(inCb));
    if (st != noErr) {
        std::fprintf(stderr, "[FullDuplexAudioIO] VoiceProcessingIO SetInputCallback failed: %d\n", static_cast<int>(st));
        StopMacVoiceProcessingIO();
        return false;
    }

    AURenderCallbackStruct outCb{};
    outCb.inputProc = MacVpOutputCallback;
    outCb.inputProcRefCon = this;
    st = AudioUnitSetProperty(vp_unit_, kAudioUnitProperty_SetRenderCallback,
                              kAudioUnitScope_Input, 0, &outCb, sizeof(outCb));
    if (st != noErr) {
        std::fprintf(stderr, "[FullDuplexAudioIO] VoiceProcessingIO SetRenderCallback failed: %d\n", static_cast<int>(st));
        StopMacVoiceProcessingIO();
        return false;
    }

    st = AudioUnitInitialize(vp_unit_);
    if (st != noErr) {
        std::fprintf(stderr, "[FullDuplexAudioIO] VoiceProcessingIO Initialize failed: %d\n", static_cast<int>(st));
        StopMacVoiceProcessingIO();
        return false;
    }

    is_running_.store(true, std::memory_order_release);
    st = AudioOutputUnitStart(vp_unit_);
    if (st != noErr) {
        std::fprintf(stderr, "[FullDuplexAudioIO] VoiceProcessingIO Start failed: %d\n", static_cast<int>(st));
        is_running_.store(false, std::memory_order_release);
        StopMacVoiceProcessingIO();
        return false;
    }

    hardware_aec_active_.store(true, std::memory_order_release);
    return true;
}

void FullDuplexAudioIO::StopMacVoiceProcessingIO() {
    if (vp_unit_) {
        AudioOutputUnitStop(vp_unit_);
        AudioUnitUninitialize(vp_unit_);
        AudioComponentInstanceDispose(vp_unit_);
        vp_unit_ = nullptr;
    }
    hardware_aec_active_.store(false, std::memory_order_release);
}
#endif

bool FullDuplexAudioIO::StartStreams() {
    if (is_running_.load(std::memory_order_acquire)) {
        return true;
    }
    if (!enable_hardware_streams_) {
        is_running_.store(true, std::memory_order_release);
        return true;
    }


#if defined(AUDIO_AGENT_USE_OBOE)
    // 1. 配置录音流（16kHz Mono，语音通信专属预设）
    oboe::AudioStreamBuilder inBuilder;
    inBuilder.setDirection(oboe::Direction::Input)
             ->setPerformanceMode(oboe::PerformanceMode::LowLatency)
             ->setSharingMode(oboe::SharingMode::Shared)
             ->setFormat(oboe::AudioFormat::Float)
             ->setChannelCount(oboe::ChannelCount::Mono)
             ->setSampleRate(mic_sample_rate_)
             ->setInputPreset(oboe::InputPreset::VoiceCommunication) // 硬件 AEC/NS/AGC
             ->setDataCallback(this)
             ->setErrorCallback(this);

    oboe::Result res = inBuilder.openStream(input_stream_);
    if (res != oboe::Result::OK) {
        // 短暂休眠 50ms 重新尝试一次，应对音频 HAL 拓扑切换瞬态被占用的情况
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        res = inBuilder.openStream(input_stream_);
        if (res != oboe::Result::OK) {
            return false;
        }
    }

    // 2. 配置播放流（24kHz，VoiceCommunication 用途用于回声参考回路）
    oboe::AudioStreamBuilder outBuilder;
    outBuilder.setDirection(oboe::Direction::Output)
              ->setPerformanceMode(oboe::PerformanceMode::LowLatency)
              ->setSharingMode(oboe::SharingMode::Exclusive)
              ->setFormat(oboe::AudioFormat::Float)
              ->setChannelCount(oboe::ChannelCount::Mono)
              ->setSampleRate(spk_sample_rate_)
              ->setUsage(oboe::Usage::VoiceCommunication) // 与录音流配对构成 DSP AEC 闭环
              ->setDataCallback(this)
              ->setErrorCallback(this);

    res = outBuilder.openStream(output_stream_);
    if (res != oboe::Result::OK) {
        // 当系统其他应用或媒体刚刚释放时，Exclusive 独占模式可能不可用，平滑降级至 Shared 共享混音模式
        outBuilder.setSharingMode(oboe::SharingMode::Shared);
        res = outBuilder.openStream(output_stream_);
    }
    if (res != oboe::Result::OK) {
        if (input_stream_) {
            input_stream_->close();
            input_stream_.reset();
        }
        return false;
    }

    // 并行请求启动硬件流
    oboe::Result rOut = output_stream_->requestStart();
    oboe::Result rIn = input_stream_->requestStart();
    if (rOut != oboe::Result::OK || rIn != oboe::Result::OK) {
        if (output_stream_) {
            output_stream_->stop();
            output_stream_->close();
            output_stream_.reset();
        }
        if (input_stream_) {
            input_stream_->stop();
            input_stream_->close();
            input_stream_.reset();
        }
        return false;
    }
    hardware_aec_active_.store(true, std::memory_order_release);
#elif defined(__APPLE__)
    // Prefer single-unit VoiceProcessingIO for closed-loop hardware DSP AEC.
    // Fallback to AudioQueue only if VoiceProcessingIO is unavailable (e.g. headless/virtual audio device).
    if (StartMacVoiceProcessingIO()) {
        return true;
    }

    AudioStreamBasicDescription inFmt{};
    inFmt.mSampleRate = mic_sample_rate_;
    inFmt.mFormatID = kAudioFormatLinearPCM;
    inFmt.mFormatFlags = kAudioFormatFlagIsFloat | kAudioFormatFlagIsPacked;
    inFmt.mFramesPerPacket = 1;
    inFmt.mChannelsPerFrame = 1;
    inFmt.mBitsPerChannel = 32;
    inFmt.mBytesPerPacket = sizeof(float);
    inFmt.mBytesPerFrame = sizeof(float);

    OSStatus stIn = AudioQueueNewInput(&inFmt, MacAudioInputCallback, this, nullptr, kCFRunLoopCommonModes, 0, &input_queue_);
    if (stIn == noErr && input_queue_) {
        UInt32 bufBytes = 512 * sizeof(float);
        for (int i = 0; i < 3; ++i) {
            if (AudioQueueAllocateBuffer(input_queue_, bufBytes, &in_buffers_[i]) == noErr) {
                AudioQueueEnqueueBuffer(input_queue_, in_buffers_[i], 0, nullptr);
            }
        }
        AudioQueueStart(input_queue_, nullptr);
    }

    AudioStreamBasicDescription outFmt = inFmt;
    outFmt.mSampleRate = spk_sample_rate_;

    OSStatus stOut = AudioQueueNewOutput(&outFmt, MacAudioOutputCallback, this, nullptr, kCFRunLoopCommonModes, 0, &output_queue_);
    if (stOut == noErr && output_queue_) {
        UInt32 bufBytes = 480 * sizeof(float);
        for (int i = 0; i < 3; ++i) {
            if (AudioQueueAllocateBuffer(output_queue_, bufBytes, &out_buffers_[i]) == noErr) {
                std::fill_n(static_cast<float*>(out_buffers_[i]->mAudioData), 480, 0.0f);
                out_buffers_[i]->mAudioDataByteSize = bufBytes;
                AudioQueueEnqueueBuffer(output_queue_, out_buffers_[i], 0, nullptr);
            }
        }
        AudioQueueStart(output_queue_, nullptr);
    }
#endif

    is_running_.store(true, std::memory_order_release);
    return true;
}

/**
 * @brief 停止并释放音频流
 */
void FullDuplexAudioIO::StopStreams() {
    if (!is_running_.load(std::memory_order_acquire)) return;

    is_running_.store(false, std::memory_order_release);

#if defined(AUDIO_AGENT_USE_OBOE)
    if (input_stream_) {
        input_stream_->stop();
        input_stream_->close();
        input_stream_.reset();
    }
    if (output_stream_) {
        output_stream_->stop();
        output_stream_->close();
        output_stream_.reset();
    }
#elif defined(__APPLE__)
    StopMacVoiceProcessingIO();
    if (input_queue_) {
        AudioQueueStop(input_queue_, true);
        AudioQueueDispose(input_queue_, true);
        input_queue_ = nullptr;
    }
    if (output_queue_) {
        AudioQueueStop(output_queue_, true);
        AudioQueueDispose(output_queue_, true);
        output_queue_ = nullptr;
    }
#endif

    hardware_aec_active_.store(false, std::memory_order_release);
    recent_speaker_rms_.store(0.0f, std::memory_order_release);
    if (spk_ring_buffer_) {
        spk_ring_buffer_->clear();
    }
}

/**
 * @brief 路由热重连（如拔插耳机、蓝牙断开触发）
 * 
 * 采用 CAS 原子标志位防止并发重复重启，睡眠 20ms 等待 Android 音频 HAL 层路由完成拓扑切换。
 */
bool FullDuplexAudioIO::RestartStreams() {
    bool expected = false;
    if (!is_restarting_.compare_exchange_strong(expected, true)) {
        return false; // 正在重启中，直接忽略并发请求
    }

    StopStreams();
    // 等待硬件音频 HAL 拓扑完成稳定（通常在 20~50ms 内）
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    bool success = StartStreams();

    is_restarting_.store(false, std::memory_order_release);
    return success;
}

#if defined(AUDIO_AGENT_USE_OBOE)
/**
 * @brief Oboe 实时音频回调（运行于高优先级实时音频线程）
 * 
 * 【高实时铁律】：严禁在此函数内执行任何锁操作（mutex）、动态内存分配（new/malloc）或阻塞系统调用！
 * 所有数据交换完全依托无锁 SPSC 环形缓冲区完成。
 */
oboe::DataCallbackResult FullDuplexAudioIO::onAudioReady(
    oboe::AudioStream *stream,
    void *audioData,
    int32_t numFrames
) {
    auto* float_ptr = static_cast<float*>(audioData);
    int32_t channelCount = stream->getChannelCount();
    int32_t totalSamples = numFrames * channelCount;

    if (stream->getDirection() == oboe::Direction::Input) {
        // --- 录音输入链路 ---
        if (mic_ring_buffer_) {
            if (channelCount <= 1) {
                // 单声道直接推入无锁缓冲区
                mic_ring_buffer_->write(float_ptr, numFrames);
            } else {
                // 若硬件返回立体声麦克风，降混（Downmix）为 16kHz 单声道提供给 VAD/ASR
                float mono_buf[1024];
                int32_t count = std::min(numFrames, 1024);
                for (int32_t i = 0; i < count; ++i) {
                    mono_buf[i] = 0.5f * (float_ptr[i * channelCount] + float_ptr[i * channelCount + 1]);
                }
                mic_ring_buffer_->write(mono_buf, count);
            }
        }
    } else {
        // --- 播音输出链路 ---
        // 关键点：底层声卡请求的 numFrames 数据必须完全被填满。
        // 若 TTS 尚未生成足够采样点（发生 Underrun），必须用 0.0f 静音彻底填平（Zero-fill），
        // 绝对禁止遗留未初始化的内存脏数据，否则扬声器会爆发出剧烈刺耳的白噪声与杂音！
        if (channelCount <= 1) {
            size_t read_count = 0;
            if (spk_ring_buffer_) {
                read_count = spk_ring_buffer_->read(float_ptr, numFrames);
            }
            if (read_count < static_cast<size_t>(numFrames)) {
                std::fill(float_ptr + read_count, float_ptr + numFrames, 0.0f);
            }
            UpdateSpeakerReferenceRms(float_ptr, static_cast<size_t>(numFrames));
        } else {
            // 双声道输出：从单声道环形缓冲区读取后，复制至 L/R 两侧声道
            float mono_buf[1024];
            int32_t count = std::min(numFrames, 1024);
            size_t read_count = 0;
            if (spk_ring_buffer_) {
                read_count = spk_ring_buffer_->read(mono_buf, count);
            }
            if (read_count < static_cast<size_t>(count)) {
                std::fill(mono_buf + read_count, mono_buf + count, 0.0f);
            }
            UpdateSpeakerReferenceRms(mono_buf, static_cast<size_t>(count));
            for (int32_t i = 0; i < count; ++i) {
                float sample = mono_buf[i];
                for (int32_t c = 0; c < channelCount; ++c) {
                    float_ptr[i * channelCount + c] = sample;
                }
            }
            if (totalSamples > count * channelCount) {
                std::fill(float_ptr + count * channelCount, float_ptr + totalSamples, 0.0f);
            }
        }
    }
    return oboe::DataCallbackResult::Continue;
}

/**
 * @brief 音频流异常关闭回调（如蓝牙耳机断开、外接麦克风拔出）
 */
void FullDuplexAudioIO::onErrorAfterClose(oboe::AudioStream *stream, oboe::Result error) {
    if (error == oboe::Result::ErrorDisconnected) {
        // 异步派发至独立子线程重新拉起音频流，防止阻塞当前 Oboe 错误回调
        std::thread([this]() {
            this->RestartStreams();
        }).detach();
    }
}
#else
/**
 * @brief 宿主机模拟/单元测试环境下的音频输入注入
 */
void FullDuplexAudioIO::ProcessMockInputFrames(const float* data, int32_t numFrames) {
    if (mic_ring_buffer_) {
        mic_ring_buffer_->write(data, numFrames);
    }
}

/**
 * @brief 宿主机模拟/单元测试环境下的放音读取（带静音填充）
 */
void FullDuplexAudioIO::ProcessMockOutputFrames(float* data, int32_t numFrames) {
    size_t read_count = 0;
    if (spk_ring_buffer_) {
        read_count = spk_ring_buffer_->read(data, numFrames);
    }
    if (read_count < static_cast<size_t>(numFrames)) {
        std::fill(data + read_count, data + numFrames, 0.0f);
    }
    UpdateSpeakerReferenceRms(data, static_cast<size_t>(numFrames));
}
#endif

void FullDuplexAudioIO::UpdateSpeakerReferenceRms(const float* samples, size_t count) {
    if (!samples || count == 0) {
        recent_speaker_rms_.store(0.0f, std::memory_order_release);
        return;
    }
    double sum_sq = 0.0;
    for (size_t i = 0; i < count; ++i) {
        sum_sq += static_cast<double>(samples[i]) * static_cast<double>(samples[i]);
    }
    float frame_rms = static_cast<float>(std::sqrt(sum_sq / static_cast<double>(count)));
    float prev = recent_speaker_rms_.load(std::memory_order_relaxed);
    // Fast attack on playback start, smooth release across acoustic room decay (~60ms)
    float alpha = (frame_rms > prev) ? 0.7f : 0.35f;
    float next = prev * (1.0f - alpha) + frame_rms * alpha;
    if (next < 1e-4f) next = 0.0f;
    recent_speaker_rms_.store(next, std::memory_order_release);
}

size_t FullDuplexAudioIO::SimulateMicInput(const float* data, size_t count) {
    if (!mic_ring_buffer_) return 0;
    return mic_ring_buffer_->write(data, count);
}

size_t FullDuplexAudioIO::SimulateSpeakerOutput(float* dest, size_t count) {
    if (!spk_ring_buffer_) return 0;
    size_t got = spk_ring_buffer_->read(dest, count);
    UpdateSpeakerReferenceRms(dest, got);
    return got;
}

} // namespace audio_agent
