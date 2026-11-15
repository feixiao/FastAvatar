# AI Audio Engine (ae) 架构规范与技术全景

`ae` (AI Audio Engine) 是 FastAvatar 跨平台全双工语音交互与认知记忆一体化 C++17 原生引擎。它将高可靠、低延迟的**端侧实时声学计算管道（Core Pipeline）**与具备长期持久化能力的**认知协同层（Cognitive Harness）**紧密整合，对外提供统一的纯 C API（[ae/include/ae.h](include/ae.h) / `libae`）以及极薄的跨平台（Android JNI、macOS/iOS Swift、Desktop CGo）接入支持。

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
        direction TB
        CAPI["ae_* 核心 API<br/>• 生命周期: ae_create / ae_start / ae_stop / ae_destroy<br/>• 声学推拉: ae_push_mic_pcm (16kHz) / ae_pull_speaker_pcm (24kHz)<br/>• 意图调度: ae_submit_query / ae_trigger_barge_in<br/>• 记忆管理: ae_save_memory / ae_get_all_facts_json<br/>• 流式断句: ae_chunker_*"]
        Compat["向后兼容层<br/>• audio_agent.h (原 core 接口别名)<br/>• harness_c_api.h (原 harness 接口别名)"]
    end

    subgraph AE["AI Audio Engine (ae 引擎内核)"]
        direction TB

        subgraph Harness["认知协同与持久化层 (Cognitive Harness)"]
            direction LR
            HarnessCore["Harness<br/>(总协调中枢与观察者级联)"]
            MemoryStore["MemoryStore<br/>(长期记忆持久化 / 内置 JSON 存储)"]
            CloudBridge["CloudBridge<br/>(云端多轮上下文组装 / SSE 流式桥接)"]
            MemoryExtractor["MemoryExtractor<br/>(独立后台线程 / 异步画像提取)"]
            ExplicitMemory["ExplicitMemoryHandler<br/>(显式口语指令拦截: 记住/忘掉)"]
            Router["ConversationRouter<br/>(端云双环意图分流与状态跟踪)"]
        end

        subgraph CorePipeline["全双工实时计算管道 (Core Real-time Pipeline)"]
            direction TB

            subgraph AudioPerception["声学前端与感知输入"]
                LockFree["LockFreeSPSCRingBuffer<br/>(无锁单产单消环形缓冲)"]
                AudioIO["FullDuplexAudioIO<br/>(音频采播生命周期与硬件模式)"]
                Perception["SherpaOnnxPerceptionEngine<br/>(VAD 开嗓判决 / 800ms 端点切断 / 流式 ASR)"]
                LockFree --> AudioIO --> Perception
            end

            subgraph BrainDecision["意图仲裁与端侧推理"]
                Arbiter{"IntentArbiter & TinyClassifier<br/>(零幻觉意图仲裁与快慢分流)"}
                FastSLM["MnnLlmEngine<br/>(端侧轻量 SLM / 前缀 KV 复用 / 打断回滚)"]
                Persona["CompanionPersona<br/>(伴侣人设 / 时间感知动态提示词)"]
                Watchdog["Watchdog & Repetition<br/>(TTFT 超时熔断 / N-gram 幻觉检测)"]
            end

            subgraph SynthesisOutput["流式分词与语音合成"]
                Chunker["StreamingSentenceChunker<br/>(首句 6 字节极速微切 / 工具调用标签拦截)"]
                TTS["Unified Edge TTS<br/>(端侧统一神经语音合成 / 24kHz)"]
                Chunker --> TTS
            end

            subgraph ThreeTier["三级内存认知 (ThreeTierMemory)"]
                L1["L1: 活跃对话轮次环形缓冲 (Fixed Prompt + 最近 4 轮)"]
                L2["L2: 淘汰对话闲暇语义归纳 (6 轮淘汰 + 空闲 10s 触发)"]
                L3["L3: 长期语义事实库 (Facts Store & 向量检索)"]
            end

            subgraph HardwareOpt["硬件底层调优"]
                CpuAffinity["CpuAffinity<br/>(异构 CPU 大小核拓扑探测与性能核绑定)"]
            end
        end

        subgraph PlatformAbstractions["平台抽象接口 (ae/include/platform/)"]
            IFile["IFileSystem<br/>(POSIX 文件系统 / 移动端内置数据目录)"]
            IHttp["IHttpClient<br/>(流式 SSE / HTTP POST 抽象接口)"]
            IAudio["IAudioDevice<br/>(Oboe / CoreAudio 平台音频设备抽象)"]
        end
    end

    Callers --> UnifiedAPI
    UnifiedAPI --> HarnessCore
    UnifiedAPI --> CorePipeline

    %% Harness ↔ Platform
    MemoryStore -. 读写 memory.json .-> IFile
    CloudBridge -. SSE 流式请求 .-> IHttp

    %% Pipeline ↔ Harness 协作
    Arbiter -- "本地快环 (≤150ms)" --> FastSLM
    Arbiter -- "云端慢环请求" --> CloudBridge
    Arbiter -- "显式记忆指令" --> ExplicitMemory

    CloudBridge -- "流式 Token 回灌" --> Chunker
    FastSLM -- "端侧生成 Token" --> Chunker
    ExplicitMemory -- "增删事实/画像" --> MemoryStore
    MemoryStore -- "冷启动载入 / 增量同步" --> L3
    ThreeTier -. "上下文多轮注入" .-> Arbiter

    %% 打断与后处理
    Perception -. "开嗓打断信号 (≤80ms)" .-> AudioIO
    Perception -. "RollbackTokens 回滚 KV 缓存" .-> FastSLM
    CorePipeline -- "OnTurnCompleted 轮次结束" --> MemoryExtractor
    MemoryExtractor -- "后台异步提取事实" --> MemoryStore
```

---

## 2. 双环流转与全双工打断时序 (Dual-Loop & Barge-in Dataflow)

```mermaid
sequenceDiagram
    autonumber
    actor User as 用户 (User)
    participant HW as 音频硬件 (16k Mic / 24k Speaker)
    participant Ring as LockFreeRingBuffer
    participant Perception as SherpaOnnxPerception
    participant Arbiter as IntentArbiter
    participant Engine as MnnLlm / CloudBridge
    participant Chunker as StreamingSentenceChunker
    participant Memory as ThreeTierMemory & MemoryStore

    User->>HW: 发声说话
    HW->>Ring: 写入麦克风 PCM 帧
    Ring->>Perception: 读出 512 采样点音频帧 (32ms)
    Perception->>Perception: VAD 能量检测 + Zipformer 实时转写
    Perception->>Arbiter: 输出识别文本 (Partial 临时 / Final 终态)

    alt 1. 端侧极速快环 (≤150ms: 状态 / 控制 / 设备指令)
        Arbiter->>Engine: MnnLlmEngine 本地轻量推理 (Prefix KV Cache 复用)
        Engine->>Chunker: 流式输出 Token
        Chunker->>HW: 首句 6 字节 (约 2 汉字) 极速微切句送入 TTS 播报
    else 2. 云端认知慢环 (开放式问答 / 复杂多轮推理)
        Arbiter->>Memory: 提取 L1 历史轮次 + L3 关联事实与用户画像
        Memory-->>Arbiter: 组装标准 Chat JSON 上下文
        Arbiter->>Engine: CloudBridge 发起 HTTP SSE 流式请求
        Engine-->>Chunker: 逐 Token 流式回灌
        Chunker->>HW: 首句快速微切发声，后续按 21 字节 (约 7 汉字) 平滑断句
    else 3. 显式口语记忆指令 ("记住我叫小明" / "忘掉咖啡")
        Arbiter->>Memory: ExplicitMemoryHandler 解析指令并更新画像
        Memory->>Memory: MemoryStore 增量写盘 (memory.json)
        Memory-->>HW: 直接返回即时口语安抚反馈："好的，我已经记住了"
    end

    Note over User,HW: === 用户播报中途突然开嗓 (Barge-in 全双工打断 ≤80ms) ===
    User->>HW: 突然开口说话 ("等等，换一首歌")
    HW->>Perception: 麦克风拾取到用户开嗓信号
    Perception->>HW: ① 立即掐断扬声器 PCM 输出并清空硬件缓冲区 (≤80ms)
    Perception->>Chunker: ② Reset 清空当前切片缓冲与待播队列
    Perception->>Engine: ③ 终止云端 SSE 连接 / 调用 RollbackTokens 回滚 MNN 端侧 KV Cache
    Perception->>Memory: ④ 截断保留实际已播出的文字内容，记录至 L1 历史对话
    Perception->>Memory: ⑤ 状态机瞬间切回 LISTENING，无缝进入新一轮识别
```

---

## 3. 核心子系统与工程特性说明

### 3.1 统一 C API 接口设计 ([ae/include/ae.h](include/ae.h))
对外导出纯 C 符号（基于 `extern "C"` 与 `__attribute__((visibility("default")))`），彻底隔离 C++ 标准库与 ABI，提供三大语言薄胶水层：
- **生命周期**：`ae_create`、`ae_start`、`ae_stop`、`ae_destroy`。
- **声学推拉**：`ae_push_mic_pcm`（接收 16kHz Float 单声道采音）、`ae_pull_speaker_pcm`（拉取 24kHz Float 放音）、`ae_speaker_available`。
- **调度打断**：`ae_submit_query`、`ae_trigger_barge_in`、`ae_get_state`（`IDLE` / `LISTENING` / `THINKING` / `SPEAKING`）。
- **持久化管理**：`ae_save_memory`、`ae_get_all_facts_json`、`ae_get_memory_prompt`。
- **组件级访问**：`ae_chunker_create` / `push` / `flush` / `reset`、`ae_arbitrate_intent`。
- **向后兼容**：保留全部 `audio_agent_*` 与 `harness_*` 的类型别名与前向函数，零成本迁移现有 Go CGo 与 Android JNI 调用代码。

### 3.2 动态流式断句器 ([ae/include/StreamingSentenceChunker.hpp](include/StreamingSentenceChunker.hpp))
- **非对称阈值微切句**：
  - 首句阈值：`FIRST_CHUNK_MIN_BYTES = 6`（UTF-8 编码下约 2 个汉字，如“好的”、“收到”），使首字发声时延（TTFT）压降到极限；
  - 后续句子阈值：`SUBSEQUENT_CHUNK_MIN_BYTES = 21`（约 7 个汉字），平衡 TTS 合成的音律自然度与流式吞吐。
- **静默工具标签拦截**：在 Token 流中自动拦截并提取 `<|tool_call|>...<|/tool_call|>` 结构化 JSON 负载，通过回调向业务层分发，避免合成引擎播报出机械文本。
- **幻觉重复抑制**：内置基于滑动窗口的 N-gram 重复模式检测，当模型发生 Token 重复循环时主动触发看门狗熔断。

### 3.3 三级内存与持久化架构 ([ae/include/ThreeTierMemory.hpp](include/ThreeTierMemory.hpp) & [ae/include/MemoryStore.hpp](include/MemoryStore.hpp))
- **L1 (对话轮次缓冲)**：维护固定系统提示词与最近 4 轮对话环形队列，支持打断时截断实际播报内容。
- **L2 (闲暇语义提炼)**：当对话被淘汰出 L1（超出 6 轮）并在系统闲暇超过 10 秒后，触发后台异步语义归纳，提炼成精炼事实。
- **L3 (事实库检索)**：基于关键词或向量相似度（Embedding），在构建云端或本地 Prompt 时动态 Top-K 检索事实并注入上下文。
- **持久化存储 (MemoryStore)**：负责事实库（Facts）、结构化用户画像（Profiles：身份/偏好/习惯等）、情境事件（Episodes）的落盘。当前版本内置原子安全的 JSON 序列化，依赖平台 `IFileSystem` 接口注入。

### 3.4 端侧小模型与全双工优化 ([ae/include/MnnLlmEngine.hpp](include/MnnLlmEngine.hpp) & [ae/include/CpuAffinity.hpp](include/CpuAffinity.hpp))
- **动态链接安全隔离 (dlopen)**：采用动态查找 `libllm.so` 的方式加载阿里 MNN-LLM，避免在无权重设备上硬链接导致启动崩溃（Crash-on-Load）。
- **Prefix KV Cache 预热与复用**：冷启动时对固定 System Prompt 进行 Prefill 计算并冻结缓存，使首 Token 计算从 ~140ms 降至 ~20ms。
- **精准打断回滚 (`RollbackTokens`)**：打断发生时，将 KV Cache 精准截断至实际已播报 Token 数，避免未播报文本污染后续轮次的注意力上下文。
- **异构大小核绑定**：探测移动芯片性能核（Big Cores）与能效核（LITTLE Cores）拓扑，将实时声学感知与推理线程绑定到大核，防止系统动态降频引起的音频爆音与丢帧。

---

## 4. 目录与核心模块代码对应索引

| 模块目录 / 头文件 | 职责说明 | 关键代码实现 |
|:---|:---|:---|
| [ae/include/ae.h](include/ae.h) | 统一 C API 导出头文件 | [ae/src/ae_c_api.cpp](src/ae_c_api.cpp) |
| [ae/include/AudioAgentPipeline.hpp](include/AudioAgentPipeline.hpp) | 全双工对话管道调度核心状态机 | [ae/src/AudioAgentPipeline.cpp](src/AudioAgentPipeline.cpp) |
| [ae/include/ThreeTierMemory.hpp](include/ThreeTierMemory.hpp) | 三级记忆管理核心 (L1 缓冲 / L2 提炼 / L3 事实) | [ae/src/ThreeTierMemory.cpp](src/ThreeTierMemory.cpp) |
| [ae/include/Harness.hpp](include/Harness.hpp) | 认知与持久化总协调中枢 (Facade) | [ae/src/Harness.cpp](src/Harness.cpp) |
| [ae/include/MemoryStore.hpp](include/MemoryStore.hpp) | 长期事实与画像持久化管理 | [ae/src/MemoryStore.cpp](src/MemoryStore.cpp) |
| [ae/include/CloudBridge.hpp](include/CloudBridge.hpp) | 云端大模型多轮通信与 SSE 流式代理 | [ae/src/CloudBridge.cpp](src/CloudBridge.cpp) |
| [ae/include/MemoryExtractor.hpp](include/MemoryExtractor.hpp) | 独立后台线程异步对话画像抽取 | [ae/src/MemoryExtractor.cpp](src/MemoryExtractor.cpp) |
| [ae/include/ExplicitMemoryHandler.hpp](include/ExplicitMemoryHandler.hpp) | 口语显式记忆指令解析与拦截 | [ae/src/ExplicitMemoryHandler.cpp](src/ExplicitMemoryHandler.cpp) |
| [ae/include/ConversationRouter.hpp](include/ConversationRouter.hpp) | 对话意图路由策略与 DST 状态追踪 | [ae/src/ConversationRouter.cpp](src/ConversationRouter.cpp) |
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
