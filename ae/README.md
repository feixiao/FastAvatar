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

## 3. 核心管道微观架构与深度剖析 (Detailed Core Pipeline Breakdown)

> 展开内层 `AudioAgentPipeline` 内部的细粒度组件拓扑，涵盖声学、算法、内存与硬件加速。

```mermaid
flowchart LR
    subgraph Ingress["声学输入前端"]
        direction TB
        Mic["麦克风采集 (16kHz)"] --> Ring["LockFreeSPSCRingBuffer<br/>(无锁单产单消缓冲)"]
        Ring --> AudioIO["FullDuplexAudioIO<br/>(采播生命周期驱动)"]
        AudioIO --> Perception["SherpaOnnxPerceptionEngine<br/>(Silero/ONNX VAD + Zipformer ASR)"]
    end

    subgraph Decision["决策大脑与认知"]
        direction TB
        Arbiter{"IntentArbiter<br/>(意图分流仲裁器)"}
        MnnLlm["MnnLlmEngine<br/>(MNN 端侧 SLM / KV Cache 复用)"]
        Mem["ThreeTierMemory<br/>(L1轮次 / L2闲暇归纳 / L3事实)"]
        Watchdog["Watchdog & Repetition<br/>(TTFT 超时熔断 / N-gram 幻觉检测)"]
        Persona["CompanionPersona<br/>(伴侣人设 / 时间感知 Prompt)"]
    end

    subgraph Egress["流式切词与合成"]
        direction TB
        Chunker["StreamingSentenceChunker<br/>(6B/21B 非对称微切句 / 工具标签拦截)"]
        TTS["Unified Edge TTS<br/>(端侧神经语音合成 24kHz)"]
        Spk["扬声器硬件放音"]
        Chunker --> TTS --> Spk
    end

    subgraph Hardware["硬件底层优化"]
        Affinity["CpuAffinity<br/>(异构大小核探测 / 性能核绑定)"]
    end

    Perception --> Arbiter
    Arbiter --> MnnLlm
    Arbiter -. 注入上下文 .-> Mem
    MnnLlm --> Chunker

    %% 打断与控制
    Perception -. "开嗓打断信号 (<=80ms)" .-> AudioIO
    Perception -. "打断即时回滚 KV 缓存" .-> MnnLlm
```

### 3.1 动态流式断句器 ([ae/include/StreamingSentenceChunker.hpp](include/StreamingSentenceChunker.hpp))
- **非对称阈值微切句**：
  - 首句阈值：`FIRST_CHUNK_MIN_BYTES = 6`（UTF-8 编码下约 2 个汉字，如“好的”、“收到”），使首字发声时延（TTFT）压降到极限；
  - 后续句子阈值：`SUBSEQUENT_CHUNK_MIN_BYTES = 21`（约 7 个汉字），平衡 TTS 合成的音律自然度与流式吞吐。
- **静默工具标签拦截**：在 Token 流中自动拦截并提取 `<|tool_call|>...<|/tool_call|>` 结构化 JSON 负载，通过回调向业务层分发，避免合成引擎播报出机械文本。
- **幻觉重复抑制**：内置基于滑动窗口的 N-gram 重复模式检测，当模型发生 Token 重复循环时主动触发看门狗熔断。

### 3.2 三级内存与持久化架构 ([ae/include/ThreeTierMemory.hpp](include/ThreeTierMemory.hpp) & [ae/include/MemoryStore.hpp](include/MemoryStore.hpp))
- **L1 (对话轮次缓冲)**：维护固定系统提示词与最近 4 轮对话环形队列，支持打断时截断实际播报内容。
- **L2 (闲暇语义提炼)**：当对话被淘汰出 L1（超出 6 轮）并在系统闲暇超过 10 秒后，触发后台异步语义归纳，提炼成精炼事实。
- **L3 (事实库检索)**：基于关键词或向量相似度（Embedding），在构建云端或本地 Prompt 时动态 Top-K 检索事实并注入上下文。
- **持久化存储 (MemoryStore)**：负责事实库（Facts）、结构化用户画像（Profiles：身份/偏好/习惯等）、情境事件（Episodes）的落盘。当前版本内置原子安全的 JSON 序列化，依赖平台 `IFileSystem` 接口注入。

### 3.3 端侧小模型与全双工优化 ([ae/include/MnnLlmEngine.hpp](include/MnnLlmEngine.hpp) & [ae/include/CpuAffinity.hpp](include/CpuAffinity.hpp))
- **动态链接安全隔离 (dlopen)**：采用动态查找 `libllm.so` 的方式加载阿里 MNN-LLM，避免在无权重设备上硬链接导致启动崩溃（Crash-on-Load）。
- **Prefix KV Cache 预热与复用**：冷启动时对固定 System Prompt 进行 Prefill 计算并冻结缓存，使首 Token 计算从 ~140ms 降至 ~20ms。
- **精准打断回滚 (`RollbackTokens`)**：打断发生时，将 KV Cache 精准截断至实际已播报 Token 数，避免未播报文本污染后续轮次的注意力上下文。
- **异构大小核绑定**：探测移动芯片性能核（Big Cores）与能效核（LITTLE Cores）拓扑，将实时声学感知与推理线程绑定到大核，防止系统动态降频引起的音频爆音与丢帧。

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
