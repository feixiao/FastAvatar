# AI Audio Engine (ae) Harness 开发者架构指南与系统解构

> **文档定位**：本文档从 **Harness 开发者（线束与认知协同层工程师）** 的第一视角，深入解构 FastAvatar `ae` (AI Audio Engine) 的整体架构、设计哲学、模块协作拓扑、生命周期流转、端云双环调度、四位一体心智装配以及跨平台依赖倒置机制。  
> **适用读者**：负责 `ae` 认知层扩展、内存画像演进、端云协同桥接、跨平台接入（Android JNI / macOS Swift / Desktop CGo）及 Harness 单元测试的系统研发工程师。

---

## 1. 宏观设计哲学：Core Pipeline 与 Cognitive Harness 的双层解耦

在 `ae` 的架构设计中，核心遵循**“执行引擎（Core Pipeline）与线束框架（Cognitive Harness）严格分离”**的工程原则：

```mermaid
flowchart TB
    subgraph Caller_Layer["上层接入平台 (Caller Layer)"]
        direction LR
        Android["Android (JNI / Oboe)"]
        Apple["macOS / iOS (Swift / CoreAudio)"]
        Desktop["Desktop (CGo / PortAudio)"]
    end

    subgraph AE_Architecture["AI Audio Engine (ae)"]
        direction TB

        subgraph Harness_Boundary["外层认知协同线束 (avatar_harness::Harness)"]
            direction TB
            Facade["Harness Facade 门面中枢"]
            
            subgraph Cognition_Services["认知管理与协作服务"]
                Router["ConversationRouter\n(DST 对话状态跟踪与双环路由)"]
                Cloud["CloudBridge\n(HTTP SSE 流式多轮代理与打断熔断)"]
                MemStore["MemoryStore\n(L1-L4 画像持久化与原子落盘)"]
                Evo["EvolutionWorker\n(异步自进化与画像提炼后台线程)"]
                CharReg["CharacterRegistry\n(SOUL.md 角色灵魂中枢)"]
                SkillReg["SkillRegistry\n(SKILL.md 预置领域插件与微调)"]
            end

            subgraph Platform_DI["平台依赖倒置 (Platform DI)"]
                I_FS["IFileSystem (文件抽象)"]
                I_HTTP["IHttpClient (网络抽象)"]
                I_Audio["IAudioDevice (音频设备抽象)"]
            end

            Facade --> Cognition_Services
            Cognition_Services -.-> Platform_DI
        end

        subgraph Core_Boundary["内层实时声学管道 (audio_agent::AudioAgentPipeline)"]
            direction TB
            VAD_ASR["流式声学前端\n(Sherpa-ONNX VAD + ASR)"]
            FSM["确定性有限状态机 (FSM)\n(IDLE / LISTENING / THINKING / SPEAKING)"]
            Brain["端侧大脑 (SLM 推理)\n(MNN-LLM Prefix KV 缓存)"]
            Chunker["流式断句微切器\n(StreamingSentenceChunker)"]
            TTS["神经语音合成\n(ISpeechSynthesisEngine)"]
            RingBuf["无锁环形缓冲区 (Lock-Free SPSC)\n(16kHz Mic / 24kHz Speaker)"]
            Affinity["CPU Affinity 异构核绑定\n(大核认知 / 小核感知)"]
            
            VAD_ASR --> FSM --> Brain --> Chunker --> TTS
            RingBuf -.-> VAD_ASR
            TTS -.-> RingBuf
        end

        Facade <== "全双工双向总线 (事件回调 / 数据推拉 / 打断仲裁)" ==> Core_Boundary
    end

    Caller_Layer <== "统一纯 C API (ae.h / libae)" ==> Facade
```

### 1.1 职责边界对照表

| 维度 | 内层 Core Pipeline (`audio_agent`) | 外层 Cognitive Harness (`avatar_harness`) |
| :--- | :--- | :--- |
| **主导类** | [AudioAgentPipeline.hpp](../include/AudioAgentPipeline.hpp) | [Harness.hpp](../include/Harness.hpp) |
| **关注核心** | 毫秒级声学信号流、确定性状态机、端侧推理 | 语义理解、意图分流、记忆画像、端云协同、生命周期 |
| **时间敏感度** | **硬实时**（VAD 压音 $<30\text{ms}$，Barge-in 硬打断 $<5\text{ms}$） | **软实时与异步**（快环 $<150\text{ms}$，慢环 P50 $<800\text{ms}$，后台空闲整固） |
| **内存与 I/O 哲学** | 纯内存零系统调用、无锁 SPSC 环形缓冲、静态预分配 | 平台抽象依赖注入（`IFileSystem` / `IHttpClient`）、文件原子落盘 |
| **上下文范围** | 当前活跃会话（单轮/近期滑动窗口 L1 缓冲） | 跨会话长期持久化（Facts、Profiles、Episodes、Affective 心智画像） |
| **对上层暴露** | 内部实现细节，不直接暴露给 App | 统一门面收敛，直接支撑 [ae.h](../include/ae.h) 纯 C 接口 |

> [!IMPORTANT]
> **Harness 开发第一铁律**：Core Pipeline 内部**严禁**发生任何阻塞式磁盘写盘、网络通信或复杂 JSON 反序列化操作；所有平台 I/O 与长程认知决策，必须全部收敛在 Harness 层执行。

---

## 2. Harness 核心组件拓扑与所有权模型 (Component Ownership)

在 [Harness.hpp](../include/Harness.hpp) 中，`Harness` 扮演典型的 **Facade（外观中枢）** 角色，通过组合管理以下 10 大核心组件：

```mermaid
classDiagram
    class Harness {
        -shared_ptr~IFileSystem~ fs_
        -shared_ptr~IHttpClient~ http_
        -shared_ptr~IAudioDevice~ audio_device_
        -shared_ptr~AudioAgentPipeline~ pipeline_
        -shared_ptr~MemoryStore~ memory_store_
        -shared_ptr~ExplicitMemoryHandler~ memory_handler_
        -shared_ptr~CloudBridge~ cloud_bridge_
        -shared_ptr~MemoryExtractor~ memory_extractor_
        -shared_ptr~ConversationRouter~ router_
        -shared_ptr~SkillRegistry~ skill_registry_
        -shared_ptr~CharacterRegistry~ character_registry_
        -shared_ptr~EvolutionWorker~ evolution_worker_
        +Init(config) bool
        +Start() bool
        +Stop() void
        +SubmitQuery(query) void
        +TriggerBargeIn() void
        +AssembleCombinedPrompt(query, is_edge_slm) string
    }

    class AudioAgentPipeline {
        +SubmitUserQuery(query) void
        +TriggerBargeIn() void
        +StartCloudTurn(query) void
        +PushCloudToken(token) void
        +FinishCloudTurn() void
        +AbortCloudTurn() void
    }

    class MemoryStore {
        +Load(path) bool
        +Save(path) bool
        +AddFact(text, ts) void
        +SetProfile(cat, key, val) void
        +FormatMemoryPrompt() string
        +FormatAffectivePrompt() string
    }

    class ConversationRouter {
        +DecideRoute(query, cloud_enabled, is_offline) RouteDecision
    }

    class CloudBridge {
        +ExecuteCloudTurnAsync(query, sys_prompt, history, facts, profile) void
        +Abort() void
    }

    class EvolutionWorker {
        +Start() void
        +Stop() void
        +EnqueueTurn(record) void
    }

    class CharacterRegistry {
        +DiscoverAndLoad(dir) size_t
        +AssembleCharacterPrompt(id, query, is_edge_slm) string
    }

    class SkillRegistry {
        +DiscoverAndLoad(dir) size_t
        +ApplySkillPatch(id, find, replace, edge_prompt) bool
    }

    Harness *-- AudioAgentPipeline
    Harness *-- MemoryStore
    Harness *-- ConversationRouter
    Harness *-- CloudBridge
    Harness *-- EvolutionWorker
    Harness *-- CharacterRegistry
    Harness *-- SkillRegistry
```

### 2.1 关键组件所有权与协作契约

1. **`pipeline_` ([AudioAgentPipeline.hpp](../include/AudioAgentPipeline.hpp))**：
   - 底层全双工引擎。Harness 在启动时负责注入 System Prompt、持久化事实与观察者钩子，在对话时负责分发文本查询或打断信令。
2. **`memory_store_` ([MemoryStore.hpp](../include/MemoryStore.hpp))**：
   - 跨会话长期心智存储，管理 L1 Facts、L2 Profiles、L3 Episodes 及 L4 Affective Model。依赖 `fs_` 实现冷启动载入与原子落盘。
3. **`router_` ([ConversationRouter.hpp](../include/ConversationRouter.hpp))**：
   - 多轮对话状态跟踪器（DST），基于用户文本、离线模式与网络状态判定路由（`LOCAL_FAST`、`LOCAL_MEMORY`、`CLOUD_GATEWAY`、`EDGE_SLM`）。
4. **`cloud_bridge_` ([CloudBridge.hpp](../include/CloudBridge.hpp))**：
   - 云端慢环长连接客户端。依赖 `http_` 发起 SSE 流式调用，逐 Token 灌入 `pipeline_->PushCloudToken()`，并在打断时秒级切断 HTTP 连接。
5. **`character_registry_` ([CharacterRegistry.hpp](../include/CharacterRegistry.hpp))**：
   - 角色灵魂中枢，扫描 `assets/characters/` 并解析 `SOUL.md`，装配基座 Prompt。
6. **`skill_registry_` ([SkillRegistry.hpp](../include/SkillRegistry.hpp))**：
   - 外挂技能插件库，扫描 `assets/skills/` 并解析 `SKILL.md`，提供渐进式 Advice 注入并支持微规则动态 Patch。
7. **`evolution_worker_` ([EvolutionWorker.hpp](../include/EvolutionWorker.hpp))**：
   - 后台低优先级常驻线程，负责会话结束后的情绪差值 $\Delta\text{Valence}$ 复盘、事实启发式归纳及 `USER.md` 画像提炼。

---

## 3. Harness 完整生命周期流转 (Lifecycle Sequence)

Harness 严格遵循四阶段确定性生命周期：**构造注入 $\rightarrow$ 初始化挂接 $\rightarrow$ 运行调度 $\rightarrow$ 停止刷盘**。

```mermaid
sequenceDiagram
    autonumber
    actor Caller as 平台接入层 (JNI / Swift / C-API)
    participant H as Harness (Facade)
    participant FS as IFileSystem
    participant Mem as MemoryStore
    participant Pipe as AudioAgentPipeline
    participant Evo as EvolutionWorker
    participant Cloud as CloudBridge

    Note over Caller, Cloud: 阶段 1: 构造注入 (Dependency Injection)
    Caller->>H: Harness(fs, http, pipeline, audio_device)
    
    Note over Caller, Cloud: 阶段 2: 初始化挂接 (Init & Wiring)
    Caller->>H: Init(config)
    H->>Mem: Load() (加载 memory.json / USER.md)
    H->>Pipe: InjectFacts(mem.GetAllFacts()) (灌入 Core 事实库)
    H->>Pipe: SetOnFactAdded(callback) (监听闲暇事实反哺)
    H->>Pipe: SetObserver(obs) (级联挂接 on_turn_completed)
    
    Note over Caller, Cloud: 阶段 3: 启动服务 (Start)
    Caller->>H: Start()
    H->>Evo: Start() (启动后台复盘线程)
    H->>Pipe: Start() (启动声学/FSM线程，绑定大/小核)

    Note over Caller, Cloud: 阶段 4: 运行调度 (Runtime Dispatch)
    Caller->>H: SubmitQuery("帮我催一下周报")
    H->>H: DecideRoute()
    alt 命中云端慢环
        H->>Cloud: ExecuteCloudTurnAsync(...)
        Cloud-->>Pipe: PushCloudToken(token) (逐字送 Chunker)
    else 命中端侧快环
        H->>Pipe: SubmitUserQuery(...)
    end

    Note over Caller, Cloud: 阶段 5: 停止退出与刷盘 (Stop & Teardown)
    Caller->>H: Stop()
    H->>Cloud: Abort() (断开 SSE 流)
    H->>Evo: Stop() (唤醒并 join 后台线程)
    H->>Pipe: Stop() (停止采播与模型推理)
    H->>Mem: Save() (原子写盘持久化)
```

### 3.1 观察者级联体系 (Observer Cascade)

Harness 在 `Init()` 中通过重包装 `audio_agent::PipelineObserver`，构建了向内监听与向外分发的级联闭环：

```cpp
// 摘自 ae/src/Harness.cpp
audio_agent::PipelineObserver obs = observer_;
auto user_on_turn_completed_aff = obs.on_turn_completed_affective;

obs.on_turn_completed_affective = [this, user_on_turn_completed_aff](
    const std::string& user_query,
    const std::string& assistant_response,
    bool was_interrupted,
    const audio_agent::AffectiveState& affect
) {
    // 1. 内部自动截获：入队驱动后台自进化与情绪复盘工作线程
    if (evolution_worker_) {
        audio_agent::AffectiveState start_aff; // 轮次前状态
        std::string active_skill = skill_registry_ ? skill_registry_->MatchTrigger(user_query) : "";
        evolution_worker_->EnqueueTurn(user_query, assistant_response, was_interrupted, start_aff, affect, active_skill);
    }
    // 2. 外部级联透传：通知上层 UI / JNI 状态更新
    if (user_on_turn_completed_aff) {
        user_on_turn_completed_aff(user_query, assistant_response, was_interrupted, affect);
    }
};

pipeline_->SetObserver(obs);
```

---

## 4. 平台抽象与依赖倒置规范 (Platform DI)

为了确保 `ae` 能够在 Android (AAOS / Phone)、macOS (Apple Silicon)、iOS 及 Linux 边缘节点上无缝编译运行，Harness 对所有平台敏感操作进行了纯虚抽象：

```mermaid
classDiagram
    class IFileSystem {
        <<interface>>
        +FileExists(path) bool*
        +ReadFile(path) string*
        +WriteFile(path, content) bool*
        +ListDirectory(dir) vector~string~*
        +GetAppDataDir() string*
    }

    class IHttpClient {
        <<interface>>
        +StreamPost(url, headers, body, on_chunk, on_error) bool*
        +Abort() void*
    }

    class IAudioDevice {
        <<interface>>
        +Start(config) bool*
        +Stop() void*
        +ReadMic(buf, count) size_t*
        +WriteSpeaker(buf, count) size_t*
    }

    class PosixFileSystem {
        +实现标准 POSIX 文件读写与原子临时文件替换
    }

    class MockHttpClient {
        +测试用流式 SSE 模拟器
    }

    IFileSystem <|.. PosixFileSystem
    IHttpClient <|.. MockHttpClient
```

### 4.1 跨平台适配指引

| 平台抽象接口 | macOS / Linux 实现 | Android (AAOS / Mobile) 实现 | 单元测试 Mock |
| :--- | :--- | :--- | :--- |
| **`IFileSystem`** | [PosixFileSystem.cpp](../src/platform/PosixFileSystem.cpp)<br>使用标准 POSIX API，数据存放在 `~/.avatar/` | [PosixFileSystem.cpp](../src/platform/PosixFileSystem.cpp)<br>通过 JNI 将 Android 上下文的 `context.filesDir` 传入 | 纯内存虚拟文件系统 / 隔离临时目录 `mktemp -d` |
| **`IHttpClient`** | `LibcurlHttpClient` 或平台原生长连接 | 通过 JNI 桥接 Java 层的 `OkHttp` SSE 客户端 | `MockHttpClient` (支持模拟 Token 流式切分与打断) |
| **`IAudioDevice`** | macOS CoreAudio / AudioQueue 适配 | Android Oboe (AAudio/OpenSL ES) 极低时延独占模式 | 模拟环形音频流管道推拉 |

---

## 5. 端云双环调度流与意图决策树 (Query Flow & Dual Loop)

当业务层调用 `Harness::SubmitQuery(query)` 投递一段转写文本时，Harness 启动多轮意图仲裁与路由机制：

```mermaid
flowchart TD
    Query["用户输入文本 (SubmitQuery)"] --> DecideRoute{"ConversationRouter\nDecideRoute()"}

    DecideRoute -- "LOCAL_MEMORY\n(口语显式记忆)" --> MemHandler["ExplicitMemoryHandler\nTryHandle()"]
    MemHandler --> WriteMem["立即写入持久化 MemoryStore\n(增删改查事实/偏好)"]
    WriteMem --> ConfirmTTS["生成口语确认语音 ('好的，已为您记住')\n直接送 Core 播报"]

    DecideRoute -- "CLOUD_GATEWAY\n(开放问答/复杂协同)" --> CloudFlow["云端慢环协同流程"]
    subgraph Cloud_Step["CloudBridge 执行流"]
        ExtractHistory["1. 提取 Core 近期多轮上下文 (GetActiveTurns)"]
        RetrieveFacts["2. 检索语义相关事实 (RetrieveRelevantFacts)"]
        AssembleCloudPrompt["3. 动态装配宿主 SOUL 与技能复合 Prompt"]
        BuildRequest["4. 组装 OpenAI 标准 Chat Completions JSON"]
        StreamSSE["5. 发起 HTTP SSE 流式代理 (ExecuteCloudTurnAsync)"]
    end
    CloudFlow --> ExtractHistory --> RetrieveFacts --> AssembleCloudPrompt --> BuildRequest --> StreamSSE
    StreamSSE -- "实时 Token 流" --> PushToken["pipeline_->PushCloudToken()"]
    PushToken --> ChunkerTTS["Core Chunker 极速微切句送 TTS"]

    DecideRoute -- "EDGE_SLM / LOCAL_FAST\n(极速人设/控制指令)" --> EdgeFlow["端侧快环执行流程 (<150ms)"]
    subgraph Edge_Step["Edge SLM 执行流"]
        AssembleEdgePrompt["1. 装配端侧 3B 深度蒸馏微微规则 (<250字)"]
        SetCorePrompt["2. pipeline_->GetMemory().SetSystemPrompt()"]
        SubmitCore["3. pipeline_->SubmitUserQuery(query)"]
    end
    EdgeFlow --> AssembleEdgePrompt --> SetCorePrompt --> SubmitCore
    SubmitCore --> LocalInfer["MNN-LLM 端侧快速推理 / 规则短路"]
```

---

## 6. 四位一体心智模型装配机制 (SOUL / USER / MEMORY / SKILL)

FastAvatar 确立了面向陪伴场景的四位一体认知心智架构：

$$\text{Cognitive Quad-Model} = \underbrace{\text{SOUL.md}}_{\text{Who I am}} + \underbrace{\text{USER.md}}_{\text{Who You are}} + \underbrace{\text{MEMORY.md}}_{\text{What We shared}} + \underbrace{\text{SKILL.md}}_{\text{How I act}}$$

### 6.1 `AssembleCombinedPrompt()` 三层动态装配算法

在 [Harness.cpp](../src/Harness.cpp#L190-L251) 中，Prompt 装配不是简单的字符串拼接，而是根据端侧/云端预算动态折叠的三层渐进结构：

```mermaid
flowchart TD
    subgraph Layer1["第 1 层：宿主灵魂 (Soul Layer · 冻结基座)"]
        Soul["CharacterRegistry::AssembleCharacterPrompt()\n(来自 SOUL.md：角色性格、纯口语、严禁客服腔、字数铁律)"]
        Catalog["+ Compact Skill Catalog (<100 tokens 目录索引，仅云端慢环注入)"]
    end

    subgraph Layer2["第 2 层：外挂技能插件 (Skill Plugin Layer · 情绪敏感按需注入)"]
        TriggerMatch{"SkillRegistry::MatchTriggerWithMood()\n结合文本关键词 + 用户当前情绪状态匹配"}
        ExtractAdvice["SkillRegistry::ExtractSkillAdvice()\n(端侧切片 250 字 / 云端提取 1200 字微规则)"]
        Notice["+ 铁律指示：'请始终以你的角色身份与口吻输出该建议'"]
    end

    subgraph Layer3["第 3 层：易变心智画像 (Volatile Affective Context · 实时注入)"]
        MoodTag["【当前感知情绪】: 疲惫/悲伤 (唤醒度 / 效价指标)"]
        AffProfile["MemoryStore::FormatAffectivePrompt()\n• 沟通禁忌 (anti_patterns)\n• 敏感压力源 (stressors)\n• 有效安抚锚点 (soothing_anchors)"]
    end

    Layer1 --> Layer2 --> Layer3 --> FinalPrompt["最终组装 System Prompt (灌入 SLM / Cloud LLM)"]
```

---

## 7. 全双工打断 (Barge-in) 的级联合约

全双工交互的成败关键在于**打断延迟与副作用清理**。当用户开嗓插话时，Harness 执行跨层级联熔断：

```mermaid
sequenceDiagram
    autonumber
    actor User as 用户 (插话开嗓)
    participant VAD as Core Perception (VAD)
    participant Pipe as Core AudioAgentPipeline
    participant H as Harness (Facade)
    participant Cloud as CloudBridge
    participant UI as 上层应用 (UI / Observer)

    User->>VAD: 麦克风 PCM 开嗓信号
    VAD->>Pipe: 判定用户开嗓起讲 (Voice Activity Detected)
    Pipe->>H: 内部触发或外部调用 TriggerBargeIn()
    
    par 链路 A: 云端慢环强杀 (Cancel Cloud LLM)
        H->>Cloud: Abort()
        Cloud->>Cloud: 立即终止 HTTP SSE 连接并取消流传输
        Note over Cloud: 杜绝云端继续推送废 Token，节省算力与网络带宽
    and 链路 B: 端侧快环硬件掐断 (Hardware Cutoff)
        H->>Pipe: TriggerBargeIn()
        Pipe->>Pipe: 1. <=5ms 掐断扬声器输出并清空播放缓冲区
        Pipe->>Pipe: 2. 清空 Chunker 微切句排队队列
        Pipe->>Pipe: 3. 记录已播报断点，回滚端侧 Prefix KV Cache
    and 链路 C: 状态机与 UI 同步 (State Sync)
        Pipe->>UI: on_barge_in(spoken_interrupted_text)
        Pipe->>UI: on_state_changed(SPEAKING -> LISTENING)
    end
```

---

## 8. 陪伴型自进化慢环 (`EvolutionWorker`)

针对陪伴型 Agent 的核心特征，`ae` 废弃了通用 Agent 频繁捏造零碎新技能的设计，自进化全面收敛为**心智生长与话术微调**：

```mermaid
stateDiagram-v2
    [*] --> Idle: 守护线程启动

    state Idle {
        [*] --> Waiting
        Waiting --> TurnReceived: EnqueueTurn() 任务入队
    }

    TurnReceived --> EvaluateFeedback: 评估用户情绪差值 ΔV 与打断率

    state EvaluateFeedback {
        [*] --> CheckCurator
        CheckCurator --> RecordCurator: 技能反馈计入健康度账本
        RecordCurator --> TriggerRollback: 连续 3 次 ΔV < -0.3 或打断
        TriggerRollback --> RestoreBak: 还原 SKILL.md.bak 快照 (零 LLM 开销)
    }

    EvaluateFeedback --> ExtractHeuristics: 启发式心智特征挖掘
    
    state ExtractHeuristics {
        ExtractFacts: 提取用户长期事实 (Facts)
        ExtractAntiPatterns: 提取沟通禁忌 ("别跟我讲大道理")
        ExtractAnchors: 提取安抚锚点 ("提到家里的小猫很开心")
        SaveStore: 原子安全刷盘 memory.json (USER.md)
    }

    ExtractHeuristics --> SkillReview: 满足纠错门槛 ("以后遇到这种情况要...")

    state SkillReview {
        CheckActive: 是否处于特定技能上下文？
        CheckActive --> PatchExisting: 是 -> ApplySkillPatch() (打补丁并自动生成 .bak)
        CheckActive --> UpdateAffective: 否 -> 沉淀为 USER 情感画像中的安抚偏好
    }

    SkillReview --> Idle: 完成当前轮次复盘，休眠等待
```

---

## 9. 跨语言 C-ABI 导出规范 (FFI Layer)

Harness 对外通过 [ae.h](../include/ae.h) 输出纯 C 符号接口，确保极薄胶水层适配：

```c
// 1. 引擎生命周期
AE_API ae_engine_t* ae_create(const ae_config_t* config, const ae_callbacks_t* callbacks);
AE_API bool ae_start(ae_engine_t* engine);
AE_API void ae_stop(ae_engine_t* engine);
AE_API void ae_destroy(ae_engine_t* engine);

// 2. 对话与全双工打断
AE_API void ae_submit_query(ae_engine_t* engine, const char* query);
AE_API void ae_trigger_barge_in(ae_engine_t* engine);

// 3. 内存与事实管理
AE_API bool ae_save_memory(ae_engine_t* engine);
AE_API char* ae_get_all_facts_json(const ae_engine_t* engine);
AE_API char* ae_get_memory_prompt(const ae_engine_t* engine);

// 4. 角色与技能动态扩展
AE_API size_t ae_load_characters(ae_engine_t* engine, const char* characters_dir);
AE_API bool ae_set_active_character(ae_engine_t* engine, const char* character_id);
AE_API size_t ae_load_skills(ae_engine_t* engine, const char* skills_dir);
```

### 9.1 不透明句柄数据结构

在 [ae_c_api.cpp](../src/ae_c_api.cpp) 中，句柄结构体组合了 `Harness` 与底层回调代理：

```cpp
struct ae_engine_t {
    std::shared_ptr<Harness> harness;
    std::shared_ptr<AudioAgentPipeline> pipeline;
    ae_callbacks_t callbacks;
};
```

上层仅需持有 `ae_engine_t*` 指针，彻底杜绝 C++ ABI 跨编译器符号污染问题。

---

## 10. Harness 单元测试与扩展指南

Harness 提供了一套纯内存、零硬件依赖的轻量单元测试基础设施，位于 [harness_test_main.cpp](../test/harness_test_main.cpp)。

### 10.1 核心测试套件清单

Harness 维护的 12 组独立单元测试套件包括：

1. `TestMemoryStorePersistence`: 验证 Facts/Profiles/Episodes 多维持久化与原子写盘；
2. `TestExplicitMemoryHandler`: 验证口语记忆指令拦截与 TTS 确认回复；
3. `TestConversationRouter`: 验证 DST 领域追踪与端云双环路由矩阵；
4. `TestCloudBridgeMultiTurn`: 验证流式 SSE 消费与超时熔断；
5. `TestMemoryExtractor`: 验证后台多轮会话异步事实自动挖掘；
6. `TestSkillRegistryAndProgressiveDisclosure`: 验证三层渐进注入与 Advice 提取；
7. `TestCharacterRegistryAndBaymax`: 验证 `SOUL.md` 角色人设热加载与基座组装；
8. `TestEmotionPerceptorAndProsodyFusion`: 验证流式声学特征与情绪融合；
9. `TestSkillDynamicPatchAndCuratorRollback`: 验证动态微调与三振出局 `.bak` 自动快照回滚；
10. `TestHonchoAffectiveProfileAndEvolutionWorker`: 验证情绪差值复盘与 `USER.md` 心智画像沉淀；
11. `TestHarnessFullLifecycleAndBargeIn`: 验证完整门面组合装配与级联打断；
12. `TestNativeJniBridge`: 验证 C-ABI 句柄分配与跨语言安全释放。

### 10.2 运行与构建命令

在仓库根目录下运行：

```bash
# 仅构建 ae 引擎静态库与测试套件
make ae-build

# 执行包含 Harness 12 组测试在内的全量 30 组自动化测试
make ae-test
```
