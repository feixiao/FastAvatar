package main

import (
	"context"
	"fmt"
	"io"
	"net/http"
	"os"
	"sync"
	"time"
	"avatar/internal/asr"
	"avatar/internal/cloud"
	"avatar/internal/config"
	"avatar/internal/engine"
	"avatar/internal/interaction"
	"avatar/internal/llm"
	"avatar/internal/memory"
	"avatar/internal/persona"
	"avatar/internal/sidecar"
	"avatar/internal/skin"
	"avatar/internal/tts"

	"github.com/wailsapp/wails/v2/pkg/runtime"
)

// App struct
type App struct {
	ctx         context.Context
	cfg         config.AppConfig
	pipeline    *engine.Pipeline
	cloudClient *cloud.Client
	sidecar     *sidecar.LlamaManager
	vault       *memory.Vault
	personaMgr  *persona.Manager
	bondMgr     *persona.BondManager
	skinMgr     *skin.Manager
	asrEngine   asr.Engine
	synth       tts.Synthesizer
	mu                sync.Mutex
	isExpanded        bool
	lastVAD           time.Time
	speakingStartTime time.Time
}
func (a *App) emitEvent(eventName string, data ...interface{}) {
	if a.ctx != nil {
		runtime.EventsEmit(a.ctx, eventName, data...)
	}
}


// NewApp creates a new App application struct
func NewApp() *App {
	cfg := config.LoadConfig()
	// 自动探测本地端侧小模型端点与双模型分流 (LM Studio / Ollama 等)
	ctxProbe, cancelProbe := context.WithTimeout(context.Background(), 1*time.Second)
	if llm.ProbeEndpoint(ctxProbe, cfg.LLM.Edge.BaseURL, "") {
		// 探测当前运行端点已加载的模型
		loadedModels, _ := llm.FetchLoadedModels(ctxProbe, cfg.LLM.Edge.BaseURL, "")
		modelIsLoaded := false
		for _, m := range loadedModels {
			if m == cfg.LLM.Edge.Model {
				modelIsLoaded = true
				break
			}
		}

		edgeSize, isThinking, _ := llm.AnalyzeModelAttributes(cfg.LLM.Edge.Model)
		// 如果当前配置的模型未加载、或者是超大深度思考模型、或者是超过3B的大模型、或者为空，则自动校准。
		if !modelIsLoaded || isThinking || edgeSize > llm.MaxEdgeModelParamSize || cfg.LLM.Edge.Model == "" {
			if eM, cM, ok := llm.DetectDualModels(ctxProbe, cfg.LLM.Edge.BaseURL, ""); ok && eM != "" {
				fmt.Printf("[模型校准] 检测到当前端侧小模型配置 (%s, 估算: %.1fB) 需要校正，自动适配端侧小模型: %s (云端/深度模型: %s)\n", cfg.LLM.Edge.Model, edgeSize, eM, cM)
				cfg.LLM.Edge.Model = eM
				if cM != "" && (cfg.LLM.Model == "" || cfg.LLM.Model == cfg.LLM.Edge.Model) {
					cfg.LLM.Model = cM
				}
				_ = config.SaveConfig(cfg)
			}
		}
	} else if detectedURL, detectedModel, ok := llm.AutoDetectEndpoint(ctxProbe); ok {
		fmt.Printf("自动检测到本地端侧小模型运行于 %s (模型: %s)，已自动接入\n", detectedURL, detectedModel)
		cfg.LLM.BaseURL = detectedURL
		cfg.LLM.Edge.BaseURL = detectedURL
		if detectedModel != "" {
			cfg.LLM.Model = detectedModel
			detSize, isTh, _ := llm.AnalyzeModelAttributes(detectedModel)
			if !isTh && detSize <= llm.MaxEdgeModelParamSize {
				cfg.LLM.Edge.Model = detectedModel
			} else {
				cfg.LLM.Edge.Model = "qwen2.5-0.5b-instruct"
			}
		}
		_ = config.SaveConfig(cfg)
	}
	cancelProbe()

	sidecarMgr := sidecar.NewLlamaManager(cfg.LlamaServer, cfg.LocalGGUF, cfg.SidecarPort)

	// 初始化记忆、人格与羁绊管理器
	vault, err := memory.NewVault("")
	if err != nil {
		fmt.Printf("Init memory vault error: %v\n", err)
	}
	personaMgr, err := persona.NewManager("")
	if err != nil {
		fmt.Printf("Init persona manager error: %v\n", err)
	}
	bondMgr, err := persona.NewBondManager("")
	if err != nil {
		fmt.Printf("Init bond manager error: %v\n", err)
	}
	skinMgr := skin.NewManager("")

	// 初始化 ASR 语音识别引擎
	var asrEng asr.Engine
	if cfg.ASR.Engine == "native_mac" {
		asrEng = asr.NewNativeMacEngine(cfg.ASR.Locale, string(cfg.Mode))
	} else {
		asrEng = asr.NewMockEngine()
	}

	// 初始化 TTS 引擎
	var synth tts.Synthesizer
	activeVoice := cfg.TTS.Voice
	activeRate := cfg.TTS.Rate
	if personaMgr != nil {
		slot := personaMgr.GetActiveSlot()
		if slot.VoiceOverride != "" {
			activeVoice = slot.VoiceOverride
		}
		if slot.RateOverride > 0 {
			activeRate = slot.RateOverride
		}
	}

	if cfg.TTS.Engine == "tiny_voca" {
		tvSynth, err := tts.NewResidentTinyVocaSynthesizer(cfg.TTS.BinPath, cfg.TTS.ModelDir)
		if err == nil {
			tvSynth.SetVoice(activeVoice)
			tvSynth.SetRate(activeRate)
			synth = tvSynth
			fmt.Println("[TTS] 已加载 Resident TinyVoca-zh 极速端侧语音合成引擎 (<30ms RTF)")
		} else {
			fmt.Printf("[TTS 警告] tiny_voca 引擎启动失败 (%v)，回退至备选方案\n", err)
		}
	}

	if synth == nil && cfg.TTS.Engine == "sherpa_onnx" {
		binPath := cfg.TTS.BinPath
		if binPath == "" {
			binPath = "bin/sherpa-onnx-offline-tts-play"
		}
		modelDir := cfg.TTS.ModelDir
		if modelDir == "" || modelDir == "models/vits-zh-aishell3" {
			if _, err := os.Stat("models/kokoro-int8-multi-lang-v1_0"); err == nil {
				modelDir = "models/kokoro-int8-multi-lang-v1_0"
			} else {
				modelDir = "models/vits-zh-aishell3"
			}
		}
		if _, err := os.Stat(modelDir); os.IsNotExist(err) {
			if _, err := os.Stat("models/vits-zh-aishell3"); err == nil {
				modelDir = "models/vits-zh-aishell3"
			}
		}
		if _, err := os.Stat(binPath); err == nil {
			sherpaSynth := tts.NewSherpaOnnxSynthesizer(binPath, modelDir, 45, activeRate)
			sherpaSynth.SetVoice(activeVoice)
			synth = sherpaSynth
		} else {
			// 优先检查已部署的 resident tiny-voca-zh 极速模型
			tinyWeights := "/Users/fx/wk/github/tiny-voca-zh/weights/tiny-voca-zh.onnx"
			if _, err := os.Stat(tinyWeights); err == nil {
				tvSynth, err := tts.NewResidentTinyVocaSynthesizer("", "")
				if err == nil {
					tvSynth.SetVoice(activeVoice)
					tvSynth.SetRate(activeRate)
					synth = tvSynth
					fmt.Println("[TTS] sherpa-onnx 可执行文件未就绪，自动平滑切换至 Resident TinyVoca-zh 极速合成引擎")
				}
			}
			if synth == nil {
				fmt.Printf("[TTS 警告] sherpa_onnx 可执行文件未就绪 (%s)，降级为 mac_say\n", binPath)
				synth = tts.NewMacSaySynthesizer(activeVoice, activeRate)
			}
		}
	}

	if synth == nil {
		if tvSynth, err := tts.NewResidentTinyVocaSynthesizer("", "models/tiny-voca-zh"); err == nil {
			tvSynth.SetVoice(activeVoice)
			tvSynth.SetRate(activeRate)
			synth = tvSynth
			fmt.Println("[TTS] 自动加载 Resident TinyVoca-zh 原生端侧语音合成引擎 (<30ms RTF)")
		}
	}

	if synth == nil && cfg.TTS.Engine == "mac_say" {
		synth = tts.NewMacSaySynthesizer(activeVoice, activeRate)
	} else if synth == nil {
		synth = tts.NewMockSynthesizer()
	}
	pipe := engine.NewPipeline(cfg, synth, vault, personaMgr, bondMgr)

	// 统一绑定云端网关客户端 (端侧不持有云端大模型 API Key，复杂推理收拢至网关 :8088)
	cloudClient := cloud.NewClient(cfg.CloudServerURL, "user_mac", "mac_client_01", "mac")
	pipe.SetCloudClient(cloudClient)

	return &App{
		cfg:         cfg,
		pipeline:    pipe,
		cloudClient: cloudClient,
		sidecar:     sidecarMgr,
		vault:       vault,
		personaMgr:  personaMgr,
		bondMgr:     bondMgr,
		skinMgr:     skinMgr,
		asrEngine:   asrEng,
		synth:       synth,
	}
}

// startup is called when the app starts.
func (a *App) startup(ctx context.Context) {
	a.ctx = ctx

	// 注册 Pipeline 事件广播
	a.pipeline.SetCallbacks(func(s engine.State) {
		fmt.Printf("[状态流转] -> %s\n", s)
		if s == engine.StateSpeaking {
			a.mu.Lock()
			a.speakingStartTime = time.Now()
			a.mu.Unlock()
		}
		if a.asrEngine != nil {
			_ = a.asrEngine.SetSpeaking(s == engine.StateSpeaking)
		}
		a.emitEvent("avatar:state", string(s))
	}, func(speech string) {
		fmt.Printf("[伴侣播报] %s\n", speech)
		a.emitEvent("avatar:speech", speech)
	}, func(slot persona.PersonaSlot) {
		a.emitEvent("avatar:persona", slot)
	}, func(bond persona.BondData) {
		a.emitEvent("avatar:bond", bond)
	})

	// 注册端云双模型意图路由遥测
	a.pipeline.SetModelRouteCallback(func(route string, model string, isEdge bool) {
		if route == "CLOUD_GATEWAY" || !isEdge {
			fmt.Printf("[端云遥测] 本轮对话经由【云端网关】(%s) 调度处理完成\n", a.cfg.CloudServerURL)
		} else {
			fmt.Printf("[端云遥测] 本轮对话经由【本地端侧小模型】(%s) 本地处理完成，零网络开销\n", model)
		}
		a.emitEvent("avatar:model_route", map[string]interface{}{
			"route":   route,
			"model":   model,
			"is_edge": isEdge,
		})
	})

	// 注册桌宠动作与动画回调 (支持语音指令/大模型触发肢体互动)
	a.pipeline.SetPetActionCallback(func(payload interaction.PetActionPayload) {
		fmt.Printf("[桌宠动作] 执行动作: %s | 动画轨: %s | 位移: %s | 描述: %s\n", payload.Action, payload.Cue, payload.Move, payload.Message)
		var bondData persona.BondData
		if a.bondMgr != nil && payload.XP > 0 {
			a.bondMgr.AddInteraction()
			bondData = a.bondMgr.GetData()
			a.emitEvent("avatar:bond", bondData)
		}
		a.emitEvent("avatar:pet_action", map[string]interface{}{
			"action":  payload.Action,
			"cue":     payload.Cue,
			"move":    payload.Move,
			"message": payload.Message,
			"xp":      payload.XP,
			"bond":    bondData,
		})
	})

	// 注册 ASR 语音识别回调并异步启动
	if a.asrEngine != nil {
		a.asrEngine.SetCallbacks(func(partial string) {
			fmt.Printf("[正在倾听] %s\n", partial)
			if a.pipeline.State() == engine.StateSpeaking {
				a.pipeline.Interrupt()
			}
			a.emitEvent("avatar:speech_partial", partial)
			a.emitEvent("avatar:state", "listening")
		}, func(final string) {
			fmt.Printf("[听到输入] %s\n", final)
			a.emitEvent("avatar:speech_final", final)
			a.emitEvent("avatar:state", "thinking")
			go func() {
				err := a.pipeline.Chat(context.Background(), final)
				if err != nil {
					fmt.Printf("[对聊失败] %v\n", err)
					a.emitEvent("avatar:error", fmt.Sprintf("Chat error: %v", err))
				}
			}()
		}, func(speaking bool, energy float64) {
			now := time.Now()
			a.mu.Lock()
			shouldEmit := now.Sub(a.lastVAD) >= 120*time.Millisecond
			if shouldEmit {
				a.lastVAD = now
			}
			a.mu.Unlock()

			if shouldEmit {
				a.emitEvent("avatar:mic_energy", energy)
			}
			if speaking {
				if a.pipeline.State() == engine.StateSpeaking {
					a.mu.Lock()
					speakingAge := now.Sub(a.speakingStartTime)
					a.mu.Unlock()
					if speakingAge >= 350*time.Millisecond {
						a.pipeline.Interrupt()
					}
				}
				if a.pipeline.State() == engine.StateIdle {
					a.emitEvent("avatar:state", "listening")
				}
			}
		}, func(errMsg string) {
			fmt.Printf("[ASR 异常] %s\n", errMsg)
			a.emitEvent("avatar:error", errMsg)
		})
		a.asrEngine.SetStateCallback(func(s string) {
			if a.pipeline.State() == engine.StateListening || a.pipeline.State() == engine.StateIdle {
				a.emitEvent("avatar:state", s)
			}
		})

		go func() {
			if err := a.asrEngine.Start(ctx); err != nil {
				fmt.Printf("ASR engine start error: %v\n", err)
				a.emitEvent("avatar:error", fmt.Sprintf("语音引擎启动失败: %v", err))
			} else {
				fmt.Printf("[语音引擎] 原生 ASR 进程已成功启动 (模式: %s)\n", a.cfg.Mode)
			}
		}()
	}

	// 异步尝试启动本地伴生服务（如果存在模型）
	go func() {
		_ = a.sidecar.Start(context.Background())
	}()

	// 初始广播当前人格与羁绊数据
	if a.personaMgr != nil {
		a.emitEvent("avatar:persona", a.personaMgr.GetActiveSlot())
	}
	if a.bondMgr != nil {
		a.emitEvent("avatar:bond", a.bondMgr.GetData())
	}
	a.emitEvent("avatar:cloud_consent", a.cfg.CloudConsent)
	a.emitEvent("avatar:mode", string(a.cfg.Mode))

	// 若开启了联网大模型授权，异步完成云端网关握手与 Token 获取
	if a.cfg.CloudConsent && a.cloudClient != nil {
		fmt.Printf("[云端网关] 联网大模型授权已开启 (cloud_consent=true)，正在向网关 (%s) 建立连接...\n", a.cfg.CloudServerURL)
		go func() {
			ctxToken, cancelToken := context.WithTimeout(context.Background(), 3*time.Second)
			defer cancelToken()
			if res, err := a.cloudClient.AcquireSessionToken(ctxToken, true); err != nil {
				fmt.Printf("[云端网关] 初始握手失败: %v\n", err)
			} else {
				fmt.Printf("[云端网关] 成功建立会话 Room: %s\n", res.RoomName)
			}
		}()
	} else {
		fmt.Printf("[云端网关] 初始状态: 联网授权未开启 (cloud_consent=false)，处于纯离线隐私保护模式\n")
	}

	// 初始广播形态与桌宠外观配置
	a.emitEvent("avatar:display_form", a.cfg.DisplayForm)
	a.emitEvent("avatar:pet_skin", a.cfg.PetSkin)
	if a.cfg.DisplayForm == "capsule" {
		runtime.WindowSetSize(a.ctx, 360, 80)
	} else {
		runtime.WindowSetSize(a.ctx, 320, 360)
	}

	// 异步检测端侧小模型与云端网关服务连通性并提示
	go func() {
		time.Sleep(600 * time.Millisecond)
		ctxTest, cancelTest := context.WithTimeout(context.Background(), 1*time.Second)
		defer cancelTest()
		if !llm.ProbeEndpoint(ctxTest, a.cfg.LLM.Edge.BaseURL, "") {
			a.emitEvent("avatar:error", fmt.Sprintf("端侧小模型未连接 (%s)。请启动 LM Studio 或 Ollama 运行端侧小模型。", a.cfg.LLM.Edge.BaseURL))
		}
		if a.cfg.CloudConsent {
			req, err := http.NewRequestWithContext(ctxTest, http.MethodGet, a.cfg.CloudServerURL+"/health", nil)
			if err != nil {
				fmt.Printf("[服务探活] 云端网关请求创建失败 (%s): %v\n", a.cfg.CloudServerURL, err)
				a.emitEvent("avatar:error", fmt.Sprintf("云端网关异常: %v", err))
			} else if resp, err := http.DefaultClient.Do(req); err != nil || resp.StatusCode != http.StatusOK {
				fmt.Printf("[服务探活] 云端网关未启动或不可达 (%s)。如需使用大模型，请运行 make server\n", a.cfg.CloudServerURL)
				a.emitEvent("avatar:error", fmt.Sprintf("云端网关未启动 (%s)。如需使用大模型，请运行 make server 启动网关。", a.cfg.CloudServerURL))
			} else {
				_ = resp.Body.Close()
				fmt.Printf("[服务探活] 云端网关连通正常 (HTTP 200 OK): %s\n", a.cfg.CloudServerURL)
			}
		}
	}()
	// 初始伴侣醒来开场白（根据当前激活人格动态输出）
	go func() {
		time.Sleep(1200 * time.Millisecond)
		greeting := "你终于醒啦~ 今天想聊点什么呀？"
		if a.personaMgr != nil {
			active := a.personaMgr.GetActiveSlot()
			if active.Greeting != "" {
				greeting = active.Greeting
			}
		}
		a.emitEvent("avatar:speech", greeting)
	}()
}

// shutdown is called when the app terminates
func (a *App) shutdown(ctx context.Context) {
	if a.sidecar != nil {
		a.sidecar.Stop()
	}
	if a.asrEngine != nil {
		_ = a.asrEngine.Stop()
	}
	if a.pipeline != nil {
		a.pipeline.Interrupt()
	}
	if closer, ok := a.synth.(io.Closer); ok {
		_ = closer.Close()
	}
}

// SendTextMessage 处理来自前端的文本提问
func (a *App) SendTextMessage(text string) error {
	if text == "" {
		return nil
	}
	fmt.Printf("[文本输入] %s\n", text)
	go func() {
		err := a.pipeline.Chat(context.Background(), text)
		if err != nil {
			fmt.Printf("[对聊失败] %v\n", err)
			a.emitEvent("avatar:error", fmt.Sprintf("Chat error: %v", err))
		}
	}()
	return nil
}

// Interrupt 打断当前说话
func (a *App) Interrupt() {
	a.pipeline.Interrupt()
}

// GetState 获取当前状态
func (a *App) GetState() string {
	return string(a.pipeline.State())
}

// GetMode 获取当前交互模式 ("hands_free" 或 "ptt")
func (a *App) GetMode() string {
	a.mu.Lock()
	defer a.mu.Unlock()
	return string(a.cfg.Mode)
}

// ToggleMode 切换连续畅聊与快捷键触发模式
func (a *App) ToggleMode() string {
	a.mu.Lock()
	defer a.mu.Unlock()

	if a.cfg.Mode == config.ModeHandsFree {
		a.cfg.Mode = config.ModePTT
	} else {
		a.cfg.Mode = config.ModeHandsFree
	}
	_ = config.SaveConfig(a.cfg)
	if a.asrEngine != nil {
		_ = a.asrEngine.SetMode(string(a.cfg.Mode))
	}
	a.emitEvent("avatar:mode", string(a.cfg.Mode))
	return string(a.cfg.Mode)
}

// StartPTT 开始按键语音输入
func (a *App) StartPTT() error {
	if a.asrEngine == nil {
		return fmt.Errorf("asr engine not available")
	}
	return a.asrEngine.PTTStart()
}

// StopPTT 结束按键语音输入并触发识别
func (a *App) StopPTT() error {
	if a.asrEngine == nil {
		return fmt.Errorf("asr engine not available")
	}
	return a.asrEngine.PTTStop()
}

// ==================== 记忆管理 API ====================

func (a *App) GetMemoryData() memory.MemoryData {
	if a.vault == nil {
		return memory.MemoryData{}
	}
	return a.vault.GetData()
}

func (a *App) AddOrUpdateProfile(category, key, value string) memory.ProfileItem {
	if a.vault == nil {
		return memory.ProfileItem{}
	}
	item := a.vault.AddOrUpdateProfile(category, key, value)
	runtime.EventsEmit(a.ctx, "avatar:memory_updated", a.vault.GetData())
	return item
}

func (a *App) DeleteProfile(id string) bool {
	if a.vault == nil {
		return false
	}
	ok := a.vault.DeleteProfile(id)
	if ok {
		runtime.EventsEmit(a.ctx, "avatar:memory_updated", a.vault.GetData())
	}
	return ok
}

func (a *App) AddEpisode(content string, tags []string) memory.EpisodeItem {
	if a.vault == nil {
		return memory.EpisodeItem{}
	}
	item := a.vault.AddEpisode(content, tags)
	runtime.EventsEmit(a.ctx, "avatar:memory_updated", a.vault.GetData())
	return item
}

func (a *App) DeleteEpisode(id string) bool {
	if a.vault == nil {
		return false
	}
	ok := a.vault.DeleteEpisode(id)
	if ok {
		runtime.EventsEmit(a.ctx, "avatar:memory_updated", a.vault.GetData())
	}
	return ok
}

// ==================== 人格卡槽 API ====================

func (a *App) GetPersonaData() persona.PersonaData {
	if a.personaMgr == nil {
		return persona.PersonaData{}
	}
	return a.personaMgr.GetData()
}
// SetWindowExpanded 动态调整窗口大小（紧凑胶囊/桌宠 vs 展开管理抽屉）
func (a *App) SetWindowExpanded(expanded bool) {
	a.mu.Lock()
	defer a.mu.Unlock()
	a.isExpanded = expanded
	if a.ctx == nil {
		return
	}
	if expanded {
		runtime.WindowSetSize(a.ctx, 360, 520)
	} else {
		if a.cfg.DisplayForm == "capsule" {
			runtime.WindowSetSize(a.ctx, 360, 80)
		} else {
			runtime.WindowSetSize(a.ctx, 320, 360)
		}
	}
}

func (a *App) SetActivePersona(id string) (persona.PersonaSlot, error) {
	if a.personaMgr == nil {
		return persona.PersonaSlot{}, fmt.Errorf("persona manager not initialized")
	}
	slot, err := a.personaMgr.SetActiveSlot(id)
	if err == nil {
		if a.pipeline != nil {
			a.pipeline.UpdateVoiceConfig(slot.VoiceOverride, slot.RateOverride)
		}
		runtime.EventsEmit(a.ctx, "avatar:persona", slot)
	}
	return slot, err
}

func (a *App) RotatePersona() persona.PersonaSlot {
	if a.personaMgr == nil {
		return persona.PersonaSlot{}
	}
	slot := a.personaMgr.RotateSlot()
	if a.pipeline != nil {
		a.pipeline.UpdateVoiceConfig(slot.VoiceOverride, slot.RateOverride)
	}
	runtime.EventsEmit(a.ctx, "avatar:persona", slot)
	return slot
}

func (a *App) SetAutoSchedule(enable bool) {
	if a.personaMgr != nil {
		a.personaMgr.SetAutoSchedule(enable)
	}
}

// ==================== 关系羁绊 API ====================

func (a *App) GetBondData() persona.BondData {
	if a.bondMgr == nil {
		return persona.BondData{}
	}
	return a.bondMgr.GetData()
}

// CheckEngineStatus 检测本地端侧与云端可用状态
func (a *App) CheckEngineStatus() map[string]bool {
	ctx, cancel := context.WithTimeout(context.Background(), 1*time.Second)
	defer cancel()

	edgeOk := llm.ProbeEndpoint(ctx, a.cfg.LLM.Edge.BaseURL, "")
	cloudGatewayOk := false
	req, err := http.NewRequestWithContext(ctx, http.MethodGet, a.cfg.CloudServerURL+"/health", nil)
	if err == nil {
		if resp, err := http.DefaultClient.Do(req); err == nil {
			cloudGatewayOk = (resp.StatusCode == http.StatusOK)
			_ = resp.Body.Close()
		}
	}
	ollamaOk := llm.ProbeEndpoint(ctx, "http://127.0.0.1:11434/v1", "")

	fmt.Printf("[服务状态] 探活检测 | 端侧SLM: %v (%s) | 云端网关: %v (%s) | 联网授权: %v\n", edgeOk, a.cfg.LLM.Edge.BaseURL, cloudGatewayOk, a.cfg.CloudServerURL, a.cfg.CloudConsent)

	return map[string]bool{
		"local_sidecar": edgeOk,
		"edge_slm":      edgeOk,
		"cloud_gateway": cloudGatewayOk,
		"cloud_consent": a.cfg.CloudConsent,
		"ollama":        ollamaOk,
	}
}
// GetDualModelInfo 获取当前生效的端侧小模型与云端大模型配置信息
func (a *App) GetDualModelInfo() map[string]string {
	a.mu.Lock()
	defer a.mu.Unlock()
	return map[string]string{
		"edge_url":      a.cfg.LLM.Edge.BaseURL,
		"edge_model":    a.cfg.LLM.Edge.Model,
		"cloud_gateway": a.cfg.CloudServerURL,
		"cloud_consent": fmt.Sprintf("%t", a.cfg.CloudConsent),
	}
}

// SetCloudConsent 切换是否开启联网大模型授权
func (a *App) SetCloudConsent(consented bool) bool {
	a.mu.Lock()
	a.cfg.CloudConsent = consented
	_ = config.SaveConfig(a.cfg)
	a.mu.Unlock()

	fmt.Printf("[云端配置] 联网大模型授权变更 -> cloud_consent=%v\n", consented)
	a.pipeline.SetCloudConsent(consented)
	a.emitEvent("avatar:cloud_consent", consented)

	if consented && a.cloudClient != nil {
		fmt.Printf("[云端网关] 授权开启，正在向网关 (%s) 申请会话 Token...\n", a.cfg.CloudServerURL)
		go func() {
			ctxToken, cancelToken := context.WithTimeout(context.Background(), 3*time.Second)
			defer cancelToken()
			_, _ = a.cloudClient.AcquireSessionToken(ctxToken, true)
		}()
	} else {
		fmt.Printf("[云端网关] 联网授权已关闭，后续开放式问题将不再上云，严格保护本地隐私\n")
	}
	return consented
}

// ToggleCloudConsent 切换联网大模型授权状态
func (a *App) ToggleCloudConsent() bool {
	a.mu.Lock()
	newVal := !a.cfg.CloudConsent
	a.mu.Unlock()
	return a.SetCloudConsent(newVal)
}

// GetCloudConsent 获取当前联网大模型授权状态
func (a *App) GetCloudConsent() bool {
	a.mu.Lock()
	defer a.mu.Unlock()
	return a.cfg.CloudConsent
}

// GetCloudServerURL 获取当前云端网关服务地址
func (a *App) GetCloudServerURL() string {
	a.mu.Lock()
	defer a.mu.Unlock()
	return a.cfg.CloudServerURL
}

// SetCloudServerURL 更新云端网关地址并重新绑定
func (a *App) SetCloudServerURL(url string) string {
	a.mu.Lock()
	a.cfg.CloudServerURL = url
	_ = config.SaveConfig(a.cfg)
	a.cloudClient = cloud.NewClient(url, "user_mac", "mac_client_01", "mac")
	a.pipeline.SetCloudClient(a.cloudClient)
	a.mu.Unlock()
	fmt.Printf("[云端配置] 云端网关服务地址更新为: %s\n", url)
	return url
}

// ==================== 桌面宠物 API ====================

// GetDisplayForm 获取当前形态 ("pet" 桌面宠物 或 "capsule" 悬浮胶囊)
func (a *App) GetDisplayForm() string {
	a.mu.Lock()
	defer a.mu.Unlock()
	if a.cfg.DisplayForm == "" {
		return "pet"
	}
	return a.cfg.DisplayForm
}

// SetDisplayForm 切换桌面宠物 / 极简胶囊形态并调整窗口
func (a *App) SetDisplayForm(form string) string {
	a.mu.Lock()
	defer a.mu.Unlock()

	if form != "capsule" {
		form = "pet"
	}
	prevForm := a.cfg.DisplayForm
	a.cfg.DisplayForm = form
	_ = config.SaveConfig(a.cfg)

	if a.ctx != nil {
		if !a.isExpanded {
			if form == "capsule" {
				runtime.WindowSetSize(a.ctx, 360, 80)
			} else {
				runtime.WindowSetSize(a.ctx, 320, 360)
			}
		}
		if prevForm != form {
			runtime.EventsEmit(a.ctx, "avatar:display_form", form)
		}
	}
	return form
}

// GetPetSkin 获取当前桌宠皮肤 ID (默认官方宠伴: luoxiaohei2d)
func (a *App) GetPetSkin() string {
	a.mu.Lock()
	defer a.mu.Unlock()
	if a.cfg.PetSkin == "" {
		return "luoxiaohei2d"
	}
	return a.cfg.PetSkin
}

// SetPetSkin 切换桌宠皮肤
func (a *App) SetPetSkin(skinID string) string {
	a.mu.Lock()
	defer a.mu.Unlock()

	if skinID == "" {
		skinID = "luoxiaohei2d"
	}
	if a.cfg.PetSkin == skinID {
		return skinID
	}
	a.cfg.PetSkin = skinID
	_ = config.SaveConfig(a.cfg)

	if a.ctx != nil {
		runtime.EventsEmit(a.ctx, "avatar:pet_skin", skinID)
	}
	return skinID
}

// GetSkinsList 获取内置和已导入的皮肤列表
func (a *App) GetSkinsList() []skin.SkinInfo {
	if a.skinMgr == nil {
		return skin.BuiltinSkins
	}
	return a.skinMgr.ListSkins()
}

// ImportSkinPackage 导入 Codex pet 皮肤包（目录、pet.json 或 zip）
func (a *App) ImportSkinPackage(sourcePath string) (skin.SkinInfo, error) {
	if a.skinMgr == nil {
		return skin.SkinInfo{}, fmt.Errorf("skin manager not initialized")
	}
	info, err := a.skinMgr.ImportSkin(sourcePath)
	if err != nil {
		return skin.SkinInfo{}, err
	}
	// 自动切换为新导入的皮肤
	a.SetPetSkin(info.ID)
	return info, nil
}

// InteractPet 桌面宠物交互（抚摸/投喂/戳戳/唤醒）
func (a *App) InteractPet(action string) map[string]interface{} {
	a.mu.Lock()
	defer a.mu.Unlock()

	var bondData persona.BondData
	var leveledUp bool
	if a.bondMgr != nil {
		_, leveledUp = a.bondMgr.AddInteraction()
		bondData = a.bondMgr.GetData()
		if a.ctx != nil {
			runtime.EventsEmit(a.ctx, "avatar:bond", bondData)
		}
	}

	msg := "高兴地跳了起来！"
	cue := "jumping"
	switch action {
	case "pet":
		if a.cfg.PetSkin == "luoxiaohei2d" {
			msg = "罗小黑舒服地眯起黄绿大眼，欢快摇了摇分叉尾巴~ (亲密度 +5!)"
		} else if a.cfg.PetSkin == "whale" {
			msg = "舒服地眯起眼睛晃动鱼鳍~ (亲密度 +5!)"
		} else if a.cfg.PetSkin == "cat" {
			msg = "舒服地眯起眼睛发出呼噜声~ (亲密度 +5!)"
		} else if a.cfg.PetSkin == "fox" {
			msg = "欢快地摇着毛茸茸的大尾巴~ (亲密度 +5!)"
		} else {
			msg = "舒服地眯起眼睛贴了贴你~ (亲密度 +5!)"
		}
		cue = "jumping"
	case "feed":
		if a.cfg.PetSkin == "luoxiaohei2d" {
			msg = "罗小黑敏捷暴风干饭，一口吞下小鱼干！(亲密度 +5!)"
		} else if a.cfg.PetSkin == "whale" {
			msg = "嗷呜一口吃掉白饭配鱼片，满脸满足！"
		} else if a.cfg.PetSkin == "cat" {
			msg = "嗷呜一口吃掉小鱼干，吧唧着嘴巴超开心！"
		} else {
			msg = "嗷呜一口吃掉小零食，满脸满足！"
		}
		cue = "running"
	case "rice":
		if a.cfg.PetSkin == "luoxiaohei2d" {
			msg = "罗小黑狼吞虎咽狂吃大米饭，满足地打了个饱嗝~ (亲密度 +5!)"
		} else if a.cfg.PetSkin == "whale" {
			msg = "捧着热气腾腾的大米饭大口干饭！真香~ (亲密度 +5!)"
		} else if a.cfg.PetSkin == "cat" {
			msg = "把小脑袋埋进大白饭碗里大口吧唧吧唧！(亲密度 +5!)"
		} else {
			msg = "开心地享用大米饭，满脸满足！(亲密度 +5!)"
		}
		cue = "running"
	case "turbo":
		if a.cfg.PetSkin == "luoxiaohei2d" {
			msg = "罗小黑飞身扑向食物，两只爪子疯狂刨饭！(亲密度 +5!)"
		} else if a.cfg.PetSkin == "whale" {
			msg = "抱紧钢盆疯狂干饭，两只小脚丫欢快扑腾乱蹬！(亲密度 +5!)"
		} else if a.cfg.PetSkin == "cat" {
			msg = "抱住大碗狂吃一空，心满意足地舔着胡须！(亲密度 +5!)"
		} else {
			msg = "风卷残云般狂吃大餐，元气满满！(亲密度 +5!)"
		}
		cue = "running"
	case "grass":
		if a.cfg.PetSkin == "luoxiaohei2d" {
			msg = "罗小黑敏捷纵跳扑住逗猫草，耳朵开心地抖了抖~ (亲密度 +5!)"
		} else {
			msg = "一个飞扑按住小草玩具，尾巴得意地摇了摇~ (亲密度 +5!)"
		}
		cue = "jumping"
	case "poke":
		if a.cfg.PetSkin == "luoxiaohei2d" {
			msg = "罗小黑转过头眨了眨黄绿大眼睛，双耳竖起看着你：喵？"
		} else {
			msg = "歪过头眨巴着眼睛看着你：怎么啦？"
		}
		cue = "jumping"
	case "wake":
		if a.cfg.PetSkin == "luoxiaohei2d" {
			msg = "罗小黑伸了个懒腰抖抖耳朵，迈着轻盈猫步开始巡视桌面啦！"
		} else {
			msg = "揉了揉眼睛，元气满满地醒来啦！"
		}
		if a.personaMgr != nil {
			active := a.personaMgr.GetActiveSlot()
			if active.Greeting != "" {
				msg = active.Greeting
			}
		}
		cue = "wake"
	}

	if leveledUp {
		msg = fmt.Sprintf("🎉 羁绊升级到 %s！", bondData.LevelName)
	}

	return map[string]interface{}{
		"action":    action,
		"message":   msg,
		"cue":       cue,
		"xp":        bondData.XP,
		"level":     bondData.Level,
		"levelName": bondData.LevelName,
		"leveledUp": leveledUp,
	}
}

// ToggleAlwaysOnTop 切换窗口置顶
func (a *App) ToggleAlwaysOnTop() bool {
	a.mu.Lock()
	defer a.mu.Unlock()

	a.cfg.AlwaysOnTop = !a.cfg.AlwaysOnTop
	_ = config.SaveConfig(a.cfg)
	if a.ctx != nil {
		runtime.WindowSetAlwaysOnTop(a.ctx, a.cfg.AlwaysOnTop)
	}
	return a.cfg.AlwaysOnTop
}

// ==================== 自主漫游与手感调参 (DialKit) API ====================

// ToggleAutoRoaming 切换桌面自主漫游开关
func (a *App) ToggleAutoRoaming() bool {
	a.mu.Lock()
	defer a.mu.Unlock()
	a.cfg.AutoRoaming = !a.cfg.AutoRoaming
	_ = config.SaveConfig(a.cfg)
	if a.ctx != nil {
		runtime.EventsEmit(a.ctx, "avatar:auto_roaming", a.cfg.AutoRoaming)
	}
	return a.cfg.AutoRoaming
}

// GetAutoRoaming 获取桌面自主漫游开关状态
func (a *App) GetAutoRoaming() bool {
	a.mu.Lock()
	defer a.mu.Unlock()
	return a.cfg.AutoRoaming
}

// SetAutoRoaming 设置桌面自主漫游开关
func (a *App) SetAutoRoaming(enable bool) bool {
	a.mu.Lock()
	defer a.mu.Unlock()
	a.cfg.AutoRoaming = enable
	_ = config.SaveConfig(a.cfg)
	if a.ctx != nil {
		runtime.EventsEmit(a.ctx, "avatar:auto_roaming", a.cfg.AutoRoaming)
	}
	return a.cfg.AutoRoaming
}

// GetDialParams 获取 DialKit 调参参数 (scale, speed)
func (a *App) GetDialParams() map[string]float64 {
	a.mu.Lock()
	defer a.mu.Unlock()
	scale := a.cfg.PetScale
	if scale == 0 {
		scale = 1.15
	}
	speed := a.cfg.RoamSpeed
	if speed == 0 {
		speed = 1.2
	}
	return map[string]float64{
		"scale": scale,
		"speed": speed,
	}
}

// SetDialParam 设置 DialKit 参数
func (a *App) SetDialParam(key string, val float64) {
	a.mu.Lock()
	defer a.mu.Unlock()
	switch key {
	case "scale":
		a.cfg.PetScale = val
	case "speed":
		a.cfg.RoamSpeed = val
	}
	_ = config.SaveConfig(a.cfg)
	if a.ctx != nil {
		runtime.EventsEmit(a.ctx, "avatar:dial_param", map[string]interface{}{
			"key": key,
			"val": val,
		})
	}
}

// GetWindowPosition 获取原生窗口坐标
func (a *App) GetWindowPosition() []int {
	if a.ctx == nil {
		return []int{0, 0}
	}
	x, y := runtime.WindowGetPosition(a.ctx)
	return []int{x, y}
}

// SetWindowPosition 设置原生窗口坐标并支持贴边吸附
func (a *App) SetWindowPosition(x, y int) {
	if a.ctx == nil {
		return
	}
	// 距离屏幕左边缘 < 30px 自动贴边
	if x < 30 && x >= 0 {
		x = 0
	}
	if y < 30 && y >= 0 {
		y = 0
	}
	runtime.WindowSetPosition(a.ctx, x, y)
}

// QuitApp 退出应用
func (a *App) QuitApp() {
	if a.ctx != nil {
		runtime.Quit(a.ctx)
	}
}
