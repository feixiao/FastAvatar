# AI Audio Engine (ae) 架构规范与技术全景

`ae` (AI Audio Engine) 是 FastAvatar 跨平台全双工语音交互与认知记忆一体化 C++17 原生引擎。它将高可靠、低延迟的**端侧实时声学计算管道（Core Pipeline）**与具备长期持久化能力的**认知协同层（Cognitive Harness）**紧密整合，对外提供统一的 C API（`ae.h` / `libae`）以及极薄的跨平台接入支持。

---

## 1. 架构总览图 (Architecture Overview)

```mermaid
flowchart TB
    subgraph Callers["应用层接入 (Platform Callers & Bindings)"]
        direction LR
        Android["Android / AAOS<br/>(JNI Glue)"]
        Desktop["Desktop App<br/>(CGo / Go)"]
        Apple["macOS / iOS<br/>(Swift / ObjC)"]
    end

    subgraph UnifiedAPI["统一 C API 接口层 (ae/include/ae.h)"]
        CAPI["ae_* API<br/>(ae_create, ae_push_audio, ae_step, ae_barge_in, ae_register_callback)"]
        Compat["向后兼容层<br/>audio_agent.h / harness_c_api.h"]
    end

    subgraph AE["AI Audio Engine (ae)"]
        direction TB

        subgraph Harness["认知协同与平台抽象 (Cognitive & Platform Services)"]
            direction LR
            HarnessCore["Harness<br/>(总协调中枢)"]
            MemoryStore["MemoryStore<br/>(长期记忆持久化 SQLite/JSON)"]
            CloudBridge["CloudBridge<br/>(云端多轮与流式 SSE 协议)"]
            MemoryExtractor["MemoryExtractor<br/>(异步对话长程抽取)"]
            ExplicitMemory["ExplicitMemoryHandler<br/>(显式指令: 记住/忘掉)"]
            Router["ConversationRouter<br/>(多轮 DST 路由)"]
        end

        subgraph CorePipeline["全双工实时计算管道 (Core Acoustic & Real-time Pipeline)"]
            direction TB

            subgraph AudioPerception["声学采集与感知输入"]
                AudioIO["FullDuplexAudioIO<br/>(无锁 SPSC 环形缓冲)"]
                Perception["SherpaOnnxPerceptionEngine<br/>(VAD 开嗓 / 能量判决 / ASR 转写)"]
                AudioIO --> Perception
            end

            subgraph BrainDecision["意图分流与端云大脑"]
                Arbiter{"IntentArbiter & TinyClassifier<br/>(意图仲裁与快慢分流)"}
                FastSLM["MnnLlmEngine<br/>(端侧轻量 SLM / 前缀 KV 复用)"]
                Persona["CompanionPersona<br/>(伴侣人设 / 时间上下文)"]
                Watchdog["Watchdog & Repetition<br/>(TTFT 超时监控 / 幻觉熔断)"]
            end

            subgraph SynthesisOutput["流式分词与语音输出"]
                Chunker["StreamingSentenceChunker<br/>(动态首句切词 / 工具标签过滤)"]
                TTS["Unified Edge TTS<br/>(端侧神经语音合成)"]
                Chunker --> TTS
            end

            subgraph ThreeTier["三级内存认知 (ThreeTierMemory)"]
                L1["L1: 对话轮次工作缓冲 (Turns Buffer)"]
                L2["L2: 实时实体记忆 (Entity Slots)"]
                L3["L3: 偏好事实库 (Facts & Profiles)"]
            end
        end

        subgraph PlatformAbstractions["平台抽象接口 (ae/include/platform/)"]
            IFile["IFileSystem<br/>(Posix / Android FilesDir)"]
            IHttp["IHttpClient<br/>(Curl / Android OkHttp / WinHttp)"]
            IAudio["IAudioDevice<br/>(Oboe / CoreAudio / PortAudio)"]
        end
    end

    Callers --> UnifiedAPI
    UnifiedAPI --> HarnessCore
    UnifiedAPI --> CorePipeline

    %% Harness ↔ Platform
    MemoryStore -. 读写事实 .-> IFile
    CloudBridge -. SSE 请求 .-> IHttp

    %% Pipeline ↔ Harness 协作
    Arbiter -- "本地快环 (≤150ms)" --> FastSLM
    Arbiter -- "云端慢环请求" --> CloudBridge
    Arbiter -- "显式记忆指令" --> ExplicitMemory

    CloudBridge -- "流式 Token 回灌" --> Chunker
    FastSLM -- "本地生成 Token" --> Chunker
    ExplicitMemory -- "更新事实" --> MemoryStore
    MemoryStore -- "启动加载 / 增量注入" --> L3
    ThreeTier -. "上下文注入" .-> Arbiter

    %% 打断与后处理
    Perception -. "开嗓打断信号 (≤80ms)" .-> AudioIO
    Perception -. "打断时回滚 KV 缓存" .-> FastSLM
    CorePipeline -- "OnTurnCompleted 轮次结束" --> MemoryExtractor
    MemoryExtractor -- "异步长程画像沉淀" --> MemoryStore
```

---

## 2. 双环与打断全双工时序 (Dual-Loop & Barge-in Dataflow)

```mermaid
sequenceDiagram
    autonumber
    actor User as 用户 (User)
    participant HW as 音频硬件 (Mic/Speaker)
    participant Perception as VAD & ASR (PerceptionEngine)
    participant Arbiter as IntentArbiter
    participant Engine as MnnLlm / CloudBridge
    participant Chunker as StreamingSentenceChunker
    participant Memory as ThreeTierMemory & MemoryStore

    User->>HW: 发声说话
    HW->>Perception: PCM 实时音频流
    Perception->>Perception: VAD 开嗓判定 + ASR 实时转写
    Perception->>Arbiter: 输出文本 (Partial / Final)

    alt 1. 本地极速快环 (≤150ms: 控制 / 状态 / 设备)
        Arbiter->>Engine: MnnLlmEngine 本地推理 (KV Cache 复用)
        Engine->>Chunker: 产生首批 Token
        Chunker->>HW: 4~6 字微切句播报 (TTS 发声)
    else 2. 云端认知慢环 (开放式问答 / 复杂多轮)
        Arbiter->>Memory: 读取 L1 历史 + L3 记忆事实
        Memory-->>Arbiter: 组装结构化上下文
        Arbiter->>Engine: CloudBridge 组装 SSE 发送云端
        Engine-->>Chunker: 流式 Token 实时回灌
        Chunker->>HW: 首句快速合成与播报
    else 3. 显式记忆操作 ("记住我叫小明")
        Arbiter->>Memory: ExplicitMemoryHandler 写入
        Memory->>Memory: MemoryStore 增量持久化落盘
        Memory-->>HW: 返回播报："好的，我记住了"
    end

    Note over User,HW: === 用户播报中途突然开嗓 (Barge-in 打断) ===
    User->>HW: 突然打断说话 ("等等，换一首")
    HW->>Perception: 麦克风检测到用户语音
    Perception->>HW: ① 立即掐断扬声器 PCM 输出 (≤80ms)
    Perception->>Chunker: ② 清空待播句切片队列
    Perception->>Engine: ③ 终止云端 SSE / 本地 MNN 回滚打断前 KV Cache
    Perception->>Memory: ④ 保留实际已播出的截断文本，记录至 L1 历史
```

---

## 3. 目录与核心模块职责划分

| 模块目录 / 文件 | 职责说明 | 关联依赖 / 关键特性 |
|:---|:---|:---|
| [ae/include/ae.h](include/ae.h) | 统一 C API 导出头文件 | `ae_t` 句柄、全生命周期管理、管道控制、记忆操作与回调注册 |
| [ae/include/audio_agent.h](include/audio_agent.h) | 向后兼容 C API 头文件 | 保持原有 `audio_agent_*` 命名空间无缝迁移 |
| [ae/include/harness_c_api.h](include/harness_c_api.h) | 向后兼容 Harness C API 头文件 | 保留原有 `harness_*` 接口定义 |
| [ae/include/AudioAgentPipeline.hpp](include/AudioAgentPipeline.hpp) | 全双工对话管道调度核心 | 状态机驱动（`IDLE`、`LISTENING`、`THINKING`、`SPEAKING`） |
| [ae/include/ThreeTierMemory.hpp](include/ThreeTierMemory.hpp) | 三级记忆管理核心 | L1 轮次管理（支持打断丢弃）、L2 实体槽位、L3 偏好事实库 |
| [ae/include/Harness.hpp](include/Harness.hpp) | 认知与持久化协调中枢 | 连接 Core 与 MemoryStore / CloudBridge / MemoryExtractor |
| [ae/include/MemoryStore.hpp](include/MemoryStore.hpp) | 长期记忆持久化存储 | 负责将事实、用户画像持久化到磁盘文件 |
| [ae/include/CloudBridge.hpp](include/CloudBridge.hpp) | 云端大模型多轮通信代理 | 携带上下文历史，管理断线重连与 SSE 流式 Token 解析 |
| [ae/include/MemoryExtractor.hpp](include/MemoryExtractor.hpp) | 异步对话记忆沉淀 | 对话轮次完成（`OnTurnCompleted`）后低优先级后台提取画像 |
| [ae/include/ExplicitMemoryHandler.hpp](include/ExplicitMemoryHandler.hpp) | 显式口头记忆指令解析 | 提取"记住我喜欢..."并写入记忆库 |
| [ae/include/ConversationRouter.hpp](include/ConversationRouter.hpp) | 对话意图路由策略 | 管理端侧快环、云端慢环的分流规则 |
| [ae/include/SherpaOnnxPerceptionEngine.hpp](include/SherpaOnnxPerceptionEngine.hpp) | 声学前端与感知核心 | 包含基于 Sherpa-ONNX 的 VAD、能量门限与 ASR |
| [ae/include/StreamingSentenceChunker.hpp](include/StreamingSentenceChunker.hpp) | 流式微切句与工具调用过滤 | 首句 4~6 字动态低时延切片、标点平滑合并、过滤 `<tool_call>` 标签 |
| [ae/include/MnnLlmEngine.hpp](include/MnnLlmEngine.hpp) | 端侧轻量小语言模型引擎 | 基于 MNN 运行本地 SLM，支持 Prefix KV Cache 预热与回滚 |
| [ae/include/platform/](include/platform/) | 跨平台纯虚抽象接口 | 定义 `IFileSystem`, `IHttpClient`, `IAudioDevice` |

---

## 4. 构建与测试

在根目录下执行：

```bash
# 编译 ae 库 (同时输出 libae.a, libae.dylib 以及兼容别名 libaudio_agent.dylib)
make ae-build

# 执行 ae 统一测试套件 (包含 18 组核心声学测试 + 7 组认知记忆测试，共 25 组)
make ae-test
```
