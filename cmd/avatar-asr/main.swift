import Foundation
import Speech
import AVFoundation

class SpeechManager: NSObject, AVSpeechSynthesizerDelegate {
    private let audioEngine = AVAudioEngine()
    private let playerNode = AVAudioPlayerNode()
    private let speechSynthesizer = AVSpeechSynthesizer()
    private var speechRecognizer: SFSpeechRecognizer?
    private var recognitionRequest: SFSpeechAudioBufferRecognitionRequest?
    private var recognitionTask: SFSpeechRecognitionTask?

    private var localeId: String = "zh-CN"
    private var mode: String = "hands_free" // "hands_free" | "ptt"
    private var isAvatarSpeaking: Bool = false
    private var speakingStartTime: Date = Date.distantPast
    private var sessionStartTime: Date = Date()
    private var lastTranscriptionTime: Date = Date.distantPast
    private var lastText: String = ""
    private var hasSpeech: Bool = false
    private var isFinalizing: Bool = false
    private var isListening: Bool = false
    private var isPttActive: Bool = false
    private var tapInstalled: Bool = false
    private var playerAttached: Bool = false
    private var currentSessionID: Int = 0
    private var currentPlaybackToken: Int = 0
    private var noiseFloor: Float = 0.003

    // Speech-band DSP VAD state (300-3400Hz cascade + consecutive barge-in debounce)
    private var hpPrevX: Float = 0
    private var hpPrevY: Float = 0
    private var lpPrevY: Float = 0
    private var bargeInSpeechFrames: Int = 0
    private let bargeInConfirmFrames: Int = 3
    private let bargeInGraceSec: TimeInterval = 0.20
    private var preRollBuffers: [AVAudioPCMBuffer] = []
    private let maxPreRollFrames: Int = 5120 // ~320ms at 16kHz

    private let targetFormat = AVAudioFormat(commonFormat: .pcmFormatFloat32, sampleRate: 16000, channels: 1, interleaved: false)!
    private var audioConverter: AVAudioConverter?
    private var reconfigureWorkItem: DispatchWorkItem?
    private var isReconfiguring: Bool = false

    private func nowMs() -> Int64 {
        return Int64(ProcessInfo.processInfo.systemUptime * 1000.0)
    }

    private func ensurePlayerAttached() {
        if !playerAttached {
            audioEngine.attach(playerNode)
            audioEngine.connect(playerNode, to: audioEngine.mainMixerNode, format: nil)
            playerAttached = true
        }
    }

    private func handleConfigurationChange() {
        guard isListening else { return }
        reconfigureWorkItem?.cancel()
        let workItem = DispatchWorkItem { [weak self] in
            self?.reconfigureAudioEngine()
        }
        reconfigureWorkItem = workItem
        DispatchQueue.main.asyncAfter(deadline: .now() + 0.35, execute: workItem)
    }

    init(localeId: String = "zh-CN", mode: String = "hands_free") {
        super.init()
        self.localeId = localeId
        self.mode = mode
        speechSynthesizer.delegate = self
        setupRecognizer(localeId: localeId)

        NotificationCenter.default.addObserver(forName: .AVAudioEngineConfigurationChange, object: audioEngine, queue: .main) { [weak self] _ in
            self?.handleConfigurationChange()
        }
    }

    private func setupRecognizer(localeId: String) {
        self.localeId = localeId
        let locale = Locale(identifier: localeId)
        speechRecognizer = SFSpeechRecognizer(locale: locale)
    }

    private func reconfigureAudioEngine() {
        guard isListening, !isReconfiguring else { return }
        isReconfiguring = true
        defer { isReconfiguring = false }

        fputs("[avatar-asr] Audio engine route/configuration changed, reconfiguring...\n", stderr)
        if tapInstalled {
            audioEngine.inputNode.removeTap(onBus: 0)
            tapInstalled = false
        }
        if playerNode.isPlaying {
            playerNode.stop()
        }
        audioEngine.stop()
        audioEngine.reset()
        playerAttached = false

        let inputNode = audioEngine.inputNode
        ensurePlayerAttached()
        audioConverter = nil
        if #available(macOS 10.15, *) {
            if !inputNode.isVoiceProcessingEnabled {
                do {
                    try inputNode.setVoiceProcessingEnabled(true)
                } catch {
                    fputs("[avatar-asr] Re-enable VoiceProcessingIO note: \(error.localizedDescription)\n", stderr)
                }
            }
        }

        // Passing format: nil uses the bus's natural hardware format and prevents NSException format mismatch crashes
        inputNode.installTap(onBus: 0, bufferSize: 1024, format: nil) { [weak self] buffer, _ in
            self?.processAudioBuffer(buffer)
        }
        tapInstalled = true

        do {
            try audioEngine.start()
            let currentFormat = inputNode.outputFormat(forBus: 0)
            fputs("[avatar-asr] Audio engine restarted with format: \(currentFormat)\n", stderr)
            if mode == "hands_free" || (mode == "ptt" && isPttActive) {
                startRecognitionSession()
            }
        } catch {
            fputs("[avatar-asr] Failed to restart audio engine: \(error.localizedDescription)\n", stderr)
        }
    }

    func start() {
        guard !isListening else { return }

        let inputNode = audioEngine.inputNode
        ensurePlayerAttached()
        audioConverter = nil
        if #available(macOS 10.15, *) {
            do {
                try inputNode.setVoiceProcessingEnabled(true)
                fputs("[avatar-asr] VoiceProcessingIO (hardware AEC/NS/AGC) enabled successfully.\n", stderr)
            } catch {
                fputs("[avatar-asr] VoiceProcessingIO note: \(error.localizedDescription)\n", stderr)
            }
        }

        if !tapInstalled {
            inputNode.installTap(onBus: 0, bufferSize: 1024, format: nil) { [weak self] buffer, _ in
                self?.processAudioBuffer(buffer)
            }
            tapInstalled = true
        }
        do {
            try audioEngine.start()
            isListening = true
            if mode == "hands_free" {
                startRecognitionSession()
            }
            let currentFormat = inputNode.outputFormat(forBus: 0)
            fputs("[avatar-asr] Audio engine started. Format: \(currentFormat)\n", stderr)
            sendJSON([
                "event": "ready",
                "locale": localeId,
                "on_device": speechRecognizer?.supportsOnDeviceRecognition ?? false
            ])
            sendJSON(["event": "state", "state": mode == "hands_free" ? "listening" : "idle"])
        } catch {
            fputs("[avatar-asr] Failed to start audio engine: \(error.localizedDescription)\n", stderr)
            sendJSON(["event": "error", "message": "Failed to start audio engine: \(error.localizedDescription)"])
        }
    }

    func stop() {
        guard isListening else { return }
        isListening = false
        if playerNode.isPlaying {
            playerNode.stop()
        }
        audioEngine.stop()
        if tapInstalled {
            audioEngine.inputNode.removeTap(onBus: 0)
            tapInstalled = false
        }
        recognitionRequest?.endAudio()
        recognitionTask?.cancel()
        recognitionRequest = nil
        recognitionTask = nil
        sendJSON(["event": "state", "state": "idle"])
    }

    private func startRecognitionSession() {
        recognitionTask?.cancel()
        recognitionTask = nil
        recognitionRequest = nil
        currentSessionID += 1
        let thisSessionID = currentSessionID
        sessionStartTime = Date()
        lastTranscriptionTime = Date.distantPast
        lastText = ""
        hasSpeech = false
        isFinalizing = false

        let request = SFSpeechAudioBufferRecognitionRequest()
        request.shouldReportPartialResults = true
        if speechRecognizer?.supportsOnDeviceRecognition == true {
            request.requiresOnDeviceRecognition = true
        }
        self.recognitionRequest = request

        guard let recognizer = speechRecognizer, recognizer.isAvailable else {
            fputs("[avatar-asr] Speech recognizer unavailable for \(localeId)\n", stderr)
            sendJSON(["event": "error", "message": "Speech recognizer unavailable for locale \(localeId)"])
            return
        }

        recognitionTask = recognizer.recognitionTask(with: request) { [weak self] result, error in
            guard let self = self else { return }
            guard thisSessionID == self.currentSessionID else {
                // Ignore callbacks from old, replaced sessions
                return
            }

            if let result = result {
                let text = result.bestTranscription.formattedString.trimmingCharacters(in: .whitespacesAndNewlines)
                if !text.isEmpty {
                    self.lastText = text
                    self.lastTranscriptionTime = Date()
                    self.hasSpeech = true

                    if self.isAvatarSpeaking {
                        self.sendJSON(["event": "barge_in", "text": text, "ts_ms": self.nowMs()])
                    }
                    self.sendJSON(["event": "partial", "text": text, "ts_ms": self.nowMs()])
                }

                if result.isFinal {
                    let finalText = !text.isEmpty ? text : self.lastText
                    if !finalText.isEmpty {
                        fputs("[avatar-asr] Finalized: \(finalText)\n", stderr)
                        self.sendJSON(["event": "final", "text": finalText, "ts_ms": self.nowMs()])
                    } else {
                        self.sendJSON(["event": "state", "state": "idle"])
                    }
                    self.lastText = ""
                    self.hasSpeech = false
                    self.isFinalizing = false
                    if self.mode == "hands_free" && self.isListening {
                        DispatchQueue.main.async {
                            self.startRecognitionSession()
                        }
                    }
                }
            }

            if let error = error {
                fputs("[avatar-asr] recognitionTask end/error: \(error.localizedDescription)\n", stderr)
                let nsErr = error as NSError
                // Do not restart if explicitly cancelled (code 216)
                if nsErr.code == 216 {
                    return
                }
                if !self.lastText.isEmpty {
                    fputs("[avatar-asr] Finalized on task end: \(self.lastText)\n", stderr)
                    self.sendJSON(["event": "final", "text": self.lastText])
                    self.lastText = ""
                } else {
                    if nsErr.code == 201 {
                        self.sendJSON(["event": "error", "message": "系统听写未开启，请在 macOS 系统设置 -> 键盘 -> 听写中开启"])
                    }
                    if self.mode == "ptt" {
                        self.sendJSON(["event": "state", "state": "idle"])
                    }
                }
                self.hasSpeech = false
                self.isFinalizing = false

                if self.mode == "hands_free" && self.isListening {
                    DispatchQueue.main.asyncAfter(deadline: .now() + 0.3) { [weak self] in
                        guard let self = self, thisSessionID == self.currentSessionID else { return }
                        self.startRecognitionSession()
                    }
                }
            }
        }
    }

    private func convertTo16kMono(_ buffer: AVAudioPCMBuffer) -> AVAudioPCMBuffer? {
        let inputFormat = buffer.format
        if inputFormat.sampleRate == 16000 && inputFormat.channelCount == 1 {
            guard let copy = AVAudioPCMBuffer(pcmFormat: targetFormat, frameCapacity: buffer.frameLength),
                  let src = buffer.floatChannelData?[0],
                  let dst = copy.floatChannelData?[0] else {
                return buffer
            }
            copy.frameLength = buffer.frameLength
            dst.initialize(from: src, count: Int(buffer.frameLength))
            return copy
        } else if inputFormat.sampleRate == 16000,
                  let ch0 = buffer.floatChannelData?[0],
                  let monoBuffer = AVAudioPCMBuffer(pcmFormat: targetFormat, frameCapacity: buffer.frameLength),
                  let dst = monoBuffer.floatChannelData?[0] {
            monoBuffer.frameLength = buffer.frameLength
            dst.initialize(from: ch0, count: Int(buffer.frameLength))
            return monoBuffer
        } else {
            if audioConverter == nil || audioConverter?.inputFormat != inputFormat {
                audioConverter = AVAudioConverter(from: inputFormat, to: targetFormat)
                if let conv = audioConverter {
                    conv.channelMap = [0]
                }
            }
            let ratio = 16000.0 / inputFormat.sampleRate
            let cap = AVAudioFrameCount(Double(buffer.frameLength) * ratio)
            if let outBuffer = AVAudioPCMBuffer(pcmFormat: targetFormat, frameCapacity: max(cap, 1024)),
               let converter = audioConverter {
                var consumed = false
                var error: NSError?
                let status = converter.convert(to: outBuffer, error: &error) { _, outStatus in
                    if consumed {
                        outStatus.pointee = .noDataNow
                        return nil
                    }
                    consumed = true
                    outStatus.pointee = .haveData
                    return buffer
                }
                if status != .error && outBuffer.frameLength > 0 {
                    return outBuffer
                }
            }
        }
        return nil
    }

    private func evaluateSpeechBandVad(_ mono16k: AVAudioPCMBuffer) -> (isSpeech: Bool, rms: Float) {
        guard let ch = mono16k.floatChannelData?[0] else { return (false, 0) }
        let frames = Int(mono16k.frameLength)
        if frames <= 0 { return (false, 0) }

        let alphaHp: Float = 0.8946
        let alphaLp: Float = 0.5718
        var totalSq: Float = 0
        var bandSq: Float = 0
        var peak: Float = 0
        var zeroCrossings: Int = 0
        var prevBp = lpPrevY

        for i in 0..<frames {
            let x = ch[i]
            totalSq += x * x
            let ax = abs(x)
            if ax > peak { peak = ax }

            let hp = alphaHp * (hpPrevY + x - hpPrevX)
            hpPrevX = x
            hpPrevY = hp
            let bp = lpPrevY + alphaLp * (hp - lpPrevY)
            lpPrevY = bp

            bandSq += bp * bp
            if (bp >= 0 && prevBp < 0) || (bp < 0 && prevBp >= 0) {
                zeroCrossings += 1
            }
            prevBp = bp
        }

        let totalRms = sqrt(totalSq / Float(frames))
        let bandRms = sqrt(bandSq / Float(frames))
        let bandRatio = totalSq > 1e-12 ? (bandSq / totalSq) : 0
        let zcr = Float(zeroCrossings) / Float(frames)
        let crest = totalRms > 1e-6 ? (peak / totalRms) : 0

        if !hasSpeech && !isAvatarSpeaking {
            let clamped = min(bandRms, 0.035)
            let alpha: Float = clamped < noiseFloor ? 0.12 : 0.03
            noiseFloor = (1.0 - alpha) * noiseFloor + alpha * clamped
        }

        let baseThreshold = max(Float(0.008), noiseFloor * 2.4)
        let speakingThreshold = max(Float(0.015), noiseFloor * 3.0)
        let threshold = isAvatarSpeaking ? speakingThreshold : baseThreshold

        let energyOk = bandRms > threshold
        let bandOk = bandRatio >= 0.35
        let zcrOk = (zcr >= 0.012 && zcr <= 0.36)
        let notImpulse = crest <= 6.5
        return (energyOk && bandOk && zcrOk && notImpulse, bandRms)
    }

    private func appendPreRoll(_ mono16k: AVAudioPCMBuffer) {
        preRollBuffers.append(mono16k)
        var total = preRollBuffers.reduce(0) { $0 + Int($1.frameLength) }
        while total > maxPreRollFrames && preRollBuffers.count > 1 {
            total -= Int(preRollBuffers.removeFirst().frameLength)
        }
    }

    private func processAudioBuffer(_ buffer: AVAudioPCMBuffer) {
        guard let mono16k = convertTo16kMono(buffer) else { return }
        let vad = evaluateSpeechBandVad(mono16k)
        let now = Date()
        let userSpeaking = isAvatarSpeaking ? vad.isSpeech : (hasSpeech || vad.isSpeech)

        if vad.rms > 0.0015 {
            sendJSON(["event": "vad", "speaking": userSpeaking, "energy": vad.rms])
        }

        // 2. Closed-loop VoiceProcessingIO cancels speaker echo; require multi-frame speech debounce
        //    + grace window before triggering barge-in, and replay pre-roll audio so opening syllables are preserved.
        if isAvatarSpeaking {
            appendPreRoll(mono16k)
            let inGrace = now.timeIntervalSince(speakingStartTime) < bargeInGraceSec
            if !inGrace && vad.isSpeech {
                bargeInSpeechFrames += 1
                if bargeInSpeechFrames >= bargeInConfirmFrames {
                    bargeInSpeechFrames = 0
                    let t0 = ProcessInfo.processInfo.systemUptime
                    stopAudioInternal(cancelled: true)
                    if speechSynthesizer.isSpeaking {
                        speechSynthesizer.stopSpeaking(at: .immediate)
                    }
                    isAvatarSpeaking = false
                    let muteMs = (ProcessInfo.processInfo.systemUptime - t0) * 1000.0
                    sendJSON([
                        "event": "barge_in",
                        "text": "",
                        "ts_ms": nowMs(),
                        "mute_ms": muteMs
                    ])
                    // Flush captured pre-roll PCM directly into recognizer so opening syllables are not clipped
                    if (mode == "hands_free" && isListening && !isFinalizing) || (mode == "ptt" && isPttActive) {
                        for pre in preRollBuffers {
                            recognitionRequest?.append(pre)
                        }
                    }
                    preRollBuffers.removeAll()
                }
            } else {
                bargeInSpeechFrames = 0
            }
            return
        }

        bargeInSpeechFrames = 0
        if !preRollBuffers.isEmpty {
            preRollBuffers.removeAll()
        }

        if (mode == "hands_free" && isListening && !isFinalizing) || (mode == "ptt" && isPttActive) {
            recognitionRequest?.append(mono16k)
        }

        // 4. Hands-free utterance finalization on 900ms silence after speech (对齐大肥鱼自然轮次判停)
        if mode == "hands_free" && hasSpeech && !lastText.isEmpty && !isFinalizing {
            let silenceDuration = now.timeIntervalSince(lastTranscriptionTime)
            if silenceDuration >= 0.90 {
                isFinalizing = true
                hasSpeech = false
                let finalizingSessionID = currentSessionID
                DispatchQueue.main.async {
                    self.recognitionRequest?.endAudio()
                }
                DispatchQueue.main.asyncAfter(deadline: .now() + 1.5) { [weak self] in
                    guard let self = self,
                          finalizingSessionID == self.currentSessionID,
                          self.isFinalizing else {
                        return
                    }

                    let finalText = self.lastText.trimmingCharacters(in: .whitespacesAndNewlines)
                    if !finalText.isEmpty {
                        fputs("[avatar-asr] Finalized by silence watchdog\n", stderr)
                        self.sendJSON(["event": "final", "text": finalText])
                    }
                    self.lastText = ""
                    self.hasSpeech = false
                    self.isFinalizing = false

                    if self.mode == "hands_free" && self.isListening {
                        self.startRecognitionSession()
                    }
                }
            }
        }

        // 5. Periodic session keep-alive to avoid 60s timeout
        if mode == "hands_free" && !hasSpeech && !isFinalizing && now.timeIntervalSince(sessionStartTime) > 25.0 {
            sessionStartTime = now
            DispatchQueue.main.async {
                self.startRecognitionSession()
            }
        }
    }

    func pttStart() {
        mode = "ptt"
        isPttActive = true
        if !isListening {
            start()
        }
        startRecognitionSession()
        sendJSON(["event": "state", "state": "listening"])
    }

    func pttStop() {
        isPttActive = false
        recognitionRequest?.endAudio()

        // Watchdog: finalize within 600ms if isFinal/error didn't fire
        DispatchQueue.main.asyncAfter(deadline: .now() + 0.6) { [weak self] in
            guard let self = self else { return }
            if self.mode == "ptt" {
                if !self.lastText.isEmpty {
                    self.sendJSON(["event": "final", "text": self.lastText])
                    self.lastText = ""
                } else {
                    self.sendJSON(["event": "state", "state": "idle"])
                }
            }
        }
    }

    func setAvatarSpeaking(_ speaking: Bool) {
        if speaking && !isAvatarSpeaking {
            speakingStartTime = Date()
            bargeInSpeechFrames = 0
        }
        isAvatarSpeaking = speaking
        if !speaking {
            bargeInSpeechFrames = 0
            preRollBuffers.removeAll()
        }
    }

    func playWav(path: String) {
        stopAudioInternal(cancelled: false)
        let url = URL(fileURLWithPath: path)
        guard let audioFile = try? AVAudioFile(forReading: url) else {
            sendJSON(["event": "error", "message": "Failed to open wav file: \(path)"])
            sendJSON(["event": "audio_done", "cancelled": true, "ts_ms": nowMs()])
            return
        }

        ensurePlayerAttached()
        if !audioEngine.isRunning {
            try? audioEngine.start()
        }

        currentPlaybackToken += 1
        let token = currentPlaybackToken
        isAvatarSpeaking = true
        speakingStartTime = Date()
        bargeInSpeechFrames = 0

        playerNode.scheduleFile(audioFile, at: nil, completionCallbackType: .dataPlayedBack) { [weak self] _ in
            DispatchQueue.main.async {
                guard let self = self, token == self.currentPlaybackToken else { return }
                self.isAvatarSpeaking = false
                self.sendJSON(["event": "audio_done", "cancelled": false, "ts_ms": self.nowMs()])
            }
        }
        playerNode.play()
        sendJSON(["event": "audio_start", "ts_ms": nowMs()])
    }

    private func stopAudioInternal(cancelled: Bool) {
        currentPlaybackToken += 1
        let wasPlaying = playerNode.isPlaying
        if wasPlaying {
            playerNode.stop()
            if cancelled {
                sendJSON(["event": "audio_done", "cancelled": true, "ts_ms": nowMs()])
            }
        }
    }

    func stopAudio() {
        stopAudioInternal(cancelled: true)
        isAvatarSpeaking = false
        bargeInSpeechFrames = 0
        preRollBuffers.removeAll()
    }

    func speak(text: String, rate: Float = 0.52) {
        stopAudioInternal(cancelled: false)
        if speechSynthesizer.isSpeaking {
            speechSynthesizer.stopSpeaking(at: .immediate)
        }
        let utterance = AVSpeechUtterance(string: text)
        utterance.voice = AVSpeechSynthesisVoice(language: localeId)
        utterance.rate = rate
        isAvatarSpeaking = true
        speakingStartTime = Date()
        bargeInSpeechFrames = 0
        speechSynthesizer.speak(utterance)
    }

    func stopSpeaking() {
        stopAudioInternal(cancelled: true)
        if speechSynthesizer.isSpeaking {
            speechSynthesizer.stopSpeaking(at: .immediate)
        }
        isAvatarSpeaking = false
        bargeInSpeechFrames = 0
        preRollBuffers.removeAll()
    }

    func speechSynthesizer(_ synthesizer: AVSpeechSynthesizer, didStart utterance: AVSpeechUtterance) {
        isAvatarSpeaking = true
        speakingStartTime = Date()
        sendJSON(["event": "tts_start", "ts_ms": nowMs()])
    }

    func speechSynthesizer(_ synthesizer: AVSpeechSynthesizer, didFinish utterance: AVSpeechUtterance) {
        isAvatarSpeaking = false
        sendJSON(["event": "tts_done", "ts_ms": nowMs()])
    }

    func speechSynthesizer(_ synthesizer: AVSpeechSynthesizer, didCancel utterance: AVSpeechUtterance) {
        isAvatarSpeaking = false
        sendJSON(["event": "tts_done", "cancelled": true, "ts_ms": nowMs()])
    }

    func setMode(_ m: String) {
        let prev = mode
        mode = m
        if prev == "ptt" && m == "hands_free" && isListening {
            startRecognitionSession()
        }
    }

    private func sendJSON(_ dict: [String: Any]) {
        if let data = try? JSONSerialization.data(withJSONObject: dict),
           let str = String(data: data, encoding: .utf8) {
            print(str)
            fflush(stdout)
        }
    }
}

// ==================== CLI Entry Point ====================

var selectedLocale = "zh-CN"
var selectedMode = "hands_free"
let args = CommandLine.arguments
for i in 0..<args.count {
    if args[i] == "--locale" && i + 1 < args.count {
        selectedLocale = args[i + 1]
    }
    if args[i] == "--mode" && i + 1 < args.count {
        selectedMode = args[i + 1]
    }
}

let manager = SpeechManager(localeId: selectedLocale, mode: selectedMode)

// Read commands from stdin line-by-line
DispatchQueue.global(qos: .userInteractive).async {
    while let line = readLine() {
        let trimmed = line.trimmingCharacters(in: .whitespacesAndNewlines)
        if trimmed.isEmpty { continue }

        guard let data = trimmed.data(using: .utf8),
              let json = try? JSONSerialization.jsonObject(with: data) as? [String: Any],
              let cmd = json["cmd"] as? String else {
            continue
        }

        DispatchQueue.main.async {
            switch cmd {
            case "start":
                manager.start()
            case "stop":
                manager.stop()
            case "ptt_start":
                manager.pttStart()
            case "ptt_stop":
                manager.pttStop()
            case "set_speaking":
                if let speaking = json["speaking"] as? Bool {
                    manager.setAvatarSpeaking(speaking)
                }
            case "set_mode":
                if let mode = json["mode"] as? String {
                    manager.setMode(mode)
                }
            case "speak":
                if let text = json["text"] as? String {
                    let rate = (json["rate"] as? NSNumber)?.floatValue ?? 0.52
                    manager.speak(text: text, rate: rate)
                }
            case "stop_speaking":
                manager.stopSpeaking()
            case "play_wav":
                if let path = json["path"] as? String {
                    manager.playWav(path: path)
                }
            case "stop_audio":
                manager.stopAudio()
            default:
                break
            }
        }
    }

    // Stdin closed -> clean shutdown
    DispatchQueue.main.async {
        manager.stop()
        exit(0)
    }
}

// Auto-start on launch
DispatchQueue.main.async {
    manager.start()
}

RunLoop.main.run()
