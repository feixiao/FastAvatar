# `ae` 引擎伴侣认知与交互增强设计文档

> **适用范围**：`ae/`（C++17 AI Audio Engine）`avatar_harness` 与 `audio_agent` 层  
> **目标**：在不破坏现有 ≤80ms 全双工打断（Barge-in）与端云双环低延迟架构的前提下，吸收 OpenAmika 的三项核心上层设计：**Prompt Cache 友好的四层组装**、**无摘要证据记忆（Evidence Memory）**、以及**先说后做的异步工具（Post-Speech Clerk）与后台反思层（ReflectionWorker）**。

---

## 1. Prompt Cache 友好的四层组装顺序

### 1.1 问题背景
当前 `CloudBridge::BuildRequestBody` 与 `Harness::AssembleCombinedPrompt` 会将易变信息（每轮召回的记忆事实、当前分钟级时间、每轮感知到的情绪状态、动态技能片段）直接拼入 `system` 消息中。这会导致云端（OpenRouter / DeepSeek / Claude）及端侧（MNN / llama.cpp）的 Prefix KV Cache 在每轮对话后全部失效。

### 1.2 四层稳定性切分
按“变更频率从低到高”严格排序，所有每轮变化的内容只放入末尾的瞬态 `TurnEnvelope`（不落盘进 L1 `history`）：

| 层级 | 内容 | 变化频率 | 位置 |
| :--- | :--- | :--- | :--- |
| **Layer 0 (Static Prefix)** | 角色灵魂设定、发音铁律、静态技能目录 | 仅切换角色时 | `messages[0]` (`system`) |
| **Layer 1 (Session Context)** | 持久化用户画像（`ProfileItem`）、情感心智画像（`AffectiveProfile`） | 仅画像更新时 | `messages[0]` (`system`) 末尾 |
| **Layer 2 (Append-Only History)** | L1 活跃多轮对话记录（`user` / `assistant`） | 只追加不修改 | `messages[1..2N]` |
| **Layer 3 (Ephemeral Turn Envelope)** | 本轮时间、本轮检索的证据记忆、动态情绪/技能片段、后台工具刚送达结果、反思提示 `<hint>` | **每轮必变** | 仅拼接到最后一条 `user` 消息前，**不写入 L1** |

### 1.3 C++ 接口设计
- `CloudBridge.hpp` 新增 `TurnEnvelope` 结构体与 `BuildRequestBodyCacheFriendly(...)`（保留原有 `BuildRequestBody(...)` 向后兼容）。
- `Harness.hpp` 新增 `AssembleStaticSystemPrompt(bool is_edge_slm)` 与 `BuildTurnEnvelope(const std::string& query)`。

---

## 2. 无摘要证据记忆（Evidence Memory）

### 2.1 设计原则
借鉴 OpenAmika **Candidate F** 记忆模型，在现有 `MemoryStore`（`ProfileItem` + `EpisodeItem` + `MemoryFact`）基础上增加 **无摘要证据条目 `EvidenceItem`**：
1. **原话强校验（Raw Quote Verification）**：每条 `EvidenceItem` 必须同时携带 `claim`（结构化事实）与 `raw_quote`（用户原话逐字切片）。`MemoryStore::AddEvidence` 在入库前调用 `VerifyRawQuote(source_text, raw_quote)`，经空白与中英文标点归一化后校验子串存在性，不匹配直接拒收，从根源消除抽取幻觉。
2. **BM25 + 可选 `.f32` 二进制向量侧车混合召回**：
   - 文本侧采用 UTF-8 单字 + 双字（Unigram + Bigram）BM25 倒排打分，并施加自然对数时间衰减 `1 / (1 + ln(1 + age_days))`。
   - 向量侧将 `float32` 向量剥离出 `memory.json`，存入只追加的二进制侧车文件 `<memory_file>.vectors.f32`（小端序），`EvidenceItem.vector_index` 记录行号。
   - 若传入 `query_embedding` 且侧车存在对应向量，则按 `0.5 * Norm(BM25) + 0.5 * Cosine` 混合排序；纯离线无向量时自动退化为纯 BM25。
3. **持久化重试队列（`MemoryExtractor`）**：
   - 增加有界重试队列（默认最大重试 3 次，指数退避 `60s / 300s / 1200s`），避免瞬态失败导致记忆静默丢失。

---

## 3. 先说后做的异步工具（PostSpeechClerk）与后台反思层（ReflectionWorker）

### 3.1 PostSpeechClerk（先说后做 + 原话校验）
- **核心理念**：主对话环只负责以角色口吻口头回应用户（0 阻塞），对话完成后由 `PostSpeechClerk` 在后台提取工具调用。
- **安全与一致性护栏**：
  1. **不干扰主动发言与被打断轮次**：`was_interrupted == true` 或 `is_proactive == true` 的轮次绝不触发 Clerk。
  2. **原话引用校验（Quote Check）**：提取出的每个 `ToolCallRequest` 必须携带 `user_quote`，代码强校验其必须真实存在于本轮 `user_query` 中，防止模型擅自发起未授权调用。
  3. **策略门禁（`AUTO` / `CONFIRM` / `DENY`）**：`AUTO` 工具立即异步执行；`CONFIRM` 工具挂起等待用户确认；`DENY` 工具直接拦截。
  4. **防丢回流（Durable Delivery）**：执行结果进入 `PendingDeliveries`。若播报期间被用户 Barge-in 打断，结果保持未传达状态，自动注入下一轮 `TurnEnvelope.delivered_tools`。

### 3.2 ReflectionWorker（锚定 `SpeechDone` 的后台反思）
- **精准计时锚点**：静默计时器不以 LLM 文本生成结束为起点，而是严格锚定在端侧扬声器真正播完最后一帧的 `OnSpeechDone(timestamp_ms)`；一旦检测到用户开嗓（`OnUserSpeechStart()`）立即重置。
- **三态反思决策**：静默超时（`NORMAL = 30s` / `RARE = 90s` / `OFF`）后输出：
  - `SILENT`：保持安静（默认保守）。
  - `HINT`：写入 `pending_hint_`，悄悄注入下一轮 `TurnEnvelope`，微调下次回复语气。
  - `SPEAK`：触发 `on_proactive_speak` 主动搭话（标记 `is_proactive = true`，不触发记忆写入与 Clerk，杜绝自激循环）。
