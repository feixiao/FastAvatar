import Foundation
import Speech
import AVFoundation

class SpeechManager: NSObject, AVSpeechSynthesizerDelegate {
    private let audioEngine = AVAudioEngine()
    private let speechSynthesizer = AVSpeechSynthesizer()
    private var speechRecognizer: SFSpeechRecognizer?
    private var recognitionRequest: SFSpeechAudioBufferRecognitionRequest?
    private var recognitionTask: SFSpeechRecognitionTask?

    private var localeId: String = "zh-CN"
    private var mode: String = "hands_free" // "hands_free" | "ptt"
    private var isAvatarSpeaking: Bool = false
    private var sessionStartTime: Date = Date()
    private var lastTranscriptionTime: Date = Date.distantPast
    private var lastText: String = ""
    private var hasSpeech: Bool = false
    private var isFinalizing: Bool = false
    private var isListening: Bool = false
    private var isPttActive: Bool = false
    private var tapInstalled: Bool = false
    private var currentSessionID: Int = 0
    private var noiseFloor: Float = 0.003

    private let targetFormat = AVAudioFormat(commonFormat: .pcmFormatFloat32, sampleRate: 16000, channels: 1, interleaved: false)!
    private var audioConverter: AVAudioConverter?
    private var reconfigureWorkItem: DispatchWorkItem?
    private var isReconfiguring: Bool = false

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
        audioEngine.stop()
        audioEngine.reset()

        let inputNode = audioEngine.inputNode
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
                        self.sendJSON(["event": "barge_in", "text": text])
                    }
                    self.sendJSON(["event": "partial", "text": text])
                }

                if result.isFinal {
                    let finalText = !text.isEmpty ? text : self.lastText
                    if !finalText.isEmpty {
                        fputs("[avatar-asr] Finalized: \(finalText)\n", stderr)
                        self.sendJSON(["event": "final", "text": finalText])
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

    private func processAudioBuffer(_ buffer: AVAudioPCMBuffer) {
        guard let channelData = buffer.floatChannelData?[0] else { return }
        let frames = Int(buffer.frameLength)
        if frames <= 0 { return }

        // 1. Calculate RMS energy
        var sum: Float = 0
        for i in 0..<frames {
            let s = channelData[i]
            sum += s * s
        }
        let rms = sqrt(sum / Float(frames))
        // Dynamic adaptive noise floor tracking
        if !hasSpeech && !isAvatarSpeaking {
            noiseFloor = 0.95 * noiseFloor + 0.05 * min(rms, 0.03)
        }
        let speechThreshold = max(Float(0.006), noiseFloor * 2.2)
        let isVoiceActive = rms > speechThreshold
        let userSpeaking = isAvatarSpeaking ? (isVoiceActive && rms > max(Float(0.012), noiseFloor * 2.5)) : (hasSpeech || isVoiceActive)

        if rms > 0.0015 {
            sendJSON(["event": "vad", "speaking": userSpeaking, "energy": rms])
        }

        // 2. Hardware VoiceProcessingIO automatically cancels avatar speaker echo.
        // For barge-in during avatar speech, detect genuine user conversational voice:
        if isAvatarSpeaking {
            if userSpeaking {
                sendJSON(["event": "barge_in", "text": ""])
            }
            return
        }

        // 3. Convert input buffer to 16kHz mono buffer
        let inputFormat = buffer.format
        if inputFormat.sampleRate == 16000 && inputFormat.channelCount == 1 {
            // Native 16kHz mono: bypass converter directly
            if (mode == "hands_free" && isListening && !isFinalizing) || (mode == "ptt" && isPttActive) {
                recognitionRequest?.append(buffer)
            }
        } else if inputFormat.sampleRate == 16000,
                  let ch0 = buffer.floatChannelData?[0],
                  let monoBuffer = AVAudioPCMBuffer(pcmFormat: targetFormat, frameCapacity: buffer.frameLength) {
            // VoiceProcessingIO 16kHz multi-channel (channel 0 is voice-processed speech)
            monoBuffer.frameLength = buffer.frameLength
            if let dst = monoBuffer.floatChannelData?[0] {
                dst.initialize(from: ch0, count: Int(buffer.frameLength))
            }
            if (mode == "hands_free" && isListening && !isFinalizing) || (mode == "ptt" && isPttActive) {
                recognitionRequest?.append(monoBuffer)
            }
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
                    if (mode == "hands_free" && isListening && !isFinalizing) || (mode == "ptt" && isPttActive) {
                        recognitionRequest?.append(outBuffer)
                    }
                }
            } else if inputFormat.channelCount == 1 {
                if (mode == "hands_free" && isListening && !isFinalizing) || (mode == "ptt" && isPttActive) {
                    recognitionRequest?.append(buffer)
                }
            }
        }

        let now = Date()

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
        isAvatarSpeaking = speaking
    }
    func speak(text: String, rate: Float = 0.52) {
        if speechSynthesizer.isSpeaking {
            speechSynthesizer.stopSpeaking(at: .immediate)
        }
        let utterance = AVSpeechUtterance(string: text)
        utterance.voice = AVSpeechSynthesisVoice(language: localeId)
        utterance.rate = rate
        isAvatarSpeaking = true
        speechSynthesizer.speak(utterance)
    }

    func stopSpeaking() {
        if speechSynthesizer.isSpeaking {
            speechSynthesizer.stopSpeaking(at: .immediate)
        }
        isAvatarSpeaking = false
    }

    func speechSynthesizer(_ synthesizer: AVSpeechSynthesizer, didStart utterance: AVSpeechUtterance) {
        isAvatarSpeaking = true
        sendJSON(["event": "tts_start"])
    }

    func speechSynthesizer(_ synthesizer: AVSpeechSynthesizer, didFinish utterance: AVSpeechUtterance) {
        isAvatarSpeaking = false
        sendJSON(["event": "tts_done"])
    }

    func speechSynthesizer(_ synthesizer: AVSpeechSynthesizer, didCancel utterance: AVSpeechUtterance) {
        isAvatarSpeaking = false
        sendJSON(["event": "tts_done", "cancelled": true])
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
