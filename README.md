# Avatar — 端云协同可打断智能语音伴侣

[![Go](https://img.shields.io/badge/Go-1.21+-00ADD8?style=flat&logo=go)](https://golang.org)
[![Wails](https://img.shields.io/badge/Wails-v2-DF1A2A?style=flat)](https://wails.io)
[![Architecture](https://img.shields.io/badge/Architecture-Unified%20Edge%20TTS-007ACC?style=flat)](#)
[![Platform](https://img.shields.io/badge/Platform-macOS%20%7C%20Android-green?style=flat)](#)
[![License](https://img.shields.io/badge/License-MIT-blue.svg)](LICENSE)

Avatar 是一套**端云协同、双环驱动（Dual-Loop）、全链路文本流（SSE）、端侧统一发声（Unified Edge TTS）、支持说话打断（Barge-in）**的跨平台智能语音伴侣系统。包含**轻量桌面端（Go + Wails + Swift 原生 ASR，Mac 优先）**、**移动端（Pixel 原生 Android）**以及**极简云端实时网关服务（Go Realtime Gateway :8088）**。

> **当前双工状态说明**：当前桌面端与 Android 默认模式均运行在**可打断半双工（Half-Duplex with Barge-in）**轮流对话模式，而非真正意义上的全双工（边说边听持续识别与双向实时语音流）。C++ `ae` 引擎底层已提供基于无锁环形缓冲与 Android Oboe 的双工采播原型（实验性 `native_c_edge` 模式），但端到端全双工能力仍在演进中。

---

## 🧩 语音 AI 核心流水线与交互现状 (Voice AI Pipeline)

系统当前采用**支持插话打断（Barge-in）的半双工流式轮流对话**架构（桌面端播报期间暂停 ASR 送帧，依赖能量门限打断后再恢复倾听；云端通信为 HTTP POST + SSE 单向文本流），由 **7 大语音 AI 模块** 串联构建：

```mermaid
flowchart LR
    A["1. Audio I/O<br/>(音频采集 & 播报)"] --> B["2. VAD<br/>(能量门限 / 开嗓判定)"]
    B --> C["3. ASR<br/>(流式语音识别 / 轮次转写)"]
    C --> D{"4. NLU & LLM 大脑<br/>(端云双环分流中枢)"}
    D -- "快环 (≤150ms): 记忆/人设/SLM" --> F["6. Unified Edge TTS<br/>(端侧统一发声)"]
    D -- "慢环 (P50≤800ms): 云端认知推理" --> E["5. Sentence Splitter<br/>(流式断句微切器)"]
    E --> F
    F --> G["扬声器硬件播报<br/>(Speaker Output)"]

    B -. "用户插话 (能量触发 / 手动打断)" .-> H["7. Barge-in Controller<br/>(可打断控制中枢)"]
    H -- "停止当前 TTS & 清空待播" --> F
    H -- "异步终止云端推理 (CancelFunc)" --> D
```

| 模块 | 核心职责 | 输入 / 输出 | 当前实际实现与双工边界 |
| :--- | :--- | :--- | :--- |
| **1. Audio I/O & AEC** | 麦克风采音与扬声器放音 | 麦克风 PCM ➔ 音频帧 | **macOS**：`cmd/avatar-asr` 启用 `AVAudioEngine` `VoiceProcessingIO`，但 TTS 由独立子进程播放，未与 `AVAudioEngine` 输出总线形成闭环回声参考；**Android/C++**：默认使用系统音频焦点控制，实验性 `ae` 模式通过 Oboe `VoiceCommunication` + `FullDuplexAudioIO` SPSC 环形缓冲实现双路采播 |
| **2. VAD (语音活动检测)** | 实时能量检测与静音判停，播报时辅助触发打断 | PCM ➔ 开嗓/闭嗓/能量事件 | **macOS**：`cmd/avatar-asr` 基于动态噪声底噪的 RMS 能量门限（900ms 静音判停）；**C++ `ae`**：`SherpaOnnxPerceptionEngine` 当前使用局部平均绝对值能量门限（注：`docs/` 中的 Silero VAD 尚未接入） |
| **3. ASR (流式语音识别)** | 语音转写，输出 Partial 与 Final 文本 | 语音音频流 ➔ 文本 | **macOS**：Swift `SFSpeechRecognizer`（**播报期间 `isAvatarSpeaking=true` 会跳过音频送入、暂停持续识别**，打断或播完后恢复）；**Android**：系统 `SpeechRecognizer` 或 `sherpa-onnx` Zipformer |
| **4. NLU & LLM 大脑** | 意图短路拦截与端云双环推理 | 转写文本 ➔ 控制指令 / Token 流 | 端侧 `FastPathHandler` / `FastDispatcher` / `IntentArbiter` + 本地 SLM；云端 Go 网关 (`server/` HTTP SSE Token 流，非双向语音流) |
| **5. Sentence Splitter** | 流式分词切句，降低首字播报延迟 | LLM Token 流 ➔ 断句文本块 | `internal/splitter` (Go)；Android `SentenceChunker`；C++ `StreamingSentenceChunker` |
| **6. Unified Edge TTS** | 端侧统一发声底座，快慢环统一由端侧合成 | 文本句子 ➔ 语音播报 | `internal/tts` (`ResidentTinyVocaSynthesizer` / `SherpaOnnxSynthesizer` / `MacSaySynthesizer`)；Android `TinyVocaSpeechSynthesizer` / 原生 `TextToSpeech` |
| **7. Barge-in Controller** | 半双工插话打断与生成取消 | 打断事件 ➔ 停播与取消信令 | **macOS**：播报 350ms 保护期后若 VAD 触发，调用 `pipeline.Interrupt()` 终止 TTS 进程并向云端发送 `/api/v1/session/interrupt`；**Android**：UI/焦点触发 `interrupt()`；**C++ `ae`**：`TriggerBargeIn()` 清空 `spk_ring_buffer_` 并回滚轮次上下文 |

### 为什么当前还不是“真全双工”？
1. **macOS 桌面端为门控式半双工**：`cmd/avatar-asr/main.swift` 在 `isAvatarSpeaking` 为 `true` 时直接 `return`，不会把麦克风帧继续送给 `SFSpeechRecognizer`；仅在超过较高 RMS 阈值且持续过 `app.go` 的 `350ms` 保护期后掐断 TTS 并重启下一轮识别，无法在模型说话的同时连续识别同一句完整插话，也不存在模型边听边说的语音重叠处理。
2. **macOS 端缺乏跨进程 AEC 闭环**：TTS 通过独立进程（`say` / `tiny-voca` / `sherpa-onnx-offline-tts-play`）发声，与 `avatar-asr` 的 `AVAudioEngine` 不在同一音频图谱内，因此无法依赖硬件参考信号实现真正全双工抗回声，必须依赖 `isAvatarSpeaking` 门控与 350ms 保护窗防自激打断。
3. **Android 默认模式为半双工轮流对话**：默认 `hybrid_cloud` 模式依赖系统 `SpeechRecognizer` 单轮识别，播报期间不持续开麦流式识别；仅实验性 `native_c_edge` 模式具备 C++ `ae` 的底层双工环形缓冲基础设施，但 `ae` 的 `SherpaOnnxPerceptionEngine` 仍以能量门限为主、Silero VAD 尚未接入，且 C ABI 默认绑定 `MockHttpClient`。
4. **端云链路为半双工请求-响应**：客户端与 `server/` 之间采用 HTTP POST + SSE 单向文本流与独立的 `/api/v1/session/interrupt` 中断接口，并非 WebSocket / gRPC 全双工双向流。

---

## 🌟 核心特性

- ⚡️ **端云双环 + 全链路传文本架构 (Dual-Loop & Text Streaming)**：
  - **全链路传文本**：云端只负责认知推理，通过 HTTP SSE（Server-Sent Events）将大模型生成的 Token 文本流以最快速度推给端侧，零音视频流带宽与服务器成本开销。
  - **端侧极速快环（≤ 150ms）**：毫秒级意图短路拦截器、本地记忆底座、多模态人格引擎与离线伴生小模型（SLM），断网物理隔离依然可用。
  - **云端深度慢环（P50 ≤ 800ms）**：基于 Go 实时网关，支持流式 SSE 极速吐字、多轮深度推理与首句微切（4~6 字）。
- 🎙️ **端侧统一语音合成 (Unified Edge TTS · 零音色割裂)**：
  - 无论是端侧快环 A 还是云端慢环 B，最终文字全部汇入**端侧同一个高质量离线 TTS 引擎发声**，彻底根除“本地机械音 vs 云端真人音”的人格割裂，音色与语速 100% 绝对一致。
- ⚡️ **可打断半双工对话 (Half-Duplex with Barge-in)**：
  - 播报期间可通过语音能量阈值（macOS 350ms 保护窗后触发）或手动操作触发 `Interrupt()`，在端侧中止 TTS 播放并清空待播切句，同时向云端下发中断信令取消当前 LLM 生成协程（CancelFunc），随后切回倾听态。
- 🛡️ **严格隐私合规与防破产护栏 (Zero-Retention & Quota Guardrails)**：
  - 原始音频流绝对不出端，未经用户显式授权严禁文本上云；云端零留存，严禁在服务端持久化任何用户转写内容。
  - 意图层零延迟危机安全熔断（$\le 10\mu s$），网关防刷配额限制与全局 Token 账单告警，杜绝天价调用。
- 📊 **工业级 AI 能力评估体系 (Golden Dataset & LLM-as-a-Judge Gate)**：
  - 内置 4 梯队私域黄金评测集与 5 分制口语化量规，支持 `make eval` 一键自动化跑分与 CI/CD 发版门禁。
- 🖥️ **跨平台原生体验 (macOS 优先)**：
  - **macOS**：Go + Wails 轻量悬浮胶囊与桌宠，常驻内存约 25–35MB（搭配本地编译的 `avatar-asr` 与原生 TTS）；`AVAudioEngine` 开启 `VoiceProcessingIO`，播报期间通过能量门限与 350ms 保护窗实现可打断半双工对聊。
  - **Android**：针对 Google Pixel 10 定制的 Material 3 + 11 状态严密状态机前台服务（支持标准半双工 `hybrid_cloud` 与实验性 C++ `native_c_edge` 双模式）。

> 📖 **关于完整的架构拓扑与协议细节，请查阅 [系统工程架构设计文档 (docs/architecture.md)](docs/architecture.md)。**  
> 🐋 **关于桌面宠物互动、干饭彩蛋与可打断语音对聊，请查阅 [Desktop Pet 桌面宠物与语音互动指南 (docs/desktop-pet.md)](docs/desktop-pet.md)。**

---

## 🚀 快速开始

### 1. 启动云端实时网关 (Go Gateway :8088)

云端实时网关负责大模型接入与 HTTP SSE 流式文本推送。支持宿主机秒级裸跑或 Docker 容器化编排：

```bash
# 方式 A: 本地宿主机秒级启动 (零 Docker 依赖，开发调试强烈推荐)
# 自动嗅探本地 LM Studio (http://127.0.0.1:1234/v1) 或 Ollama
make server-dev

# 方式 B: 通过 Docker Compose 启动容器集群
cp server/.env.example server/.env
make server
make server-logs # 查看运行日志
```

### 2. 启动桌面端应用 (macOS)

桌面端包含 Wails 透明胶囊/桌宠界面、Swift 原生连续语音识别（AVAudioEngine）与 Sherpa-ONNX 离线统一发声引擎：

```bash
# 方式 A: 打包并前台启动 App (终端直接查看端云遥测与识别实时日志，推荐)
make start-log

# 方式 B: 打包为 macOS 原生 .app 并在后台运行
make start

# 方式 C: 源码调试直接运行
make run
```

### 3. 启动终端智能语音伴侣 (ae_cli)

`ae_cli` 是基于 C++17 原生声学计算管道与认知 Harness 协同引擎（`ae`）构建的高性能终端命令行伴侣：
- **零硬件门槛**：默认启用纯文字交互模式（Text-Only REPL），零声卡与麦克风硬件依赖，可在终端秒级体验意图路由、多角色切换与记忆流转；
- **7 种灵魂人设自由切换**：内置白羊座·小炽（`aries_enfp`）、金牛座·磐石（`taurus_istj`）、水瓶座·零度（`aquarius_entp`）、双鱼座·浅汐（`pisces_infj`）、大白（`baymax`）、大肥鱼（`whale`）、贴心女友（`girlfriend`），支持星座、MBTI 性格以及专属音色语速配置；
- **端侧三级长效记忆沉淀**：支持 L1 活跃轮次上下文、L2 语义提取与 L3 事实偏好落盘持久化（`memory.json`）；
- **指令与工具调用可视化**：终端流式逐句打字机输出，结构化捕获与回显动画触发（`[Action]`）、空间位移（`[Motion]`）与工具调用（`[Tool]`）。

```bash
# 方式 A: 通过 Makefile 一键编译并启动 (推荐)
make ae-cli

# 方式 B: 手动 CMake 编译并启动
cmake -B ae/build -S ae && cmake --build ae/build
./ae/build/ae_cli

# 常用启动参数与单次查询测试
./ae/build/ae_cli -q "你好，请做个自我介绍"     # 单次问答查询后退出 (适合脚本自动化)
./ae/build/ae_cli -p whale                    # 指定初始激活人设 (例如大肥鱼)
./ae/build/ae_cli -p baymax                   # 初始激活大白
./ae/build/ae_cli --list-chars                # 列出所有已扫描到的角色及音色/星座
./ae/build/ae_cli --list-skills               # 列出所有已扫描到的技能
./ae/build/ae_cli -a                          # 启用声卡音频硬件流式推拉模式
./ae/build/ae_cli -m custom_memory.json       # 指定长效记忆存储文件
```

**终端 REPL 交互指令与技巧**：
- `/help`：查看所有命令说明
- `/switch <id>`：运行时切换角色（如 `/switch whale`、`/switch baymax`）
- `/chars`：查看当前已装载的所有角色（ID / 星座 / MBTI / 音色 / 触发词）
- `/skills`：查看当前已装载的外部扩展技能
- `/facts` 或 `/memory`：查看当前已沉淀的长效事实记忆库
- `/clear`：清空当前会话短期轮次上下文
- `/status`：查看当前引擎各指标与运行状态
- `/quit` 或 `/exit`：安全保存记忆并退出程序
- **口语化交互支持**：支持口语自然换人设（如 `"切换白羊模式"`、`"浅汐在吗"`、`"呼叫金牛"`）、显式口语记忆指令（如 `"记住我喜欢喝热美式"`、`"我平时喜欢喝什么"`、`"忘掉咖啡的事"`）以及动作指令（如 `"往前走两步"`、`"跳个舞"`）。

### 4. 运行端云协同端到端集成测试

```bash
# 一键验证「网关启动 ➔ Token 获取 ➔ 意图路由 ➔ 端侧打断 ➔ 云端截断」全链路贯通
make test-e2e
```

### 5. 运行 AI 能力评估黄金评测集 (LLM-as-a-Judge 门禁)

```bash
# 运行 4 梯队黄金评测集并生成质量与合规打分报告
make eval
```
---

## 🛠️ Makefile 常用指令

| 指令 | 说明 |
| :--- | :--- |
| **`make server`** | 统一通过 Docker Compose 后台启动云端轻量网关服务（Go 网关 :8088） |
| **`make server-stop`** | 停止后台容器服务 |
| **`make server-logs`** | 查看后台容器实时运行日志 |
| `make server-dev` | 本地宿主机直接秒级运行 Go 实时网关（零 Docker 依赖，开发调试推荐） |
| **`make test-e2e`** | 运行端云协同端到端对接与毫秒级协同打断集成测试 |
| `make start` | 一键打包并启动 macOS 原生 App（后台运行） |
| **`make start-log`** | 打包并在当前终端前台启动 App（可直接查看完整实时日志） |
| `make package` | 编译并打包为 macOS 原生应用（生成 `build/bin/Avatar.app`） |
| `make build` | 仅编译桌面端可执行二进制文件 |
| `make asr` | 编译 macOS 原生离线语音识别组件（`bin/avatar-asr`） |
| `make test` | 运行项目所有 Go 单元测试 |
| `make android-test` | 运行 Android 原生客户端单元测试 |
| `make android-build` (或 `make apk`) | 构建 Android 原生客户端 Debug APK |
| `make android-install` (或 `make install-apk` / `make install`) | 构建并安装 Android Debug APK 到已连接的设备或模拟器 |
| `make clean` | 清理构建产物与临时文件 |
| **`make ae-cli`** | 一键编译并启动 ae 交互式终端伴侣（C++17 纯文字终端交互） |
| `make ae-build` | 编译 C++17 AI Audio Engine 全栈（`libae.dylib` / `libae.a` / `ae_cli` / `ae_test`） |
| `make ae-test` | 运行 ae 全套单元测试套件（25+ 项声学与认知协同全量测试） |

---

## 📂 项目结构

```
├── server/                 # 【云端服务】轻量实时网关 (Go) 容器与信令编排
├── ae/                     # 【原生引擎】C++17 AI Audio Engine 核心声学管道与认知 Harness
│   ├── cli/                # ae_cli 终端交互式命令行伴侣 (Text-only / Audio REPL)
│   ├── include/            # 跨平台纯 C API (ae.h) 与 Harness 头文件
│   ├── src/                # 实时声学管道、流式微切句、情绪感知与三级长效记忆
│   └── test/               # 引擎全量单元测试与性能基准测试
├── internal/               # 【核心内部模块】
│   ├── cloud/              # 端侧与云端服务的长连接协同客户端 (Token / 打断 / 静音)
│   ├── dispatcher/         # 端侧意图分流路由器 (本地控制 vs 云端慢环决策)
│   ├── engine/             # 桌面端状态机与会话调度循环
│   ├── splitter/           # 流式文本断句器 (首句微切低延时播报)
│   ├── asr/                # 语音识别抽象层
│   └── tts/                # 语音合成抽象层 (macOS say / 云端 TTS)
├── cmd/                    # 【可执行工具与测试套件】
│   ├── avatar-asr/         # macOS 原生高性能 Swift 离线语音识别 CLI
│   └── e2e-test/           # 端云协同端到端集成与打断贯通验收测试
├── android/                # 【移动端】Google Pixel 10 原生 Android 客户端
├── frontend/               # 【桌面端前端】透明动态岛声波胶囊 (HTML + CSS + Web Audio)
├── docs/                   # 【系统设计与规范】
│   └── architecture.md     # 🌟 系统全景架构设计文档 (时序图/状态机/接口契约)
├── app.go / main.go        # Wails 应用绑定胶水层与桌面入口
└── Makefile                # 统一构建、测试与运维指令
```

---

## ⚙️ 配置说明

桌面端首次启动会自动在用户目录下生成配置文件：`~/.avatar/config.json`：
- **端侧小模型 (Local SLM)**：客户端直连本地轻量模型（Ollama / LM Studio），配置 `llm.base_url`（如 `http://127.0.0.1:11434/v1`）与 `model`（如 `qwen2.5-0.5b-instruct`），负责极速闲聊、日常问候与本地情绪安抚；
- **云端实时网关 (`cloud_server_url`)**：配置指向自建云网关实例（默认 `http://127.0.0.1:8088`）。客户端严禁直连外部大模型及携带厂商 API Key，所有复杂认知推理统一由网关代理；
- **联网大模型授权 (`cloud_consent`)**：客户端联网开关（默认 `false` 纯离线隐私保护）。开启时允许复杂问题上云网关，关闭时仅在端侧响应小模型与本地规则记忆。
---

## 📚 详细设计与技术文档

所有底层技术设计、协议定义与工程规范请查阅 `docs/` 目录：
- 🌟 **[系统工程架构文档 (System Architecture)](docs/architecture.md)**：双环架构、客户端分层、云端基础设施、时序图、状态机、REST API 契约与安全机制。
- 📘 **[01 通用 Agent 端云协同 Harness 架构与技术实现白皮书](docs/ai-agent-harness-architecture.md)**：智能座舱与通用 Agent Runtime 线束体系、车规安全互锁、双环协同设计。
- ⚡️ **[02 个人语音助手 Harness 与跨端端云架构设计规范](docs/personal-voice-agent-harness-spec.md)**：目标架构规范，包含全双工流式状态机、单通道 gRPC 双向流架构、双级打断仲裁、三层闲时整固与移动端 ADPF 温控设计。
- 📱 **[03 端侧系统架构与组件技术说明规范 (Edge Architecture Specification)](docs/edge-client-architecture.md)**：以 Android / Pixel 10 & AAOS 为例，详细拆解 UI、前台常驻保活、声学 AEC、C-ABI 意图短路、JNI、C++17 原生 Harness、端侧神经推理与统一 TTS 等 11 大组成部分。
- 🧬 **[04 ae 自进化技能与多模态流式情绪感知架构设计规范 (ae/docs/self-evolving-emotion-architecture.md)](ae/docs/self-evolving-emotion-architecture.md)**：ae 引擎对齐 Hermes Agent 核心机制（渐进式披露、三振出局回滚快照、SOUL/USER/MEMORY/SKILL 四位一体心智模型）与 $<1.5\text{ms}$ 零显存流式声学韵律情绪感知技术规范。
- 🧭 **[05 ae Harness 架构设计 (ae/docs/harness-architecture.md)](ae/docs/harness-architecture.md)**：以源码为准的 Harness 组件所有权、线程模型、生命周期不变量、7 路请求路由、持久化语义、失败处理、C ABI 契约与已知缺陷清单。
- 🤖 **[Android 移动端开发指南](android/README.md)**：Pixel 10 客户端构建、测试与前台服务配置。
- 🐋 **[Desktop Pet 桌面宠物与语音互动指南 (docs/desktop-pet.md)](docs/desktop-pet.md)**：macOS 桌面宠物交互规范、干饭动效、嘴型闭环、大肥鱼及全桌宠自由替换说明。
