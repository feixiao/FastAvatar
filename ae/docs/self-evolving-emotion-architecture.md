# ae 自进化与情绪感知架构设计规范 (Hermes-Aligned Architecture)

> **文档定位**：本规范定义了 `ae` (Avatar Engine / Harness) 对齐 **Hermes Agent** 核心机制（自主进化技能、四层记忆模型、渐进式披露、Curator 策展生命周期）并深度整合**多模态流式情绪感知**的系统架构、数据契约、运行时调度与安全防护规范。  
> **核心原则**：
> 1. **零新增大模型体积**：通过流式声学韵律特征 + 文本情绪锚点 + 交互行为融合，实现 $<1.5\text{ms}$ 零显存开销情绪感知。
> 2. **双环协同自进化**：端侧快环消费技能（$<150\text{ms}$），云端慢环异步静默复盘蒸馏技能（后台 Daemon 线程）。
> 3. **闭环防劣化机制**：以用户情绪效价差值（$\Delta\text{Valence}$）与打断率（Barge-in）为强化信号，实行“三振出局”自动回滚快照。
> 4. **陪伴型防人格割裂（去动态新建技能）**：绝不动态凭空创建散碎新技能。自进化全面收敛为“心智画像生长（`USER.md`）+ 记忆沉淀（`MEMORY.md`）+ 既有人格局部微调（`patch_skill`）”。

---

## 1. 架构对比与对齐矩阵

| 维度 | Hermes Agent (CLI / Code) | 当前 `ae` (v1.0) | 升级后 `ae` (v2.0) |
| :--- | :--- | :--- | :--- |
| **技能格式** | `~/.hermes/skills/*/SKILL.md` (agentskills.io 开放标准) | `assets/skills/*/SKILL.md` / `skill.json` | 兼容 `SKILL.md`，扩展端侧极简切片 `edge_prompt` 与版本快照 `.bak` |
| **技能加载策略** | **渐进式披露 (Progressive Disclosure)**：仅注入单行摘要，按需 `skill_view` | 启动时全量解析加载，口语触发词匹配 | **三层渐进注入**：目录索引 (<100 tokens) $\rightarrow$ 动态提取微规则建议 (<250 tokens) |
| **自进化触发源** | $\ge 5$ 次工具调用、错误恢复、用户显式纠错 | 仅静态加载，无自动进化能力 | **双触发驱动**：① 任务流转（复杂交互/纠错）；② **用户情绪剧烈波动或负向恶化** |
| **进化执行位置** | 本地 `background_review.py` (调云端/本地大模型) | 无 | **云端慢环异步蒸馏**：`EvolutionWorker` 调 `CloudBridge` 生成补丁并原子写盘 |
| **防劣化与淘汰** | `Curator`：14天活跃降级、30天冷置归档、GEPA 演进 | 仅内存热重载，无生命周期维护 | **情绪强化 Curator**：结合 $\Delta V$ 与打断率，“三振出局”静默回滚，14/30天冷热流转 |
| **情绪感知机制** | 无（纯文本上下文驱动） | 仅字面语义与预置人设 | **流式声学韵律 + 语义词典 + 交互行为三维融合**，全流程 $<1.5\text{ms}$ |
| **记忆体系** | 4层：`MEMORY/USER.md` + `session_search` + Skills + Honcho | 3层：L1 Working + L2 Episodic + L3 Facts | 升级为 4 层，新增 **L4 Affective User Model (情绪心智画像)** |

---

## 2. 全系统端云协同架构拓扑

全系统划分为**端侧实时快环 (Edge Fast Loop)** 与**异步认知自进化慢环 (Background Slow Loop)** 两个正交线程域：

```mermaid
flowchart TB
    subgraph Audio_Front["前端感知层 (Acoustic & Perception)"]
        Mic["16kHz 麦克风 PCM"] --> Sherpa["SherpaOnnxPerceptionEngine (Zipformer ASR)"]
        Mic --> EP["EmotionPerceptor (流式韵律提取器)"]
        Sherpa -- "Partial / Final Text" --> EP
    end

    subgraph Emotion_Core["情绪融合与认知决策 (Cognitive Core)"]
        EP -- "实时计算 (RMS / ZCR / CPS / 停顿 / Barge-in)" --> AffectiveState["AffectiveState\n(Valence, Arousal, MoodTag)"]
        AffectiveState --> Router["ConversationRouter / IntentArbiter"]
        
        Mem["FourTierMemory\n(L1: Frozen / L2: FTS / L3: Skills / L4: Affective)"] <--> Router
        SkillReg["SkillRegistry\n(Static Assets + Evolved Dir)"] <--> Router
    end

    subgraph Execution_Loop["端侧极速快环 (<150ms Execution)"]
        Router -- "装配 Stable + On-Demand + Volatile Prompt" --> MNN["MnnLlmEngine / Edge SLM (3B)"]
        AffectiveState -. "调节语速 / 停顿 / 音量" .-> TTS["SpeechSynthesisEngine (TTS)"]
        MNN --> TTS
    end

    subgraph Evolution_Loop["云端异步自进化慢环 (Background Daemon)"]
        TTS -- "OnTurnCompleted (带前/后情绪状态)" --> EvoWorker["EvolutionWorker (后台守护线程)"]
        EvoWorker -- "计算 ΔValence 强化增益" --> Curator["SkillCurator (健康度与回滚审计)"]
        Curator -- "连续 3 次负反馈" --> Rollback["自动还原 .bak 快照 (零 LLM 开销)"]
        
        EvoWorker -- "满足进化门槛 (纠错 / 情绪恶化 / 周期复盘)" --> Cloud["CloudBridge (_VOICE_SKILL_REVIEW_PROMPT)"]
        Cloud -- "JSON: patch_skill / update_affective / none" --> EvoWorker
        EvoWorker -- "原子打补丁 / 演进 USER.md 心智画像" --> SkillReg
        SkillReg -- "轻量热重载 Reload()" --> Router
    end
```

---

## 3. 多模态流式情绪感知器 (`EmotionPerceptor`)

### 3.1 零模型开销设计原理
系统不外挂 150MB+ 的重型离线模型，而是在 C++ 的 32ms（512 采样点）音频帧流式接收过程中直接计算统计量：
1. **声学物理量 (Acoustic Prosody)**：
   - **能量均方根 (RMS dB)**：检测说话音量与突发冲量。
   - **零交叉率方差 (ZCR Variance)**：高频摩擦音与基频抖动代理指标（Jitter Proxy）。
   - **字符语速 (CPS, Characters Per Second)**：结合 ASR 吐字时间戳计算 $\text{CPS} = \frac{\text{汉字数}}{\text{发音时长}}$。
   - **静音停顿率 (Pause Ratio)**：计算一句话内 $VAD=0$ 时长占比。
   - **动态基线校准 (EMA Calibration)**：维护用户默认语速与能量的指数滑动平均，消除个体发音习惯差异。
2. **交互行为特征 (Interaction Behavior)**：
   - 连续打断（Barge-in）次数 $\ge 2$ 或机器人发音 $<1.5\text{s}$ 即被打断 $\rightarrow$ 强置 `FRUSTRATED`（焦躁/不耐烦）。
3. **轻量文本情绪锚点 (Lexical Anchors)**：
   - 复用 `TinyIntentClassifier` 的前缀树与关键词哈希表，提取“太烦了/服了/无语/哈哈/谢谢/崩溃”等高置信度情绪词。

### 3.2 情绪状态定义契约 (`EmotionTypes.hpp`)

```cpp
namespace audio_agent {

enum class MoodTag : uint8_t {
    NEUTRAL = 0,    ///< 平和、中立
    HAPPY = 1,      ///< 喜悦、轻松
    EXCITED = 2,    ///< 兴奋、激动
    SAD = 3,        ///< 悲伤、低落
    ANXIOUS = 4,    ///< 焦虑、担忧
    ANGRY = 5,      ///< 愤怒、暴躁
    FRUSTRATED = 6, ///< 挫败、不耐烦（如频繁打断）
    TIRED = 7,      ///< 疲惫、无精打采（语速慢、长停顿）
    TOUCHED = 8     ///< 感动、温情
};

struct AffectiveState {
    MoodTag mood{MoodTag::NEUTRAL};
    float valence{0.0f};  ///< 情绪效价 [-1.0 (极度负向) ~ +1.0 (极度正向)]
    float arousal{0.0f};  ///< 唤醒度 [0.0 (极度平静/低沉) ~ 1.0 (极度激动/激烈)]
    float confidence{0.5f};

    // 声学快照
    float speech_rate_cps{0.0f};
    float energy_db{0.0f};
    float pause_ratio{0.0f};

    // 交互行为
    int consecutive_barge_ins{0};
    bool user_expressed_gratitude{false};
    bool user_expressed_complaint{false};

    std::string ToString() const;
};

} // namespace audio_agent
```

### 3.3 情绪感知决策矩阵与下游流转

| 复合判定规则 | 判决 `MoodTag` | $\text{Valence}$ | $\text{Arousal}$ | 下游协同影响 |
| :--- | :--- | :--- | :--- | :--- |
| $\text{BargeIn} \ge 2$ 或（语速偏高且含反问/打断短句） | `FRUSTRATED` | -0.70 | 0.85 | **路由短路**：强制单句回答（$\le 20$字），TTS 语速提至 1.1x，禁止寒暄套话 |
| 能量低于基线 10dB + 语速 $<2.5\text{CPS}$ + 停顿率 $>35\%$ | `TIRED` / `SAD` | -0.50 | 0.20 | **提示词注入**：启用知心伴侣镜像共情，TTS 语速降至 0.9x，增补舒缓呼吸停顿 |
| 语速 $>5.5\text{CPS}$ + 能量高于基线 8dB + 疑问否定词密布 | `ANXIOUS` / `ANGRY` | -0.80 | 0.90 | **技能唤醒**：优先匹配 `de-escalation`（安抚降温）相关技能策略切片 |
| 识别到笑声语义或轻松语调 + $\text{CPS}$ 正常 | `HAPPY` | +0.80 | 0.60 | **记忆强化**：标记该轮回复为“正面样本”，提升当前技能正向权重 |

---

## 4. 对齐 Hermes 的三层提示词装配规范 (Progressive Disclosure)

为保障端侧 3B 模型的 **Prefix KV Cache 命中率** 并实现技能的渐进式披露，系统提示词重构为三层：

```mermaid
flowchart TD
    subgraph L1["Layer 1: Stable Prefix (会话期 100% 冻结，命中 KV Cache)"]
        S1["核心人设与角色基底 (Soul Definition)"]
        S2["语音伴侣铁律 (禁 Markdown / 禁客服套话 / 1~3 句口语)"]
        S3["紧凑技能目录索引 (Skill Catalog Summary, <100 tokens)"]
        S4["L1 永久记忆事实 (User & Agent Facts)"]
    end

    subgraph L2["Layer 2: On-Demand Skill Knowledge (按需动态挂载)"]
        K1["当前命中触发词的技能微规则 / 操作切片 (<250 tokens)"]
        K2["从 L2 Episodic FTS 检索出的 2 条最相关历史事实"]
    end

    subgraph L3["Layer 3: Volatile Affective Context (每轮高频变动，置于最末)"]
        V1["当前用户情绪与时段: [情绪: 焦虑(Arousal:0.85) | 时段: 深夜]"]
        V2["L4 情绪禁忌画像 (Anti-patterns: '用户此刻极度反感说教')"]
    end

    L1 --> L2 --> L3 --> FinalPrompt["最终组装 System Prompt -> 送入 MnnLlmEngine"]
```

### 4.1 目录索引格式 (Catalog Format)
在 Stable Prefix 中仅注入极简目录（每项仅约 15 tokens），避免上下文爆炸：
```text
[Available Skills]
- goutoujunshi: 职场/人际博弈军师，输出狠辣破局策略。
- emotional_soothing: 应对悲伤或焦虑情绪，使用精准镜像倾听话术。
- auto_code_debug: 针对开发排错，输出直接可执行的命令排查流。
- evolved_meeting_prep: 用户自定义进化技能：极速会议纪要整理与待办拆解。
```

---

## 5. 云端异步自进化慢环 (`EvolutionWorker` + `SkillCurator`)

### 5.1 技能文件规范与动态落盘结构
系统将技能划分为**出厂静态技能**与**自进化动态技能**：
```text
assets/skills/
├── goutoujunshi/             # 出厂内置静态技能 (Read-Only)
│   ├── SKILL.md
│   └── skill.json
└── evolved/                  # 运行时自主生成的动态技能 (Read-Write)
    ├── skill_telemetry.json  # 技能健康度与指标账本
    ├── meeting_prep/
    │   ├── SKILL.md          # 标准 agentskills.io 格式
    │   ├── SKILL.md.v1.bak   # 自动回滚历史快照
    │   └── metadata.json     # 版本、创建原因、触发情绪
    └── .archived/            # 超过 30 天未激活冷置技能
```

### 5.2 触发自进化的四维信号
对话完成时（`OnTurnCompleted`），由后台守护线程 `EvolutionWorker` 评估是否满足进化门槛：
1. **多轮深度排错或交互**：单话题连续交互 $\ge 5$ 轮且得到闭环解决。
2. **用户显式纠错**：用户口语表达“你这么说不对”、“以后遇到这种情况你要…”等否定/重塑指令。
3. **情绪效价显著跃迁**：
   - **正向强化 ($\Delta\text{Valence} \ge +0.5$)**：用户从极度焦虑（-0.7）转变为轻松感谢（+0.8），总结本轮成功沟通策略。
   - **负向警示 ($\Delta\text{Valence} \le -0.4$)**：用户情绪剧烈恶化，触发防错策略补丁更新。

### 5.3 云端 Review 提示词模板 (`_VOICE_SKILL_REVIEW_PROMPT`)

```text
你是一个端侧语音 Agent 的技能自进化与复盘专家。
请审查刚刚完成的多轮人机会话上下文以及用户情绪流转变化。

【输入指标】
- 用户起始情绪: {mood_start} (Valence: {valence_start})
- 用户最终情绪: {mood_end} (Valence: {valence_end})
- 是否被打断: {was_interrupted}
- 触发的技能 ID: {active_skill_id}

【核心任务】
判定本次会话是否沉淀出值得长久固化的知识、沟通规则或情感心智偏好：
1. 若已有技能或角色话术存在策略缺陷或未预料的边缘情况，输出 patch_skill 对其微调（禁止大面积重写，严禁破坏既有规则）；
2. 若用户展示了个性化的情绪爆点、沟通禁忌、安抚偏好或生活事实，输出 update_affective_model 更新用户心智画像 (USER.md / MEMORY.md)；
3. 【陪伴型铁律】：严禁输出 create_skill 动态捏造新技能，防止角色灵魂 (SOUL.md) 被切碎与意图路由污染；
4. 若无高价值经验，输出 {"action": "none"}。
【硬性约束】
- 生成的 edge_prompt 必须专为端侧 3B 小模型深度蒸馏，字数控制在 250 汉字以内；
- 规则必须是可立即执行的肯定句/否定句，严禁客套空话。

【输出 JSON 契约】
{
  "action": "patch_skill" | "update_affective_model" | "none",
  "skill_id": "xxx (当 action 为 patch_skill 时必填)",
  "patch_target": "SKILL.md",
  "find_block": "原有失效/劣质话术片段",
  "replace_block": "升级后的精准话术与微规则",
  "distilled_edge_prompt": "蒸馏后的 200 字端侧微规则",
  "rationale": "进化理由：情绪效价由 -0.6 跃升至 +0.7"
}
```

### 5.4 零 LLM 开销的防劣化策展器 (`SkillCurator`)

```mermaid
stateDiagram-v2
    [*] --> Active: 技能微调补丁 (vN) / 预置技能激活
    
    state Active {
        [*] --> Monitoring
        Monitoring --> FeedbackEvaluated: 用户对话触发该技能
        FeedbackEvaluated --> ConsecutiveFailures: ΔV < -0.3 或 <2s 内被用户打断
        FeedbackEvaluated --> ResetFailures: ΔV >= 0 且无打断
    }

    ConsecutiveFailures --> AutoRollback: 连续负反馈计数 == 3
    AutoRollback --> Active: 恢复 SKILL.md.bak (版本回退)
    AutoRollback --> Archived: 若为 v1 无历史版本，直接废弃

    Active --> Stale: 超过 14 天未触发
    Stale --> Active: 用户显式命中关键词重新激活
    Stale --> Archived: 超过 30 天未触发
    Archived --> [*]: 永久冷置于 .archived 目录
```

1. **写前强制快照**：任何 `patch_skill` 落地前，`IFileSystem` 自动复制 `SKILL.md` 为 `SKILL.md.v{N}.bak`。
2. **三振出局 (3-Strike Auto-Rollback)**：
   - 技能更新上线后，每次激活均追踪用户后续情绪响应。
   - 若连续 3 次出现打断或情绪负向滑坡（$\Delta V < -0.3$），无需调用 LLM，本地 C++ 状态机秒级还原 `.bak` 快照，避免小模型“越学越蠢”。
3. **冷热衰减周期**：
   - 14 天未调用：降级为 `stale`，从 Stable 目录索引中剔除，释放常驻 Prompt 预算。
   - 30 天未调用：彻底移入 `evolved/.archived/`。

---

## 6. 四位一体心智模型 (SOUL / USER / MEMORY / SKILL)

FastAvatar 对齐 Hermes / Letta 开放标准，确立陪伴型 Agent 的四位一体认知心智体系：

| 心智载体 | 核心语义 | 内容定义 | 更新时序 | 注入阶段 |
| :--- | :--- | :--- | :--- | :--- |
| **`SOUL.md`** | **Who I am**<br>(角色灵魂) | 角色人设、核心性格、口语发音铁律（控制字数、无 Markdown、无客服腔） | 开发者或用户换肤配置 | 会话启动时生成冻结基座 Prompt |
| **`USER.md`** | **Who You are**<br>(用户心智画像) | 基础标签（身份/习惯）+ L4 情感画像（压力源、沟通禁忌、安抚锚点） | `EvolutionWorker` 异步抽取演进 | 匹配到对应情绪状态或慢环时实时注入 |
| **`MEMORY.md`** | **What We shared**<br>(事实与经历) | 长期事实（Facts）+ 近期情景备忘（Episodes） | 显式指令修改或闲暇自动整固 | 命中追忆或生成多轮上下文时召回 |
| **`SKILL.md`** | **How I act**<br>(专业外挂技能) | 预置领域插件（恋爱分析、哄睡等），**禁止动态新建，仅允许 patch 微调** | 异步微规则补丁落地 | 匹配意图/情绪触发词时注入单条 Advice |
### 6.1 L4 情感画像数据格式示例
```json
{
  "affective_profile": {
    "stressors": ["工作周报", "周一早会", "代码死锁Bug"],
    "anti_patterns": ["不要说'你要冷静'", "不要长篇大论列四五条建议", "禁止机械客服式道歉"],
    "soothing_anchors": ["提到家里的柴犬能迅速平静", "偏好直接说第一步最小行动"],
    "preferred_persona_on_sad": "companion"
  }
}
```

---

## 7. 模块演进与代码落地规划

| 实施阶段 | 核心交付物 | 涉及关键代码组件 | 验收标准 |
| :--- | :--- | :--- | :--- |
| **Phase 1: 情绪感知基座** | `EmotionPerceptor` | `include/EmotionPerceptor.hpp`<br>`src/EmotionPerceptor.cpp`<br>`SherpaOnnxPerceptionEngine.cpp` | • 流式 32ms 帧提取 RMS/ZCR/CPS/停顿率 $<0.5\text{ms}$<br>• 情绪判定准确捕获疲惫、暴躁与打断焦躁<br>• 单测覆盖声学计算与基线校准 |
| **Phase 2: 渐进披露与技能热读写** | `SkillRegistry` 演进 + `SkillCurator` | `include/SkillRegistry.hpp`<br>`src/SkillRegistry.cpp` | • 实现 `PatchSkill` 动态微调<br>• 实现三振出局 `.bak` 自动快照与回滚机制<br>• Prompt 组装重构为 Stable/On-Demand/Volatile 三层 |
| **Phase 3: 异步自进化闭环** | `EvolutionWorker` (升级 `MemoryExtractor`) | `include/EvolutionWorker.hpp`<br>`src/EvolutionWorker.cpp`<br>`src/Harness.cpp` | • `OnTurnCompleted` 自动化评估情绪变化 $\Delta V$<br>• 云端 `_SKILL_REVIEW_PROMPT` 契约打通<br>• 模拟多轮会话产生静默技能生成与回滚闭环 |
