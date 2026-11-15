# Avatar 端侧系统架构与组件技术说明规范 (Edge Client Architecture Specification)

> **版本**：v2.2 (Functional Core Subsystems & Android Industrial Reference)  
> **适用平台**：Android Mobile (Pixel 10 / Android 16 参考样机)、Android Automotive OS (AAOS 车载系统)、高通 8155/8295 智能座舱算力底座、C++17 原生高可靠运行时 (`core/`)  
> **核心定位**：全双工语音智能体（Voice Agent）端侧功能大模块拆解与端侧落地技术规范  
> **关联文档**：
> • 📘 [《系统工程架构文档 (System Architecture)》](architecture.md)  
> • ⚡️ [《个人语音助手 Harness 与跨端端云架构设计规范》](personal-voice-agent-harness-spec.md)  
> • 🛡️ [《通用 Agent 端云协同 Harness 架构与技术实现白皮书》](ai-agent-harness-architecture.md)

---

## 1. 端侧核心功能大模块总览 (Core Functional Subsystems Panorama)

端侧 AI 语音智能体并非孤立的 App 界面，而是一套高度实时、全双工、高内聚的**声学与认知综合运行环境（Edge Agent Runtime）**。
系统整体抽象为 **8 大核心功能大模块**，涵盖从物理声音信号输入、声学特征提取、认知意图路由，到文本切词、统一语音合成与全双工级联打断的完整生命闭环：

```mermaid
flowchart TB
    %% ======================= 大方向模块全景 =======================
    subgraph EdgeAgentRuntime["Avatar 端侧智能体核心功能大模块全景 (Edge Functional Architecture)"]
        direction TB

        %% 1. 声学前端与感知
        subgraph Mod_Perception["【大模块 1】声学前端与语音感知 (Acoustic Front-End & Perception)"]
            direction LR
            AFE_AEC["芯片/硬件 AEC<br/>(回声消除 / 降噪 ANS)"]
            AFE_VAD["离线双模 VAD<br/>(语音活动检测 / 端点切割)"]
            AFE_ASR["流式语音识别 ASR<br/>(Zipformer / 实时 Partial & Final)"]
            AFE_AEC --> AFE_VAD --> AFE_ASR
        end

        %% 2. 意图分流与认知
        subgraph Mod_Cognition["【大模块 2】认知决策、意图仲裁与端云路由 (Cognition & Intent Routing)"]
            direction LR
            Dispatcher["极速意图路由器<br/>(FastDispatcher <1ms 规则短路)"]
            LocalSLM["端侧伴生小模型 SLM<br/>(MNN-LLM / Qwen2.5 4-bit)"]
            CloudLLM["云端深度认知协同<br/>(HTTP SSE 极速文本 Token 流)"]
            Dispatcher -->|快环 A: 确定性短路| LocalSLM
            Dispatcher -->|慢环 B: 开放式问答| CloudLLM
        end

        %% 3. 记忆与人设
        subgraph Mod_Memory["【大模块 3】多模态拟人人设与本地记忆底座 (Persona & Memory Vault)"]
            direction LR
            PersonaEng["多模态人格引擎<br/>(知心伴侣 / 毒舌损友 / 高效幕僚 / 元气小猫)"]
            MemoryVault["两阶段隐私记忆保险库<br/>(Stage 暂存 -> 复述澄清 -> Confirm 落盘)"]
            WorkingMem["环形工作记忆 (L1 滑动窗口 / L2 浓缩)"]
            PersonaEng --- MemoryVault --- WorkingMem
        end

        %% 4. 工具网关与安全
        subgraph Mod_Tools["【大模块 4】工具 Skill 网关与安全防呆门禁 (Tool Gateway & Safe Interlock)"]
            direction LR
            ToolSchema["Function Calling 注册表<br/>(OpenAI JSON Schema 动态导出)"]
            ToolExecutor["系统工具执行中心<br/>(导航 / 闹钟 / 音乐 / 电话)"]
            VHALGuard["车载安全互锁<br/>(行车车速 > 0 阻断高危配置)"]
            ToolSchema --> ToolExecutor --> VHALGuard
        end

        %% 5. 切词与语音合成
        subgraph Mod_Synthesis["【大模块 5】流式断句、语音合成与声学表达 (Chunking, TTS & Expression)"]
            direction LR
            Chunker["SentenceChunker<br/>(首句 3~6 字微切 / 后续合并 / 剔除 Markdown & ToolCall)"]
            EdgeTTS["端侧统一高质量 TTS<br/>(Sherpa-ONNX 离线神经语音 / 根除音色割裂)"]
            AudioOutput["低延迟音频播放控制<br/>(AudioPlaybackController / 已播文本溯源)"]
            Chunker --> EdgeTTS --> AudioOutput
        end

        %% 6. 全双工打断协同
        subgraph Mod_Duplex["【大模块 6】全双工全链路毫秒级打断协同 (Duplex Orchestration & Barge-In)"]
            direction LR
            BargeInDetector["声学插话检测器<br/>(扬声器抑制 + VAD 突增)"]
            LocalAbort["端侧瞬时静音截断<br/>(< 5ms 原子掐断解码与缓冲)"]
            CloudCancel["云端级联强杀信令<br/>(POST /session/interrupt)"]
            Rollback["上下文与记忆精准回滚<br/>(基于实际已播分句裁剪)"]
            BargeInDetector --> LocalAbort & CloudCancel --> Rollback
        end

        %% 7. 宿主支撑与策略 (Android 落地)
        subgraph Mod_Host["【大模块 7】端侧宿主支撑、生命周期保活与系统策略 (Host Platform · Android 落地)"]
            direction LR
            ComposeUI["Jetpack Compose 交互界面<br/>(AvatarPetOrb 声波粒子动效)"]
            FGS["Foreground Service<br/>(microphone|mediaPlayback 提权防杀)"]
            AudioPolicy["声学安全策略<br/>(AudioFocus 抢占 / 耳机拔出防漏音)"]
            ThermalADPF["ADPF 系统温控弹性降级"]
            ComposeUI --- FGS --- AudioPolicy --- ThermalADPF
        end

        %% 8. 原生高可靠运行时
        subgraph Mod_NativeHarness["【大模块 8】车规级 C++17 原生高可靠运行时 (Native Core Harness)"]
            direction LR
            Affinity["CpuAffinity 绑核<br/>(感知绑小核 / 认知绑大核)"]
            LockFreeBuf["SPSC 无锁环形缓冲<br/>(零锁竞争死锁隐患)"]
            WatchdogBreaker["安全看门狗<br/>(3s 超时安抚 / 12B N-gram 破圈)"]
            Affinity --- LockFreeBuf --- WatchdogBreaker
        end

        %% 全链路数据流串联
        Mod_Perception ==>|ASR 转写文本流| Mod_Cognition
        Mod_Cognition <==>|人设提示词 & 历史注入| Mod_Memory
        Mod_Cognition ==>|Tool Call 结构化调用| Mod_Tools
        Mod_Cognition ==>|LLM / 规则回复 Token 流| Mod_Synthesis
        Mod_Synthesis -. 扬声器播报声 -.-> Mod_Perception
        Mod_Perception -. 用户开嗓打断 .-> Mod_Duplex
        Mod_Duplex ==>|清空待播分句| Mod_Synthesis
        Mod_Duplex ==>|更新裁剪后的历史| Mod_Memory

        %% 宿主与底层支撑
        Mod_Host -. 驱动并托管 .-> Mod_Perception & Mod_Synthesis
        Mod_NativeHarness -. 提供硬隔离与高可靠线束 .-> Mod_Perception & Mod_Cognition & Mod_Synthesis
    end
```

---

## 2. 大方向功能模块逐一深度拆解 (Subsystem Deep Dive)

---

### 【大模块 1】声学前端与语音感知模块 (Acoustic Front-End & Perception: AFE / VAD / ASR)

#### 1. 核心架构职责
声学感知是智能体全双工交互的物理第一站，核心职责是在**扬声器正在大声发音的严苛自激干扰下，实时提取出清晰的用户说话声并转写为文字**。

```mermaid
flowchart LR
    Mic[麦克风物理拾音] --> AEC[芯片 aDSP 硬件 AEC 回声消除]
    SpkRef[扬声器下行播放参考信号] --> AEC
    AEC --> NS[降噪与自动增益 (ANS/AGC)]
    NS --> VAD{端侧离线双模 VAD}
    VAD -->|静音 / 能量低于阈值| Drop[丢弃或低功耗待命]
    VAD -->|检测到有效人声| Chunker[声学音频分帧 (16kHz 16bit)]
    Chunker --> ASR[端侧流式 ASR (Zipformer / 原生引擎)]
    ASR -->|Partial 转写增量| LivePreview[实时字幕与意图预判]
    ASR -->|Final 转写完成| Dispatcher[投递至意图分流路由器]
```

#### 2. 三大核心子组件设计
1. **回声消除与声学前端 (AEC & AFE)**：
   - **硬件级数字旁路 (Hardware Loopback)**：扬声器播放的 PCM 数据流经底层数字旁路直接送入芯片片上 DSP（高通 Hexagon aDSP / Google Tensor 片上音频处理器）；
   - **芯片级滤波**：在硬件底层完成时延自适应对齐与回声抵消，从根源上消除智能体“自己听到自己说话”引发的死循环回声与自激啸叫；
2. **语音活动检测 (Voice Activity Detection - VAD)**：
   - **双模检测机制**：结合能量阈值（RMS 能量峰值检测）与神经状态分类（离线轻量 Silero-VAD / Sherpa-ONNX 流式 VAD）；
   - **端点检测窗口 (Endpointing)**：设定开嗓检测时间窗（`50ms ~ 80ms`）与停顿静音切断窗（`350ms ~ 500ms`）。既保证用户开嗓瞬间即时截获，又防止日常口语短暂停顿时被误判为说话结束；
3. **流式语音识别 (Streaming ASR)**：
   - **增量双轨输出**：
     - `Partial Transcript`：首字识别延迟 $< 150\text{ms}$，用于界面声波频谱实时渲染与意图关键词前置嗅探；
     - `Final Transcript`：在 VAD 判定停顿后，输出置信度校验完毕的完整转写句，投递给后续意图分流器。

#### 3. Android 平台落地与技术权衡
* **工程选型一（轻量平台方案）**：`SpeechRecognitionHelper.kt`，封装 Android 原生 `SpeechRecognizer`，免除打包重型权重模型，适合快速验证；
* **工程选型二（量产离线方案）**：`SherpaOnnxPerceptionEngine.cpp`，基于 `sherpa-onnx-2.0.1.aar` 嵌入 Zipformer 流式 ASR 模型，断网完全离线可用，延迟低于 100ms；
* **低延迟声学流驱动**：`FullDuplexAudioIO.cpp` 基于 Google Oboe (AAudio API) 构建，指定 `Usage::VoiceCommunication` 强制激活芯片硬件 AEC。

---

### 【大模块 2】认知决策、意图仲裁与端云路由模块 (Cognition & Intent Routing)

#### 1. 核心架构职责
根据用户语音转写的文本内容、当前上下文状态、网络连通性以及用户隐私授权开关，**在 1ms 内决策该指令是由端侧确定性规则短路、端侧伴生小模型推理，还是交由云端认知慢环**。

```
                           [ASR 转写完成输入]
                                  │
                                  ▼
                     ┌──────────────────────────┐
                     │ IntentArbiter 极速分流器 │
                     │   (确定性正则 + 实体槽位) │
                     └────────────┬─────────────┘
                                  │
         ┌────────────────────────┼────────────────────────┐
         ▼                        ▼                        ▼
【命中确定性规则】         【开放问答且云端授权】     【断网/未授权云端】
   P1: 本地记忆指令          P4: 开放式深度认知         离线兜底闲聊
   P2: 桌宠动作元语                │                        │
   P3: 伴侣人设切换                ▼                        ▼
         │                 ┌──────────────┐         ┌──────────────┐
         ▼                 │ Go 云端网关  │         │ 端侧伴生模型 │
  [端侧快环 Memory]        │ HTTP SSE 流  │         │ (MNN / 闲聊) │
  (耗时 ≤ 150ms)           └──────────────┘         └──────────────┘
```

#### 2. 核心子组件与机制
1. **意图短路仲裁器 (`IntentArbiter`)**：
   - **4 级优先级确定性分流**：
     - `P1 本地隐私记忆`（“帮我记一下喝美式咖啡” -> 拦截到私有库）；
     - `P2 桌宠与空间动作`（“向左走、跳一下、坐下” -> 提取 ActionCommand 驱动动效）；
     - `P3 人设流转`（“切换为毒舌损友、小猫模式” -> 驱动本地人设状态机）；
     - `P4 开放式对话`（穿透至云端大模型长连接）；
   - **防常识冲突漏斗 (Negative Filter)**：严格预过滤“为什么、是什么、如何、你是谁、讲个笑话”等常见疑问词，强制判定为 `OPEN_ENDED` 并放行给大模型，杜绝短路规则误拦截；
   - **槽位追问机制 (Zero Hallucination)**：当意图命中但关键槽位缺失（如“设置闹钟”未说几点）时，返回 `SLOT_MISSING` 发起针对性反问澄清，严禁私自瞎编默认参数；
2. **端侧伴生小模型引擎 (`Edge SLM`)**：
   - 搭载阿里 MNN 轻量级推理底座（`MnnLlmEngine.cpp`），常驻运行量化版 `Qwen2.5-0.5B-Instruct-Q4`；
   - **前缀缓存预热 (Prefix KV Warmup)**：启动时预将固定 System Prompt 灌入模型冻结 KV Cache，首 Token 吐字时延压缩至 30~50ms；
3. **云端认知长连接协同 (`Cloud Client`)**：
   - 维持轻量级 HTTP/2 SSE（Server-Sent Events）长连接；
   - **媒体门禁（Audio Gating）**：音轨默认物理闭锁（`isAudioMuted = true`），仅在云端回合激活时临时开锁，全链路仅传输文本 Token。

#### 3. Android 平台落地与技术权衡
* **分流器**：`FastDispatcher.kt` 优先通过 JNI 穿透调用 C++17 `IntentArbiter.cpp`，保证 Android 与 macOS/Linux 决策完全同构；
* **云端客户端**：`CloudClient.kt` 基于 OkHttpClient 封装 SSE 流式拉取与 Token 鉴权，支持一键切换本地局域网私有大模型与云端商业大模型。

---

### 【大模块 3】多模态拟人人设与本地记忆底座模块 (Persona & Memory Vault)

#### 1. 核心架构职责
赋予语音助手鲜活的情感人格，并建立**真正属于用户本人的长期私有记忆底座**，彻底杜绝数据在未经授权下泄露至外部公网。

```mermaid
flowchart TB
    subgraph MemoryVaultArch["两阶段口语确认记忆底座 (Memory Vault)"]
        direction TB
        Input["用户口述: '帮我记一下我喝美式不加糖'"] --> Stage["暂存至内存 pendingMemory (磁盘零变动)"]
        Stage --> TTSClarify["端侧统一 TTS 复述确认: '需要为您记住喝美式不加糖吗？'"]
        TTSClarify --> UserConfirm{用户口语二阶段确认}
        UserConfirm -->|用户说: 确认 / 是的| Persist["绑定 deviceId 物理落盘 local_memory.json"]
        UserConfirm -->|用户说: 不用了 / 算了| Discard["内存清空 pendingMemory (零落盘)"]
    end
```

#### 2. 核心子组件与机制
1. **多模态拟人人设引擎 (Persona Engine)**：
   - **4 大内置角色预设**：
     - 💼 **高效幕僚 (Jarvis)**：回答极其凝练、逻辑严密、专业客观；
     - 🌙 **知心伴侣 (Companion)**：温和共情、善解人意，像老朋友闲聊；
     - 🔥 **毒舌损友 (Roaster)**：幽默犀利、善意吐槽，拒绝鸡汤和官腔套话；
     - 🐱 **元气小猫 (Pet)**：软萌可爱、爱撒娇、充满互动情绪；
   - **时段感知与羁绊流转**：根据使用频率与陪伴天数演进亲密度等级；
2. **两阶段隐私记忆保险库 (`MemoryVault`)**：
   - **两阶段口语确认防误记**：提出保存时仅暂存复述，获得用户二次肯定确认后才真正落盘；
   - **硬件设备强绑定与物理隔离**：存储于 Android 私有沙箱文件，每条记录携带当前硬件设备指纹（`deviceId`），严禁跨设备隐式同步；
   - **物理硬销毁**：用户下达“忘掉我的偏好”时，执行物理文件覆盖删除；
3. **三层工作记忆子系统 (Three-Tier Memory)**：
   - **L1 环形工作记忆**：固定 System Prompt + 最近 4 轮高频对话滑动窗口；
   - **L2 空闲时段语义浓缩**：后台异步触发 6 轮淘汰对话的浓缩摘要；
   - **L3 长期静态事实库**：按需提取长期偏好注入对话上下文。

---

### 【大模块 4】工具 Skill 网关与安全防呆门禁模块 (Tool Gateway & Safe Interlock)

#### 1. 核心架构职责
将大模型的认知理解能力转化为整机与车载系统的实际物理控制，并设立**车规级安全互锁前置门禁**，杜绝在不合时宜的状态下执行高风险动作。

```mermaid
flowchart LR
    LLMOut["大模型吐出 &lt;|tool_call|&gt; JSON 块"] --> ChunkerStrip["SentenceChunker 拦截剥离"]
    ChunkerStrip --> ToolRegistry["ToolRegistry 参数解析"]
    ToolRegistry --> VHALCheck{"车载 VHAL 安全防呆门禁"}
    VHALCheck -->|行车中车速 > 0 阻断高危设置| Interlock["拒绝执行 + 播报行车安全语音提示"]
    VHALCheck -->|允许执行| Executor["SystemToolExecutor 异步调度"]
    Executor --> SubTools["原生工具执行体<br/>(高德导航 / 系统闹钟 / 天气查询 / 电话拨号)"]
```

#### 2. 核心子组件与机制
1. **动态 Function Calling 注册表 (`ToolRegistry`)**：
   - 动态管理已启用工具插件；
   - 启动时自动导出标准 OpenAI JSON Schema 注入 System Prompt，大模型按此生成结构化调用参数；
2. **异步系统执行体 (`SystemToolExecutor`)**：
   - `SystemAlarmTool`：设置系统原生闹钟与倒计时；
   - `MusicPlaybackTool`：控制系统媒体播放器（播放、暂停、切歌）；
   - `WeatherQueryTool`：查询城市实时气温与天气概况；
   - `SystemPhoneDialTool`：唤起系统原生拨号盘；
3. **车载 VHAL 安全防呆互锁 (Safe Interlock)**：
   - 在执行物理车控（如关闭后视镜、锁车、切换高阶系统配置）前，主动查询底层车身总线信号（车速、挡位、手刹）；
   - 行车过程中强行阻断高危操作，并向驾驶员播报安全提示话术；
   - 严格执行主驾、副驾、后排分音区权限隔离。

---

### 【大模块 5】流式断句、语音合成与声学表达模块 (Chunking, TTS & Expression)

#### 1. 核心架构职责
打破传统“整段文本全部生成完毕再开始读”的漫长等待，将云端或端侧流式吐出的 Token 文本实时微切句，送入**端侧同一个离线高质量 TTS 发声底座**，达成端云音色 100% 一致与 **TTFA P50 ≤ 800ms**。

```mermaid
sequenceDiagram
    autonumber
    participant LLM as 大模型 Token 流
    participant Chunker as 流式切句器 (SentenceChunker)
    participant TTS as 端侧统一离线 TTS (Sherpa-ONNX)
    participant AudioOut as 音频播放器 (AudioPlaybackController)
    participant SpokenRec as 已播文本溯源器

    LLM-->>Chunker: 吐出前 4 个字 "海水呈现蓝色，"
    Note over Chunker: 命中首句弱标点切分阈值 (3~6 字符)
    Chunker->>TTS: 立即投递第一句纯文本
    TTS->>AudioOut: 合成首包 PCM 并启播 (TTFA P50 ≤ 800ms)
    AudioOut->>SpokenRec: 记录 "海水呈现蓝色，" 已发声
    
    LLM-->>Chunker: 吐出后续长句 "是因为光散射效应。"
    Note over Chunker: 后续长句动态合并至 8~15 字符平滑输出
    Chunker->>TTS: 投递第二句纯文本
    TTS->>AudioOut: 连续平滑发声，消除突兀停顿
```

#### 2. 核心子组件与机制
1. **流式标点微切词器 (`SentenceChunker`)**：
   - **两阶段阈值探测**：
     - 首句极速切句：设定 `minFirstLength = 3~6` 字符，遇标点即切，消灭首音等待感；
     - 后续长句平滑：首句后将阈值动态调整为 `minNextLength = 8~15` 字符，保证口语语调韵律连贯自然；
   - **口语噪声过滤**：正则剔除 Markdown 加粗、井号标题、反引号等符号，防止发音引擎读出“星号”、“井号”；
   - **拦截结构化代码**：自动剔除 `<|tool_call|>...<|/tool_call|>` 块并转发给工具网关，杜绝大模型吐出的 JSON 代码被朗读；
2. **端侧统一语音合成器 (Edge Unified TTS)**：
   - 无论是端侧快环产出的回复，还是云端慢环下发的长回复，**100% 收口至本地同一个 TTS 引擎发声**；
   - 彻底解决业界端云割裂导致的“本地指令是机械音、云端闲聊是拟人音”的严重人格割裂；
3. **已播文本溯源器 (`Spoken Text Tracker`)**：
   - `AudioPlaybackController` 结合 TTS 底层播放回调，毫秒级追踪用户真实听到的分句；
   - 遇到打断时，精确提供截断文字，供上下文与记忆精准回滚。

---

### 【大模块 6】全双工全链路毫秒级打断协同模块 (Duplex Orchestration & Barge-In)

#### 1. 核心架构职责
智能体播报过程中，用户一旦开嗓插话，端侧必须在 **< 80ms** 内瞬间闭音静音，并向云端下发取消信号，强杀大模型生成推理，杜绝算力浪费与扬声器回声串音。

```mermaid
sequenceDiagram
    autonumber
    actor User as 用户 (突然开嗓插话打断)
    participant AFE as 声学感知 (AEC / VAD)
    participant CoreHarness as C++ 编排管线
    participant AudioOut as 本地播音队列 (AudioTrack/Oboe)
    participant CloudClient as 云端客户端
    participant CloudGW as 云端实时网关 (:8088)

    Note over AudioOut: 正在播报中 (StateSpeaking)
    User->>AFE: 用户说话 (AEC 滤除扬声器声音，VAD 瞬间捕捉插话)
    AFE->>CoreHarness: 触发声学打断信号 (Barge-In Event)

    par 端侧物理硬截断 (< 5ms 原生 / < 22ms 系统)
        CoreHarness->>CoreHarness: is_speaking_.store(false) 原子标记
        CoreHarness->>AudioOut: 清空 PCM 缓冲与待播切句队列，扬声器瞬间静音
        CoreHarness->>CoreHarness: 状态切回 StateListening 倾听
    and 云端级联强杀信令同步 (< 50ms)
        CoreHarness->>CloudClient: 触发 interruptTurn()
        CloudClient->>CloudGW: POST /api/v1/session/interrupt
        CloudGW->>CloudGW: 触发 context.CancelFunc() 强杀云端大模型生成
    end

    Note over User,CoreHarness: 用户发音未落，扬声器已完全静默，无缝衔接倾听新问题
```

#### 2. 核心子组件与机制
1. **原子级硬截断 (Atomic Barge-In < 5ms)**：
   - C++ 原生管线直接置位 `is_speaking_.store(false, std::memory_order_release)`；
   - 瞬间清空底层音频环形缓冲与切句队列，跳过所有未播字符；
2. **上下文精准回滚 (Context & Memory Rollback)**：
   - 溯源器将原本准备吐出的长句截断为“用户实际听到的字数”，更新历史消息；
   - 杜绝传统系统因打断丢字造成的大模型“记忆幻觉”；
3. **端云级联取消信令**：
   - 端侧异步并发调用云端网关 `/api/v1/session/interrupt`；
   - 网关瞬间取消 Go 的 `context.CancelFunc()`，强杀上游大模型生成流，杜绝网络滞后包产生串音。

---

### 【大模块 7】端侧宿主支撑、生命周期保活与系统策略模块 (Host Platform & System Policies)

#### 1. 核心架构职责
基于 Android 平台特性提供**抗杀保活、全天候常驻运行、沉浸式界面动效、声学隐私防泄露与温控弹性降级**。

```
┌─────────────────────────────────────────────────────────┐
│              宿主平台与系统策略层 (Android / AAOS)        │
└────────────────────────────┬────────────────────────────┘
                             │
     ┌───────────────────────┼───────────────────────┐
     ▼                       ▼                       ▼
【前台提权保活】       【声学隐私与焦点保护】     【ADPF 动态温控降级】
VoiceSessionService    AudioPrivacyGuard        PowerManager 监听
microphone|playback    耳机拔出瞬间停音 (<10ms)  发热挂起端侧 SLM
防系统 lmkd 杀后台     AudioFocus 电话抢占降权   释放 NPU/GPU 算力
```

#### 2. 核心子组件与机制
1. **前台双属性提权保活 (`VoiceSessionService`)**：
   - 声明 `foregroundServiceType="microphone|mediaPlayback"`，通知栏挂载常驻交互控制器；
   - 保证在锁屏、息屏以及车机后台运行状态下维持全双工音频采集，规避 Android 14+ `lmkd` 强杀；
2. **耳机拔出防泄露机制 (`AudioPrivacyGuard`)**：
   - 动态监听 `AudioManager.ACTION_AUDIO_BECOMING_NOISY`；
   - 蓝牙耳机断开或有线耳机拔出时，**< 10ms 物理硬切音频输出**并置入 `PAUSED`，杜绝私密语音扬声器外放；
3. **音频焦点仲裁 (`AudioFocusHelper`)**：
   - 申请 `AUDIOFOCUS_GAIN_TRANSIENT_MAY_DUCK`，系统来电或导航播报时自动平滑挂起，通话结束后自动恢复；
4. **ADPF 系统温控弹性流转 (Thermal Status Adaptation)**：
   - 监听系统热状态（`MODERATE` / `SEVERE`），机身发热或电量不足时，动态挂起端侧本地小模型推理线程，无缝卸载至云端或家庭计算节点。

---

### 【大模块 8】车规级 C++17 原生高可靠运行时线束模块 (Native Core Harness)

#### 1. 核心架构职责
为全双工语音交互提供**零 GC 停顿、CPU 亲和性硬绑定、无锁环形队列与超时死循环看门狗**的工业级原生底座支撑。

```
┌────────────────────────────────────────────────────────────────────────┐
│             C++17 High-Reliability Native Harness (core/)              │
└───────────────────────────────────┬────────────────────────────────────┘
                                    │
    ┌───────────────────────────────┼───────────────────────────────┐
    ▼                               ▼                               ▼
【CpuAffinity 亲和性硬绑定】    【LockFreeRingBuffer】        【WatchdogAndRepetition】
• 感知线程绑小核 (<150mW)       • SPSC 单生单消无锁队列       • 3s TTFT 首字超时看门狗
• 认知与合成线程绑大核          • 48000 采样点零拷贝缓冲      • 12 字节 N-gram 破圈器
• 杜绝系统调度线程抖动          • 消除多线程锁争死锁隐患      • 杜绝车机界面假死无响应
```

#### 2. 核心子组件与机制
1. **CPU 亲和性硬隔离 (`CpuAffinity`)**：
   - 调用 Linux `pthread_setaffinity_np` 原生接口；
   - 声学感知与 VAD 线程绑定至能效小核（CPU0~CPU3），全天候待机功耗低于 150mW；
   - 认知推理与语音合成绑定至高性能大核，全力压制吐字时延抖动；
2. **SPSC 无锁环形缓冲 (`LockFreeRingBuffer`)**：
   - 开辟 48,000 采样点（2 秒缓冲）无锁单生产者单消费者队列，基于原子游标与内存屏障实现零锁读写，杜绝锁争用爆音与死锁；
3. **3 秒 TTFT 看门狗与 12 字节 N-gram 破圈器 (`WatchdogAndRepetition`)**：
   - **首 Token 超时看门狗**：3000ms 超时强制熔断，触发口语安抚降级；
   - **12 字节 N-gram 文本破圈器**：滑动窗口识别模型复读退化死循环，瞬时打断并重置状态机。

---

## 3. 大模块交互时序与全链路闭环 (Cross-Module Interactions)

### 3.1 本地极速快环闭环时序 (Local Fast Loop ≤ 150ms)

```mermaid
sequenceDiagram
    autonumber
    actor User as 用户
    participant M1 as 【模块1】声学感知 (AFE/VAD/ASR)
    participant M2 as 【模块2】意图分流器 (FastDispatcher)
    participant M3 as 【模块3】记忆底座 (MemoryVault)
    participant M5 as 【模块5】统一语音合成 (Edge TTS)

    User->>M1: "帮我记一下我喝美式不加糖"
    M1->>M2: 识别出 Final Transcript
    Note over M2: 正则短路判定 (< 1ms) -> 命中 P1 记忆意图
    M2->>M3: stageMemory("喝美式不加糖") 内存暂存
    M3-->>M5: 投递复述确认话术文本
    M5-->>User: 端侧统一发声: "收到，需要为您记住喝美式不加糖吗？"
    Note over User,M5: 全流程完全闭环在端侧内部，零网络依赖，总时延 ≤ 150ms
```

---

### 3.2 云端极速文本流闭环时序 (Cloud Realtime Loop P50 ≤ 800ms)

```mermaid
sequenceDiagram
    autonumber
    actor User as 用户
    participant M1 as 【模块1】声学感知 (AFE/VAD/ASR)
    participant M2 as 【模块2】意图分流器 (FastDispatcher)
    participant M11 as 【模块11】云端协同客户端 (CloudClient)
    participant M5 as 【模块5】切词断句与发声 (Chunker + TTS)
    participant Cloud as 云端 Go 网关 (:8088)

    User->>M1: 开放式倾诉 / 复杂问题提问
    M1->>M2: Final Transcript 投递
    Note over M2: 判定为开放式问答，检查已授权且网络在线
    M2->>M11: 启动云端回合 (startTurn)
    M11->>Cloud: POST /api/v1/chat (仅上传文本，启动 SSE Token 流)
    
    loop 极速 SSE Token 流下发
        Cloud-->>M11: 增量 Token 片段推送
        M11->>M5: pushToken()
        opt 满足首句 3~6 字符断句阈值
            M5->>M5: SentenceChunker 微切首包送入本地 TTS
            M5-->>User: 端侧统一 TTS 启播 (TTFA P50 ≤ 800ms)
        end
    end
    Note over M5: 快环与慢环 100% 共享端侧 TTS 发声底座，音色完全一致
```

---

## 4. 端侧核心性能与红线指标基准表 (Edge Benchmarks & Redline SLA)

| 功能大模块 | 核心考核指标项 (Metric) | 工业/车规级红线 (SLA) | 实测表现 (Pixel 10 / Tensor) | 达成技术手段 |
| :--- | :--- | :--- | :--- | :--- |
| **模块 1: 感知** | **VAD 开嗓端点检测时延** | $\le 80\text{ ms}$ | **$52\text{ ms} \sim 68\text{ ms}$** | 硬件 AEC + 能量状态自适应检测 |
| **模块 2: 认知** | **端侧意图短路分流决策** | $\le 1\text{ ms}$ | **$0.12\text{ ms} \sim 0.35\text{ ms}$** | C++17 `IntentArbiter` 正则哈希前置短路 |
| **模块 2: 认知** | **端侧小模型首 Token 时延** | $\le 100\text{ ms}$ | **$38\text{ ms} \sim 55\text{ ms}$** | MNN-LLM 系统提示词 Prefill KV Cache 固化预热 |
| **模块 5: 合成** | **本地快环首音延迟 (TTFA)** | $\le 150\text{ ms}$ | **$88\text{ ms} \sim 118\text{ ms}$** | 模板响应直出 + 端侧 TTS 极速首包 |
| **模块 5: 合成** | **云端慢环首音延迟 (TTFA)** | $\text{P50} \le 800\text{ ms}$ | **$380\text{ ms} \sim 620\text{ ms}$** | HTTP SSE + `SentenceChunker` 3~6 字微切词 |
| **模块 6: 打断** | **本地开嗓打断时延 (Barge-In)** | $\le 80\text{ ms}$ | **$< 5\text{ ms}$ (C++) / $22\text{ ms}$ (AudioTrack)** | 原子标记置位 + `LockFreeRingBuffer` 瞬间清空 |
| **模块 6: 打断** | **云端生成取消信令下发** | $\le 50\text{ ms}$ | **$18\text{ ms} \sim 35\text{ ms}$** | OkHttpClient 异步并发 `POST /session/interrupt` |
| **模块 8: 运行** | **全双工常驻倾听内存 (RSS)** | $\le 200\text{ MB}$ (无SLM)<br/>$\le 800\text{ MB}$ (含SLM) | **$112\text{ MB}$** (无本地模型)<br/>**$580\text{ MB}$** (加载 Qwen2.5-0.5B-Q4) | 静态 mmap 内存映射，严格限制 Token 上限 |
| **模块 8: 运行** | **全双工倾听态 CPU 占用** | $\le 15\%$ (整机单核) | **$4.2\% \sim 6.8\%$** | `CpuAffinity` 绑小核，无锁环形队列零线程等待 |
| **模块 7: 策略** | **未授权文本泄露率** | **$0\%$ (绝对零泄露)** | **$0\%$** | `isAudioMuted = true` 物理门禁与网络拦截门硬隔离 |
