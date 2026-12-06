# ae Harness 架构设计

> **读者**：修改 `avatar_harness::*`、`ae.h` C ABI 或平台适配层的工程师。
> **基准**：本文所有陈述均对照 `main@67b1bf3` 源码核实；行号链接指向该版本。未实现或仅有 Mock 的部分在文中显式标注 **[未实现]** / **[Mock]**。
> **相关**：情绪感知与技能自进化的目标设计见 [self-evolving-emotion-architecture.md](self-evolving-emotion-architecture.md)（该文档描述目标态，本文描述现状）。

---

## 1. 分层与边界

```mermaid
flowchart TB
    App["平台胶水 (JNI / Swift / CGo)"] -->|"ae.h C ABI"| CAPI["ae_c_api.cpp<br/>ae_engine_t"]
    CAPI --> H["avatar_harness::Harness"]
    subgraph Harness["avatar_harness (认知与持久化)"]
        H --> Router["ConversationRouter"]
        H --> MemH["ExplicitMemoryHandler"]
        H --> Cloud["CloudBridge"]
        H --> Store["MemoryStore"]
        H --> Extractor["MemoryExtractor"]
        H --> Evo["EvolutionWorker"]
        H --> Skills["SkillRegistry"]
        H --> Chars["CharacterRegistry"]
    end
    subgraph Core["audio_agent (实时管道)"]
        Pipe["AudioAgentPipeline"]
        Mem3["ThreeTierMemory"]
        Persona["CompanionPersonaManager"]
        Pipe --- Mem3
        Pipe --- Persona
    end
    H --> Pipe
    Cloud -->|"PushCloudToken / FinishCloudTurn / AbortCloudTurn"| Pipe
    Pipe -.->|"PipelineObserver 回调"| H
    Store -.-> FS["IFileSystem"]
    Cloud -.-> HTTP["IHttpClient"]
```

| 层 | 命名空间 | 职责 | 不负责 |
| :--- | :--- | :--- | :--- |
| Core | `audio_agent` | 音频 I/O、VAD/ASR、FSM、端侧 LLM、切句、TTS 队列、打断、会话内三级记忆 | 文件、网络、跨会话持久化 |
| Harness | `avatar_harness` | 路由、云端桥接、持久化、技能/角色加载、Prompt 装配、后台抽取 | 实时音频路径 |
| C ABI | 全局 C 符号 | 句柄管理、回调转发、字符串所有权 | 业务逻辑 |

**边界规则（目标）**：Core 线程上不做磁盘或网络 I/O。**现状存在违例**，见 §11 #1。

---

## 2. 组件与所有权

全部成员为 `std::shared_ptr`，在 [Harness::Init](../src/Harness.cpp#L39-L149) 中按下表顺序创建（`pipeline_` 例外，见注）。

| 成员 | 创建点 | 依赖 | 自有线程 |
| :--- | :--- | :--- | :--- |
| `pipeline_` | 构造函数注入；为空时用 `SherpaOnnxPerceptionEngine` + **[Mock]** `MockCloudLlmEngine` + 静音 `DefaultTtsSynthesisEngine` 自建（[L27-L32](../src/Harness.cpp#L27-L32)） | — | 4 个（§3） |
| `memory_store_` | Init 第 1 步 | `IFileSystem` | 无 |
| `memory_handler_` | 第 3 步 | `memory_store_` | 无 |
| `cloud_bridge_` | 第 4 步 | `IHttpClient`、`pipeline_` | 每轮 1 个 worker |
| `memory_extractor_` | 第 5 步 | `memory_store_` | 1 个 |
| `router_` | 第 6 步 | — | 无 |
| `skill_registry_` | 第 7 步，扫描 `skills_dir` | `IFileSystem` | 无 |
| `evolution_worker_` | 第 7 步之后 | store、skills、cloud_bridge | 1 个 |
| `character_registry_` | 第 8 步，扫描 `characters_dir` | `IFileSystem` | 无 |
| `audio_device_` | 构造函数注入 | — | **[未使用]**：只保存，不调用 |

**所有权说明**

- `pipeline_` 是共享所有权：`ae_engine_t` 也持有一份（[ae_c_api.cpp:29-33](../src/ae_c_api.cpp#L29-L33)）。
- `Get*()` 访问器把所有子组件暴露给调用方，因此 Facade 不是封闭边界；调用方绕过 Harness 直接改子组件时，§4 的不变量不再成立。

---

## 3. 线程模型

| 线程 | 所属 | 职责 |
| :--- | :--- | :--- |
| 调用方线程 | 平台层 | `SubmitQuery`、`TriggerBargeIn`、`Push/PullPcm`、`Save/LoadMemory` |
| `perception_thread_` | Pipeline | VAD/ASR |
| `cognition_thread_` | Pipeline | 端侧 LLM 推理、端侧轮次完成回调 |
| `expression_thread_` | Pipeline | TTS 队列消费 |
| `idle_monitor_thread_` | Pipeline | 每 1s 检查 IDLE，触发 L2→L3 归纳（[L716-L723](../src/AudioAgentPipeline.cpp#L716-L723)） |
| `CloudBridge::worker_thread_` | Harness | 阻塞执行 `IHttpClient::StreamSSE`，逐 token 调用 `PushCloudToken` |
| `MemoryExtractor::worker_thread_` | Harness | 消费轮次队列，启发式抽事实 |
| `EvolutionWorker` 线程 | Harness | 消费轮次队列，画像抽取与技能反馈 |

**`on_turn_completed*` 会在三种线程上触发**，回调实现必须线程安全且不能阻塞：

| 触发源 | 线程 | 代码 |
| :--- | :--- | :--- |
| 端侧轮次完成 | cognition | [AudioAgentPipeline.cpp:608-612](../src/AudioAgentPipeline.cpp#L608-L612) |
| 云端轮次完成 | CloudBridge worker | [L331-L348](../src/AudioAgentPipeline.cpp#L331-L348) |
| 打断（含云端出错导致的 Abort） | 调用 `TriggerBargeIn` 的线程 | [L226-L232](../src/AudioAgentPipeline.cpp#L226-L232) |

C ABI 回调（`ae_callbacks_t`）同样在上述非调用方线程触发；平台层必须自行切回 UI 线程。

**锁**：`MemoryStore::mtx_`、`SkillRegistry::mutex_`、`ThreeTierMemory::mtx_`、Pipeline 的 `tts_mtx_` / `spoken_mtx_` / `cloud_turn_mtx_`。Harness 不持有自己的锁，`SubmitQuery` 也没有串行化，并发调用的行为未定义。

---

## 4. 生命周期与不变量

```mermaid
sequenceDiagram
    participant C as 调用方
    participant H as Harness
    participant S as MemoryStore
    participant P as Pipeline
    participant X as MemoryExtractor
    participant E as EvolutionWorker
    participant B as CloudBridge

    C->>H: Harness(fs, http, pipeline?, audio_device?)
    C->>H: SetObserver(obs)
    C->>H: Init(config)
    H->>S: Load()  (失败被忽略)
    H->>P: InjectFacts / SetOnFactAdded
    H->>H: 创建子组件, 扫描 skills / characters
    H->>P: SetObserver(包装后的 obs)
    C->>H: Start()
    H->>X: Start()
    H->>E: Start()
    H->>P: Start()  (预热前缀, 启音频流, 起 4 线程)
    C->>H: Stop()
    H->>B: Abort()
    H->>X: Stop()
    H->>E: Stop()
    H->>P: Stop()
    H->>S: Save()  (仅当 is_running_)
```

**不变量（调用方必须遵守，代码未强制）**

1. **`SetObserver` 必须在 `Init` 之前调用。** `Init` 会包装 `observer_`，把 MemoryExtractor 和 EvolutionWorker 挂进 `on_turn_completed*`。`Init` 之后再调用 [Harness::SetObserver](../src/Harness.cpp#L330-L335) 会直接覆盖包装，两个后台 worker 会静默失联。`ae_create` 当前顺序正确（[ae_c_api.cpp:87-98](../src/ae_c_api.cpp#L87-L98)）。
2. **`Init` 只能调用一次。** 重复调用会重建子组件。旧 worker 会由析构函数 `Stop()` 回收；但如果已经 `Start()`，`is_running_` 仍为 true，再次 `Start()` 会直接返回，新建的 worker 永远不会启动。
3. `Init` 恒返回 `true`，记忆文件缺失或损坏不会上报。
4. worker 的 `Stop()` 在 `is_running_` 置否后直接退出循环，**队列中未处理的轮次会被丢弃**（[MemoryExtractor.cpp:97-108](../src/MemoryExtractor.cpp#L97-L108)）。

---

## 5. 请求路由

[ConversationRouter::DecideRoute](../src/ConversationRouter.cpp#L27-L100) 按顺序命中第一条；[Harness::SubmitQuery](../src/Harness.cpp#L253-L290) 按结果分派：

| 路由 | 判定 | Harness 行为 | Prompt 装配 |
| :--- | :--- | :--- | :--- |
| `LOCAL_MEMORY` | 显式记忆指令 | `TryHandle` 写 MemoryStore → `AddTurn(query, feedback)` → `SubmitUserQuery(query)`；`TryHandle` 失败时落到末尾分支 | 无 |
| `LOCAL_PERSONA` | 人设切换 | `SubmitUserQuery`，由 `CompanionPersonaManager` 拦截 | 无 |
| `LOCAL_ACTION` | 动作指令 | `SubmitUserQuery` | 无 |
| `LOCAL_TOOL` | 确定性工具 | `SubmitUserQuery` | 无 |
| `SLOT_MISSING` | 槽位缺失 | `SubmitUserQuery` | 无 |
| `EDGE_SLM` | 离线、云禁用或兜底 | `SetSystemPrompt(AssembleCombinedPrompt(q, true))` → `SubmitUserQuery` | 端侧预算 |
| `CLOUD_GATEWAY` | 在线且云启用 | 取 `GetActiveTurns()` + `RetrieveRelevantFacts(q, 3)` + `FormatMemoryPrompt()` + 云端 Prompt → `ExecuteCloudTurnAsync` | 云端预算 |

注：`LOCAL_MEMORY` 并不直接播报 `feedback_speech`，而是把原始 query 再交给 Pipeline（见 §11 #3）。

---

## 6. Prompt 装配

[AssembleCombinedPrompt](../src/Harness.cpp#L190-L251) 按以下顺序拼接字符串：

| 段 | 来源 | 端侧 (`is_edge_slm=true`) | 云端 |
| :--- | :--- | :--- | :--- |
| 1. 基座 | 当前人设 id 命中 `CharacterRegistry` → `AssembleCharacterPrompt`；否则命中 `SkillRegistry` → `AssembleSkillPrompt`；否则 `ThreeTierMemory::GetSystemPrompt()`，再否则 `active_slot.system_prompt` | 技能基座预算 200 | 技能基座预算 1500 |
| 2. 技能目录 | `GetCompactCatalogPrompt()` | 不注入 | 注入 |
| 3. 技能建议 | `MatchTriggerWithMood(query, last_affect)` 命中且不是基座本身 → `ExtractSkillAdvice` | 预算 250 | 预算 1200 |
| 4. 当前情绪 | `GetLastAffectiveState()`，非 `NEUTRAL` 时注入 mood / arousal / valence | 同左 | 同左 |
| 5. 情感画像 | `MemoryStore::FormatAffectivePrompt()` | 同左 | 同左 |

预算单位以各 Registry 实现为准。`SOUL / USER / MEMORY / SKILL` 是概念命名，与存储的对应关系为：

| 概念 | 实际载体 |
| :--- | :--- |
| SOUL | `assets/characters/<id>/SOUL.md`（或 `soul.json`） |
| SKILL | `assets/skills/<id>/SKILL.md` |
| USER | `memory.json` → `profiles` + `affective_profile` |
| MEMORY | `memory.json` → `facts` + `episodes`，加上 Core `ThreeTierMemory` |

磁盘上**不存在** `USER.md` / `MEMORY.md` 文件。

---

## 7. 打断

[Harness::TriggerBargeIn](../src/Harness.cpp#L295-L302) 的实际执行顺序：

```mermaid
sequenceDiagram
    participant C as 调用方线程
    participant B as CloudBridge
    participant P as Pipeline
    C->>B: Abort()
    B->>B: is_active_ = false
    B->>B: http_->AbortStream()
    B->>P: AbortCloudTurn()
    P->>P: TriggerBargeIn() (仅 THINKING/SPEAKING 生效)
    Note over P: abort_flag_ = true<br/>清空 tts_queue_<br/>清空 spk_ring_buffer_<br/>RollbackLastAssistantTurn<br/>llm->RollbackTokens<br/>on_barge_in / on_turn_completed(interrupted=true)<br/>on_turn_completed_affective(start=轮次开始时情绪, end=当前情绪)<br/>state = LISTENING
    P->>P: 重置 cloud_chunker_, 停 watchdog
    B->>B: join(worker_thread_)  阻塞调用方
    C->>P: TriggerBargeIn() (此时已是 LISTENING, 空操作)
```

- 扬声器静音发生在 `join` 之前，不受 HTTP 拆连耗时影响；但**调用方线程会阻塞到 `StreamSSE` 返回**，耗时取决于 `IHttpClient::AbortStream` 的实现。
- 只有 Pipeline 处于 THINKING 或 SPEAKING 时才执行打断；在 IDLE 或 LISTENING 下调用是空操作。
- 云端**传输失败**不走这条路径，见 §10。

---

## 8. 持久化

**文件**：`<GetAppDataDir()>/memory.json`（[MemoryStore.cpp:159-179](../src/MemoryStore.cpp#L159-L179)）。

```json
{
  "facts":    [{ "fact_text": "", "created_at_ms": 0 }],
  "profiles": [{ "category": "", "key": "", "value": "", "updated_at_ms": 0 }],
  "episodes": [{ "summary": "", "tags": [], "created_at_ms": 0 }],
  "affective_profile": {
    "preferred_persona_on_sad": "",
    "stressors": [], "anti_patterns": [], "soothing_anchors": []
  }
}
```

- **无 schema 版本字段**，结构变更没有迁移路径。
- **原子替换**：[PosixFileSystem::WriteFile](../src/platform/PosixFileSystem.cpp#L50-L82) 写同目录唯一临时文件 `<path>.tmp.<pid>.<seq>` → `fsync` → `rename` → `fsync` 目录。读者只会看到旧文件或完整新文件；失败时删除临时文件并返回 false。`IFileSystem::WriteFile` 的契约要求所有实现提供同样保证。
- **写入方**（均调用 `Save()`）：
  - `MemoryExtractor` 线程：本轮抽取结果，以及 `RequestSave()` 合并的请求（[MemoryExtractor.cpp:98-149](../src/MemoryExtractor.cpp#L98-L149)）
  - `EvolutionWorker` 线程（[EvolutionWorker.cpp:191, 230](../src/EvolutionWorker.cpp#L191)）
  - 调用方线程：`ExplicitMemoryHandler`、`Stop()`、`ae_save_memory`

  Core 线程不写盘：`SetOnFactAdded` 回调（可能在 idle 线程、且持有 `ThreeTierMemory` 锁时触发）只做 `MemoryStore::AddFact` + `MemoryExtractor::RequestSave()`（[Harness.cpp:50-59](../src/Harness.cpp#L50-L59)）。`Stop()` 之后未执行的请求由 `Harness::Stop` 末尾的 `SaveMemory()` 兜底。

  `Save()` 持 `save_mtx_` 完成“`ToJson()` 快照 + `WriteFile`”，多个写者串行落盘，后落盘的快照不会比先落盘的旧。锁序 `save_mtx_ → mtx_`。
- **技能快照**：`ApplySkillPatch` 写入前先把原文件备份为 `SKILL.md.bak`（[SkillRegistry.cpp:318-319](../src/SkillRegistry.cpp#L318-L319)），只保留一份。

---

## 9. 后台 worker

两个 worker 订阅不同的回调，但都对 `user_query` 调用 `MemoryExtractor::ExtractHeuristicFacts`。事实写入靠 `AddFact` 文本去重，所以不会重复入库，只是重复计算。

| | `MemoryExtractor` | `EvolutionWorker` |
| :--- | :--- | :--- |
| 订阅 | `on_turn_completed` | `on_turn_completed_affective` |
| 事实 | `AddFact` | `AddFact` + `SetProfile` |
| 情感画像 | — | 关键词前缀匹配 → `stressors` / `anti_patterns` / `soothing_anchors`（[L96-L127](../src/EvolutionWorker.cpp#L96-L127)） |
| 技能反馈 | — | `RecordSkillOutcome(skill, ΔV, interrupted)`，`ΔV = affect_end.valence − affect_start.valence` |

**技能演进规则（全部为本地启发式，零 LLM 调用）**

- 触发条件（[L129-L148](../src/EvolutionWorker.cpp#L129-L148)，以及 L196 的计数）：query 含纠错关键词，或 `ΔV ≥ 0.50` / `ΔV ≤ -0.40`，或累计 5 轮。
- `ExecuteCloudSkillReview` 名字里有 Cloud，但**不调用 `CloudBridge`**。它只解析“以后（你）遇到这种情况要…”后面的文本：当前有激活技能时 `ApplySkillPatch`，否则写入 `soothing_anchors`。**云端技能蒸馏 [未实现]**。
- Curator（[SkillRegistry.cpp:401-450](../src/SkillRegistry.cpp#L401-L450)）：`interrupted` 或 `ΔV < -0.30` 计一次负反馈，连续 3 次回滚到 `.bak`；闲置 14 天降级，30 天归档。
- `affect_start` 由 Pipeline 在轮次开始时采样（cognition 线程出队 query / `StartCloudTurn`），`affect_end` 在完成或打断时采样，经 `on_turn_completed_affective` 一并上报。打断时 `NotifyBargeIn` 先于 `affect_end` 采样，因此打断对情绪的影响计入 ΔV。
- `active_skill_id` 由 `MatchTrigger(user_query)` **在轮次完成后**重新计算，不一定是本轮实际注入的技能（§6 用的是 `MatchTriggerWithMood`）。

---

## 10. 失败语义

| 场景 | 当前行为 |
| :--- | :--- |
| `memory.json` 缺失或损坏 | `Load` 返回 false，`Init` 忽略，以空记忆运行 |
| 云端首 token 超过 3s | watchdog 置 abort 后调用 `EnqueueTtsSentence(兜底话术)`，但 `EnqueueTtsSentence` 在 abort 置位时直接丢弃，**兜底话术实际不会播报**（见 §11 #11） |
| 云端 SSE `on_error` / `StreamSSE` 返回 false | `FailCloudTurn`（[AudioAgentPipeline.cpp:368-391](../src/AudioAgentPipeline.cpp#L368-L391)）：停 watchdog，丢弃未成句 token，已入队句子继续播报；已送出的部分写入 L1 历史；**不上报 `on_turn_completed*`、不触发 `on_barge_in`**；TTS 队列为空时回到 LISTENING。不降级到端侧 |
| N-gram 重复 | 同 watchdog：置 abort 后兜底话术被丢弃 |
| 技能 patch 写盘失败 | `ApplySkillPatch` 返回 false，调用方忽略 |
| `IHttpClient` 未实现 `AbortStream` | 打断时 `join` 阻塞到流自然结束 |

---

## 11. 已知缺陷

| # | 问题 | 位置 | 影响 |
| :--- | :--- | :--- | :--- |
| 1 | ~~Core 线程同步写盘~~ 已修复：回调只 `RequestSave()`，由 `MemoryExtractor` 线程落盘 | §8 | — |
| 2 | ~~ΔV 基线恒为默认值~~ 已修复：Pipeline 采样 `affect_start` 随事件上报 | §9 | — |
| 3 | ~~`LOCAL_MEMORY` 不播报确认语，query 二次进入 Pipeline~~ 已修复：`SpeakDirect` 直通 TTS 并同步状态 | [Harness.cpp](../src/Harness.cpp) | — |
| 4 | ~~云端网络错误被记为打断~~ 已修复：传输失败走 `FailCloudTurn` | §10 | — |
| 5 | ~~`Init` 后调用 `SetObserver` 会覆盖级联~~ 已修复：`SetObserver` 重新编织 worker 级联 | [Harness.cpp](../src/Harness.cpp) | — |
| 6 | ~~`memory.json` 写入非原子，且多线程并发写~~ 已修复：tmp + fsync + rename，`Save()` 串行化 | §8 | — |
| 7 | ~~`RollbackTokens(spoken_so_far.size())` 传的是 UTF-8 字节数，不是 token 数~~ 已修复：改为 `AudioAgentPipeline::EstimateTokenCount(spoken_so_far)` 按 UTF-8 码点与词片估算 token | [AudioAgentPipeline.cpp](../src/AudioAgentPipeline.cpp) | — |
| 8 | ~~`ThreeTierMemory::GetSystemPrompt()` 无锁返回引用~~ 已修复：加锁返回深拷贝值 | [ThreeTierMemory.hpp](../include/ThreeTierMemory.hpp) | — |
| 9 | ~~C ABI 写死 `MockHttpClient`~~ 已修复：`ae_create` 接入真实可中断 `PosixHttpClient` | [ae_c_api.cpp](../src/ae_c_api.cpp) | — |
| 10 | CPU 亲和性绑定未接入：`CpuAffinity` 只在测试中调用 | `src/` 无调用点 | 头文件注释中的大小核绑定不成立 |
| 11 | ~~watchdog / N-gram 兜底话术被丢弃~~ 已修复：`EnqueueTtsSentence` 支持 `force=true` 直通 | [AudioAgentPipeline.cpp](../src/AudioAgentPipeline.cpp) | — |
| 12 | ~~C ABI `audio_agent_pipeline_abort_cloud_turn` 只有打断语义，没有对应 `FailCloudTurn` 的入口~~ 已修复：新增 `ae_fail_cloud_turn` / `audio_agent_pipeline_fail_cloud_turn` 与 `ae_abi_version` | [ae_c_api.cpp](../src/ae_c_api.cpp) | — |

---

## 12. 平台抽象

| 接口 | 方法 | 现有实现 |
| :--- | :--- | :--- |
| [IFileSystem](../include/platform/IFileSystem.hpp) | `ReadFile`、`WriteFile`、`FileExists`、`CreateDirectories`、`GetAppDataDir` | `PosixFileSystem`（macOS / Linux / Android NDK 通用；Android 由上层传入 `filesDir`） |
| [IHttpClient](../include/platform/IHttpClient.hpp) | `Post`、`StreamSSE(url, headers_json, body, on_token, on_done, on_error)`、`AbortStream` | `PosixHttpClient`（原生 POSIX Socket + chunked/coalesced SSE + 线程安全 `shutdown` 瞬时打断，已接入 `ae_create`）；测试用 `MockHttpClient` |
| [IAudioDevice](../include/platform/IAudioDevice.hpp) | `StartCapture(cb)`、`StopCapture`、`StartPlayback(rate)`、`StopPlayback`、`WritePlaybackPcm` | 无实现，Harness 也不调用；音频实际走 Pipeline 内部的 `FullDuplexAudioIO`（macOS `VoiceProcessingIO` / Android Oboe） |

新增 `IHttpClient` 实现的要求：`StreamSSE` 在 CloudBridge worker 线程上阻塞调用；`AbortStream` 必须能从其他线程让 `StreamSSE` 尽快返回（见 §7）；`on_done` / `on_error` 二者恰好调用一次。

---

## 13. C ABI

定义见 [ae.h](../include/ae.h)，实现见 [ae_c_api.cpp](../src/ae_c_api.cpp)。

- **句柄**：`ae_create` → `ae_start` → `ae_stop` → `ae_destroy`。`ae_create` 内部已完成 `SetObserver` + `Init`。
- **字符串所有权**：所有返回 `char*` 的函数（`ae_get_all_facts_json`、`ae_get_memory_prompt`、`ae_arbitrate_intent`、`ae_dispatch_intent*`、`ae_assemble_prompt`）返回 `malloc` 分配的内存，调用方必须用 `ae_free_string` 释放。
- **回调线程**：见 §3，不保证在调用方线程。`user_data` 的生命周期必须覆盖到 `ae_destroy` 返回。
- **配置缺口**：`ae_config_t` 不含 `skills_dir` / `characters_dir`，`Init` 使用相对 cwd 的默认值 `assets/skills`、`assets/characters`；需要显式调用 `ae_load_skills` / `ae_load_characters`。
- **兼容符号**：`audio_agent_pipeline_*`、`harness_*` 为旧 API 别名。
- **版本**：没有 ABI 版本查询函数 **[未实现]**。

---

## 14. 性能数据

`./ae/build/ae_bench` 实测（Apple Silicon，2026-11-18，Mock 引擎）：

| 指标 | 结果 |
| :--- | :--- |
| Ring buffer | 22.34 ns/op |
| Intent arbiter | 8.76 µs/query |
| Sentence chunker | 0.02 µs/token |
| Barge-in（CPU 侧） | 0.10 µs/interrupt |
| Pipeline turnaround（Mock LLM/TTS） | 34.16 µs/turn |

Barge-in 数值只覆盖 `TriggerBargeIn` 的 CPU 路径，不含硬件播放缓冲排空、云端拆连和真实模型。端到端声学延迟**未测量**。

---

## 15. 测试

[harness_test_main.cpp](../test/harness_test_main.cpp) 包含 12 个 Harness 测试，均为纯内存或临时目录，不依赖硬件：

`TestMemoryStorePersistence`、`TestExplicitMemoryHandler`、`TestConversationRouter`、`TestCloudBridgeMultiTurn`、`TestMemoryExtractor`、`TestHarnessEndToEnd`、`TestHarnessCApi`、`TestSkillRegistryAndDynamicSkills`、`TestCharacterRegistryAndSoulEngine`、`TestEmotionPerceptorAndProsodyFusion`、`TestSkillDynamicPatchAndCuratorRollback`、`TestHonchoAffectiveProfileAndEvolutionWorker`

```bash
make ae-test                 # 30 个套件（18 Core + 12 Harness）
./ae/build/ae_bench          # §14 性能数据
```

§11 中的 #2、#3、#4、#5、#6 目前没有测试覆盖。
