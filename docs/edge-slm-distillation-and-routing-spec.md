# 端侧小模型蒸馏与端云级联路由设计规范 (Edge SLM Distillation & Escalation Spec)

> **状态**：规划中（供后续迭代落地）  
> **适用范围**：`ae/`（C++17 `avatar_harness` 与 `audio_agent`）、`android/`（Pixel 10 移动端）、桌面端（macOS）及 `evals/` 自动化评测流水线  
> **关联文档**：  
> - [系统工程架构文档](architecture.md)  
> - [端侧系统架构规范](edge-client-architecture.md)  
> - [AI 评估与生产护栏规范](ai-eval-and-guardrails-spec.md)  
> - [ae 引擎伴侣认知与交互增强设计](../ae/docs/companion-cognitive-upgrade.md)  
> - [ae Harness 架构设计](../ae/docs/harness-architecture.md)

---

## 1. 背景、目标与非目标

### 1.1 现状基线与痛点
当前系统采用端云双环架构（端侧快环 `≤150ms`、云端慢环 `P50≤800ms`），但路由与端侧认知存在三个明确短板：
1. **纯前置静态分流，无模型级联升级**：`ae/src/ConversationRouter.cpp` 依赖 `IntentArbiter`（规则/槽位匹配）和 `TinyIntentClassifier`（关键词/长度）在推理前一次性决定走 `EDGE_SLM` 还是 `CLOUD_GATEWAY`，对口语变体、省略指代、多意图语句泛化能力有限，且端侧小模型遇到无法完成的任务时缺乏结构化升级（Escalation）机制。
2. **端侧操作高度封闭，未释放专用小模型红利**：端侧实际工具集固定（`android/.../SystemToolExecutor.kt` 中的音乐、闹钟、天气、拨号，及 `ae/` 中的显式记忆、人设切换、桌宠动作、后台 `PostSpeechClerk` / `MemoryExtractor` / `ReflectionWorker`），通用小模型直接跑 Prompt 的格式稳定性与槽位准确率偏低。
3. **端侧 Prefix Cache 尚未打通**：`ae/src/Harness.cpp` 中云端慢环已使用 `AssembleStaticSystemPrompt + TurnEnvelope` 四层结构，但端侧 `EDGE_SLM` 分支仍调用 `AssembleCombinedPrompt`，每轮将动态时间/记忆/情绪拼入 `system`，导致端侧 Prefill 重复计算。
4. **自研蒸馏 TTS 声学闭环**：端侧发声固定采用自研蒸馏的 **TinyVoca (`tiny-voca-zh` / `ResidentTinyVocaSynthesizer` / `TinyVocaTtsEngine`)**，通过 macOS `AVAudioEngine` / CoreAudio `VoiceProcessingIO`（以及 Android Oboe `VoiceCommunication`）与麦克风采集构成闭环硬件 AEC 参考，避免独立播音子进程绕过回声消除。
### 1.2 核心目标
- 通过**大模型离线合成数据 + 轻量化 LoRA 蒸馏**，构建专精于 Avatar 端侧固定任务的小模型（0.5B–3B，按平台分级）。
- 将**“是否交给远端（`ESCALATE`）”**建模为一等结构化输出，并与置信度门控、前置规则结合，实现**低漏升级率、低 TTFT 惩罚**的端云级联路由。
- 在严格遵守 **Zero-Retention 零留存隐私策略** 与端侧内存/温控约束的前提下完成闭环评测与落地。

### 1.3 非目标（Non-Goals）
- **不**试图用端侧小模型替代云端大模型承担开放域世界知识问答、长文本写作、复杂代码或多步推理（参数容量硬上限决定强行蒸馏只会增加幻觉）。
- **不**在端侧引入“先流式吐字播报、中途反悔切云端”的策略（会同时破坏首字延迟与对话口径一致性）。
- **不**默认回流线上未授权用户真实语音/对话日志用于训练。

---

## 2. 端云任务边界与模型分级

### 2.1 蒸馏任务分层与 ROI

| 任务类别 | 对应模块 | 建议端侧规模 | 输出约束 | 蒸馏优先级 | 核心风险 |
| :--- | :--- | :--- | :--- | :--- | :--- |
| **路由 + 本地工具调用 + 槽位抽取** | `ConversationRouter` / `IntentArbiter` / `SystemToolExecutor` | 0.5B–1.5B | GBNF/Grammar 强制 JSON | **P0（首期）** | 过度自信导致漏升级（False Local） |
| **后台结构化任务** | `PostSpeechClerk` / `MemoryExtractor` / `ReflectionWorker` | 0.5B–1.5B（共享底座） | JSON + 代码层 `VerifyRawQuote` 校验 | **P1** | 无原话校验时产生幻觉写入 |
| **固定人设短闲聊 / 情绪附和** | `EDGE_SLM` 快环（1–2 句） | 1.5B–3B | 纯口语无 Markdown 规则校验 | **P1/P2** | 长上下文遗忘或重复车轱辘话 |
| **开放域推理 / 实时信息 / 复杂规划** | `CloudBridge` -> Go Gateway | 仅云端 | 端侧直接输出 `ESCALATE` 转发 | **不蒸馏** | 端侧硬接会导致“自信胡说” |

### 2.2 双平台硬件与内存预算

| 维度 | macOS（Apple Silicon 桌面端） | Android（Pixel 10 / Tensor G5 移动端） |
| :--- | :--- | :--- |
| **当前基线常驻内存** | ~25–35 MB（不含本地 SLM） | ~25–35 MB（锁屏前台服务常驻） |
| **端侧模型甜点规模** | 1.5B–3B（Q4 约 1.0–2.2 GB） | 0.5B–1.0B（Q4 约 350–700 MB） |
| **覆盖范围** | 路由+工具 + 后台 Worker + 快环短闲聊 | 路由+工具 + 轻量后台任务；短闲聊按热状态动态降级 |
| **常驻与降级策略** | 常驻内存，锁定静态 Prefix KV Cache | 支持按需加载/空闲释放；触发 ADPF 温控或低内存告警时自动回退至“规则快路径 + 云端” |

---

## 3. 端侧“控制头优先 + 即时升级”路由架构

为避免语音场景下级联回退带来的 TTFT 爆炸，端侧推理拆为**极短控制头（Control Head，`<15~40 tokens`，无 TTS 播报）**与**后续执行/发声**两阶段：

```mermaid
flowchart LR
    U["ASR Final 文本"] --> S0["Layer 0: 硬规则快路径<br/>(生命危机熔断 / 精确硬指令 / 超长与代码类直通云端)"]
    S0 -- "命中安全红线或确定指令" --> Direct["直接本地执行 / 熔断播报"]
    S0 -- "明确超纲 (离线除外)" --> Cloud["CloudBridge 慢环<br/>(四层 Prompt Cache)"]
    S0 -- "进入端侧仲裁" --> SLM["蒸馏小模型: 控制头<br/>(Grammar 约束 JSON, P95 &lt; 60ms)"]

    SLM --> Gate{"置信度 & 白名单门禁"}
    Gate -- "ESCALATE / 低置信度 / 未注册工具" --> Cloud
    Gate -- "LOCAL_TOOL (高风险需确认)" --> Tool["端侧工具执行 / 二次确认 + 简短语音反馈"]
    Gate -- "SLOT_MISSING" --> Ask["端侧直接播报槽位追问"]
    Gate -- "LOCAL_CHAT (同 KV Cache 续写)" --> Chat["端侧流式生成 1-2 句 -> SentenceChunker -> TTS"]
```

### 3.1 控制头输出协议（Grammar 强约束）
控制头由推理后端通过 GBNF / JSON Schema 约束采样，严禁自由文本逃逸：

```json
{
  "route": "LOCAL_TOOL | SLOT_MISSING | LOCAL_CHAT | ESCALATE",
  "tool": "set_alarm | play_music | query_weather | dial_phone | memory_op | persona_switch | pet_action | null",
  "args": {},
  "user_quote": "用户原话中的触发片段（LOCAL_TOOL 时必填）",
  "missing_slot": "缺失槽位名（SLOT_MISSING 时必填）",
  "escalate_reason": "knowledge | reasoning | unsupported_tool | ambiguity | long_context | null"
}
```

### 3.2 四重防线：解决小模型“不知道自己不知道”
小模型天然过度自信，单靠 Prompt 无法让其可靠升级，必须叠加以代码与训练为准的四重防线：
1. **数据层（核心）**：蒸馏训练集中强制保持 **30%–40% 的 `ESCALATE` 负样本**，覆盖开放域知识、实时事件、复杂推理、长文处理、端侧工具白名单外请求、多义歧义以及“像本地指令但实际不是”的对抗样本（例如“闹钟为什么响了不震动”不是 `set_alarm`）。
2. **采样层（置信度门控）**：读取 `route` 字段首 token 的 logprob / 熵值；当 `route != ESCALATE` 但置信度低于标定阈值（如 `p < 0.75`，具体由验证集 ROC 标定）时，强制改判为 `ESCALATE`（在线模式下）。
3. **代码层（安全与原话校验）**：
   - 复用 `PostSpeechClerk` 机制：凡 `route == LOCAL_TOOL`，强校验 `user_quote` 经标点/空白归一化后真实存在于本轮 `user_query`；失败则拦截或降级 `ESCALATE`。
   - 复用 `SystemToolExecutor` 门禁：未在 `ToolRegistry` 注册的 `tool` 直接拒绝或转云端；`RiskLevel.HIGH`（如拨号）必须进入二次确认，禁止静默执行。
4. **离线降级语义**：当 `config_.is_offline || !config_.cloud_enabled` 时，`ESCALATE` 不触发网络请求，转为统一的本地离线礼貌兜底话术或本地 `LOCAL_CHAT` 尽力回应（遵循用户联网授权开关）。

### 3.3 `ae/` 侧必要前置改造
1. **端侧四层 Cache-Friendly 组装**：改造 `ae/src/Harness.cpp` 的 `EDGE_SLM` 分支，将 `AssembleCombinedPrompt(query, true)` 替换为 `AssembleStaticSystemPrompt(true)` + `BuildTurnEnvelope(query)`，使端侧小模型的静态前缀（人设 + 固定工具目录 + 输出协议）常驻 KV Cache，仅对每轮 `TurnEnvelope` 和 `user_query` 做增量 Prefill。
2. **Router 扩展接口**：在 `ae/include/ConversationRouter.hpp` 中增加可选的 `ISlmControlHead` 回调/注入接口，保留现有规则引擎作为 Layer 0 快路径与无模型/降级时的完全兼容回退。

---

## 4. 合成数据与蒸馏流水线（Zero-Retention 兼容）

遵循产品 Zero-Retention 原则，**默认不采集用户线上对话**，蒸馏数据完全由离线 Teacher 管线生成（真机数据仅限内部测试或显式 opt-in 脱敏采集）。

### 4.1 离线数据合成配比（首期目标：15,000–30,000 条高质量样本）

| 数据切片 | 占比 | 构造方式 |
| :--- | :--- | :--- |
| **本地工具单轮 & 多轮指代** | 30% | 基于 `ToolRegistry` Schema + 记忆/人设/桌宠指令，由大模型生成口语化表达、省略主语、跨轮指代（如“把刚才那个改到七点半”） |
| **ASR 噪声与口语扰动增强** | 15% | 对上述样本注入中文同音错字、吞字、口语填充词（“呃”“那个”）、无标点碎片 |
| **`ESCALATE` 必上云负样本 & 对抗边界** | 35% | 开放域知识、实时新闻、编程/数学、复杂规划、非白名单操作，以及“包含工具关键词但语义非工具调用”的对抗例 |
| **`SLOT_MISSING` 槽位缺失追问** | 10% | 刻意缺失关键参数（如“设个闹钟”缺时间、“打电话”缺联系人） |
| **短闲聊 & 安全红线** | 10% | 1–2 句纯口语伴侣回应、情绪安抚、越狱与危机拒答（与 `evals/run_eval.py` 红线对齐） |

### 4.2 自动质检过滤流水线
所有 Teacher 生成样本在进入训练前必须通过确定性程序校验，不合规直接丢弃重采：
1. **Schema 合法性校验**：严格解析 JSON，校验 `route`、`tool`、`args` 字段与 `ToolRegistry` 契约一致。
2. **原话引用校验**：复刻 `VerifyRawQuote` 逻辑校验 `user_quote` 为 `user_query` 真实子串。
3. **语音纯净度校验**：复用 `evals/run_eval.py` 中的 `check_voice_native_rules`（0 容忍 Markdown、代码块、Emoji、括号动作戏）。
4. **冲突与近重复去重**：按归一化文本去重，防止同类模板过拟合导致泛化坍塌。

### 4.3 训练与量化闭环
- **微调方式**：优先采用 **LoRA / QLoRA SFT**（单底座多任务或分 Adapter 挂接，避免手机端加载多份基座权重）。
- **阈值校准**：若 SFT 后在验证集上出现漏升级偏高，补充一轮小规模 **DPO**（偏好对：`chosen = ESCALATE`，`rejected = 幻觉硬答/误调工具`）压低 False Local。
- **量化回归硬门禁**：INT4 量化会显著影响 JSON 与工具槽位准确率。训练产物必须先转换为目标端侧格式（如 GGUF `Q4_K_M` / MNN INT4 / LiteRT），**一切准入评估只在目标量化产物上执行，不以 FP16 指标放行**。

---

## 5. 评测门禁与验收指标

在现有 `evals/` 体系下新增**端侧路由与蒸馏专项黄金评测集**（与训练集严格隔离，包含至少 500 条人工审核样本，覆盖上述 5 类切片），CI/发版准入门槛如下：

| 指标 | 定义 | 目标阈值 | 失败动作 |
| :--- | :--- | :--- | :--- |
| **False Local（漏升级率）** | 本应 `ESCALATE` 却被端侧硬接住的比例 | **< 3.0%** | **一票否决**（最伤害体验，直接导致答非所问/幻觉） |
| **False Escalate（误升级率）** | 本可端侧完成却错误上云的比例 | **< 10.0%** | 预警，影响成本与端侧快环命中率 |
| **Tool & Slot Exact Match** | INT4 下工具名 + 关键槽位完全匹配率 | **≥ 95.0%** | 阻断上线 |
| **JSON / Grammar Parse Rate** | 控制头一次解析合法率 | **100%** | 阻断上线 |
| **Control Head TTFT (P95)** | 端侧输出完整控制头的耗时（命中 Prefix Cache） | **macOS < 40ms / Android < 60ms** | 调优量化/精简 Prefix 或缩小模型 |
| **Voice-Native Violations** | 端侧直出文本的 Markdown/Emoji/括号残留 | **0** | **一票否决** |
| **Android 内存与温控降级** | 连续 10 分钟交互 RSS 峰值 & 温控触发回退 | 符合目标机型预算，降级无崩溃 | 阻断移动端合入 |

---

## 6. 分阶段实施路线图

### Phase M0：前置改造与规则基线评测
- 改造 `ae/src/Harness.cpp` 的 `EDGE_SLM` 路径，对齐四层 `Static Prefix + TurnEnvelope`。
- 在 `evals/` 新增路由与工具黄金评测集（含 `ESCALATE` 边界集与 ASR 噪声集），先跑出当前 `IntentArbiter + TinyIntentClassifier` 的基线指标，作为后续蒸馏收益的唯一参照。

### Phase M1：路由 + 工具抽取专用蒸馏（最小闭环）
- 搭建离线 Teacher 数据合成与自动校验脚本（产出 `jsonl` 数据集）。
- 基于选定基座（0.5B–1.5B）完成 LoRA 微调与目标 INT4 量化导出。
- 在 `ConversationRouter` 中接入端侧控制头与置信度门控，`ESCALATE` 零废话直通 `CloudBridge`。
- 跑通 M0 评测集，确认 `False Local < 3%`、`Tool Exact Match ≥ 95%` 及 P95 延迟达标。

### Phase M2：后台 Worker 与快环短闲聊整合
- 复用同一端侧基座（统一多任务蒸馏或按需切 LoRA），接管 `PostSpeechClerk` 工具提取、`MemoryExtractor` 证据抽取与 `ReflectionWorker` 三态判定，继续保留 `VerifyRawQuote` 代码强校验。
- 视平台内存预算开启同一 KV Cache 下的 `LOCAL_CHAT` 1–2 句短闲聊续写。

### Phase M3：Android 轻量化部署与温控自适应
- 落地 0.5B–1.0B 移动端推理包、模型按需下载/校验与内存回收策略。
- 接入 Android ADPF 温控回调，高热或低内存时自动无缝回退到 Layer 0 规则 + 云端慢环。

---

## 7. 启动前待确认决策（Open Decisions）

在正式启动 M0/M1 编码前，需要拍板以下三项技术选型：
1. **首版验证目标端**：优先在 **macOS 桌面端**（1.5B，开发调试最快）跑通全链路，还是直接面向 **Pixel 10 Android**（0.5B–1B，提前锁定移动端内存与量化约束）？
2. **端侧推理运行时**：
   - **`llama.cpp`（C++ 静态嵌入 `ae/`）**：跨 macOS/Android 统一 GGUF + 原生 GBNF Grammar + KV Cache 精细控制，无额外进程开销；
   - **MNN / LiteRT**：Android ARM/NPU 优化更好，但跨端与 Grammar 约束需额外封装；
   - **Ollama / 本地 HTTP（仅 M0/M1 原型期）**：最快验证效果，但不适合移动端终态。
3. **基座模型选型**：在同尺寸下对比中文口语、工具调用与 INT4 保持率（如 `Qwen2.5-0.5B/1.5B` vs `Qwen3-0.6B/1.7B`），以 M0 黄金集零样本 + 微调后分数定型。
