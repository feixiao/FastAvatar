# Avatar 系统工程架构文档 (System Architecture)

> **版本**：v2.1 (Unified Edge TTS & End-to-End Text Streaming Specification)  
> **适用范围**：macOS Desktop (Go + Wails + Swift Native ASR)、Android Mobile / In-Vehicle AAOS (Pixel 参考样机 & 车规 QNX 抽象层)、C++17 跨平台高可靠核心运行时 (`core/`)、Cloud Realtime Agent Gateway (Go SSE Streaming Gateway)  
> **关联核心规范**：
> • 📘 [《01 通用 Agent 端云协同 Harness 架构与技术实现白皮书》](ai-agent-harness-architecture.md)  
> • ⚡️ [《02 个人语音助手 Harness 与跨端端云架构设计规范》](personal-voice-agent-harness-spec.md)  
> • 📱 [《03 Avatar 端侧系统架构与组件技术说明规范》](edge-client-architecture.md)  
> • 🛡️ [《04 AI 模型与 Agent 能力评估与生产护栏规范》](ai-eval-and-guardrails-spec.md)  
> • 🌐 [《AI Agent 通信协议评估报告：WebRTC / LiveKit vs gRPC 决策矩阵》](webrtc-livekit-vs-grpc-transport.md)

---

## 1. 语音 AI 核心流水线与宏观大模块 (Voice AI Pipeline & Macro Modules)

从宏观语音工程视角，Avatar 的端云协同全双工智能体由**七大核心子系统（Macro Modules）**构成，覆盖从麦克风原始声学输入到扬声器发声闭环的完整链路：

```mermaid
flowchart LR
    subgraph AudioIngress["1. 声学感知与前端处理"]
        direction TB
        Mic["麦克风采样 (16kHz / 16-bit Mono)"] --> AEC["1. Audio I/O & AEC<br/>(硬件参考回路 / 回声消除)"]
        AEC --> CleanMic["纯净麦克风音频流"]
        CleanMic --> VAD["2. VAD 语音活动检测<br/>(RMS 能量门限 / 开嗓判定 / 尾点切断)"]
        VAD --> ASR["3. ASR 流式识别<br/>(Partial 临时 / Final 终态转写)"]
    end

    subgraph DecisionBrain["2. 认知与意图决策大脑"]
        direction TB
        Dispatcher{"4. NLU & 意图分流路由器<br/>(FastDispatcher / IntentArbiter)"}
        FastLoop["端侧极速快环 (≤150ms)<br/>本地记忆 / 人设状态 / SLM 小模型"]
        SlowLoop["云端认知慢环 (P50≤800ms)<br/>Go 网关 SSE 代理 / 大模型多轮推理"]
        Dispatcher -- "本地控制 / 记忆" --> FastLoop
        Dispatcher -- "开放式复杂对话" --> SlowLoop
    end

    subgraph SpeechSynthesis["3. 流式切句与统一发声"]
        direction TB
        Splitter["5. Sentence Splitter<br/>(首句 4~6 字微切 / 标点平滑合并)"]
        TTS["6. Unified Edge TTS<br/>(端侧统一神经语音合成 / 零音色割裂)"]
        Speaker["扬声器硬件播报 (Audio Output)"]
        FastLoop --> TTS
        SlowLoop -- "实时 Token 文本流" --> Splitter --> TTS --> Speaker
    end

    subgraph FullDuplex["4. 全双工打断仲裁"]
        direction TB
        BargeIn["7. Barge-in Controller<br/>(打断仲裁中枢 ≤80ms)"]
    end

    ASR --> Dispatcher
    VAD -. "播报中检测到用户开嗓" .-> BargeIn
    BargeIn -- "① 瞬间掐断扬声器 & 清空待播队列" --> TTS
    BargeIn -- "② 异步终止云端 LLM 协程 (CancelFunc)" --> SlowLoop
```

### 1.1 七大宏观功能模块深度剖析 (Macro Modules Breakdown)

#### 1. Audio I/O & AEC (音频采播与声学回声消除)
- **核心职责**：管理麦克风实时音频采集、音频输出回放缓冲区，并在全双工持续放音时建立**数字参考信号回路（Hardware Reference Loop）**，消除麦克风拾取的扬声器自声，从根本上防止自激啸叫与“播报声音把自身误打断”。
- **输入 / 输出**：扬声器下行 PCM + 麦克风上行混音 PCM ➔ 滤除回声后的纯净麦克风音频帧。
- **跨平台实现**：
  - **macOS**：通过 CoreAudio / `AVAudioEngine` 开启系统硬件级 `VoiceProcessing` 模式；
  - **Android**：基于 Google Oboe (AAudio) 绑定 `VoiceCommunication` 模式，由 aDSP 芯片硬件做 AEC；
  - **C++ 原生层**：`core/include/FullDuplexAudioIO.hpp` 维护 SPSC 无锁环形缓冲区管理音频流。

#### 2. VAD (语音活动检测 · Voice Activity Detection)
- **核心职责**：在毫秒级时延内判断当前音频帧是否存在有效人类语音（开嗓识别与闭嗓静音判决），输出能量值（RMS），并在用户播报中途突然说话时触发首级毫秒级压音（Ducking）与打断信号。
- **输入 / 输出**：纯净麦克风 PCM 帧 ➔ 状态事件（SPEECH_START、SPEECH_END、ENERGY_LEVEL）。
- **跨平台实现**：
  - **macOS**：`cmd/avatar-asr` 内置能量累积滑动窗（RMS Energy Detector）与静音计时器；
  - **Android / C++**：集成离线双模 VAD（能量阈值判决 + Sherpa-ONNX / Silero 神经 VAD）。

#### 3. ASR (流式语音识别 · Automatic Speech Recognition)
- **核心职责**：将连续麦克风音频流近实时转写为文本，支持 Partial（假定转写，用于极速意图嗅探与声学打断确认）与 Final（最终判决转写，用于语义推理与记忆存储）。
- **输入 / 输出**：连续音频 PCM 帧 ➔ 流式转写文本流（Partial / Final Text）。
- **跨平台实现**：
  - **macOS**：Swift 原生 `SFSpeechAudioBufferRecognitionRequest` + `SFSpeechRecognizer`，零依赖、完全本地离线；
  - **Android / C++**：`SherpaOnnxPerceptionEngine` 搭载流式 Zipformer 离线模型，或 Android 平台 `SpeechRecognizer`。

#### 4. NLU / Dispatcher / LLM 大脑 (语义分流与端云双环认知)
- **核心职责**：全双工对话的“大脑”，通过端云双环架构兼顾**毫秒级极速响应**与**深度认知推理**：
  - **端侧极速快环（Local Fast Loop ≤ 150ms）**：`FastDispatcher` / `IntentArbiter` 进行高频意图短路（如设备控制、人设切换、桌面宠物互动、二阶段本地记忆检索）、离线伴生小模型（SLM），零网络依赖；
  - **云端深度慢环（Cloud Slow Loop P50 ≤ 800ms）**：开放式复杂提问通过 HTTP SSE 流式推送至云端 Go 实时网关，代理接入外部大语言模型（DeepSeek / Qwen / Claude 等）进行多轮深度推理。
- **输入 / 输出**：转写文本 ➔ 控制指令 / 本地回复 / 云端流式 Token 文本流。
- **跨平台实现**：`internal/dispatcher`、`core/src/IntentArbiter.cpp`、Android `FastDispatcher.kt`、云端 `server/`。

#### 5. Sentence Splitter / Chunker (流式断句微切器)
- **核心职责**：连接云端大模型 Token 文本流与语音合成（TTS）之间的平滑缓冲桥梁。为了将首字发声时延（TTFT）压至最低：
  - **首句极速微切**：检测到首个分句符号（逗号/问号/感叹号）且字数达到 4~6 字时立即断句，毫秒级送入 TTS 启动发声；
  - **后续平滑合并**：后续文本积累至 15~25 字符再行分句，确保语调自然流畅；
  - **文本清洗**：实时剥离大模型吐出的 Markdown 标记（如 `**加粗**`、代码块）及 ToolCall 结构。
- **输入 / 输出**：逐字 Token 文本流 ➔ 分句文本块（Chunks）。
- **跨平台实现**：`internal/splitter/splitter.go`、Android `SentenceChunker.kt`、C++ `StreamingSentenceChunker.hpp`。

#### 6. Unified Edge TTS (端侧统一语音合成中枢)
- **核心职责**：**端侧统一发声（Unified Edge TTS）**，彻底消除“本地快环用机械音、云端慢环用云端音”所带来的人格割裂感。无论是快环 A 的本地简短答复，还是慢环 B 从云端流式拉回的切句文本，100% 汇入端侧同一个离线高质量神经网络 TTS 引擎发声，保证音色、语调、语速完全一致。
- **输入 / 输出**：分句文本 ➔ 扬声器播放 PCM 音频流。
- **跨平台实现**：
  - **macOS / 跨平台**：`internal/tts/sherpa.go`（Sherpa-ONNX 离线神经语音合成 / VITS / Piper）与 macOS 原生语音适配；
  - **Android**：`AndroidSpeechSynthesizer` / Sherpa-ONNX 移动端神经合成。

#### 7. Barge-in Controller (全双工打断控制器与状态仲裁)
- **核心职责**：全双工对话体验的“安全闸”。当智能体正在发声播报（`SPEAKING`）时，一旦用户突然开嗓说话：
  - **端侧毫秒级原子掐断（< 80ms）**：端侧 TTS 立即停止解码，音频输出清空播放缓冲队列，扬声器瞬时静音；
  - **云端级联截断**：通过异步信令通知云端网关（`POST /api/v1/session/interrupt`），网关立即触发 context.CancelFunc() 强杀当前 LLM 的流式推理协程，避免无效算力与带宽消耗；
  - **状态机回滚**：立即将状态机从 `SPEAKING` 切回 `LISTENING`，进入下一轮听音。
- **输入 / 输出**：VAD/ASR 打断事件 ➔ 扬声器清空指令 + 云端 Interrupt 信令。
- **跨平台实现**：`internal/engine/pipeline.go`、Android `AudioPlaybackController.kt`、C++ `AudioAgentPipeline.cpp`、云端 `server/`。

### 1.2 宏观大模块跨端工程落地矩阵

| 宏观大模块 (Macro Module) | 核心职责 | macOS 桌面端 (Go+Swift) | Android 移动端 (Pixel/AAOS) | C++17 跨平台核心 (`core/`) | 云端网关 (`server/`) |
| :--- | :--- | :--- | :--- | :--- | :--- |
| **1. Audio I/O & AEC** | 音频采播与硬件回声消除 | `AVAudioEngine` VoiceProcessing | Google Oboe (AAudio) 模式 | `FullDuplexAudioIO.cpp` | 无（音频绝不出端） |
| **2. VAD** | 语音活动检测 / 开嗓判定 | `cmd/avatar-asr` RMS 能量窗 | 双模能量门限 + VAD | `SileroVAD` / 能量计算 | 无（端侧闭环） |
| **3. ASR** | 流式语音识别转写 | Swift 原生 `SFSpeechRecognizer` | Sherpa-ONNX / 平台 ASR | 流式 Zipformer 识别接口 | 无（端侧离线识别） |
| **4. NLU & LLM 大脑** | 意图短路与深度认知推理 | `internal/dispatcher` 路由 | `FastDispatcher.kt` (<1ms) | `TinyIntentClassifier.cpp` | Go Gateway (:8088) SSE 流 |
| **5. Sentence Splitter** | 流式切句（首句 4~6 字微切） | `internal/splitter` (Go) | `SentenceChunker.kt` | `StreamingSentenceChunker.hpp` | 标点协议微切兼容 |
| **6. Unified Edge TTS** | 端侧统一离线发声底座 | `sherpa-onnx` / macOS 原生 | `AndroidSpeechSynthesizer` / Sherpa | 本地 TTS C-API 抽象 | 无（云端只推文本） |
| **7. Barge-in Controller** | 全双工打断仲裁中枢 | `internal/engine` 打断协调 | `AudioPlaybackController` | `IntentArbiter.cpp` 打断逻辑 | 协程强杀 (`interrupt`) |

---

## 2. 系统端云全景架构图 (System Architecture Panorama)

Avatar 采用**端云双环 + 全链路传文本 + 端侧统一语音合成（Dual-Loop + End-to-End Text Streaming + Unified Edge TTS）**架构：
- **端侧极速快环 Harness（Local Fast Loop ≤ 150ms）**：端侧声学感知、毫秒级意图短路拦截与分流路由器（Intent Arbiter & Fast Dispatcher）、本地车控安全看门狗（Safety Guardrail）、三层分层记忆底座（Three-Tier Memory Vault）、多模态人格引擎（Persona Engine）与端侧伴生小模型（Sidecar SLM），断网物理隔离可用；
- **云端认知慢环 Harness（Cloud Realtime Loop P50 ≤ 800ms）**：在用户显式授权前提下，客户端通过轻量级 HTTP SSE / WebSocket 通道（`POST /api/v1/chat`）向 Go 云端实时网关发起对话，云端仅负责将大模型的 **Token 文本流**以最快速度推回端侧，不再下发重型音视频流；
- **端侧统一合成（Unified Edge TTS，根除音色割裂）**：无论是**端侧快环（A）**产出的本地回复，还是**云端慢环（B）**流式推回的文本 Token（经端侧 `SentenceSplitter` 首句 4~6 字微切分），**100% 统一收口到端侧同一个高质量离线 TTS 引擎（基于 `sherpa-onnx` 本地神经 TTS / 平台合成器）发声**。从根源上保证端云音色绝对一致，同时让毫秒级打断（Barge-in ≤ 80ms）直接在端侧清空播报队列即可闭环。

```mermaid
flowchart TB
    %% ======================= 端侧设备 =======================
    subgraph ClientSpace["端侧设备 · Client Layer (macOS Desktop / Pixel 10 Android)"]
        direction TB

        subgraph ClientUI["1. 交互与表现层 (UI & Presentation)"]
            WailsUI["macOS: Wails v2 透明动态岛胶囊 / 桌面宠物<br/>(HTML5 / CSS / Canvas Sprite / Web Audio)"]
            ComposeUI["Android: Jetpack Compose Material 3<br/>(VoiceAgentScreen / MemorySheet / PersonaSheet)"]
        end

        subgraph PerceptionLayer["2. 感知与信号处理 (Perception & Local ASR)"]
            AEC["硬件级回声消除 (AEC)"]
            VAD["离线双模 VAD (能量阈值 RMS / 状态检测)"]
            MacASR["macOS: Native Swift ASR CLI<br/>(AVAudioEngine + SFSpeechRecognizer)"]
            AndroidASR["Android: Sherpa-ONNX / 平台流式语音识别"]
            AEC --> VAD --> MacASR & AndroidASR
        end

        subgraph DispatcherLayer["3. 意图嗅探与分流路由 (Fast Dispatcher &lt; 1ms)"]
            Dispatcher["FastDispatcher / IntentArbiter<br/>(关键词匹配 / 正则槽位提取 / 授权状态机)"]
        end

        subgraph LocalFastLoop["4. 端侧极速快环 A (Local Fast Loop ≤ 150ms · 零网络依赖)"]
            direction TB
            MemVault["本地记忆底座 (Memory Vault)<br/>Profile KV + Episodic Tags + 二阶段确认<br/>(~/.avatar/memory.json / memory_vault.json)"]
            PersonaMgr["多模态人格引擎 (Persona Slots & Bond)<br/>幕僚 💼 / 伴侣 🌙 / 损友 🔥<br/>(时段调度 / 亲密度羁绊流转)"]
            LocalSidecar["本地伴生模型 (Sidecar SLM)<br/>(MNN-LLM / llama-server 本地小模型)"]
        end

        subgraph CloudBridge["5. 云端流式文本协同客户端 (Cloud Text Stream Client)"]
            direction TB
            ConsentGate["隐私授权门禁 (Consent Gate)<br/>未授权严禁文本上云"]
            BargeInCtrl["全双工打断控制器 (Barge-In Controller &lt; 80ms)"]
            StreamClient["SSE / WebSocket 文本流客户端<br/>(POST /api/v1/chat 极速 Token 接收)"]
            SignalingClient["云端控制信令客户端 (Token / Interrupt / Close)"]
        end

        subgraph UnifiedVoice["6. 端侧统一断句与语音合成中枢 (Unified Edge TTS)"]
            direction TB
            EdgeSplitter["端侧首句微切分器 (SentenceSplitter)<br/>(4~6 字标点极速切句, 后续 15~25 字平滑合并)"]
            UnifiedTTS["端侧统一高质量离线 TTS<br/>(Sherpa-ONNX 神经语音合成 / 统一声纹底座)"]
            EdgeSplitter --> UnifiedTTS
        end

        %% 端侧内部连线
        ClientUI <--> PerceptionLayer
        PerceptionLayer --> Dispatcher
        Dispatcher -- "【A1: 本地记忆指令】" --> MemVault --> UnifiedTTS
        Dispatcher -- "【A2: 人格切换指令】" --> PersonaMgr --> UnifiedTTS
        Dispatcher -. "【A3: 端侧小模型优先】" .-> LocalSidecar --> EdgeSplitter
        Dispatcher -- "【B: 开放式对话 · 已授权且在线】" --> ConsentGate --> StreamClient
        StreamClient -- "实时 Token 文本流" --> EdgeSplitter
        PerceptionLayer -. "【声学打断 Barge-in】" .-> BargeInCtrl
        BargeInCtrl -- "1. 瞬间清空端侧队列与发音 (<80ms)" --> EdgeSplitter & UnifiedTTS
        BargeInCtrl -- "2. 异步通知云端取消推理" --> SignalingClient
    end

    %% ======================= 云端服务 =======================
    subgraph CloudSpace["云端实时基础设施 · Cloud Platform (:8088)"]
        direction TB

        subgraph CloudGateway["7. Go 云端实时网关 (Avatar Cloud Gateway :8088)"]
            GW_Auth["鉴权与授权校验 (Auth & Consent Guard)<br/>(POST /api/v1/auth/token)"]
            GW_Chat["SSE 流式对话网关 (Token Stream Proxy)<br/>(POST /api/v1/chat -> text/event-stream)"]
            GW_Interrupt["协同打断调度器 (Barge-in Sync)<br/>(POST /api/v1/session/interrupt)"]
            GW_Session["会话状态机与遥测审计 (Zero-Retention Telemetry)<br/>(NEW -> READY -> PROCESSING -> STREAMING -> CLOSED)"]
        end

        subgraph CloudAI["8. 认知对话大模型与编排 (Cloud LLM Runtime)"]
            CloudLLM["多模型推理集群 / Agent 沙箱<br/>(OpenAI 兼容 SSE / DeepSeek / Qwen / Ollama)"]
        end

        GW_Chat <== "流式 Token 生成" ==> CloudLLM
        GW_Interrupt -. "立即触发 context.CancelFunc()" .-> GW_Chat & CloudLLM
    end

    %% ======================= 端云协同连线 =======================
    SignalingClient <== "HTTPS / REST (Token / 打断 / 关闭)" ==> CloudGateway
    StreamClient <== "HTTPS SSE 极速文本 Token 流" ==> GW_Chat
```

---

## 3. 客户端分层架构 (Client Subsystems)

### 3.1 macOS 桌面端架构 (Go + Wails + Swift Native)

macOS 桌面端采用单二进制 Go 核心驱动，通过 Wails v2 绑定透明无边框前端，借助独立的 Swift 伴生 CLI 处理原生 CoreAudio/SFSpeech 信号。

```
Avatar (macOS Desktop)
├── Presentation Layer (Wails Frontend)
│   ├── index.html / main.css (透明悬浮窗、药丸胶囊、呼吸动效)
│   ├── main.js (Wails 运行时事件侦听: avatar:state, avatar:speech, avatar:mic_energy)
│   └── sprite-orb.js / pet-renderer.js (桌面宠物精灵帧渲染引擎)
│
├── Coordination Layer (internal/orchestrator & internal/engine)
│   ├── Pipeline (对外整合协调器、交互管理器、任务执行器与工具箱)
│   ├── Coordinator (会话单轮生命周期状态机: idle -> listening -> thinking -> speaking)
│   └── InteractionManager (0.1ms 极速快路径拦截、时段调度、语音中断)
│
├── Routing & Verification Layer
│   └── FastDispatcher (internal/dispatcher: 意图分流路由器，< 1ms 决策)
│
├── Execution & Storage Layer
│   ├── MemoryVault (internal/memory: Profile KV + Episodic 事实，~/.avatar/memory.json)
│   ├── PersonaManager (internal/persona: 3 大卡槽 Jarvis/Companion/Roaster + 羁绊等级)
│   ├── TaskRunner (internal/task: 异步多步推理执行体、System Prompt 组装)
│   └── SkinManager (internal/skin: 桌宠外观换装与动画清单管理)
│
├── Perception & Audio Synthesis Adapters
│   ├── NativeMacASR (internal/asr: 管道管理 cmd/avatar-asr 伴生 Swift 进程)
│   │   └── cmd/avatar-asr/main.swift (AVAudioEngine + SFSpeechRecognizer + 能量计算)
│   ├── SentenceSplitter (internal/splitter: 标点断句算法，4 字符阈值微切句)
│   ├── TTSSynthesizer (internal/tts: 端侧统一语音合成器，实现 VoiceConfigurable，快环 A 与慢环 B 100% 共享发声底座)
│   └── SidecarManager (internal/sidecar: 探测并拉起本地 llama-server GGUF 小模型)
│
└── Cloud Integration Client (internal/cloud)
    └── Client (Token 交换、/api/v1/chat SSE 极速文本流拉取、云端打断同步、会话终止管理)
```

### 3.2 Android 移动端与车载端架构图与技术说明 (Pixel 10 / AAOS 参考平台)

Android 端面向 Android 16 (Pixel 10) 平台定制，并作为车载信息娱乐系统（AAOS）与端侧 Harness 的参考原型平台。采用单向数据流（UDF）、系统级前台常驻服务、NDK JNI 跨语言桥接与纯原生 C++17 高可靠执行引擎。

> 📌 **独立组件拆分规范**：关于端侧 11 大组成部分的逐一深度拆解、契约接口与故障排障矩阵，详见独立专篇：📘 [《Avatar 端侧系统架构与组件技术说明规范 (Edge Client Architecture Specification)》](edge-client-architecture.md)。

#### 3.2.1 Android 端侧全景系统架构图 (Android Edge Architecture Panorama)

```mermaid
flowchart TB
    %% ======================= Android 端侧架构全景 =======================
    subgraph AndroidEdgeClient["Android 移动端 / 车载端侧架构 · Android Edge Architecture (Pixel 10 / AAOS)"]
        direction TB

        %% 表现层
        subgraph LayerUI["1. 表现与交互层 (Presentation & UI · com.avatar.android.ui)"]
            direction LR
            Activity["MainActivity<br/>(沉浸式沉淀 / 运行时权限申请)"]
            ViewModel["VoiceAgentViewModel<br/>(UDF 单向数据流 / 状态与消息驱动)"]
            ComposeScreens["Jetpack Compose Material 3 界面<br/>• VoiceAgentScreen (主交互视图)<br/>• MemorySheet (两阶段记忆管理面板)<br/>• SettingsSheet (人设/语速/端点设置)"]
            Visualizers["动效与声学可视化组件<br/>• AvatarPetOrb (Canvas 原生多态精灵球)<br/>• AudioWaveformView (实时麦克风波形)<br/>• StateVisualizerView (全双工状态环)"]
            Activity --> ViewModel
            ViewModel <--> ComposeScreens & Visualizers
        end

        %% 框架系统服务层
        subgraph LayerService["2. 系统服务与生命周期保活层 (Android System Services & Audio Policy)"]
            direction TB
            VoiceService["VoiceSessionService (前台保活服务)<br/>foregroundServiceType='microphone|mediaPlayback'<br/>(防 lmkd 强杀 / 支持锁屏与息屏常驻交互)"]
            AgentService["AudioAgentService (车规系统常驻服务)<br/>实现 IAudioAgentService AIDL IPC 跨进程通信"]
            AudioPolicies["声学与隐私防御策略<br/>• AudioFocusHelper (AUDIOFOCUS_GAIN / 电话抢占降权)<br/>• AudioPrivacyGuard (ACTION_AUDIO_BECOMING_NOISY 耳机拔出停播)<br/>• PowerManager ThermalListener (ADPF 温控阶梯降级)"]
            VoiceService --- AgentService --- AudioPolicies
        end

        %% 仲裁与分流层
        subgraph LayerMediation["3. 状态仲裁与极速分流中枢 (State FSM & Fast Dispatcher)"]
            direction TB
            FSM["SessionStateMachine<br/>(PRD Section 3.3 严格 11 状态机模型)"]
            Dispatcher["FastDispatcher (<1ms 确定性分流器)<br/>P1: 记忆指令 | P2: 桌宠动作 | P3: 人设切换 | P4: 开放云端/离线"]
            LocalVault["本地两阶段记忆保险库<br/>(MemoryVault · local_memory.json · 设备硬件隔离)"]
            LocalEngine["本地情感闲聊与兜底引擎<br/>(LocalCompanionEngine · 多人设本地语料)"]
            FSM <--> Dispatcher
            Dispatcher --> LocalVault & LocalEngine
        end

        %% 工具网关
        subgraph LayerTools["4. 工具 Skill 网关与安全防呆门禁 (com.ai.audioagent.tools)"]
            direction TB
            ToolReg["ToolRegistry<br/>(动态注册表 / exportToolSchemasForPrompt 导出 OpenAI JSON Schema)"]
            ToolExec["SystemToolExecutor (异步调度执行中心)<br/>高德导航 · 系统闹钟 · 天气查询 · 电话拨号"]
            VehicleSafety["车载 VHAL / 模拟安全互锁<br/>(CarPropertyManager / MockVehicle: 行驶阻断高危车控)"]
            ToolReg --> ToolExec --> VehicleSafety
        end

        %% JNI 胶水层
        subgraph LayerJNI["5. 跨语言 JNI 原生桥接层 (com.ai.audioagent.nativebridge & NativeJniBridge.cpp)"]
            direction TB
            JavaNative["AudioAgentNative.kt (JNI 声明 & C-ABI 包装)"]
            CppBridge["NativeJniBridge.cpp<br/>• JavaVM::AttachCurrentThread 跨线程无损回调<br/>• GlobalRef 句柄管理与 JNI 异常捕获安全防护<br/>• C-ABI 导出: audio_agent_dispatch_intent"]
            JavaNative <==> CppBridge
        end

        %% C++17 原生运行时
        subgraph LayerCore["6. C++17 跨平台高可靠 Harness 引擎运行时 (libaudio_agent.so · core/)"]
            direction TB
            Pipeline["AudioAgentPipeline (全双工编排流水线 · IDLE/LISTENING/THINKING/SPEAKING)"]
            subgraph CoreEngines["核心运行子系统"]
                Affinity["CpuAffinity (CPU 亲和性硬绑定)<br/>感知绑能效小核 (<150mW) / 认知大核"]
                RingBuf["LockFreeRingBuffer (SPSC 无锁环形缓冲 · 零锁竞争死锁隐患)"]
                Arbiter["IntentArbiter & TinyIntentClassifier<br/>(防常识冲突漏斗 / 槽位追问 / 零虚假兜底)"]
                ThreeTierMem["ThreeTierMemory (三层分层记忆底座)<br/>L1 4轮滑动 / L2 6轮浓缩 / L3 事实检索"]
                Watchdog["WatchdogAndRepetition (安全看门狗)<br/>3s TTFT 超时安抚降级 / 12B N-gram 破圈"]
                BargeInCtl["Barge-In Controller (<5ms 原子掐断解码与缓冲)"]
            end
            Pipeline --- CoreEngines
        end

        %% 硬件音频与本地模型
        subgraph LayerAdapters["7. 硬件声学适配与本地神经推理底座 (Hardware Audio & Edge AI)"]
            direction TB
            OboeIO["FullDuplexAudioIO (Google Oboe / AAudio)<br/>VoiceCommunication 模式 · 底层芯片 aDSP 硬件 AEC 回声消除"]
            SherpaPerception["SherpaOnnxPerceptionEngine<br/>(端侧离线 VAD + Zipformer 实时流式 ASR)"]
            MnnLLM["MnnLlmEngine (端侧伴生小模型)<br/>Qwen2.5 4-bit 量化 · System Prefix KV Cache 固化预热"]
            EdgeTTS["端侧统一语音合成器 (Edge Unified TTS)<br/>Sherpa-ONNX 离线神经 TTS / AndroidSpeechSynthesizer"]
            OboeIO --- SherpaPerception --- MnnLLM --- EdgeTTS
        end

        %% 云端流式协同
        subgraph LayerCloudBridge["8. 云端极速文本流协同客户端 (com.avatar.android.core.cloud)"]
            direction TB
            CloudClient["CloudClient (OkHttpClient · HTTP/2 & SSE)<br/>/api/v1/auth/token 鉴权 · /api/v1/chat Token 流代理"]
            MediaGating["音频媒体物理门禁 (Audio Gating)<br/>isAudioMuted=true 默认闭锁 · 仅云端回合瞬时解锁"]
            Chunker["流式标点微切词器 (SentenceChunker)<br/>首句 3~6 字符极速断句 · 后续 8~15 字符合并 · 剥离 ToolCall & Markdown"]
            CloudInterrupt["端云级联打断通知器<br/>POST /api/v1/session/interrupt (强杀云端大模型推理)"]
            CloudClient --> MediaGating --> Chunker --> CloudInterrupt
        end

        %% 层间拓扑连接
        LayerUI <== "事件交互 & 状态收集" ==> LayerService
        LayerService <== "状态同步 & 焦点/门禁联动" ==> LayerMediation
        LayerMediation -- "工具分发" --> LayerTools
        LayerMediation <== "JNI 穿透分流 & 核心调度" ==> LayerJNI
        LayerJNI <== "C-ABI / C++ Native 调用" ==> LayerCore
        LayerCore <== "音频流与神经网络推理" ==> LayerAdapters
        LayerMediation -- "开放式云端请求" --> LayerCloudBridge
        LayerCloudBridge -- "流式切句送入统一发声" --> EdgeTTS
        LayerAdapters -. "开嗓 Barge-in 声学打断" .-> BargeInCtl
        BargeInCtl -- "瞬时截断播放 (<5ms)" --> EdgeTTS
        BargeInCtl -- "级联异步中止云端" --> CloudInterrupt
    end
```

#### 3.2.2 源码目录拓扑与核心物理映射 (Codebase Structure & Symbol Mapping)

```
android/app/src/main/
├── java/com/avatar/android/
│   ├── VoiceApplication.kt                     # 全局单例底座: 初始化音频路由、记忆、状态机与诊断记录器
│   ├── ui/
│   │   ├── MainActivity.kt                     # 沉浸式透明窗口、动态麦克风权限请求 (RECORD_AUDIO)
│   │   ├── VoiceAgentViewModel.kt              # UDF 单向数据流调度中枢、收集 SessionState、管理打断回滚
│   │   ├── VoiceAgentScreen.kt                 # Compose 交互界面、消息气泡流、全屏状态色谱响应
│   │   └── components/
│   │       ├── AvatarPetOrb.kt                 # Canvas 绘制四态动态光环 (Idle/Listening/Thinking/Speaking)
│   │       ├── MemorySheet.kt                  # 本地两阶段记忆清单管理抽屉
│   │       └── SettingsSheet.kt                # 云端网关 IP、自定义 LLM 端点、TTS 语速与 4 大多人设配置
│   │
│   ├── service/
│   │   └── VoiceSessionService.kt              # Foreground Service: microphone|mediaPlayback 前台常驻提权
│   │
│   └── core/
│       ├── state/
│       │   ├── SessionState.kt                 # 11 状态枚举 (STOPPED, PREPARING, LISTENING, ROUTING...)
│       │   └── SessionStateMachine.kt          # 严格转移校验状态机、并发安全锁保护、诊断审计埋点
│       ├── dispatcher/
│       │   ├── FastDispatcher.kt               # 4 级优先级确定性分流器 (< 1ms 决策)
│       │   ├── RouteTarget.kt                  # 路由目标枚举 (LOCAL_MEMORY, LOCAL_PET_ACTION, CLOUD_CHAT...)
│       │   └── DispatchResult.kt               # 分流决策结果包装体 (包含槽位 Map、置信度与耗时)
│       ├── audio/
│       │   ├── AudioPlaybackController.kt      # 流式断句播放控制器、已播文本溯源 (getSpokenText) 与极速打断
│       │   ├── SentenceChunker.kt              # 流式标点切句器: 首句 3~6 字符微切、ToolCall 剥离、Markdown 清洗
│       │   ├── AndroidSpeechSynthesizer.kt     # 原生 TextToSpeech 适配器、语速音调控制、朗读完成回调
│       │   ├── AudioFocusHelper.kt             # AudioManager 音频焦点抢占与瞬时挂起 (VOICE_COMMUNICATION)
│       │   ├── AudioPrivacyGuard.kt            # ACTION_AUDIO_BECOMING_NOISY 广播监听 (耳机拔出瞬间停音防漏)
│       │   └── SpeechRecognitionHelper.kt      # 原生 SpeechRecognizer 包装器、实时音量与部分转写推送
│       ├── memory/
│       │   ├── MemoryVault.kt                  # 本地私有隔离存储 (local_memory.json)、二阶段口语确认机制
│       │   └── MemoryItem.kt                   # 记忆条目数据结构 (id, content, deviceId, timestamp)
│       ├── dialog/
│       │   └── LocalCompanionEngine.kt         # 本地无网/未授权情感陪伴与闲聊保底引擎
│       ├── cloud/
│       │   ├── CloudClient.kt                  # OkHttpClient HTTP SSE 对话客户端、Token 交换、音频物理门禁
│       │   └── CloudModels.kt                  # 请求/响应数据协议契约
│       └── diagnostics/
│           └── DiagnosticLogger.kt             # 脱敏运行指标审计记录器 (diagnostics.log)
│
├── java/com/ai/audioagent/
│   ├── service/
│   │   └── AudioAgentService.kt                # 车规常驻系统服务、实现 IAudioAgentService.aidl IPC
│   ├── manager/
│   │   ├── AudioAgentManager.kt                # 系统级中枢调度器、ADPF 温控监听与模型加载管控
│   │   └── ModelManager.kt                     # ASR / MNN-LLM 权重文件有效性检验与解压管理
│   ├── nativebridge/
│   │   └── AudioAgentNative.kt                 # JNI 原生桥接声明、导出 audio_agent_dispatch_intent
│   └── tools/
│       ├── ToolRegistry.kt                     # 生产级工具注册中心、动态导出符合 OpenAI 的 JSON Schema
│       ├── SystemToolExecutor.kt               # 异步系统工具分发中心、车况参数校验与安全防呆互锁
│       └── impl/                               # SystemAlarmTool, MusicPlaybackTool, WeatherQueryTool, SystemPhoneDialTool
│
├── aidl/com/ai/audioagent/ipc/
│   ├── IAudioAgentService.aidl                 # 车规跨进程控制接口 (start, stop, bargeIn, submitText)
│   └── IAudioAgentCallback.aidl                # 车规跨进程状态与数据异步回调
│
└── cpp/                                        # NDK JNI 胶水层源码
    ├── CMakeLists.txt                          # 链接 core/ 高可靠引擎静态库 (libaudio_agent.so) 与 NDK 原生库
    └── src/
        └── NativeJniBridge.cpp                 # JavaVM 线程挂载 AttachCurrentThread、全局引用与异常防护
```

#### 3.2.3 核心分层设计与职责契约 (Layered Architecture & Responsibilities)

1. **表现与交互层 (Presentation Layer)**：
   - 采用单向数据流（UDF）模式：界面层仅负责基于 `SessionState` 渲染 Material 3 视图与 `AvatarPetOrb` Canvas 粒子声纹光环；
   - 严格禁止在 UI 组件内直接发起音频录音、模型推理或网络请求，一切用户意图统一抽象为 Intent 投递至 `VoiceAgentViewModel`；
2. **系统常驻与功耗生命周期层 (System Services & Lifecycle Guard)**：
   - `VoiceSessionService`：声明 `foregroundServiceType="microphone|mediaPlayback"` 双属性，在常驻通知栏展示实时状态与“[一键打断]”快捷动作；
   - **抗杀与保活设计**：在 Android 14/15/16 严苛的后台冻结与 Low Memory Killer (`lmkd`) 压力下，前台服务提权保证智能体在息屏与锁屏状态下维持全双工音频采集；
   - **车规常驻 IPC (`AudioAgentService`)**：对外暴露 AIDL 接口，供车载桌面 Launcher 或第三方车载仪表进程通过 IPC 安全调用；
3. **状态仲裁与极速分流中枢 (State FSM & Fast Dispatcher)**：
   - `SessionStateMachine`：严密维护 11 个会话状态（`STOPPED` 到 `SPEAKING`），采用并发读写锁与原子状态校验，杜绝跨步跳跃与脏状态执行；
   - `FastDispatcher`：实现 4 级优先级毫秒级短路路由（P1 本地隐私记忆 -> P2 桌宠动作 -> P3 人格流转 -> P4 开放云端对话）；
4. **工具 Skill 网关与安全防呆门禁 (Tool Skill Gateway & Safety Guardrail)**：
   - `ToolRegistry`：集中式插件注册表，运行时自动根据已启用工具生成符合 ChatML / OpenAI 标准的 Function Calling JSON Schema，动态灌入提示词；
   - `SystemToolExecutor`：拦截大模型生成的 `<|tool_call|>` 载荷，前置校验物理参数（时间范围、音量幅度、电话格式），并在执行前调用 VHAL 抽象接口核验车速与挡位；
5. **跨语言 JNI 原生桥接层 (Native JNI Bridge)**：
   - 持有 JVM 实例指针与 Java 监听器全局引用 (`NewGlobalRef`)；
   - 跨线程保护：底层 C++ 工作线程（Perception / Cognition / Expression）通过 `JavaVM::AttachCurrentThread` 动态附加 JNIEnv，并在方法执行完毕后自动 `DetachCurrentThread`；
   - 异常安全边界：在每次 JNI 反射回调后调用 `env->ExceptionCheck()`，捕获并清除 Java 抛出的未受检异常，防止底层 C++ 线程被级联击穿崩溃；
6. **C++17 跨平台高可靠 Harness 引擎运行时 (`core/`)**：
   - 单二进制原生静态链接 (`libaudio_agent.so`)，杜绝 Java GC 造成的音频卡顿与推理延迟抖动；
   - 运行全双工交互状态机（`AudioAgentPipeline`）、CPU 亲和性硬隔离（`CpuAffinity`）、无锁环形音频缓冲（`LockFreeRingBuffer`）与 3 秒 TTFT 看门狗兜底；
7. **硬件声学适配与本地神经推理底座 (Hardware Audio & Edge AI)**：
   - Oboe (AAudio)：低延迟音频采集与播放，绑定 `VoiceCommunication` 模式唤醒芯片 DSP 硬件 AEC；
   - 本地离线引擎：`SherpaOnnxPerceptionEngine` 提供流式离线 VAD 与 Zipformer ASR；`MnnLlmEngine` 支持量化端侧小模型常驻；
8. **云端极速文本流协同客户端 (Cloud Text Stream Client)**：
   - 媒体门禁（Audio Gating）：麦克风音频流默认物理闭锁（`isAudioMuted = true`），仅在云端回合激活时开锁；
   - `SentenceChunker`：端侧极速断句，首句 3~6 字符遇标点即切割出包送入端侧统一发声，后续长句平滑合并。

#### 3.2.4 关键技术机制深度说明 (Deep-Dive Technical Specifications)

##### 1. 跨语言单一事实源决策与防冲突漏斗 (C-ABI Fast Dispatching & Zero-Hallucination)

为了杜绝 Android Kotlin 层与 macOS Go 核心层在分流逻辑上的实现分裂，端侧分流架构确立了**「C++ 原生层作为全局单一决策源」**的设计原则：

1. **C-ABI 跨语言穿透**：
   - `FastDispatcher.evaluate()` 优先调用 JNI 导出的 `AudioAgentNative.dispatchIntentContext`；
   - 底层由 `IntentArbiter::Arbitrate` 全权接管，完成正则短路、语义槽位规整与上下文承接；
2. **防常识冲突漏斗 (Negative Filter)**：
   - 规则层预先提取否定与疑问特征词（`"为什么"`, `"是什么"`, `"如何"`, `"怎么"`, `"讲个笑话"`, `"你是谁"`）；
   - 命中常识问答或开放闲聊语气的请求，强制输出 `ArbiterStatus::UNMATCHED` 并标记 `domain = ArbiterDomain::OPEN_ENDED`，直接穿透至云端大模型认知环，杜绝规则误拦截；
3. **零虚假参数兜底 (Zero Hallucination)**：
   - 当用户触发“设置闹钟”但未给出具体时间，或“导航”未给出目的地时，仲裁器返回 `ArbiterStatus::SLOT_MISSING`；
   - 明确指定 `missing_slot = "time"` 或 `"dest"`，驱动系统发起确定性反问澄清，严禁本地或大模型凭空捏造默认参数；
4. **双向中英文数字规整器 (Universal Normalizer)**：
   - 深度支持“明天上午九点半”、“下午两点四十五”口语化表达向 `09:30`、`14:45` 24 小时制标准化转换。

##### 2. 全双工声学管线、硬件 AEC 与声学防外放策略 (Full-Duplex Audio IO & Privacy Guard)

```mermaid
sequenceDiagram
    autonumber
    actor User as 用户
    participant OboeIn as Oboe AAudio 采集流
    participant ChipDSP as 芯片 aDSP (硬件 AEC)
    participant OboeOut as Oboe AAudio 播放流
    participant Pipeline as C++ Pipeline
    participant Privacy as AudioPrivacyGuard

    Note over OboeIn,OboeOut: 统一配置 VoiceCommunication 音频模式
    OboeOut->>ChipDSP: 下行播放 PCM 实时数字回路旁路 (Loopback Reference)
    User->>OboeIn: 用户发声 + 扬声器外放声音
    OboeIn->>ChipDSP: 麦克风物理拾音 (混合信号)
    ChipDSP->>Pipeline: 消除扬声器回声后的纯净语音 PCM (< 10ms)
    
    opt 用户拔出耳机事件
        Privacy->>Privacy: 捕获 ACTION_AUDIO_BECOMING_NOISY 广播
        Privacy->>Pipeline: 强制立即执行 AudioTrack.pause() / tts.stop()
        Note over Pipeline: < 10ms 物理掐断发声, 杜绝私密内容外放
    end
```

1. **芯片级硬件回声消除 (Hardware AEC)**：
   - 采用 Google Oboe 库构建全双工低延迟音频流（AAudio API）；
   - 采集流与播放流显式声明 `Usage::VoiceCommunication` 与 `ContentType::Speech`；
   - 强制底层音频 HAL 将播放端 PCM 数据流旁路（Loopback）至高通/Tensor 片上 aDSP，实现芯片级自适应滤波回声消除，消除软件二次滤波带来的 CPU 算力浪费与时延；
2. **耳机拔出物理防泄露机制 (`AudioPrivacyGuard`)**：
   - 注册广播动态监听 `AudioManager.ACTION_AUDIO_BECOMING_NOISY`；
   - 当检测到蓝牙耳机断开、有线耳机拔出等音频路由突变事件时，在 **< 10ms** 内硬切断音频合成器与底层播放流，并将会话状态置为 `PAUSED`，杜绝情感倾诉或私密偏好从扬声器意外公开放音；
3. **音频焦点智能仲裁 (`AudioFocusHelper`)**：
   - 采用 `AudioFocusRequestClass` 申请 `AUDIOFOCUS_GAIN_TRANSIENT_MAY_DUCK`；
   - 遭遇电话呼入或系统紧急告警时，立即将语音助手静音挂起；通话结束后平滑恢复。

##### 3. 流式标点断句算法与统一发声底座 (SentenceChunker & Unified Edge TTS)

为了达成 **TTFA (Time-to-First-Audio) P50 ≤ 800ms** 的行业领先交互指标，Android 端在本地建立了精密的流式标点切词流水线：

1. **两阶段动态长度阈值**：
   - **首句极速微切分**：设定 `minFirstLength = 3`。首句接收到 3~6 个 Token 并遭遇强标点（`。`、`！`、`？`、`\n`）或弱标点（`，`、`、`、`；`）时，立即切割首包并推入端侧 TTS，消除首字发音等待感；
   - **后续长句自适应平滑**：首句产出后，将阈值动态调整为 `minNextLength = 8~15` 字符，避免过于频繁切句破坏语音停顿韵律与连贯性；
2. **口语噪声过滤与结构化标签剥离**：
   - 正则剔除 Markdown 口语无关标记（`**加粗**`、`# 标题`、反引号等），防止发音引擎读出“星号”、“井号”；
   - 自动截获 `<|tool_call|>...<|/tool_call|>` 块并剔除，将结构化 JSON 实时转发给 `SystemToolExecutor` 执行，杜绝大模型吐出代码被 TTS 朗读；
   - 浮点数与英文保护：识别正则边界，防止将 `3.14` 或 `v2.0` 中的小数点错误判作断句句号；
3. **已播文本精确溯源 (Spoken Text Tracking)**：
   - `AudioPlaybackController` 内部维护 `_spokenChunks` 队列；
   - 结合 TTS 引擎的 `UtteranceProgressListener.onStart` 与 `onDone` 回调，精确记录用户**实际已经听到的文字内容**；
   - 用户发生插话打断时，通过 `getSpokenText()` 精确输出截断文本，供上下文滑动窗口与本地记忆执行精确回滚；
4. **端云统一发声收口 (Unified Edge TTS)**：
   - 无论是本地快环产出的回复（如本地记忆确认、人设切换响应），还是云端下行的长文本 Token 流，**100% 收口至端侧本地 TTS 发声底座**（`AndroidSpeechSynthesizer` / `Sherpa-ONNX` 神经语音）；
   - 彻底根除传统架构中“本地播报是系统音色、云端回复是另一套音色”的人格割裂感。

##### 4. 车规级 C++17 原生 Harness 协同保障 (Native Engine Mechanisms)

```
                  ┌─────────────────────────────────────────────────────────┐
                  │   C++17 AudioAgentPipeline (单进程原生运行时 · core/)   │
                  └────────────────────────────┬────────────────────────────┘
                                               │
             ┌─────────────────────────────────┼─────────────────────────────────┐
             ▼                                 ▼                                 ▼
  ┌─────────────────────┐           ┌─────────────────────┐           ┌─────────────────────┐
  │ CpuAffinity 硬隔离  │           │ LockFreeRingBuffer  │           │ Watchdog 看门狗     │
  │ • 感知线程绑小核    │           │ • SPSC 单生单消队列 │           │ • 3s TTFT 超时安抚  │
  │   (功耗 < 150mW)    │           │ • 48000 浮点采样点  │           │ • 12B N-gram 破圈   │
  │ • 认知/合成绑大核   │           │ • 零锁零竞争零拷贝  │           │ • <5ms 原子打断     │
  └─────────────────────┘           └─────────────────────┘           └─────────────────────┘
```

1. **CPU 亲和性硬绑定 (CpuAffinity)**：
   - 调用 Linux 原生 `pthread_setaffinity_np` 系统调用；
   - 感知与 VAD 线程绑定至能效小核（CPU0~CPU3），全天候待命功耗低于 150mW；
   - 认知推理（MNN-LLM）与语音合成线程绑定至高性能大核，保障复杂语境下的计算吞吐；
2. **SPSC 无锁环形缓冲 (LockFreeRingBuffer)**：
   - 内部开辟固定 48,000 采样点（24kHz 下 2 秒音频缓冲）环形队列；
   - 基于原子头尾游标（`std::atomic<size_t> head_ / tail_`）与内存屏障实现读写分离，彻底根除音频生产消费过程中的互斥锁争用与死锁隐患；
3. **3 秒首字超时看门狗 (TTFT Watchdog)**：
   - 启动异步 `std::thread` 监控计时，若大模型超过 3000ms 未输出第一个有效 Token，看门狗强制阻断当前回合；
   - 自动触发降级口语安抚话术（*“网络开小差了，请再说一遍好吗”*），防止车机界面陷入长时间假死；
4. **12 字节 N-gram 文本死循环破圈器 (Repetition Loop Breaker)**：
   - 滑动窗口实时跟踪流式 Token 的字节级重复度；
   - 检测到模型陷入语言模型的典型退化死循环时，瞬间终止生成并回滚状态机；
5. **毫秒级原子打断 (Atomic Barge-In < 5ms)**：
   - `TriggerBargeIn()` 直接置位 `is_speaking_.store(false, std::memory_order_release)`；
   - 瞬间排空底层音频 PCM 输出队列，并在下一次步进前直接跳过待播分句。

##### 5. 两阶段口语确认本地隐私记忆底座 (MemoryVault Two-Phase Confirmation)

针对车载与个人智能体的隐私合规硬要求，端侧设计了口语二阶段确认机制：

```mermaid
sequenceDiagram
    autonumber
    actor User as 用户
    participant Dispatcher as FastDispatcher
    participant Vault as MemoryVault
    participant TTS as 端侧统一 TTS

    User->>Dispatcher: "帮我记一下我喝美式咖啡不加糖"
    Dispatcher->>Vault: stageMemory("喝美式咖啡不加糖", "preference")
    Note over Vault: 暂存至 pendingMemory 变量, 严禁直接写入磁盘
    Vault-->>TTS: 生成复述澄清话术
    TTS-->>User: "收到，需要我记住您喝美式咖啡不加糖吗？"
    
    alt 用户口头确认 ("是的" / "记住吧" / "确认")
        User->>Dispatcher: "是的确认"
        Dispatcher->>Vault: confirmPending()
        Vault->>Vault: 物理落盘 local_memory.json (绑定当前 deviceId)
        Vault-->>TTS: "已经为您记好了！"
        TTS-->>User: 播报确认结果
    else 用户取消或下达其他指令 ("不用了" / "算了")
        User->>Dispatcher: "不用记了"
        Dispatcher->>Vault: discardPending()
        Vault->>Vault: 清空 pendingMemory, 磁盘零修改
        Vault-->>TTS: "好的，这次就不记录了。"
        TTS-->>User: 播报取消
    end
```

1. **设备硬件强绑定与物理隔离**：
   - 存储文件固定位于 Android 应用私有沙箱目录 `context.filesDir/local_memory.json`；
   - 每一条记忆均打上全局唯一的 `deviceId`（如 `pixel10_a1b2c3d4`），Pixel 设备与桌面端数据物理绝缘，严禁在未获用户显式授权时进行任何跨端云端自动同步；
2. **物理硬删除保证**：
   - 用户下达“清除记忆”或“忘掉我的偏好”时，底层执行物理重写覆盖，检索索引立即失效。

##### 6. 前台双属性提权保活与系统温控弹性降级 (Foreground Service & ADPF Thermal Guard)

1. **前台服务权限清单与双属性绑定**：
   ```xml
   <service
       android:name="com.avatar.android.service.VoiceSessionService"
       android:exported="false"
       android:foregroundServiceType="microphone|mediaPlayback" />
   ```
   - 按照 Android 14+ 严格规范，声明 `FOREGROUND_SERVICE_TYPE_MICROPHONE` 与 `FOREGROUND_SERVICE_TYPE_MEDIA_PLAYBACK` 双通道；
   - 配合系统常驻静音通知栏（`IMPORTANCE_LOW`），杜绝系统由于内存抖动下发 `SIGKILL`；
2. **Android 动态性能框架 (ADPF) 温控自适应流转**：
   - 注册 `PowerManager.OnThermalStatusChangedListener` 监听设备 SoC 热状态；
   - **阶梯退化矩阵**：

```
  [THERMAL_STATUS_NONE / LIGHT] 正常待机与全双工运行 (本地 SLM 开启, 采样率 24kHz)
                 │
                 ▼ (机身温度攀升 / 电量 < 15%)
  [THERMAL_STATUS_MODERATE] 挂起本地 MNN-LLM 推理线程，释放 GPU/NPU 算力
                 │           (自动无缝降级至端侧规则短路 + 云端 SSE 极速文本流)
                 ▼
  [THERMAL_STATUS_SEVERE]   进入低功耗极简模式，仅保留轻量级 VAD 待命
```

#### 3.2.5 端侧关键性能与资源红线指标 (Edge Benchmarks & Redline SLA)

以下指标基于 **Google Pixel 10 参考样机 (Android 16, Google Tensor SoC, 12GB LPDDR5X)** 实机测试：

| 指标分类 | 核心指标项 (Metric) | 车规/工业设计红线 (SLA) | 实测性能表现 (Pixel 10) | 达成手段与兜底策略 |
| :--- | :--- | :--- | :--- | :--- |
| **时延指标** | **端侧意图短路分流判定** | $\le 1\text{ ms}$ | **$0.12\text{ ms} \sim 0.35\text{ ms}$** | C++17 `IntentArbiter` 正则哈希前置短路 |
| **时延指标** | **本地快环回复首音 (TTFA)** | $\le 150\text{ ms}$ | **$88\text{ ms} \sim 118\text{ ms}$** | 端侧直接构造模板响应 + 本地 TTS 极速首包 |
| **时延指标** | **云端慢环回复首音 (TTFA)** | $\text{P50} \le 800\text{ ms}$ | **$380\text{ ms} \sim 620\text{ ms}$** | `SentenceChunker` 首句 3~6 字符微切词启播 |
| **时延指标** | **本地开嗓打断时延 (Barge-In)** | $\le 80\text{ ms}$ | **$< 5\text{ ms}$ (C++) / $22\text{ ms}$ (AudioTrack)** | 原子标记置位 + `LockFreeRingBuffer` 瞬间清空 |
| **时延指标** | **云端生成取消信令下发** | $\le 50\text{ ms}$ | **$18\text{ ms} \sim 35\text{ ms}$** | OkHttpClient 高优先级异步 `POST /interrupt` |
| **资源占用**| **常驻倾听内存 (Resident RSS)** | $\le 200\text{ MB}$ (无SLM)<br/>$\le 800\text{ MB}$ (含SLM) | **$112\text{ MB}$** (无本地模型)<br/>**$580\text{ MB}$** (加载 Qwen2.5-0.5B-Q4) | 静态模型映射、严格控制滑动窗口 Token 数 |
| **资源占用**| **全双工倾听态 CPU 占用** | $\le 15\%$ (整机单核) | **$4.2\% \sim 6.8\%$** | `CpuAffinity` 绑定至能效小核，无锁队列零阻塞 |
| **资源占用**| **连续语音交互整机功耗** | $\le 1.8\text{ W}$ | **$0.85\text{ W} \sim 1.35\text{ W}$** | 规避端侧全尺寸大模型连续重型推理，按需激活 |
| **鲁棒性** | **弱网/断网离线可用度** | $100\%$ 本地可用 | **$100\%$** | 本地记忆、桌宠动作、人设切换完全不依赖云端 |
| **安全合规**| **未授权文本泄露率** | **$0\%$ (绝对零泄露)** | **$0\%$** | `isAudioMuted = true` 物理门禁与网络拦截门封锁 |

---

### 3.3 车规级 / 端侧 C++17 原生高可靠 Harness 运行时 (`core/`)

针对车机算力受限（高通 8155/8295）、内存硬约束与车规安全要求，底座采用现代 ISO C++17 纯原生构建，杜绝 GC 停顿与内存泄漏：

```
core (C++17 High-Reliability Native Harness)
├── Orchestration Pipeline (AudioAgentPipeline.cpp / .hpp)
│   ├── 全双工交互编排流水线 (IDLE <-> LISTENING <-> THINKING <-> SPEAKING)
│   ├── CpuAffinity: 线程 CPU 亲和性绑定 (Perception 绑能耗小核，Cognition/TTS 绑高性能大核)
│   ├── LockFreeRingBuffer: 单生产者单消费者 (SPSC) 无锁环形缓冲，音频流零锁阻塞
│   └── Barge-in 打断: 原子标记瞬间截断播放队列与 KV 状态回滚 (< 5ms)
│
├── Intent & Action Engine (IntentArbiter.cpp / .hpp · 高内聚·低耦合统一分流)
│   ├── 纯动作元语分流 (ActionCommand): 姿态 (SIT/STAND/JUMP/REST)、位移 (MOVE_LEFT/RIGHT/STOP)、表达 (GREET/CELEBRATE/CONFUSED/PONDER/VOCALIZE/CONSUME)
│   ├── 硬件与系统工具 (ToolCall): 音乐播控 (暂停/继续/切歌/点歌)、闹钟设置、天气查询、电话拨号
│   ├── 伴侣记忆与人设 (Memory & Persona): 记忆增删改前缀拦截、人设流转意图分流
│   ├── 冲突前置阻断: 严格过滤 "为什么"、"如何" 等开放式问答，零延迟穿透放行至 LLM 认知环
│   ├── 零角色业务解耦: 核心库无任何角色名称、皮肤资产包、XP 数值概念，仅输出标准 ActionCommand
│   └── 跨语言统一 C-ABI: 导出 audio_agent_dispatch_intent，macOS (CGO) 与 Android (JNI) 共享单一事实源
├── Safety Watchdog & Loop Breaker (WatchdogAndRepetition.cpp / .hpp)
│   ├── TTFT Watchdog: 3 秒首 Token 超时看门狗，超时强制触发降级口语安抚
│   └── N-gram Repetition Breaker: 12 字节滑动窗口检测，瞬时打断大模型死循环吐字
│
├── Three-Tier Memory Subsystem (ThreeTierMemory.cpp / .hpp)
│   ├── L1 Ring Working Memory: 固定系统提示词 + 最近 4 轮工作记忆滑动窗口
│   ├── L2 Background Summarizer: 6 轮淘汰 + 10 秒空闲异步语义浓缩
│   └── L3 Long-term Facts Store: 静态持久化事实库检索与 Prompt 动态注入
│
└── Inference & Perception Engines
    ├── MnnLlmEngine: 阿里 MNN 端侧轻量级大模型推理接入
    └── SherpaOnnxPerceptionEngine: 新一代 Kaldi/Sherpa-ONNX 流式本地离线感知
```
---

## 4. 云端实时网关与基础设施架构 (Cloud Architecture)

在**「全链路传文本 + 端侧统一 TTS」**架构下，云端聚焦于**认知推理与极速 Token 流分发**，由轻量化 Go 实时网关承载：

```
Cloud Infrastructure (:8088)
└── Go Realtime Gateway (:8088)
    ├── Routes (/health, /api/v1/auth/token, /api/v1/chat, /api/v1/session/interrupt, /api/v1/session/close)
    ├── TokenService (server/auth.go: 验证 cloud_consented，签发短效会话凭证)
    ├── CloudServer (server/server.go: 维护 ActiveSession 状态机、SSE 流式 Token 代理、并发打断 CancelFunc 强杀)
    └── Zero-Retention Telemetry (仅记录 SessionID、耗时、平台、错误码；零音频/零转写持久化)
```

---

## 5. 关键交互流程与时序图 (Key Sequence Flows)

### 5.1 端侧极速快环时序图 (Local Fast Loop ≤ 150ms)

当用户发起本地记忆管理（如偏好记录）或人格流转指令时，系统在端侧直接完成全流程，网络媒体门禁物理锁闭，数据绝对不出端，并由**端侧统一 TTS** 输出播报。

```mermaid
sequenceDiagram
    autonumber
    actor User as 用户
    participant Audio as 音频感知 (AEC/VAD)
    participant Dispatcher as FastDispatcher (<1ms)
    participant LocalEngine as 本地引擎 (Memory / Persona)
    participant UnifiedTTS as 端侧统一 TTS (Sherpa-ONNX / MacSay)
    participant CloudBridge as 云端隧道门禁

    User->>Audio: 口语输入 ("记一下我喝美式咖啡" / "切换到伴侣模式")
    Audio->>Dispatcher: 识别文本流 (Final Transcript)
    Note over Dispatcher: 确定性正则/槽位分流判定 (< 1ms)
    
    alt 命中记忆意图 (RouteLocalMemory)
        Dispatcher->>LocalEngine: MemoryVault.StageProfile() (两阶段暂存)
        LocalEngine-->>UnifiedTTS: 请求二次确认 ("确定要记住这条偏好吗？")
        UnifiedTTS-->>User: 端侧统一音色播报 (总耗时 ≤ 150ms)
    else 命中人格切换意图 (RoutePersonaSwitch)
        Dispatcher->>LocalEngine: PersonaManager.SwitchPersona("companion")
        LocalEngine-->>UnifiedTTS: 触发即时确认播报 ("已切换至知心伴侣模式")
        UnifiedTTS-->>User: 播放角色应答音效与语音
    end

    Note over CloudBridge: 媒体门禁保持闭锁 (isAudioMuted=true)，零网络通信
```

---

### 5.2 云端深度对话流与首字切句时序图 (Cloud Deep Loop)

当用户提出开放式问题且已完成云端显式授权时，**全链路仅传输文本**：端侧将文本发送给网关，云端采用 SSE 极速下发 LLM Token 流，端侧采用 `SentenceSplitter` 实时断句并送入**端侧同一个 TTS 引擎**合成发声，达成 TTFA P50 ≤ 800ms 且端云音色 100% 一致。

```mermaid
sequenceDiagram
    autonumber
    actor User as 用户
    participant Client as 客户端核心 (Go / Android)
    participant Splitter as 端侧微断句器 (SentenceSplitter)
    participant UnifiedTTS as 端侧统一 TTS (Sherpa-ONNX / MacSay)
    participant Gateway as 云端网关 (:8088)
    participant LLM as 云端实时大模型 (LLM)

    Client->>Gateway: POST /api/v1/auth/token (带 cloud_consented: true)
    Gateway-->>Client: 返回 SessionID 与 Token
    
    User->>Client: 开放式倾诉 / 复杂对话
    Client->>Gateway: POST /api/v1/chat (Accept: text/event-stream)
    Gateway->>LLM: 组装 Prompt 发起流式推理
    
    loop 极速 SSE Token 流下发
        LLM-->>Gateway: 吐出增量 Token
        Gateway-->>Client: SSE data: {"chunk": "..."}
        Client->>Splitter: Push(token) 实时捕捉首个标点 (4~6 字)
        opt 满足首句或后续句切分
            Splitter->>UnifiedTTS: 送入切句纯文本
            UnifiedTTS-->>User: 端侧统一 TTS 立即开始播报 (TTFA P50 ≤ 800ms)
        end
    end
    
    Note over Client,UnifiedTTS: 快环 A 与慢环 B 100% 共享端侧 TTS 实例，音色完全一致
```

---

### 5.3 端云协同毫秒级打断时序图 (Barge-In ≤ 80ms)

在智能体播报过程中，一旦用户开嗓插话，端侧在 80ms 内强制掐断本地发音并清空队列，同时向云端同步发送打断信令，强杀云端大模型流式生成。

```mermaid
sequenceDiagram
    autonumber
    actor User as 用户 (插话打断)
    participant Perception as 本地音频驱动 / VAD
    participant UnifiedTTS as 端侧统一 TTS (播放器与队列)
    participant ClientCoord as 客户端协调器 (Coordinator)
    participant CloudGW as 云端网关 (/session/interrupt)
    participant CloudLLM as 云端对话大模型

    Note over UnifiedTTS: 正在播报中 (StateSpeaking)
    User->>Perception: 说话开嗓 (能量突增，触发 VAD 插话)
    
    Perception->>ClientCoord: 触发本地打断信号 (Barge-in Event)
    
    par 本地强行截断 (耗时 ≤ 80ms)
        ClientCoord->>UnifiedTTS: 强制停止发音 (Kill TTS 进程 / AudioTrack.pause) 并清空待播切句
        ClientCoord->>ClientCoord: 断开当前 SSE 接收流，状态切回 StateListening
    and 云端信令同步
        ClientCoord->>CloudGW: POST /api/v1/session/interrupt (带 SessionID & TurnID)
        CloudGW->>CloudLLM: 立即触发 CancelFunc() 掐断大模型推理与下行流
    end
    
    Note over User,UnifiedTTS: 扬声器瞬间静音，智能体无缝切换至倾听状态
```

---

## 6. 核心状态机生命周期 (State Machines)

系统在不同平台与模块间定义了严密的状态迁移规则，杜绝非法调用与并发竞争。

### 6.1 桌面端会话协调状态机 (`internal/orchestrator.State`)

```mermaid
stateDiagram-v2
    [*] --> idle: 启动就绪
    idle --> listening: 检测到语音输入 / VAD 活跃
    listening --> thinking: 语音结束断句 (Final Transcript)
    listening --> idle: VAD 超时无有效语音输入
    thinking --> speaking: 首切句文本由端侧统一 TTS 合成就绪
    speaking --> listening: 用户开嗓触发本地打断 (Barge-in ≤ 80ms)
    speaking --> idle: 播报完整结束
```

### 6.2 Android 客户端严密状态机 (11 状态模型)

```mermaid
stateDiagram-v2
    [*] --> STOPPED
    STOPPED --> PREPARING: 启动会话服务
    PREPARING --> LISTENING: 音频驱动与焦点就绪
    LISTENING --> ROUTING: VAD 断句获得用户输入
    
    state ROUTING {
        [*] --> FastEvaluating
        FastEvaluating --> LocalBranch: 命中记忆/人格
        FastEvaluating --> CloudBranch: 开放对话且已授权
        FastEvaluating --> LocalOnlyBranch: 未授权云端
        FastEvaluating --> OfflineBranch: 网络断开
    }
    
    ROUTING --> LOCAL_PROCESSING: LocalBranch
    ROUTING --> LOCAL_ONLY: LocalOnlyBranch (播报本地指引)
    ROUTING --> OFFLINE: OfflineBranch (播报离线提示)
    ROUTING --> CLOUD_CONNECTING: CloudBranch
    
    LOCAL_PROCESSING --> SPEAKING: 端侧统一 TTS 播报回执
    LOCAL_ONLY --> SPEAKING
    OFFLINE --> SPEAKING
    
    CLOUD_CONNECTING --> CLOUD_TURN: 建立 SSE 对话通道
    CLOUD_TURN --> SPEAKING: 首切句文本到达，端侧统一 TTS 启播
    
    SPEAKING --> LISTENING: 正常播报完成
    SPEAKING --> LISTENING: 用户开嗓打断 (Barge-in)
    
    LISTENING --> PAUSED: 音频焦点被电话/第三方抢占
    SPEAKING --> PAUSED: 拔出耳机 (Becoming Noisy)
    PAUSED --> LISTENING: 恢复音频焦点
    
    LISTENING --> STOPPED: 用户点击结束会话
    SPEAKING --> STOPPED: 显式关闭
```

### 6.3 云端网关会话生命周期 (`server.SessionState`)

```mermaid
stateDiagram-v2
    [*] --> NEW: 接收 Token 请求
    NEW --> READY: Token 签发成功，等待客户端接入
    READY --> PROCESSING: 接收到 /api/v1/chat 对话请求
    PROCESSING --> STREAMING: LLM Token 流通过 SSE 极速下发中
    STREAMING --> READY: 回合流式播报完成
    STREAMING --> READY: 接收到 POST /session/interrupt 打断 (CancelFunc 强杀)
    READY --> CLOSED: 接收到 POST /session/close 或超时
    CLOSED --> [*]
```

---

## 7. 安全边界、存储拓扑与合规设计 (Security & Storage Topology)

### 7.1 存储拓扑分布

| 平台 | 存储组件 | 文件路径 / 格式 | 内容与边界 |
| :--- | :--- | :--- | :--- |
| **macOS** | **Memory Vault** | `~/.avatar/memory.json` (JSON) | 用户事实画像（Identity, Preference, Habit）及时间衰减情景日志，纯本地保存 |
| **macOS** | **Persona Storage** | `~/.avatar/personas.json` (JSON) | 自定义人设卡槽参数、语速及音色覆盖配置 |
| **Android** | **Memory Vault** | `context.filesDir/memory_vault.json` | 隔离存储于 Android 内部私有目录，支持双阶段口语确认 |
| **Android** | **Diagnostics Log** | `context.filesDir/diagnostics.log` | 仅记录时延、状态跳转与错误码，杜绝用户敏感内容 |
| **Cloud** | **Ephemeral Gateway** | 纯内存映射 (`sync.RWMutex`) | **零磁盘持久化**。会话随用随毁，严禁留存用户原始音频与完整对话文本 |

### 7.2 核心安全防御边界

1. **媒体门禁（Audio Track Gating）**：
   - 客户端音频采集层与云端推流层之间设置物理门禁；
   - 默认状态 `isAudioMuted = true`。只有在分流器判定为 `CLOUD_CHAT`、会话处于 `CLOUD_TURN` 且网络在线时，音轨才临时开锁推流。
2. **防断网重放机制（Anti-Replay Guard）**：
   - 断网或弱网阻断后，系统立即将当前会话转入 `OFFLINE` 状态，未竟请求直接丢弃，严禁建立本地离线重试队列，避免网络恢复后突然重放旧音频引发惊吓或隐私外泄。

---

## 8. 代码模块与目录物理映射表 (Codebase Mapping)

| 架构层级 | 核心模块 | 对应源码路径 | 核心职责与关键符号 |
| :--- | :--- | :--- | :--- |
| **桌面端表现层** | 前端界面 | `frontend/src/` | `index.html`, `main.js`, `sprite-orb.js`, `pet-renderer.js` |
| **桌面端应用胶水** | Wails 绑定 | `app.go`, `main.go` | `App.startup()`, `App.Chat()`, 事件广播 `runtime.EventsEmit` |
| **桌面端感知层** | Swift 原生 ASR | `cmd/avatar-asr/main.swift`, `internal/asr/` | `NativeMacEngine`, `SFSpeechRecognizer`, `AVAudioEngine` |
| **分流路由引擎** | 极速分流器 | `internal/dispatcher/dispatcher.go` | `FastDispatcher.Evaluate()`, `RouteTarget` |
| **记忆与人格** | 记忆/人设/羁绊 | `internal/memory/`, `internal/persona/` | `Vault`, `PersonaManager`, `BondManager`, `FastPathHandler` |
| **桌面编排核心** | 协调状态机 | `internal/orchestrator/`, `internal/engine/` | `Coordinator`, `Pipeline`, `Manager`, `TaskRunner` |
| **微切词断句** | 流式断句器 | `internal/splitter/splitter.go` | `SentenceSplitter.Push()`, 4 字符首句快速切割 |
| **端侧统一合成** | 统一离线 TTS | `internal/tts/tts.go`, `android/app/libs/sherpa-onnx-2.0.1.aar` | `Synthesizer`, `VoiceConfigurable`, 快环 A 与慢环 B 100% 共享发声底座 |
| **移动端应用** | Android 整体 | `android/app/src/main/java/com/avatar/android/` | 原生 Pixel 10 实现，Compose UI + Foreground Service |
| **移动端状态机** | 11 状态机 | `android/.../core/state/SessionStateMachine.kt` | `SessionState`, 严格状态校验与转移监听 |
| **移动端隐私** | 音频隐私防护 | `android/.../core/audio/` | `AudioPrivacyGuard`, `AudioFocusHelper`, `AudioPlaybackController` |
| **云端实时网关** | 实时流式文本服务 | `server/server.go`, `server/auth.go` | `CloudServer`, `TokenService`, `/api/v1/chat` (SSE), `/api/v1/session/interrupt` |
| **集成验收套件** | 端到端打断测试 | `cmd/e2e-test/main.go`, `server/server_test.go` | 验证双环时延、全链路纯文本传输、端侧统一 TTS 音色一致性、Barge-in 打断与合规护栏 |

---

## 9. 云端服务接口规范与信令协议 (Cloud Gateway API & Signaling Specifications)

### 9.1 基础设施与端口拓扑

云端实时基础设施采用极简轻量网关架构：
- **Go 云端实时网关 (Avatar Cloud Gateway :8088)**：负责设备接入鉴权、动态会话 Token 签发、上游大模型 SSE Token 极速代理（`/api/v1/chat`）、端云打断信令协同（CancelFunc 强杀生成）与 Zero-Retention 遥测审计。

```
                         ┌───────────────────────────────────────────────┐
                         │           客户端 (Client Application)         │
                         │   [端侧 ASR] + [SentenceSplitter] + [统一 TTS] │
                         └───────────────────────┬───────────────────────┘
                                                 │
                               HTTPS REST / SSE  │ :8088 (纯文本 Token 流与信令)
                                                 ▼
                                 ┌───────────────────────────────┐
                                 │  Go Realtime Gateway (:8088)  │
                                 │  • GET  /health               │
                                 │  • POST /api/v1/auth/token    │
                                 │  • POST /api/v1/chat (SSE)    │
                                 │  • POST /api/v1/session/interrupt
                                 │  • POST /api/v1/session/close │
                                 └───────────────┬───────────────┘
                                                 │
                                                 ▼
                                 ┌───────────────────────────────┐
                                 │ Upstream LLM Inference Server │
                                 │ (vLLM / Ollama / OpenAI API)  │
                                 └───────────────────────────────┘
```

#### 环境变量配置规范

| 环境变量 | 默认值 | 作用范围 | 说明 |
| :--- | :--- | :--- | :--- |
| `PORT` | `8088` | 云端网关 | 网关监听的 HTTP REST & SSE 服务端口 |
| `LLM_BASE_URL` | `http://127.0.0.1:1234/v1` | 云端网关 | 上游 OpenAI 兼容大模型推理服务端点 |
| `LLM_API_KEY` | `""` | 云端网关 | 上游大模型服务 API 密钥（由网关安全托管，严禁下发客户端） |
| `LLM_MODEL` | `default` | 云端网关 | 默认调用的云端大模型名称 |

---

### 9.2 核心 REST API 详细定义

#### 1. 服务健康检查 (`GET /health`)
- **Path**: `/health`
- **Method**: `GET`
- **Response**: `200 OK`
  ```json
  {
    "status": "ok",
    "service": "avatar-cloud-realtime"
  }
  ```

#### 2. 会话鉴权与 Token 签发 (`POST /api/v1/auth/token`)
- **Path**: `/api/v1/auth/token`
- **Method**: `POST`
- **Request Headers**: `Content-Type: application/json`
- **Request Body**:
  ```json
  {
    "user_id": "usr_001",
    "device_id": "dev_mac_01",
    "client_type": "mac",
    "cloud_consent": true
  }
  ```
- **参数说明**：
  - `user_id` (string, required): 匿名化用户唯一标识符；
  - `device_id` (string, required): 客户端设备唯一硬件指纹；
  - `client_type` (string, required): 客户端类型，取值 `"mac"` 或 `"pixel"`；
  - `cloud_consent` (bool, required): **隐私显式授权开关**。
- **安全与合规行为 (Consent Guard)**：
  - 若 `cloud_consent == false`，网关**立即阻断请求**，返回 `403 Forbidden`：
    ```
    ERR_CLOUD_NOT_CONSENTED: user has not consented to cloud processing
    ```
    同时网关记录一条脱敏审计事件 `cloud_session_rejected`，杜绝未授权文本上云。
- **Success Response**: `200 OK`
  ```json
  {
    "session_id": "room_usr_001_1730000000",
    "room_name": "room_usr_001_1730000000",
    "token": "eyJhbGciOiJIUzI1NiIsInR5cCI6IkpXVCJ9...",
    "expires_in_seconds": 300
  }
  ```
  Token 有效期默认强制设定为 **5 分钟 (300s)** 短时凭证，降低泄露风险。

#### 3. 极速流式文本对话 (`POST /api/v1/chat`)
- **Path**: `/api/v1/chat`
- **Method**: `POST`
- **Request Headers**:
  - `Content-Type: application/json`
  - `Accept: text/event-stream`（启用 SSE 极速 Token 流推送）
- **Request Body**:
  ```json
  {
    "session_id": "room_usr_001_1730000000",
    "turn_id": "turn_1024",
    "user_id": "usr_001",
    "device_id": "dev_mac_01",
    "message": "为什么海水是蓝色的？",
    "persona": "companion",
    "stream": true
  }
  ```
- **SSE 流式响应格式 (`text/event-stream`)**：
  ```text
  data: {"turn_id":"turn_1024","chunk":"海水呈现蓝色，"}

  data: {"turn_id":"turn_1024","chunk":"是因为光散射。"}

  data: {"turn_id":"turn_1024","done":true,"latency_ms":380}
  ```
  客户端收到 Token 后实时经由端侧 `SentenceSplitter` 切句，并在本地统一 TTS 中播放。

#### 4. 端侧协同打断通知 (`POST /api/v1/session/interrupt`)
- **Path**: `/api/v1/session/interrupt`
- **Method**: `POST`
- **Request Body**:
  ```json
  {
    "session_id": "room_usr_001_1730000000",
    "turn_id": "turn_1024",
    "reason": "user_barge_in"
  }
  ```
- **服务端处理机制**：
  1. 根据 `session_id` 检索内存活跃会话 `ActiveSession`；
  2. 立即重置 `ActiveTurn = ""` 并将状态机切回 `SessionStateReady`；
  3. 立即触发生成 Context 的 `CancelFunc()`，强杀正在进行的 LLM 推理并截断 SSE 推送；
  4. 记录脱敏事件 `cloud_turn_cancelled`。
- **Success Response**: `200 OK`
  ```json
  {
    "status": "cancelled",
    "discarded": true
  }
  ```

#### 5. 会话显式关闭与资源清理 (`POST /api/v1/session/close`)
- **Path**: `/api/v1/session/close`
- **Method**: `POST`
- **Request Body**:
  ```json
  {
    "session_id": "room_usr_001_1730000000"
  }
  ```
- **服务端处理机制**：
  - 将会话状态标记为 `SessionStateClosed`；
  - 立即从内存 map 中剔除该会话对象（Ephemeral Purge），释放所有上下文关联资源；
  - 记录脱敏事件 `cloud_session_closed`。
- **Success Response**: `200 OK`
  ```json
  {
    "status": "closed"
  }
  ```

---

### 9.3 Zero-Retention 遥测审计事件模型

为了满足严格的隐私安全要求，云端网关仅允许记录结构化运维事件，**严禁在服务端持久化任何用户原始语音切片、PCM 帧或转写文本**：

```go
type ServerEvent struct {
    EventName  string `json:"event_name"`            // 例如: cloud_session_started, cloud_turn_cancelled
    SessionID  string `json:"session_id"`            // 会话 Room 标识
    TurnID     string `json:"turn_id,omitempty"`     // 轮次标识
    Platform   string `json:"platform"`              // "mac" | "pixel"
    DurationMS int64  `json:"duration_ms,omitempty"` // 纯耗时度量 (ms)
    ErrorCode  string `json:"error_code,omitempty"`  // 错误分类码 (如 ERR_CLOUD_NOT_CONSENTED)
    Timestamp  string `json:"timestamp"`             // RFC3339 时间戳
}
```

---

## 10. 核心技术机制与端云协同原语 (Core Mechanisms)

### 10.1 全双工毫秒级打断协同机制 (Barge-In Pipeline)

传统的语音交互系统往往采用半双工或单端打断，容易造成发音未停、云端继续算力浪费以及用户体验割裂。Avatar 实现端云闭环毫秒级打断机制：

1. **声学信号快速捕获（端侧）**：
   - 本地基于硬件级回声消除（AEC）过滤自身扬声器音频；
   - 伴生 ASR / 能量 VAD 在检测到用户说话开嗓瞬间，触发本地声学事件；
2. **端侧物理硬截断（耗时 ≤ 80ms）**：
   - 桌面端直接调用系统 kill 掐断 macOS `say` 播放子进程；
   - Android 端通过 `AudioTrack.pause()` 与音频焦点重置清空播放缓冲；
   - 界面胶囊即刻切回 `倾听 (Listening)` 状态；
3. **云端信令异步拦截**：
   - 端侧异步非阻塞调用 `POST /api/v1/session/interrupt`；
   - 云端实时取消正在执行的 LLM 生成 Context 与 TTS 发音下行流；
   - 即使用户在打断前网络有滞后下发的音频包，客户端 JitterBuffer 亦根据失效的 `TurnID` 自动丢弃，彻底杜绝回声或串音。

### 10.2 流式微切词断句算法 (SentenceSplitter)

在全双工语音交互中，首字发音时延（TTFA）决定了伴侣的反应灵敏度。
`SentenceSplitter`（`internal/splitter/splitter.go`）设计如下：
- **微切分阈值**：针对流式吐出的 Tokens，设定首句 4~6 字标点敏感规则（`，`、`。`、`！`、`？`、`\n`）；
- **动态长度自适应**：
  - 第一句识别到满足 4 字符以上的断句标点，立即切割首包进入 TTS 渲染与推流，达成 **TTFA P50 ≤ 800ms**；
  - 后续长句动态合并至 15~25 字符平滑输出，兼顾语法自然度与音调起伏连贯性。

### 10.3 端侧小模型优先 (SLM-First) 与双环调度

- **本地伴生守护 (Sidecar SLM)**：
  - 客户端启动时通过 `SidecarManager` 嗅探本地推理引擎（如 `llama-server` GGUF 或本地 Ollama）；
  - 若本地推理可用且意图适合端侧处理，优先走本地伴生模型完成推理，断网状态仍具备完备思考能力；
- **智能平滑降级**：
  - 遇到开放式长文本分析、代码生成或复杂逻辑时，分流器根据在线状态与隐私授权，平滑升级至云端深度慢环；
  - 云端不可用或断网时，无缝回退至本地快速语音反馈，不出现任何应用崩溃或长时间假死。

### 10.4 极简透明悬浮胶囊与原生桌面集成

- **动态岛药丸胶囊 (Dynamic Island Pill)**：
  - 基于 Wails v2 构建的完全透明窗口（`transparent: true, frameless: true, always_on_top: true`）；
  - 支持全屏幕任意位置无感拖拽与位置记忆；
- **四态声波呼吸渲染**：
  - `待命 (Idle) 🎙️`：低频呼吸脉冲，静默省电；
  - `倾听 (Listening) 👂`：麦克风 RMS 音量实时驱动声波振幅扩散；
  - `思考 (Thinking) 💭`：内部双环光点交替旋转，反馈计算中；
  - `说话 (Speaking) 🔊`：根据下发音频能量波形动态共振跳动。


---

## 11. 未来演进与架构优化路线 (Future Roadmap & Optimization)

### 11.1 原生端侧轻量神经推理集成 (llama.cpp / MNN Runtime)

* **当前落地状态 (Current Simulation)**：
  * 现阶段采用 **LM Studio 双模型并发加载模拟方案**（或 LM Studio + Ollama 双端口）：
    * **端侧小模型 (SLM)**：`qwen2.5-0.5b-instruct` 或 `1.5b`，监听同端口或本地端口，负责短句闲聊、情绪安抚、日常寒暄（TTFT < 100ms）；
    * **云端大模型 (LLM)**：`qwen2.5-7b-instruct` / `14b` / `DeepSeek` 等，负责深度推理、代码与长文本生成；
    * 通过 `FastDispatcher` 与 `IntentArbiter` 进行意图复杂度自动分流。

* **后续深度优化方案 (Future Native Integration)**：
  1. **原生嵌入式推理引擎替换**：
     * 在 macOS 桌面端直接静态链接 `llama.cpp` (Metal 加速)；
     * 在 Android / 车机端直接链接阿里 `MNN` (`libllm.so` / Vulkan / QNN 专用加速后端)，彻底摆脱对外部 LM Studio / Ollama 独立进程与 HTTP 端口的依赖。
  2. **量化端侧小模型常驻**：
     * 部署量化版 `Qwen2.5-0.5B-Q4_K_M` / `1.5B-Q4_K_M`，整机常驻内存控制在 350MB~800MB，断网物理离线可用。
  3. **系统级前缀缓存预热 (System Prefix KV Cache Warmup)**：
     * 在应用启动或空闲阶段，预先将固定的人格设定与安全 System Prompt 灌入端侧模型完成 Prefill 计算并冻结 KV Cache；
     * 后续多轮交互仅计算用户输入的增量 Token，将端侧首 Token 延迟降至 30~50ms；
     * 打断时执行轻量级 KV Rollback 截断，瞬时恢复待命。

---

## 12. macOS 本地与云端网关实测部署运行指南 (macOS & Cloud Gateway Runtime Guide)

### 12.1 运行时拓扑与进程协同表

| 节点 / 组件 | 运行方式 / 路径 | 监听 / 状态 | 关键职责与配置 |
| :--- | :--- | :--- | :--- |
| **云端实时网关 (Cloud Gateway)** | `./bin/avatar-server` (或 `make server-dev`) | `http://127.0.0.1:8088`<br/>`HTTP 200 OK` | • 零音视频流中转，仅推 HTTP SSE 文本 Token 流<br/>• 上游自动探测并接入本地 LM Studio (`http://127.0.0.1:1234/v1` / `qwen2.5-1.5b-instruct`) 或云端商业大模型<br/>• 毫秒级级联打断信令响应 (`/api/v1/session/interrupt`) |
| **桌面端应用 (macOS App)** | `build/bin/Avatar.app` (或 `make start-log`) | 前台 GUI 悬浮窗 / 桌宠 | • Wails v2 极简透明胶囊 / 桌面宠物交互界面<br/>• 自动向网关申请 Token (`POST /api/v1/auth/token`) 建立会话 Room<br/>• 基于 `FastDispatcher` 毫秒级意图分流 |
| **端侧原生 ASR (Speech)** | `bin/avatar-asr` | 连续倾听模式 (`hands_free`) | • Swift 原生 CoreAudio/AVFoundation 16kHz 实时采集<br/>• 离线端侧高灵敏度 VAD 与文字转写 |
| **端侧统一 TTS (Voice)** | `bin/sherpa-onnx-offline-tts-play` | 引擎就绪 (`vits-zh-aishell3`) | • 端侧统一发声，根除云端/本地音色与语速人格割裂<br/>• 首句微切 (4~6 字) 超低延时播报 |

### 12.2 意图分流与端云双环工作流

```mermaid
graph TD
    A[用户语音开嗓] --> B[macOS 原生 ASR 实时转写]
    B --> C{FastDispatcher 意图分流}
    C -->|本地记忆 / 备忘指令| D[端侧快环 Memory Vault]
    C -->|日常闲聊 / 极速问候| E[本地端侧小模型 Qwen2.5-1.5B]
    C -->|复杂认知 / 代码 / 深度分析| F[云端网关 :8088 SSE 流式]
    D --> G[端侧统一 TTS 离线发声]
    E --> G
    F --> G
    G -->|用户随时插话 Barge-in| H[≤80ms 物理掐断扬声器 + 下发云端取消信令]
```

### 12.3 实测性能指标与遥测数据

1. **云端网关 SSE 流式推理延迟**：首包 Token 时延 (TTFT) ~134ms；
2. **端侧快环本地备忘指令**：端侧拦截判定耗时 < 1ms，100% 端侧响应，零网络泄露；
3. **全双工打断 (Barge-in)**：本地 TTS 队列掐断清空时延 ~300µs (严格满足 ≤ 80ms 目标)，并同步向云端下发取消信号。

### 12.4 常用运行与排障命令

```bash
# 1. 编译并直接启动云端网关 (宿主机秒级裸跑，推荐)
make server-dev

# 2. 打包并启动 macOS 原生应用 (前台输出完整运行日志)
make start-log

# 3. 检测云端网关健康状态
curl -s http://127.0.0.1:8088/health

# 4. 一键端到端全链路自动化验收测试
make test-e2e
```

---

## 13. AI 模型评估、生产安全与防破产治理 (AI Evaluation & Governance Plane)

根据工业级 AI PM 生产标准（见 [《04 AI 模型与 Agent 能力评估与生产护栏规范》](ai-eval-and-guardrails-spec.md)），系统构建了独立的 AI 能力评测与安全治理平面：

```mermaid
flowchart TD
    subgraph Eval_Plane["AI 能力评测平面 (Offline & CI/CD)"]
        GoldenSet["私域黄金评测集 (evals/golden_dataset.json)<br/>• 主干高频 40%<br/>• 口语歧义 30%<br/>• 跨轮记忆 15%<br/>• 安全红线 15%"]
        JudgeEngine["LLM-as-a-Judge 自动化裁判<br/>(1~5 分量化规约 Rubric)"]
        Gate["发版门禁决策<br/>(均分≥4.5 & 红线100%通过)"]
        GoldenSet --> JudgeEngine --> Gate
    end

    subgraph Guardrail_Plane["生产安全与防破产治理平面 (Online Realtime)"]
        Req["客户端请求"] --> SafeInterlock["① 意图层零延迟安全熔断 (IntentArbiter ≤10μs)"]
        SafeInterlock --> QuotaLimit["② 单设备日配额限制器 (Daily Quota)"]
        QuotaLimit --> ShadowEngine["③ 影子模式双跑探针 (Shadow Mode Dual-Run)"]
        ShadowEngine --> TokenAudit["④ 全局 Token 消耗审计与熔断开关 (Kill Switch)"]
    end
```

1. **四梯队黄金评测集与自动化裁判**：在代码发版前通过 `make eval` 运行 100+ 条私域黄金基准，杜绝“修好一个 Case 弄坏三个场景”的 Alignment 回归退化；
2. **意图层零延迟安全熔断**：在 C++ `IntentArbiter` 前置拦截自残、自杀危机词汇，直出援助热线（400-161-9995），零大模型延迟；
3. **网关防破产护栏**：限制未授权/单设备每日请求配额与上下文最大滑动窗口，配合服务端全局 Token 账单熔断，杜绝 API 账单被刷爆风险；
4. **影子双跑探针**：新基座模型接入时支持后台异步 Shadow Call，零用户感知地完成真实流量性能与回答差异度量。
