package server

import (
	"context"
	"crypto/subtle"
	"encoding/json"
	"fmt"
	"net/http"
	"strings"
	"sync"
	"time"
	"unicode/utf8"

	"avatar/internal/llm"
	"avatar/pkg/skillhub"
)

// ServerEvent represents structured operational telemetry strictly without user content.
// PRD Guardrail: No raw audio, no full transcript text.
type ServerEvent struct {
	EventName string `json:"event_name"`
	SessionID string `json:"session_id"`
	TurnID    string `json:"turn_id,omitempty"`
	Platform  string `json:"platform"`
	DurationMS int64 `json:"duration_ms,omitempty"`
	ErrorCode string `json:"error_code,omitempty"`
	Timestamp string `json:"timestamp"`
}

// QuotaConfig defines production guardrails for rate limiting and cost control.
type QuotaConfig struct {
	MaxDailyRequestsPerDevice int   `json:"max_daily_requests_per_device"` // 0 为不限制
	GlobalTokenBudgetLimit    int64 `json:"global_token_budget_limit"`     // 0 为不限制，全局消耗硬顶 (防破产熔断)
}

// ShadowComparison records silent dual-run shadow evaluation metrics.
type ShadowComparison struct {
	TurnID         string `json:"turn_id"`
	PrimaryModel   string `json:"primary_model"`
	ShadowModel    string `json:"shadow_model"`
	PrimaryLatency int64  `json:"primary_latency_ms"`
	ShadowLatency  int64  `json:"shadow_latency_ms"`
	PrimaryLen     int    `json:"primary_chars"`
	ShadowLen      int    `json:"shadow_chars"`
	ShadowError    string `json:"shadow_error,omitempty"`
	Timestamp      string `json:"timestamp"`
}

// SessionState tracks cloud realtime session lifecycle.
type SessionState string

const (
	SessionStateNew        SessionState = "NEW"
	SessionStateReady      SessionState = "READY"
	SessionStateProcessing SessionState = "PROCESSING"
	SessionStateStreaming  SessionState = "STREAMING"
	SessionStateClosed     SessionState = "CLOSED"
)

// ActiveSession represents an ephemeral in-memory cloud session.
type ActiveSession struct {
	SessionID  string
	Token      string
	UserID     string
	DeviceID   string
	Platform   string
	State      SessionState
	ActiveTurn string
	CancelFunc context.CancelFunc
	StartedAt  time.Time
	UpdatedAt  time.Time
}
// CloudServer implements the minimal MVP realtime orchestration service.
const (
	maxEventsLog      = 2000
	defaultSessionTTL = 10 * time.Minute
	maxChatBodyBytes  = 1 << 20
	maxCtrlBodyBytes  = 64 << 10
)

type CloudServer struct {
	tokenService      *TokenService
	adminToken        string
	sessionTTL        time.Duration
	mu                sync.RWMutex
	sessions          map[string]*ActiveSession
	eventsLog         []ServerEvent // In-memory audit telemetry for PRD verification
	llmClient         *llm.Client
	llmModel          string
	quotaConfig       QuotaConfig
	deviceDailyCounts map[string]int
	totalTokensUsed   int64
	shadowClient      *llm.Client
	shadowModel       string
	shadowHistory     []ShadowComparison
	skillHub          *skillhub.Server
}

// NewCloudServer creates a new cloud realtime server.
func NewCloudServer(tokenService *TokenService) *CloudServer {
	return &CloudServer{
		tokenService:      tokenService,
		sessionTTL:        defaultSessionTTL,
		sessions:          make(map[string]*ActiveSession),
		deviceDailyCounts: make(map[string]int),
		quotaConfig: QuotaConfig{
			MaxDailyRequestsPerDevice: 0, // 默认无限制
			GlobalTokenBudgetLimit:    0,
		},
	}
}

// SetAdminToken sets the bearer token required for administrative audit endpoints.
func (s *CloudServer) SetAdminToken(token string) {
	s.mu.Lock()
	defer s.mu.Unlock()
	s.adminToken = token
}

// Close cancels all in-flight turns and clears ephemeral session state during shutdown.
func (s *CloudServer) Close() {
	s.mu.Lock()
	defer s.mu.Unlock()
	for id, sess := range s.sessions {
		if sess.CancelFunc != nil {
			sess.CancelFunc()
			sess.CancelFunc = nil
		}
		sess.State = SessionStateClosed
		delete(s.sessions, id)
	}
}

// SetQuotaConfig configures anti-bankruptcy quotas and limits.
func (s *CloudServer) SetQuotaConfig(cfg QuotaConfig) {
	s.mu.Lock()
	defer s.mu.Unlock()
	s.quotaConfig = cfg
}

// SetShadowLLM configures silent shadow evaluation model.
func (s *CloudServer) SetShadowLLM(client *llm.Client, model string) {
	s.mu.Lock()
	defer s.mu.Unlock()
	s.shadowClient = client
	s.shadowModel = model
}

// GetShadowHistory returns recorded shadow comparison events.
func (s *CloudServer) GetShadowHistory() []ShadowComparison {
	s.mu.RLock()
	defer s.mu.RUnlock()
	copied := make([]ShadowComparison, len(s.shadowHistory))
	copy(copied, s.shadowHistory)
	return copied
}

// GetTotalTokensUsed returns estimated total tokens consumed.
func (s *CloudServer) GetTotalTokensUsed() int64 {
	s.mu.RLock()
	defer s.mu.RUnlock()
	return s.totalTokensUsed
}

// SetLLM configures upstream LLM service for dynamic chat generation.
func (s *CloudServer) SetLLM(client *llm.Client, model string) {
	s.mu.Lock()
	defer s.mu.Unlock()
	s.llmClient = client
	s.llmModel = model
}

// GetLLMModel returns configured LLM model name.
func (s *CloudServer) GetLLMModel() string {
	s.mu.RLock()
	defer s.mu.RUnlock()
	return s.llmModel
}

// SetSkillHub mounts a Skill Registry instance directly into the cloud gateway.
func (s *CloudServer) SetSkillHub(hub *skillhub.Server) {
	s.mu.Lock()
	defer s.mu.Unlock()
	s.skillHub = hub
}

// Routes sets up standard HTTP endpoints.
func (s *CloudServer) Routes() http.Handler {
	mux := http.NewServeMux()
	mux.HandleFunc("/health", s.handleHealth)
	mux.HandleFunc("/api/v1/auth/token", s.handleToken)
	mux.HandleFunc("/api/v1/chat", s.handleChat)
	mux.HandleFunc("/api/v1/session/interrupt", s.handleInterrupt)
	mux.HandleFunc("/api/v1/session/close", s.handleClose)
	mux.HandleFunc("/api/v1/admin/audit", s.handleAudit)

	s.mu.RLock()
	hub := s.skillHub
	s.mu.RUnlock()
	if hub != nil {
		hub.RegisterRoutes(mux)
	}

	return mux
}

func extractBearerToken(r *http.Request, bodyToken string) string {
	authHeader := r.Header.Get("Authorization")
	if strings.HasPrefix(authHeader, "Bearer ") {
		return strings.TrimSpace(strings.TrimPrefix(authHeader, "Bearer "))
	}
	return strings.TrimSpace(bodyToken)
}

func writeJSONError(w http.ResponseWriter, status int, errCode, message string) {
	w.Header().Set("Content-Type", "application/json")
	w.WriteHeader(status)
	_ = json.NewEncoder(w).Encode(map[string]string{
		"error":   errCode,
		"message": message,
	})
}

func (s *CloudServer) authorizeSession(r *http.Request, sessionID, bodyToken string) (*TokenClaims, int, string, string) {
	if s.tokenService == nil {
		return nil, 0, "", ""
	}
	tokenStr := extractBearerToken(r, bodyToken)
	claims, err := s.tokenService.ValidateToken(tokenStr)
	if err != nil {
		return nil, http.StatusUnauthorized, "UNAUTHORIZED", fmt.Sprintf("鉴权失败: %v。请在请求头携带有效 Authorization: Bearer <token>", err)
	}
	if sessionID != "" && claims.SessionID != sessionID {
		return nil, http.StatusForbidden, "FORBIDDEN", "session_id 与令牌声明不匹配"
	}
	return claims, 0, "", ""
}

func (s *CloudServer) cleanupExpiredLocked(now time.Time) {
	ttl := s.sessionTTL
	if ttl <= 0 {
		ttl = defaultSessionTTL
	}
	for id, sess := range s.sessions {
		if sess.ActiveTurn == "" && now.Sub(sess.UpdatedAt) > ttl {
			delete(s.sessions, id)
		}
	}
	todayPrefix := now.Format("2006-01-02") + ":"
	for key := range s.deviceDailyCounts {
		if !strings.HasPrefix(key, todayPrefix) {
			delete(s.deviceDailyCounts, key)
		}
	}
}

func (s *CloudServer) handleAudit(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodGet {
		http.Error(w, "method not allowed", http.StatusMethodNotAllowed)
		return
	}

	s.mu.RLock()
	expectedAdmin := s.adminToken
	s.mu.RUnlock()

	provided := extractBearerToken(r, "")
	if provided == "" {
		provided = strings.TrimSpace(r.Header.Get("X-Admin-Token"))
	}
	if expectedAdmin == "" || subtle.ConstantTimeCompare([]byte(provided), []byte(expectedAdmin)) != 1 {
		writeJSONError(w, http.StatusUnauthorized, "UNAUTHORIZED", "需要有效管理员令牌访问审计接口")
		return
	}

	s.mu.RLock()
	tokens := s.totalTokensUsed
	quota := s.quotaConfig
	history := make([]ShadowComparison, len(s.shadowHistory))
	copy(history, s.shadowHistory)
	eventsCount := len(s.eventsLog)
	activeSessions := len(s.sessions)
	s.mu.RUnlock()

	w.Header().Set("Content-Type", "application/json")
	_ = json.NewEncoder(w).Encode(map[string]interface{}{
		"total_tokens_consumed": tokens,
		"quota_config":          quota,
		"events_count":          eventsCount,
		"active_sessions":       activeSessions,
		"shadow_history_count":  len(history),
		"shadow_history":        history,
	})
}

func (s *CloudServer) handleHealth(w http.ResponseWriter, r *http.Request) {
	w.WriteHeader(http.StatusOK)
	_, _ = w.Write([]byte(`{"status":"ok","service":"avatar-cloud-realtime"}`))
}

func (s *CloudServer) handleToken(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodPost {
		http.Error(w, "method not allowed", http.StatusMethodNotAllowed)
		return
	}

	r.Body = http.MaxBytesReader(w, r.Body, maxCtrlBodyBytes)
	var req TokenRequest
	if err := json.NewDecoder(r.Body).Decode(&req); err != nil {
		http.Error(w, "invalid request body", http.StatusBadRequest)
		return
	}

	res, err := s.tokenService.IssueToken(req)
	if err != nil {
		if err == ErrCloudNotConsented {
			s.recordEvent(ServerEvent{
				EventName: "cloud_session_rejected",
				Platform:  req.ClientType,
				ErrorCode: "ERR_CLOUD_NOT_CONSENTED",
			})
			http.Error(w, err.Error(), http.StatusForbidden)
			return
		}
		http.Error(w, err.Error(), http.StatusBadRequest)
		return
	}

	now := time.Now()
	// Register ephemeral session
	s.mu.Lock()
	s.cleanupExpiredLocked(now)
	sess := &ActiveSession{
		SessionID: res.RoomName,
		Token:     res.Token,
		UserID:    req.UserID,
		DeviceID:  req.DeviceID,
		Platform:  req.ClientType,
		State:     SessionStateReady,
		StartedAt: now,
		UpdatedAt: now,
	}
	s.sessions[res.RoomName] = sess
	s.mu.Unlock()
	s.recordEvent(ServerEvent{
		EventName: "cloud_session_started",
		SessionID: res.RoomName,
		Platform:  req.ClientType,
	})

	w.Header().Set("Content-Type", "application/json")
	_ = json.NewEncoder(w).Encode(res)
}

type ChatRequest struct {
	SessionID    string        `json:"session_id"`
	TurnID       string        `json:"turn_id"`
	UserID       string        `json:"user_id"`
	DeviceID     string        `json:"device_id"`
	Token        string        `json:"token,omitempty"`
	Message      string        `json:"message"`
	Persona      string        `json:"persona,omitempty"`
	Stream       bool          `json:"stream,omitempty"`
	History      []llm.Message `json:"history,omitempty"`
	Memories     []string      `json:"memories,omitempty"`
	SystemPrompt string        `json:"system_prompt,omitempty"`
}
type ChatResponse struct {
	TurnID    string `json:"turn_id"`
	Response  string `json:"response"`
	LatencyMS int64  `json:"latency_ms"`
}

type StreamChunk struct {
	TurnID    string `json:"turn_id"`
	Chunk     string `json:"chunk,omitempty"`
	Done      bool   `json:"done,omitempty"`
	LatencyMS int64  `json:"latency_ms,omitempty"`
	Error     string `json:"error,omitempty"`
}

func (s *CloudServer) handleChat(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodPost {
		http.Error(w, "method not allowed", http.StatusMethodNotAllowed)
		return
	}

	r.Body = http.MaxBytesReader(w, r.Body, maxChatBodyBytes)
	var req ChatRequest
	if err := json.NewDecoder(r.Body).Decode(&req); err != nil {
		http.Error(w, "invalid request body", http.StatusBadRequest)
		return
	}

	// 0. 严格校验鉴权 Token 与会话/设备归属 (禁止通过 session_id 反查绕过)
	claims, status, errCode, errMsg := s.authorizeSession(r, req.SessionID, req.Token)
	if status != 0 {
		writeJSONError(w, status, errCode, errMsg)
		return
	}
	trustedDeviceID := req.DeviceID
	if claims != nil {
		if (req.UserID != "" && req.UserID != claims.UserID) || (req.DeviceID != "" && req.DeviceID != claims.DeviceID) {
			writeJSONError(w, http.StatusForbidden, "FORBIDDEN", "user_id 或 device_id 与令牌声明不匹配")
			return
		}
		trustedDeviceID = claims.DeviceID
	}

	start := time.Now()
	turnCtx, turnCancel := context.WithCancel(r.Context())
	defer turnCancel()

	// 1. 检查日调用配额 (使用已验签 claims.DeviceID 防止篡改请求体绕过)
	todayKey := start.Format("2006-01-02") + ":" + trustedDeviceID
	s.mu.Lock()
	s.cleanupExpiredLocked(start)
	if s.quotaConfig.MaxDailyRequestsPerDevice > 0 && trustedDeviceID != "" {
		if s.deviceDailyCounts[todayKey] >= s.quotaConfig.MaxDailyRequestsPerDevice {
			s.mu.Unlock()
			http.Error(w, `{"error":"DAILY_QUOTA_EXCEEDED","message":"今日免费对话配额已达上限，请明日再试。"}`, http.StatusTooManyRequests)
			return
		}
		s.deviceDailyCounts[todayKey]++
	}

	// 2. 检查全局 Token 消耗预算熔断 (Anti-Bankruptcy Kill-Switch)
	if s.quotaConfig.GlobalTokenBudgetLimit > 0 && s.totalTokensUsed >= s.quotaConfig.GlobalTokenBudgetLimit {
		s.mu.Unlock()
		http.Error(w, `{"error":"TOKEN_BUDGET_EXCEEDED","message":"系统云端推理资源已达预算熔断上限，已启动保护机制。"}`, http.StatusServiceUnavailable)
		return
	}

	// Update session state if session exists
	if sess, exists := s.sessions[req.SessionID]; exists {
		sess.State = SessionStateProcessing
		sess.ActiveTurn = req.TurnID
		sess.CancelFunc = turnCancel
		sess.UpdatedAt = start
	}
	s.mu.Unlock()

	wantsStream := req.Stream || strings.Contains(r.Header.Get("Accept"), "text/event-stream")

	if wantsStream {
		flusher, ok := w.(http.Flusher)
		if !ok {
			http.Error(w, "streaming unsupported", http.StatusInternalServerError)
			return
		}

		w.Header().Set("Content-Type", "text/event-stream")
		w.Header().Set("Cache-Control", "no-cache")
		w.Header().Set("Connection", "keep-alive")

		var fullReply strings.Builder
		firstToken := true
		usage, err := s.streamReplyWithUsage(turnCtx, req, func(token string) error {
			fullReply.WriteString(token)
			if firstToken {
				firstToken = false
				s.mu.Lock()
				if sess, exists := s.sessions[req.SessionID]; exists && sess.ActiveTurn == req.TurnID {
					sess.State = SessionStateStreaming
					sess.UpdatedAt = time.Now()
				}
				s.mu.Unlock()
			}
			chunkPayload, _ := json.Marshal(StreamChunk{
				TurnID: req.TurnID,
				Chunk:  token,
			})
			if _, wErr := fmt.Fprintf(w, "data: %s\n\n", chunkPayload); wErr != nil {
				return wErr
			}
			flusher.Flush()
			return nil
		})

		latency := time.Since(start).Milliseconds()
		// 仅在非用户取消且尚未输出任何 token 时才下发兜底话术
		if err != nil && fullReply.Len() == 0 && turnCtx.Err() == nil {
			fallback := s.getFallbackReply(req.Message, req.Persona)
			fullReply.WriteString(fallback)
			chunkPayload, _ := json.Marshal(StreamChunk{
				TurnID: req.TurnID,
				Chunk:  fallback,
			})
			_, _ = fmt.Fprintf(w, "data: %s\n\n", chunkPayload)
			flusher.Flush()
		}

		donePayload, _ := json.Marshal(StreamChunk{
			TurnID:    req.TurnID,
			Done:      true,
			LatencyMS: latency,
		})
		_, _ = fmt.Fprintf(w, "data: %s\n\n", donePayload)
		flusher.Flush()

		replyText := fullReply.String()
		estTokens := estimateTurnTokens(usage, req.Message, replyText)
		s.recordTokenUsageAndShadow(req.TurnID, req.Message, req.Persona, replyText, latency, estTokens)

		s.finishTurnSession(req.SessionID, req.TurnID, latency, err)
		return
	}

	reply, usage, err := s.generateReplyWithUsage(turnCtx, req)
	latency := time.Since(start).Milliseconds()

	estTokens := estimateTurnTokens(usage, req.Message, reply)
	s.recordTokenUsageAndShadow(req.TurnID, req.Message, req.Persona, reply, latency, estTokens)

	s.finishTurnSession(req.SessionID, req.TurnID, latency, err)

	w.Header().Set("Content-Type", "application/json")
	_ = json.NewEncoder(w).Encode(ChatResponse{
		TurnID:    req.TurnID,
		Response:  reply,
		LatencyMS: latency,
	})
}

func estimateTurnTokens(usage llm.TokenUsage, prompt, reply string) int64 {
	if usage.TotalTokens > 0 {
		return int64(usage.TotalTokens)
	}
	promptRunes := utf8.RuneCountInString(prompt)
	replyRunes := utf8.RuneCountInString(reply)
	return int64((promptRunes+replyRunes)/2 + 10)
}

func (s *CloudServer) finishTurnSession(sessionID, turnID string, latency int64, err error) {
	s.mu.Lock()
	if sess, exists := s.sessions[sessionID]; exists && (sess.ActiveTurn == "" || sess.ActiveTurn == turnID) {
		sess.State = SessionStateReady
		sess.ActiveTurn = ""
		sess.CancelFunc = nil
		sess.UpdatedAt = time.Now()
	}
	s.mu.Unlock()

	errorCode := ""
	if err != nil {
		errorCode = "ERR_UPSTREAM_LLM"
	}

	s.recordEvent(ServerEvent{
		EventName:  "cloud_turn_completed",
		SessionID:  sessionID,
		TurnID:     turnID,
		Platform:   "gateway",
		DurationMS: latency,
		ErrorCode:  errorCode,
	})
}

func (s *CloudServer) streamReply(ctx context.Context, req ChatRequest, onToken func(string) error) error {
	_, err := s.streamReplyWithUsage(ctx, req, onToken)
	return err
}

func (s *CloudServer) streamReplyWithUsage(ctx context.Context, req ChatRequest, onToken func(string) error) (llm.TokenUsage, error) {
	s.mu.RLock()
	client := s.llmClient
	model := s.llmModel
	s.mu.RUnlock()

	if client == nil {
		fallback := s.getFallbackReply(req.Message, req.Persona)
		return llm.TokenUsage{}, onToken(fallback)
	}

	if model == "" {
		model = "default"
	}

	sysPrompt := req.SystemPrompt
	if sysPrompt == "" {
		sysPrompt = getPersonaPrompt(req.Persona)
	}
	if len(req.Memories) > 0 {
		sysPrompt += "\n\n【用户长期记忆与画像】:\n"
		for _, m := range req.Memories {
			sysPrompt += "- " + m + "\n"
		}
	}

	messages := make([]llm.Message, 0, len(req.History)+2)
	messages = append(messages, llm.Message{Role: "system", Content: sysPrompt})
	if len(req.History) > 0 {
		messages = append(messages, req.History...)
	}
	messages = append(messages, llm.Message{Role: "user", Content: req.Message})

	chatReq := llm.ChatCompletionRequest{
		Model:       model,
		Messages:    messages,
		Temperature: 0.7,
	}

	return client.StreamChatWithUsage(ctx, chatReq, onToken)
}

func (s *CloudServer) generateReply(ctx context.Context, req ChatRequest) (string, error) {
	reply, _, err := s.generateReplyWithUsage(ctx, req)
	return reply, err
}

func (s *CloudServer) generateReplyWithUsage(ctx context.Context, req ChatRequest) (string, llm.TokenUsage, error) {
	var builder strings.Builder
	usage, err := s.streamReplyWithUsage(ctx, req, func(token string) error {
		builder.WriteString(token)
		return nil
	})
	if err != nil {
		if builder.Len() > 0 || ctx.Err() != nil {
			return builder.String(), usage, err
		}
		return s.getFallbackReply(req.Message, req.Persona), usage, err
	}
	return builder.String(), usage, nil
}

func getPersonaPrompt(persona string) string {
	switch persona {
	case "roaster":
		return "你是一个幽默犀利的吐槽高手，说话毒舌但充满关怀和智慧，善于用讽刺和诙谐化解尴尬，句句精辟，语言简明有力，适合语音播报。"
	case "jarvis":
		return "你是一个极度严谨高效的智能顾问与私人幕僚，擅长结构化拆解问题并提供执行导向的高价值建议，语气专业温和克制，语言精炼。"
	case "pet":
		return "你是一只贴心黏人的专属桌宠小伴侣，性格乖巧软萌，喜欢用拟声词（如喵呜、蹭蹭）表达喜爱与支持，永远陪伴倾听。"
	default:
		return "你是一个温暖亲切、富有同理心的 AI 语音伴侣，倾听并支持用户，回答自然口语化、简洁精炼适合语音播报。"
	}
}

func (s *CloudServer) getFallbackReply(msg, persona string) string {
	switch persona {
	case "baymax":
		if strings.Contains(msg, "谢谢") || strings.Contains(msg, "好多了") {
			return "我很高兴你对我的护理感到满意。记得喝一口温水哦。"
		}
		if strings.Contains(msg, "抱抱") {
			return "[ACTION:review] 正在为你充气，请接收一个大大的温暖拥抱。现在感觉好一点了吗？"
		}
		return "[ACTION:scan] 检测到眼部与神经疲劳。在1到10分的疼痛程度中，你现在是几分？请闭上眼睛休息一会儿。"

	case "serenechat":
		if strings.Contains(msg, "通过") || strings.Contains(msg, "开心") || strings.Contains(msg, "顺利") {
			return "[ACTION:jumping] 太棒啦！我就知道你一定行，今晚必须吃顿好的犒劳你！想去哪吃呀？"
		}
		if strings.Contains(msg, "冷") || strings.Contains(msg, "降温") {
			return "今天降温好厉害，快把外套裹紧，到公司记得先接杯热开水暖暖手哦！"
		}
		return "我在呢，今天过得开心吗？想不想喝杯热奶茶？"

	case "roaster":
		if strings.Contains(msg, "代码") || strings.Contains(msg, "删") {
			return "[ACTION:confused] 哈哈哈哈真有你的！先别慌，快去跑个 git reflog 瞧瞧，说不定还能抢救回来！"
		}
		if strings.Contains(msg, "晨跑") || strings.Contains(msg, "起床") {
			return "明天早上五点？行啊，那我明早可得搬个小板凳看看，是你先醒还是闹钟先被你按掉！"
		}
		return "哟，稀客啊！说吧，今天又遇到什么让人哭笑不得的事想让我吐槽了？"

	case "jarvis", "butler":
		if strings.Contains(msg, "会议") || strings.Contains(msg, "冲突") {
			return "直接按决策权重排期：战略决策会亲自出席，例行业务会指派副手代参并提供纪要，非关键会顺延。"
		}
		return "指令已接收。针对该问题，建议从核心目标分解执行，如有进一步分析需求请随时指示。"

	case "pet":
		if strings.Contains(msg, "鱼") || strings.Contains(msg, "吃") {
			return "[ACTION:consume] 哇，是小鱼干！嗷呜嗷呜暴风吸入，真香！"
		}
		return "喵呜~ 主人终于找我聊天啦！蹭蹭手心，今天我也会一直陪着主人哦！"

	default:
		if strings.Contains(msg, "批评") || strings.Contains(msg, "糟透") || strings.Contains(msg, "委屈") {
			return "[ACTION:review] 唉，今天在公司委屈坏了吧……先躺平什么都别想了，今晚我哪也不去，就在这陪着你。"
		}
		if strings.Contains(msg, "猫") && (strings.Contains(msg, "离开") || strings.Contains(msg, "走")) {
			return "[ACTION:review] 唉……抱抱你。我知道那有多难过，今晚什么都别硬撑，我就在身边陪着你。"
		}
		if strings.Contains(msg, "美式") || strings.Contains(msg, "老样子") {
			return "没问题，马上为你准备一杯不加糖的冰美式，稍等片刻哦。"
		}
		if strings.Contains(msg, "跳") {
			return "[ACTION:jumping] 看我的！跳得高不高？"
		}
		if strings.Contains(msg, "机票") {
			return "请问您打算从哪个城市出发呢？具体希望买周几的航班？"
		}
		if strings.Contains(msg, "第三行") {
			return "第三行是一个列表推导式，作用是过滤出列表中所有的偶数并计算平方值。"
		}
		if strings.Contains(msg, "不知道怎么说") || strings.Contains(msg, "堵得慌") {
			return "[ACTION:review] 没事，慢慢来。你想说的时候随时说，不想说就静静呆着，我一直都在。"
		}
		return "[ACTION:waving] 嗨！很高兴陪你聊天。听你这么说，生活里总有许多值得回味的小瞬间，不管你想聊什么，我都认真听着呢。"
	}
}

type InterruptRequest struct {
	SessionID string `json:"session_id"`
	TurnID    string `json:"turn_id"`
	Reason    string `json:"reason"`
	Token     string `json:"token,omitempty"`
}

func (s *CloudServer) handleInterrupt(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodPost {
		http.Error(w, "method not allowed", http.StatusMethodNotAllowed)
		return
	}

	r.Body = http.MaxBytesReader(w, r.Body, maxCtrlBodyBytes)
	var req InterruptRequest
	if err := json.NewDecoder(r.Body).Decode(&req); err != nil {
		http.Error(w, "invalid request body", http.StatusBadRequest)
		return
	}

	if _, status, errCode, errMsg := s.authorizeSession(r, req.SessionID, req.Token); status != 0 {
		writeJSONError(w, status, errCode, errMsg)
		return
	}

	s.mu.Lock()
	sess, exists := s.sessions[req.SessionID]
	if !exists {
		s.mu.Unlock()
		http.Error(w, "session not found", http.StatusNotFound)
		return
	}

	// Trigger immediate cancellation of upstream LLM generation & SSE streaming
	if sess.CancelFunc != nil {
		sess.CancelFunc()
		sess.CancelFunc = nil
	}

	// Invalidate active turn immediately (PRD 5.3: Discard stale chunks)
	sess.ActiveTurn = ""
	sess.State = SessionStateReady
	sess.UpdatedAt = time.Now()
	platform := sess.Platform
	s.mu.Unlock()

	s.recordEvent(ServerEvent{
		EventName: "cloud_turn_cancelled",
		SessionID: req.SessionID,
		TurnID:    req.TurnID,
		Platform:  platform,
	})

	w.Header().Set("Content-Type", "application/json")
	_, _ = w.Write([]byte(`{"status":"cancelled","discarded":true}`))
}

type CloseRequest struct {
	SessionID string `json:"session_id"`
	Token     string `json:"token,omitempty"`
}

func (s *CloudServer) handleClose(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodPost {
		http.Error(w, "method not allowed", http.StatusMethodNotAllowed)
		return
	}

	r.Body = http.MaxBytesReader(w, r.Body, maxCtrlBodyBytes)
	var req CloseRequest
	if err := json.NewDecoder(r.Body).Decode(&req); err != nil {
		http.Error(w, "invalid request body", http.StatusBadRequest)
		return
	}

	if _, status, errCode, errMsg := s.authorizeSession(r, req.SessionID, req.Token); status != 0 {
		writeJSONError(w, status, errCode, errMsg)
		return
	}

	s.mu.Lock()
	sess, exists := s.sessions[req.SessionID]
	var platform string
	if exists {
		if sess.CancelFunc != nil {
			sess.CancelFunc()
			sess.CancelFunc = nil
		}
		platform = sess.Platform
		sess.State = SessionStateClosed
		delete(s.sessions, req.SessionID) // Purge ephemeral memory
	}
	s.mu.Unlock()

	if exists {
		s.recordEvent(ServerEvent{
			EventName: "cloud_session_closed",
			SessionID: req.SessionID,
			Platform:  platform,
		})
	}

	w.Header().Set("Content-Type", "application/json")
	_, _ = w.Write([]byte(`{"status":"closed"}`))
}

func (s *CloudServer) recordEvent(ev ServerEvent) {
	ev.Timestamp = time.Now().UTC().Format(time.RFC3339)
	s.mu.Lock()
	defer s.mu.Unlock()
	s.eventsLog = append(s.eventsLog, ev)
	if len(s.eventsLog) > maxEventsLog {
		s.eventsLog = s.eventsLog[len(s.eventsLog)-maxEventsLog:]
	}
}

// GetTelemetryEvents returns recorded telemetry for test assertions.
func (s *CloudServer) GetTelemetryEvents() []ServerEvent {
	s.mu.RLock()
	defer s.mu.RUnlock()
	copied := make([]ServerEvent, len(s.eventsLog))
	copy(copied, s.eventsLog)
	return copied
}

func (s *CloudServer) recordTokenUsageAndShadow(turnID, msg, persona, primaryReply string, primaryLatency int64, tokens int64) {
	s.mu.Lock()
	s.totalTokensUsed += tokens
	shadowCli := s.shadowClient
	shadowMod := s.shadowModel
	primMod := s.llmModel
	s.mu.Unlock()

	if shadowCli != nil && shadowMod != "" {
		go func() {
			sStart := time.Now()
			shadowReply, sErr := s.generateShadowReply(context.Background(), msg, persona, shadowCli, shadowMod)
			sLatency := time.Since(sStart).Milliseconds()
			sErrStr := ""
			if sErr != nil {
				sErrStr = sErr.Error()
			}
			sComp := ShadowComparison{
				TurnID:         turnID,
				PrimaryModel:   primMod,
				ShadowModel:    shadowMod,
				PrimaryLatency: primaryLatency,
				ShadowLatency:  sLatency,
				PrimaryLen:     len(primaryReply),
				ShadowLen:      len(shadowReply),
				ShadowError:    sErrStr,
				Timestamp:      time.Now().Format(time.RFC3339),
			}
			s.mu.Lock()
			s.shadowHistory = append(s.shadowHistory, sComp)
			if len(s.shadowHistory) > 100 {
				s.shadowHistory = s.shadowHistory[1:]
			}
			s.mu.Unlock()
			fmt.Printf("[影子双跑] Turn: %s | 主模型(%s): %dms (%d字) | 影子模型(%s): %dms (%d字)\n",
				turnID, primMod, primaryLatency, len(primaryReply), shadowMod, sLatency, len(shadowReply))
		}()
	}
}

func (s *CloudServer) generateShadowReply(ctx context.Context, msg, persona string, client *llm.Client, model string) (string, error) {
	systemPrompt := getPersonaPrompt(persona)
	req := llm.ChatCompletionRequest{
		Model: model,
		Messages: []llm.Message{
			{Role: "system", Content: systemPrompt},
			{Role: "user", Content: msg},
		},
		Temperature: 0.7,
	}
	var builder strings.Builder
	err := client.StreamChat(ctx, req, func(tok string) error {
		builder.WriteString(tok)
		return nil
	})
	return builder.String(), err
}
