# AI Audio Engine (ae) 架构规范与技术全景

`ae` (AI Audio Engine) 是 FastAvatar 跨平台全双工语音交互与认知记忆一体化 C++17 原生引擎。它将高可靠、低延迟的**端侧实时声学计算管道（Core Pipeline）**与具备长期持久化能力的**认知协同层（Cognitive Harness）**紧密整合，对外提供统一的纯 C API（[ae/include/ae.h](include/ae.h) / `libae`）以及极薄的跨平台（Android JNI、macOS/iOS Swift、Desktop CGo）接入支持。

---

## 1. 宏观系统架构图 (High-Level Architecture)

> 顶层聚焦于**组件职责边界**与**端云协同骨干**。外层 Harness 管理持久化与云端交互，内层 Core Pipeline 负责毫秒级纯内存实时声学与推理。

```mermaid
flowchart TB
    subgraph Callers["多端应用层 (Android / iOS / Desktop)"]
        direction LR
        Android["Android / AAOS"]
        Desktop["Desktop App"]
        Apple["iOS / macOS"]
    end

    subgraph AE["AI Audio Engine (ae) 引擎架构"]
        direction TB

        subgraph Core["端侧实时声学与计算管道 (Core Pipeline)"]
            direction TB
            VAD_ASR["声学感知<br/>(VAD + ASR)"]
            Brain["端侧大脑<br/>(SLM 推理)"]
            Synthesis["流式发声<br/>(Chunker + TTS)"]
            BargeIn["全双工打断<br/>(Barge-in)"]
        end

        subgraph Harness["认知协同与持久化服务 (Harness Services)"]
            direction TB
            Router["意图路由器<br/>(Router)"]
            Cloud["云端大模型代理<br/>(Cloud LLM)"]
            Memory["记忆与画像系统<br/>(Memory)"]
            Platform["系统抽象接口<br/>(Platform)"]
            Memory -.->|持久化落盘| Platform
            Cloud -.->|流式 HTTP| Platform
        end

        %% 数据流转与协同
        VAD_ASR -->|流式转写文本| Router

        Router -->|1. 端侧快环 <=150ms| Brain
        Router -->|2. 云端慢环请求| Cloud
        Router -->|3. 显式记忆指令| Memory

        Brain -->|端侧 Token 流| Synthesis
        Cloud -->|云端 Token 流| Synthesis
        Memory -.->|历史与事实上下文| Brain
        Memory -.->|多轮 Chat 上下文| Cloud

        %% 全双工打断控制流
        VAD_ASR -.->|播报中检测到用户开嗓| BargeIn
        BargeIn -.->|掐断放音与清空待播| Synthesis
        BargeIn -.->|回滚端侧 KV 缓存| Brain
        BargeIn -.->|中断云端连接| Cloud

        %% 轮次结束记忆沉淀
        Synthesis -->|对话完成| Memory
    end

    Callers -->|麦克风音频输入 16kHz| VAD_ASR
    Callers -->|文本查询与控制调度| Router
    Synthesis -->|扬声器音频输出 24kHz| Callers
```

### 1.1 核心功能模块说明

- **VAD (Voice Activity Detection · 语音活动检测)**：高灵敏实时能量与神经判决，检测用户开嗓起讲（触发打断）与说话停顿（800ms 自然端点切断）。
- **ASR (Automatic Speech Recognition · 流式语音识别)**：将麦克风采集的 16kHz PCM 音频流近实时转写为文字。
- **Router (意图分流路由器)**：多轮对话状态跟踪与意图仲裁，将请求分流至端侧快环、云端慢环或记忆管理。
- **SLM / Cloud LLM (大模型对话推理)**：
  - **端侧 SLM (极速快环 <=150ms)**：本地轻量小模型极速推理控制指令、人设问答与即时口语安抚，支持 Prefix KV Cache 缓存复用。
  - **云端 LLM (认知慢环 P50 <=800ms)**：携带多轮历史与记忆事实，调用云端大模型进行深度逻辑推理。
- **Chunker & TTS (流式微切句与语音合成)**：Chunker 对大模型输出的流式 Token 进行非对称微断句（首句 2 字极速发声），驱动 24kHz 神经 TTS 输出高保真语音。
- **Barge-in (全双工即时打断)**：全双工体验核心保镖。播报中途用户只要开嗓，<=80ms 内掐断扬声器、清空切句缓冲、精准回滚端侧 KV 缓存并中断云端连接。
- **Memory (多轮与长期记忆)**：统一管理活跃对话轮次（L1）、闲暇语义归纳（L2）与跨会话用户画像偏好持久化（L3 / MemoryStore）。
- **Platform (平台抽象接口)**：定义纯虚抽象接口（文件系统 / 网络通信 / 音频硬件），实现引擎核心与操作系统完全解耦。

---

## 2. 端云双环与全双工打断时序 (Dataflow & Barge-in)

```mermaid
sequenceDiagram
    autonumber
    actor User as 用户 (User)
    participant HW as 音频硬件 (16k Mic / 24k Speaker)
    participant Core as Core Real-time Pipeline
    participant Router as ConversationRouter
    participant HarnessServ as Harness (CloudBridge / Memory)

    User->>HW: 发声说话
    HW->>Core: 麦克风 PCM 实时输入 (16kHz)
    Core->>Core: VAD 判决开嗓 + ASR 实时流式转写
    Core->>Router: 识别文本送入路由分析

    alt 1. 端侧极速快环 (<=150ms: 状态 / 控制 / 设备指令)
        Router->>Core: 调度本地 MNN 端侧小模型推理 (Prefix KV Cache 复用)
        Core->>HW: 首句 6 字节 (约 2 汉字) 极速微切句合成送扬声器播报
    else 2. 云端认知慢环 (开放式问答 / 复杂多轮推理)
        Router->>HarnessServ: 提取 L1 对话轮次 + L3 记忆事实
        HarnessServ->>HarnessServ: CloudBridge 组装 Chat JSON 上下文并建立 SSE 流
        HarnessServ-->>Core: 逐 Token 流式回灌至 Core Pipeline
        Core->>HW: 边接收边切句送扬声器流式播报 (24kHz)
    else 3. 显式口语记忆指令 (如：记住我叫小明 / 忘掉咖啡)
        Router->>HarnessServ: ExplicitMemoryHandler 捕获并更新用户画像
        HarnessServ->>HarnessServ: MemoryStore 增量写盘落盘 (memory.json)
        HarnessServ-->>HW: 直接返回即时口语安抚反馈 (例如：好的，我已经记住了)
    end

    Note over User,HW: === 用户播报中途突然开嗓 (Barge-in 全双工打断 <=80ms) ===
    User->>HW: 突然开口打断说话 (例如：等等，换一首歌)
    HW->>Core: 麦克风拾取到用户开嗓信号
    Core->>HW: 1. 立即掐断扬声器 PCM 输出并清空底层硬件缓冲 (<=80ms)
    Core->>Core: 2. 清空流式切片缓冲队列，终止当前发音
    Core->>HarnessServ: 3. 中断云端 SSE 连接 / 触发端侧 MNN 回滚 KV 缓存
    Core->>Core: 4. 截断保留实际已播出的文字内容，记录至 L1 历史对话
    Core->>Core: 5. 状态机瞬间切回 LISTENING，无缝进入新一轮用户语音识别
```

---

## 3. 核心管道微观架构与深度剖析（宏观架构展开说明）

> 本章作为第 1 节“宏观系统架构图”中 **Core Real-time Pipeline** 与 **Harness** 的向下展开说明，将宏观概念（VAD/ASR、端侧 SLM、Chunker/TTS、Barge-in、Memory）逐一下钻，揭示内部微观 C++ 组件协作与底层工程机制。

```mermaid
flowchart LR
    subgraph Ingress["声学感知前端 (VAD + ASR)"]
        direction TB
        Mic["麦克风采样 16kHz"] --> Ring["LockFreeSPSCRingBuffer<br/>(无锁单产单消缓冲)"]
        Ring --> AudioIO["FullDuplexAudioIO<br/>(双工声学驱动)"]
        AudioIO --> Perception["SherpaOnnxPerceptionEngine<br/>(Silero VAD + Zipformer ASR)"]
    end

    subgraph Decision["端侧大脑 (SLM 推理与决策)"]
        direction TB
        Arbiter{"IntentArbiter<br/>(意图分流仲裁器)"}
        MnnLlm["MnnLlmEngine<br/>(MNN-LLM / Prefix KV 复用)"]
        Persona["CompanionPersona<br/>(伴侣人设 / 时间感知)"]
    end

    subgraph MemorySys["认知记忆系统 (Memory)"]
        direction TB
        ThreeTier["ThreeTierMemory<br/>(L1轮次 / L2归纳 / L3事实)"]
        Store["MemoryStore<br/>(原子安全持久化存储)"]
        Extractor["MemoryExtractor<br/>(后台异步画像抽取)"]
        ThreeTier <--> Store
        Extractor --> Store
    end

    subgraph Egress["流式发声 (Chunker + TTS)"]
        direction TB
        Chunker["StreamingSentenceChunker<br/>(6B/21B 非对称微切句)"]
        TTS["Unified Edge TTS<br/>(端侧神经语音合成 24kHz)"]
        Spk["扬声器硬件放音"]
        Chunker --> TTS --> Spk
    end

    subgraph Interrupt["全双工打断与调优 (Barge-in)"]
        direction TB
        Watchdog["WatchdogAndRepetition<br/>(TTFT 超时熔断 / N-gram 幻觉检测)"]
        Affinity["CpuAffinity<br/>(异构 CPU 大小核性能绑定)"]
    end

    Perception --> Arbiter
    Arbiter --> MnnLlm
    Arbiter -. 注入上下文 .-> ThreeTier
    MnnLlm --> Chunker

    %% 打断与控制
    Perception -. "开嗓打断信号 (<=80ms)" .-> AudioIO
    Perception -. "打断即时回滚 KV 缓存" .-> MnnLlm
    Perception -. "清空待播切片队列" .-> Chunker
```

### 3.1 声学感知前端 (VAD + ASR) 展开说明
- **无锁声学缓冲 ([LockFreeRingBuffer.hpp](include/LockFreeRingBuffer.hpp))**：采用单产单消（SPSC）无锁环形队列，彻底隔离音频采播硬件中断线程与业务处理线程，保证音频采集零内存分配、零锁竞争、零卡顿。
- **感知与识别引擎 ([SherpaOnnxPerceptionEngine.hpp](include/SherpaOnnxPerceptionEngine.hpp))**：集成神经/能量双模 VAD 与 Sherpa-ONNX 流式 Zipformer 模型，在 16kHz PCM 单声道输入下实现实时开嗓检测与 800ms 静音自然停顿截断，近实时输出转写文本。
- **全双工音频驱动 ([FullDuplexAudioIO.hpp](include/FullDuplexAudioIO.hpp))**：管理采播双工模式切换与数据对齐，支持硬件 AEC 参考信号回路对接。

### 3.2 端侧大脑 (SLM 推理与决策) 展开说明
- **动态链接与容错隔离 ([MnnLlmEngine.hpp](include/MnnLlmEngine.hpp))**：采用 `dlopen`/`dlsym` 运行时动态绑定阿里 MNN-LLM 官方库 `libllm.so`，实现无权重/弱算力设备上的零崩溃启动（Crash-on-Load 安全防线）。
- **Prefix KV Cache 预热复用**：冷启动时对固定的系统提示词（System Prompt）进行 Prefill 计算并冻结缓存，多轮推理仅需计算增量 Token（Incremental Prefill），将端侧首字生成时延（TTFT）从 ~140ms 降至 20~60ms。
- **意图仲裁与人设 ([IntentArbiter.hpp](include/IntentArbiter.hpp) & [CompanionPersona.hpp](include/CompanionPersona.hpp))**：毫秒级结构化意图仲裁（本地控制 / 记忆指令 / 云端问答），结合时间感知（早晚动态问候语）与人设上下文构建极速 Prompt。

### 3.3 流式微切句与发声合成 (Chunker + TTS) 展开说明
- **非对称微切句算法 ([StreamingSentenceChunker.hpp](include/StreamingSentenceChunker.hpp))**：
  - **首句阈值 `FIRST_CHUNK_MIN_BYTES = 6`**：接收到前 6 字节（约 2 个汉字，如“好的”、“收到”）即刻切出第一句送入 TTS，实现极致的口语首包响应（TTFT <=60ms）；
  - **后续阈值 `SUBSEQUENT_CHUNK_MIN_BYTES = 21`**：后续句子按 21 字节（约 7 个汉字）结合标点符号平滑合并切分，保证语音合成的自然语调与流式连贯性。
- **静默工具调用拦截**：在 Token 流中自动拦截并提取 `<|tool_call|>...<|/tool_call|>` 结构化 JSON 负载，通过回调向业务层分发，避免合成引擎播报出机械文本。
- **统一神经发声 (Unified Edge TTS)**：由端侧统一神经语音模型驱动 24kHz 高保真发音，消除端云音色割裂感。

### 3.4 全双工打断仲裁中枢 (Barge-in) 展开说明
- **毫秒级硬掐断**：用户播报中途一旦开嗓，Perception 引擎立即向 `AudioIO` 发送打断信号，<=80ms 内强制掐断扬声器 PCM 输出，并清空底层硬件回放缓冲区。
- **KV Cache 精准截断回滚 (`RollbackTokens`)**：若大模型已预先生成 100 个 Token，但实际只播报了 30 个 Token 即被打断，将端侧 KV Cache 物理截断至实际已播报长度，避免未播报内容污染后续轮次的注意力上下文。
- **看门狗与幻觉熔断 ([WatchdogAndRepetition.hpp](include/WatchdogAndRepetition.hpp))**：实时监测首字 TTFT 超时，并基于滑动窗口检测 N-gram 重复模式，当模型发生循环输出幻觉时主动熔断。
- **CPU 异构核心调度 ([CpuAffinity.hpp](include/CpuAffinity.hpp))**：探测芯片性能核（Big Cores）与能效核（LITTLE Cores）拓扑，将声学线程与推理线程绑定到大核，防止系统动态降频引起的音频爆音丢帧。

### 3.5 认知记忆系统 (Memory) 展开说明
- **三级内存模型 ([ThreeTierMemory.hpp](include/ThreeTierMemory.hpp))**：
  - **L1 (轮次缓冲)**：维护固定系统提示词与最近 4 轮活跃对话队列，支持打断时截断实际播报内容；
  - **L2 (闲暇归纳)**：当对话被淘汰出 L1（超出 6 轮）并在系统闲暇超过 10 秒后，触发后台异步语义归纳；
  - **L3 (事实库)**：内存态语义事实库，支持在端侧推理或云端组装时动态 Top-K 检索相关事实注入上下文。
- **持久化落盘存储 ([MemoryStore.hpp](include/MemoryStore.hpp))**：负责事实库（Facts）、结构化用户画像（Profiles：身份/偏好/习惯等）、情境事件（Episodes）的原子写盘与冷启动载入。
- **异步长程记忆抽取 ([MemoryExtractor.hpp](include/MemoryExtractor.hpp))**：运行于独立后台低优先级线程，轮次结束时无阻塞启发式提取画像，增量写入持久化并同步回内存态 L3。

---

## 4. 目录与核心模块代码对应索引

| 模块目录 / 头文件 | 职责说明 | 关键代码实现 |
|:---|:---|:---|
| [ae/include/ae.h](include/ae.h) | 统一 C API 导出头文件 | [ae/src/ae_c_api.cpp](src/ae_c_api.cpp) |
| [ae/include/Harness.hpp](include/Harness.hpp) | 认知与持久化总协调中枢 (Facade) | [ae/src/Harness.cpp](src/Harness.cpp) |
| [ae/include/ConversationRouter.hpp](include/ConversationRouter.hpp) | 对话意图路由策略与 DST 状态追踪 | [ae/src/ConversationRouter.cpp](src/ConversationRouter.cpp) |
| [ae/include/MemoryStore.hpp](include/MemoryStore.hpp) | 长期事实与画像持久化管理 | [ae/src/MemoryStore.cpp](src/MemoryStore.cpp) |
| [ae/include/CloudBridge.hpp](include/CloudBridge.hpp) | 云端大模型多轮通信与 SSE 流式代理 | [ae/src/CloudBridge.cpp](src/CloudBridge.cpp) |
| [ae/include/MemoryExtractor.hpp](include/MemoryExtractor.hpp) | 独立后台线程异步对话画像抽取 | [ae/src/MemoryExtractor.cpp](src/MemoryExtractor.cpp) |
| [ae/include/ExplicitMemoryHandler.hpp](include/ExplicitMemoryHandler.hpp) | 口语显式记忆指令解析与拦截 | [ae/src/ExplicitMemoryHandler.cpp](src/ExplicitMemoryHandler.cpp) |
| [ae/include/AudioAgentPipeline.hpp](include/AudioAgentPipeline.hpp) | 全双工对话管道调度核心状态机 | [ae/src/AudioAgentPipeline.cpp](src/AudioAgentPipeline.cpp) |
| [ae/include/ThreeTierMemory.hpp](include/ThreeTierMemory.hpp) | 三级记忆管理核心 (L1 缓冲 / L2 提炼 / L3 事实) | [ae/src/ThreeTierMemory.cpp](src/ThreeTierMemory.cpp) |
| [ae/include/SherpaOnnxPerceptionEngine.hpp](include/SherpaOnnxPerceptionEngine.hpp) | 声学感知前端 (VAD 能量门限 + 流式 ASR) | [ae/src/SherpaOnnxPerceptionEngine.cpp](src/SherpaOnnxPerceptionEngine.cpp) |
| [ae/include/StreamingSentenceChunker.hpp](include/StreamingSentenceChunker.hpp) | 6B/21B 非对称微切句与工具调用过滤 | [ae/src/StreamingSentenceChunker.cpp](src/StreamingSentenceChunker.cpp) |
| [ae/include/MnnLlmEngine.hpp](include/MnnLlmEngine.hpp) | 端侧 SLM 引擎 (Prefix 复用 / KV 缓存回滚) | [ae/src/MnnLlmEngine.cpp](src/MnnLlmEngine.cpp) |
| [ae/include/FullDuplexAudioIO.hpp](include/FullDuplexAudioIO.hpp) | 采播双工管理与环形音频流管道 | [ae/src/FullDuplexAudioIO.cpp](src/FullDuplexAudioIO.cpp) |
| [ae/include/LockFreeRingBuffer.hpp](include/LockFreeRingBuffer.hpp) | SPSC (单产单消) 无锁声学环形缓冲区 | Header-only 模板实现 |
| [ae/include/CpuAffinity.hpp](include/CpuAffinity.hpp) | CPU 异构核心拓扑探测与大核线程绑定 | [ae/src/CpuAffinity.cpp](src/CpuAffinity.cpp) |
| [ae/include/WatchdogAndRepetition.hpp](include/WatchdogAndRepetition.hpp) | TTFT 延时看门狗与 N-gram 重复幻觉检测 | [ae/src/WatchdogAndRepetition.cpp](src/WatchdogAndRepetition.cpp) |
| [ae/include/platform/](include/platform/) | 跨平台纯虚抽象接口 (`IFileSystem`, `IHttpClient`, `IAudioDevice`) | [ae/src/platform/PosixFileSystem.cpp](src/platform/PosixFileSystem.cpp) |

---

## 5. 构建与自动化测试验证

在仓库根目录下执行：

```bash
# 1. 编译 ae 库 (同时输出 libae.a, libae.dylib 以及兼容别名 libaudio_agent.dylib)
make ae-build

# 2. 执行 ae 统一测试套件 (包含 18 组核心声学测试 + 7 组认知记忆测试，共 25 组)
make ae-test
```
