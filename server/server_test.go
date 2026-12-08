package server

import (
	"bufio"
	"bytes"
	"encoding/json"
	"fmt"
	"net/http"
	"net/http/httptest"
	"strings"
	"testing"
	"time"

	"avatar/internal/llm"
	"avatar/pkg/skillhub"
)

func TestServer_AuthAndConsentGate(t *testing.T) {
	tokenSvc := NewTokenService(TokenConfig{
		SecretKey: "secretsecretsecret123456789012345",
	})
	srv := NewCloudServer(tokenSvc)
	handler := srv.Routes()

	// 1. Unconsented client must be rejected with 403
	bodyUnconsented, _ := json.Marshal(TokenRequest{
		UserID:       "user_01",
		DeviceID:     "mac_dev_01",
		ClientType:   "mac",
		CloudConsent: false,
	})
	req1 := httptest.NewRequest(http.MethodPost, "/api/v1/auth/token", bytes.NewReader(bodyUnconsented))
	w1 := httptest.NewRecorder()
	handler.ServeHTTP(w1, req1)

	if w1.Code != http.StatusForbidden {
		t.Fatalf("expected 403 Forbidden for unconsented request, got %d", w1.Code)
	}

	// 2. Consented client gets valid JWT and isolated room
	bodyConsented, _ := json.Marshal(TokenRequest{
		UserID:       "user_01",
		DeviceID:     "mac_dev_01",
		ClientType:   "mac",
		CloudConsent: true,
	})
	req2 := httptest.NewRequest(http.MethodPost, "/api/v1/auth/token", bytes.NewReader(bodyConsented))
	w2 := httptest.NewRecorder()
	handler.ServeHTTP(w2, req2)

	if w2.Code != http.StatusOK {
		t.Fatalf("expected 200 OK for consented request, got %d", w2.Code)
	}

	var res TokenResponse
	if err := json.Unmarshal(w2.Body.Bytes(), &res); err != nil {
		t.Fatalf("failed to decode response: %v", err)
	}
	if res.RoomName == "" || res.Token == "" {
		t.Fatalf("expected valid roomName and token, got room: %s", res.RoomName)
	}

	// 3. Pixel client gets isolated room
	bodyPixel, _ := json.Marshal(TokenRequest{
		UserID:       "user_01",
		DeviceID:     "pixel_dev_02",
		ClientType:   "pixel",
		CloudConsent: true,
	})
	req3 := httptest.NewRequest(http.MethodPost, "/api/v1/auth/token", bytes.NewReader(bodyPixel))
	w3 := httptest.NewRecorder()
	handler.ServeHTTP(w3, req3)

	var resPixel TokenResponse
	_ = json.Unmarshal(w3.Body.Bytes(), &resPixel)
	if resPixel.RoomName == res.RoomName {
		t.Fatalf("Pixel and Mac must have isolated room names, got duplicate: %s", res.RoomName)
	}
}

func TestServer_InterruptAndCloseLifecycle(t *testing.T) {
	tokenSvc := NewTokenService(TokenConfig{
		SecretKey: "secretsecretsecret123456789012345",
	})
	srv := NewCloudServer(tokenSvc)
	handler := srv.Routes()

	// 1. Establish session
	tokenReq, _ := json.Marshal(TokenRequest{
		UserID:       "user_01",
		DeviceID:     "mac_dev_01",
		ClientType:   "mac",
		CloudConsent: true,
	})
	wAuth := httptest.NewRecorder()
	handler.ServeHTTP(wAuth, httptest.NewRequest(http.MethodPost, "/api/v1/auth/token", bytes.NewReader(tokenReq)))

	var tokenRes TokenResponse
	_ = json.Unmarshal(wAuth.Body.Bytes(), &tokenRes)
	room := tokenRes.RoomName

	// 2. Client barge-in triggers interrupt
	interruptBody, _ := json.Marshal(InterruptRequest{
		SessionID: room,
		TurnID:    "turn_01",
		Reason:    "LOCAL_VAD_BARGE_IN",
	})
	wInterrupt := httptest.NewRecorder()
	rInterrupt := httptest.NewRequest(http.MethodPost, "/api/v1/session/interrupt", bytes.NewReader(interruptBody))
	rInterrupt.Header.Set("Authorization", "Bearer "+tokenRes.Token)
	handler.ServeHTTP(wInterrupt, rInterrupt)

	if wInterrupt.Code != http.StatusOK {
		t.Fatalf("expected 200 OK for interrupt, got %d: %s", wInterrupt.Code, wInterrupt.Body.String())
	}

	// 3. Close session purges ephemeral context
	closeBody, _ := json.Marshal(CloseRequest{SessionID: room})
	wClose := httptest.NewRecorder()
	rClose := httptest.NewRequest(http.MethodPost, "/api/v1/session/close", bytes.NewReader(closeBody))
	rClose.Header.Set("Authorization", "Bearer "+tokenRes.Token)
	handler.ServeHTTP(wClose, rClose)

	if wClose.Code != http.StatusOK {
		t.Fatalf("expected 200 OK for close, got %d: %s", wClose.Code, wClose.Body.String())
	}
	srv.mu.RLock()
	_, stillExists := srv.sessions[room]
	srv.mu.RUnlock()
	if stillExists {
		t.Fatal("session memory must be purged after close")
	}

	// 4. Verify telemetry conforms to PRD (zero user content)
	events := srv.GetTelemetryEvents()
	if len(events) == 0 {
		t.Fatal("expected telemetry events")
	}
	for _, ev := range events {
		if ev.EventName == "" || ev.Timestamp == "" {
			t.Errorf("incomplete telemetry event: %+v", ev)
		}
	}
}

func TestServer_LLMUnaryAndStreamingChat(t *testing.T) {
	// 1. Mock upstream OpenAI-compatible LLM endpoint
	var lastReceivedSystemPrompt string
	upstreamSrv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		var req llm.ChatCompletionRequest
		_ = json.NewDecoder(r.Body).Decode(&req)
		for _, m := range req.Messages {
			if m.Role == "system" {
				lastReceivedSystemPrompt = m.Content
			}
		}

		w.Header().Set("Content-Type", "text/event-stream")
		flusher := w.(http.Flusher)
		tokens := []string{"云端", "智能体", "为您服务。"}
		for _, tok := range tokens {
			chunkJSON := fmt.Sprintf(`{"choices":[{"delta":{"content":"%s"}}]}`, tok)
			_, _ = fmt.Fprintf(w, "data: %s\n\n", chunkJSON)
			flusher.Flush()
		}
		_, _ = fmt.Fprintf(w, "data: [DONE]\n\n")
		flusher.Flush()
	}))
	defer upstreamSrv.Close()

	tokenSvc := NewTokenService(TokenConfig{
		SecretKey: "secretsecretsecret123456789012345",
	})
	srv := NewCloudServer(tokenSvc)
	srv.SetLLM(llm.NewClient(upstreamSrv.URL, "key_123"), "qwen-2.5-7b")
	handler := srv.Routes()

	tok, err := tokenSvc.IssueToken(TokenRequest{
		UserID:       "user_frank",
		DeviceID:     "mac_01",
		ClientType:   "mac",
		CloudConsent: true,
	})
	if err != nil {
		t.Fatalf("failed to issue token: %v", err)
	}

	// 2. Unary Chat verification with Roaster persona
	unaryReqBody, _ := json.Marshal(ChatRequest{
		SessionID: tok.RoomName,
		TurnID:    "turn_01",
		UserID:    "user_frank",
		DeviceID:  "mac_01",
		Message:   "你觉得今天天气怎么样？",
		Persona:   "roaster",
	})
	wUnary := httptest.NewRecorder()
	rUnary := httptest.NewRequest(http.MethodPost, "/api/v1/chat", bytes.NewReader(unaryReqBody))
	rUnary.Header.Set("Authorization", "Bearer "+tok.Token)
	handler.ServeHTTP(wUnary, rUnary)
	if wUnary.Code != http.StatusOK {
		t.Fatalf("expected 200 OK from unary chat, got %d: %s", wUnary.Code, wUnary.Body.String())
	}
	var unaryRes ChatResponse
	if err := json.Unmarshal(wUnary.Body.Bytes(), &unaryRes); err != nil {
		t.Fatalf("failed to decode unary response: %v", err)
	}
	if unaryRes.Response != "云端智能体为您服务。" {
		t.Fatalf("expected accumulated response, got %s", unaryRes.Response)
	}
	if !strings.Contains(lastReceivedSystemPrompt, "吐槽") {
		t.Fatalf("expected roaster prompt to be sent to upstream LLM, got: %s", lastReceivedSystemPrompt)
	}

	// 3. Streaming Chat verification with SSE
	streamReqBody, _ := json.Marshal(ChatRequest{
		SessionID: tok.RoomName,
		TurnID:    "turn_02",
		UserID:    "user_frank",
		DeviceID:  "mac_01",
		Message:   "详细说说。",
		Persona:   "jarvis",
		Stream:    true,
	})
	wStream := httptest.NewRecorder()
	rStream := httptest.NewRequest(http.MethodPost, "/api/v1/chat", bytes.NewReader(streamReqBody))
	rStream.Header.Set("Authorization", "Bearer "+tok.Token)
	handler.ServeHTTP(wStream, rStream)
	if wStream.Code != http.StatusOK {
		t.Fatalf("expected 200 OK from stream chat, got %d", wStream.Code)
	}
	if !strings.Contains(wStream.Header().Get("Content-Type"), "text/event-stream") {
		t.Fatalf("expected SSE content type, got %s", wStream.Header().Get("Content-Type"))
	}

	scanner := bufio.NewScanner(wStream.Body)
	var receivedChunks []string
	foundDone := false
	for scanner.Scan() {
		line := strings.TrimSpace(scanner.Text())
		if strings.HasPrefix(line, "data:") {
			raw := strings.TrimSpace(strings.TrimPrefix(line, "data:"))
			var chunk StreamChunk
			if err := json.Unmarshal([]byte(raw), &chunk); err == nil {
				if chunk.Chunk != "" {
					receivedChunks = append(receivedChunks, chunk.Chunk)
				}
				if chunk.Done {
					foundDone = true
				}
			}
		}
	}
	if !foundDone || len(receivedChunks) == 0 {
		t.Fatalf("expected valid stream chunks and done indicator, got chunks: %v, done: %v", receivedChunks, foundDone)
	}
	if !strings.Contains(lastReceivedSystemPrompt, "严谨") {
		t.Fatalf("expected jarvis prompt, got: %s", lastReceivedSystemPrompt)
	}

	// 4. Test Upstream LLM Failure & Graceful Fallback
	upstreamSrv.Close() // terminate upstream
	wFail := httptest.NewRecorder()
	failReqBody, _ := json.Marshal(ChatRequest{
		SessionID: tok.RoomName,
		TurnID:    "turn_03",
		Message:   "测试离线",
		Persona:   "pet",
	})
	rFail := httptest.NewRequest(http.MethodPost, "/api/v1/chat", bytes.NewReader(failReqBody))
	rFail.Header.Set("Authorization", "Bearer "+tok.Token)
	handler.ServeHTTP(wFail, rFail)
	if wFail.Code != http.StatusOK {
		t.Fatalf("expected graceful 200 OK with fallback, got %d", wFail.Code)
	}
	var failRes ChatResponse
	_ = json.Unmarshal(wFail.Body.Bytes(), &failRes)
	if !failRes.Fallback || wFail.Header().Get("X-Avatar-Fallback") != "true" {
		t.Fatalf("expected fallback flag and X-Avatar-Fallback header on upstream failure, got fallback=%v header=%q", failRes.Fallback, wFail.Header().Get("X-Avatar-Fallback"))
	}
	if !strings.Contains(failRes.Response, "喵呜") {
		t.Fatalf("expected pet fallback reply on upstream failure, got %s", failRes.Response)
	}
}

func TestServer_InterruptCancelsActiveTurn(t *testing.T) {
	// Upstream LLM that blocks until context is cancelled
	cancelledChan := make(chan bool, 1)
	upstreamSrv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		w.Header().Set("Content-Type", "text/event-stream")
		flusher := w.(http.Flusher)
		chunkJSON := `{"choices":[{"delta":{"content":"开始"}}]} `
		_, _ = fmt.Fprintf(w, "data: %s\n\n", chunkJSON)
		flusher.Flush()

		// Wait for context cancellation
		<-r.Context().Done()
		cancelledChan <- true
	}))
	defer upstreamSrv.Close()

	tokenSvc := NewTokenService(TokenConfig{
		SecretKey: "secretsecretsecret123456789012345",
	})
	srv := NewCloudServer(tokenSvc)
	srv.SetLLM(llm.NewClient(upstreamSrv.URL, "key_123"), "qwen-2.5-7b")

	// 1. Establish session
	tokenReq, _ := json.Marshal(TokenRequest{
		UserID:       "user_01",
		DeviceID:     "mac_dev_01",
		ClientType:   "mac",
		CloudConsent: true,
	})
	wAuth := httptest.NewRecorder()
	srv.Routes().ServeHTTP(wAuth, httptest.NewRequest(http.MethodPost, "/api/v1/auth/token", bytes.NewReader(tokenReq)))
	var tokenRes TokenResponse
	_ = json.Unmarshal(wAuth.Body.Bytes(), &tokenRes)
	room := tokenRes.RoomName

	// 2. Start streaming chat in a goroutine
	chatDone := make(chan struct{})
	go func() {
		defer close(chatDone)
		streamReqBody, _ := json.Marshal(ChatRequest{
			SessionID: room,
			TurnID:    "turn_interrupt_test",
			UserID:    "user_01",
			DeviceID:  "mac_dev_01",
			Message:   "这是一段很长的思考题",
			Stream:    true,
		})
		wStream := httptest.NewRecorder()
		rStream := httptest.NewRequest(http.MethodPost, "/api/v1/chat", bytes.NewReader(streamReqBody))
		rStream.Header.Set("Authorization", "Bearer "+tokenRes.Token)
		srv.Routes().ServeHTTP(wStream, rStream)
	}()

	// Allow goroutine to start and connect to upstream
	time.Sleep(50 * time.Millisecond)

	// 3. Issue interrupt信令
	interruptBody, _ := json.Marshal(InterruptRequest{
		SessionID: room,
		TurnID:    "turn_interrupt_test",
		Reason:    "barge_in",
	})
	wInterrupt := httptest.NewRecorder()
	rInterrupt := httptest.NewRequest(http.MethodPost, "/api/v1/session/interrupt", bytes.NewReader(interruptBody))
	rInterrupt.Header.Set("Authorization", "Bearer "+tokenRes.Token)
	srv.Routes().ServeHTTP(wInterrupt, rInterrupt)

	if wInterrupt.Code != http.StatusOK {
		t.Fatalf("expected 200 from interrupt, got %d: %s", wInterrupt.Code, wInterrupt.Body.String())
	}
	// 4. Assert upstream received context cancellation
	select {
	case <-cancelledChan:
		// Success: upstream was cancelled by interrupt!
	case <-time.After(2 * time.Second):
		t.Fatal("expected upstream to receive cancellation within timeout")
	}

	<-chatDone
}

func TestServer_QuotaAndAntiBankruptcy(t *testing.T) {
	tokenSvc := NewTokenService(TokenConfig{
		SecretKey: "secretsecretsecret123456789012345",
	})
	srv := NewCloudServer(tokenSvc)
	handler := srv.Routes()

	// 1. 设置限额：每台设备每日最多 2 次请求
	srv.SetQuotaConfig(QuotaConfig{
		MaxDailyRequestsPerDevice: 2,
		GlobalTokenBudgetLimit:    100,
	})
	tokQuota, err := tokenSvc.IssueToken(TokenRequest{
		UserID:       "user_q",
		DeviceID:     "device_lim_01",
		ClientType:   "mac",
		CloudConsent: true,
	})
	if err != nil {
		t.Fatalf("issue token: %v", err)
	}

	chatBody, _ := json.Marshal(ChatRequest{
		SessionID: tokQuota.RoomName,
		TurnID:    "t1",
		UserID:    "user_q",
		DeviceID:  "device_lim_01",
		Message:   "你好呀",
		Stream:    false,
	})

	// 第一次请求 -> 成功
	w1 := httptest.NewRecorder()
	r1 := httptest.NewRequest(http.MethodPost, "/api/v1/chat", bytes.NewReader(chatBody))
	r1.Header.Set("Authorization", "Bearer "+tokQuota.Token)
	handler.ServeHTTP(w1, r1)
	if w1.Code != http.StatusOK {
		t.Fatalf("expected 200 on first request, got %d", w1.Code)
	}

	// 第二次请求 -> 成功
	chatBody2, _ := json.Marshal(ChatRequest{
		SessionID: tokQuota.RoomName,
		TurnID:    "t2",
		UserID:    "user_q",
		DeviceID:  "device_lim_01",
		Message:   "还在吗",
		Stream:    false,
	})
	w2 := httptest.NewRecorder()
	r2 := httptest.NewRequest(http.MethodPost, "/api/v1/chat", bytes.NewReader(chatBody2))
	r2.Header.Set("Authorization", "Bearer "+tokQuota.Token)
	handler.ServeHTTP(w2, r2)
	if w2.Code != http.StatusOK {
		t.Fatalf("expected 200 on second request, got %d", w2.Code)
	}

	// 第三次请求 -> 触发每日配额限流 (429)
	chatBody3, _ := json.Marshal(ChatRequest{
		SessionID: tokQuota.RoomName,
		TurnID:    "t3",
		UserID:    "user_q",
		DeviceID:  "device_lim_01",
		Message:   "第三次调用",
		Stream:    false,
	})
	w3 := httptest.NewRecorder()
	r3 := httptest.NewRequest(http.MethodPost, "/api/v1/chat", bytes.NewReader(chatBody3))
	r3.Header.Set("Authorization", "Bearer "+tokQuota.Token)
	handler.ServeHTTP(w3, r3)
	if w3.Code != http.StatusTooManyRequests {
		t.Fatalf("expected 429 TooManyRequests on third request, got %d", w3.Code)
	}

	// 2. 测试全局 Token 消耗预算熔断 (Kill Switch)
	srv.SetQuotaConfig(QuotaConfig{
		MaxDailyRequestsPerDevice: 100,
		GlobalTokenBudgetLimit:    10, // 设定极低预算
	})
	// 当前已消耗 tokens > 10
	tokBudget, _ := tokenSvc.IssueToken(TokenRequest{
		UserID:       "user_other",
		DeviceID:     "device_other",
		ClientType:   "mac",
		CloudConsent: true,
	})
	chatBodyBudget, _ := json.Marshal(ChatRequest{
		SessionID: tokBudget.RoomName,
		TurnID:    "t_budget",
		UserID:    "user_other",
		DeviceID:  "device_other",
		Message:   "还有预算吗",
		Stream:    false,
	})
	wBudget := httptest.NewRecorder()
	rBudget := httptest.NewRequest(http.MethodPost, "/api/v1/chat", bytes.NewReader(chatBodyBudget))
	rBudget.Header.Set("Authorization", "Bearer "+tokBudget.Token)
	handler.ServeHTTP(wBudget, rBudget)
	if wBudget.Code != http.StatusServiceUnavailable {
		t.Fatalf("expected 503 ServiceUnavailable when budget exceeded, got %d", wBudget.Code)
	}
}

func TestServer_ShadowMode(t *testing.T) {
	tokenSvc := NewTokenService(TokenConfig{
		SecretKey: "secretsecretsecret123456789012345",
	})
	srv := NewCloudServer(tokenSvc)
	srv.SetAdminToken("admin_secret_test_token")

	// Mock 上游影子模型服务
	shadowServer := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		w.Header().Set("Content-Type", "text/event-stream")
		_, _ = fmt.Fprint(w, "data: {\"choices\":[{\"delta\":{\"content\":\"影子模型回复\"}}]}\n\ndata: [DONE]\n\n")
	}))
	defer shadowServer.Close()

	shadowClient := llm.NewClient(shadowServer.URL, "test_key")
	srv.SetShadowLLM(shadowClient, "candidate_shadow_v2")

	handler := srv.Routes()
	tokShadow, _ := tokenSvc.IssueToken(TokenRequest{
		UserID:       "user_s",
		DeviceID:     "device_s",
		ClientType:   "mac",
		CloudConsent: true,
	})
	chatBody, _ := json.Marshal(ChatRequest{
		SessionID: tokShadow.RoomName,
		TurnID:    "turn_shadow_test",
		UserID:    "user_s",
		DeviceID:  "device_s",
		Message:   "测试影子模式双跑",
		Stream:    false,
	})
	w := httptest.NewRecorder()
	rShadow := httptest.NewRequest(http.MethodPost, "/api/v1/chat", bytes.NewReader(chatBody))
	rShadow.Header.Set("Authorization", "Bearer "+tokShadow.Token)
	handler.ServeHTTP(w, rShadow)
	if w.Code != http.StatusOK {
		t.Fatalf("expected 200 OK, got %d", w.Code)
	}

	// 等待异步影子协程完成
	time.Sleep(100 * time.Millisecond)

	history := srv.GetShadowHistory()
	if len(history) == 0 {
		t.Fatal("expected at least 1 shadow comparison record")
	}
	if history[0].ShadowModel != "candidate_shadow_v2" {
		t.Fatalf("expected shadow model 'candidate_shadow_v2', got %s", history[0].ShadowModel)
	}
	if history[0].ShadowLen == 0 {
		t.Fatal("expected shadow reply length > 0")
	}

	// 验证审计接口 (无令牌拒绝，携带管理员令牌通过)
	wAuditNoAuth := httptest.NewRecorder()
	handler.ServeHTTP(wAuditNoAuth, httptest.NewRequest(http.MethodGet, "/api/v1/admin/audit", nil))
	if wAuditNoAuth.Code != http.StatusUnauthorized {
		t.Fatalf("expected 401 from /api/v1/admin/audit without token, got %d", wAuditNoAuth.Code)
	}
	wAudit := httptest.NewRecorder()
	rAudit := httptest.NewRequest(http.MethodGet, "/api/v1/admin/audit", nil)
	rAudit.Header.Set("Authorization", "Bearer admin_secret_test_token")
	handler.ServeHTTP(wAudit, rAudit)
	if wAudit.Code != http.StatusOK {
		t.Fatalf("expected 200 from /api/v1/admin/audit, got %d", wAudit.Code)
	}
}

func TestServer_UnifiedSinglePortSkillHub(t *testing.T) {
	tempDataDir := t.TempDir()
	skillHub, err := skillhub.NewServer(tempDataDir)
	if err != nil {
		t.Fatalf("failed to init skillhub: %v", err)
	}

	tokenSvc := NewTokenService(TokenConfig{
		SecretKey: "secretsecretsecret123456789012345",
	})
	srv := NewCloudServer(tokenSvc)
	srv.SetSkillHub(skillHub)

	handler := srv.Routes()

	// 1. Gateway standard endpoint on unified port
	wHealth := httptest.NewRecorder()
	handler.ServeHTTP(wHealth, httptest.NewRequest(http.MethodGet, "/health", nil))
	if wHealth.Code != http.StatusOK {
		t.Fatalf("expected 200 from /health on unified handler, got %d", wHealth.Code)
	}

	// 2. Skill Registry endpoint on unified port
	wSkills := httptest.NewRecorder()
	handler.ServeHTTP(wSkills, httptest.NewRequest(http.MethodGet, "/api/v1/skills", nil))
	if wSkills.Code != http.StatusOK {
		t.Fatalf("expected 200 from /api/v1/skills on unified handler, got %d", wSkills.Code)
	}

	var skillsList []skillhub.SkillMetadata
	if err := json.Unmarshal(wSkills.Body.Bytes(), &skillsList); err != nil {
		t.Fatalf("failed to parse /api/v1/skills response: %v", err)
	}
	if len(skillsList) != 0 {
		t.Fatalf("expected empty skills list initially, got %d", len(skillsList))
	}
}

func TestServer_AuthAndMultiTurnContext(t *testing.T) {
	var capturedMessages []llm.Message
	upstreamSrv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		var req llm.ChatCompletionRequest
		_ = json.NewDecoder(r.Body).Decode(&req)
		capturedMessages = req.Messages
		w.Header().Set("Content-Type", "text/event-stream")
		flusher := w.(http.Flusher)
		_, _ = fmt.Fprint(w, "data: {\"choices\":[{\"delta\":{\"content\":\"收到上下文\"}}]}\n\ndata: [DONE]\n\n")
		flusher.Flush()
	}))
	defer upstreamSrv.Close()

	tokenSvc := NewTokenService(TokenConfig{
		SecretKey: "secret_test_key_for_multiturn_2026",
		TokenTTL:  1 * time.Second,
	})
	srv := NewCloudServer(tokenSvc)
	srv.SetLLM(llm.NewClient(upstreamSrv.URL, "test_key"), "cloud-model")
	handler := srv.Routes()

	// 1. 无 Token 请求必须返回 401 Unauthorized
	noAuthBody, _ := json.Marshal(ChatRequest{
		TurnID:  "t_no_auth",
		Message: "你好",
	})
	wNoAuth := httptest.NewRecorder()
	handler.ServeHTTP(wNoAuth, httptest.NewRequest(http.MethodPost, "/api/v1/chat", bytes.NewReader(noAuthBody)))
	if wNoAuth.Code != http.StatusUnauthorized {
		t.Fatalf("expected 401 Unauthorized for request without token, got %d", wNoAuth.Code)
	}

	// 2. 伪造篡改 Token 请求必须返回 401 Unauthorized
	wForged := httptest.NewRecorder()
	rForged := httptest.NewRequest(http.MethodPost, "/api/v1/chat", bytes.NewReader(noAuthBody))
	rForged.Header.Set("Authorization", "Bearer invalid.fake.token.signature")
	handler.ServeHTTP(wForged, rForged)
	if wForged.Code != http.StatusUnauthorized {
		t.Fatalf("expected 401 Unauthorized for forged token, got %d", wForged.Code)
	}

	// 3. 正确签发 Token 并携带多轮历史与记忆画像
	tok, err := tokenSvc.IssueToken(TokenRequest{
		UserID:       "u_test",
		DeviceID:     "d_test",
		ClientType:   "mac",
		CloudConsent: true,
	})
	if err != nil {
		t.Fatalf("issue token: %v", err)
	}

	multiTurnBody, _ := json.Marshal(ChatRequest{
		SessionID: tok.RoomName,
		TurnID:    "t_context",
		UserID:    "u_test",
		DeviceID:  "d_test",
		Message:   "你还记得我的名字吗？",
		Persona:   "companion",
		History: []llm.Message{
			{Role: "user", Content: "你好，我叫大明"},
			{Role: "assistant", Content: "你好大明，很高兴认识你！"},
		},
		Memories: []string{
			"用户姓名: 大明",
			"喜好: 喜欢喝拿铁咖啡",
		},
		Stream: true,
	})

	wValid := httptest.NewRecorder()
	rValid := httptest.NewRequest(http.MethodPost, "/api/v1/chat", bytes.NewReader(multiTurnBody))
	rValid.Header.Set("Authorization", "Bearer "+tok.Token)
	handler.ServeHTTP(wValid, rValid)

	if wValid.Code != http.StatusOK {
		t.Fatalf("expected 200 OK for valid request with context, got %d: %s", wValid.Code, wValid.Body.String())
	}

	// 验证上游大模型是否收到了合并的多轮历史与记忆画像
	if len(capturedMessages) < 4 {
		t.Fatalf("expected at least 4 messages (sys, user1, asst1, user2), got %d", len(capturedMessages))
	}
	if !strings.Contains(capturedMessages[0].Content, "大明") || !strings.Contains(capturedMessages[0].Content, "拿铁咖啡") {
		t.Fatalf("expected system prompt to contain memories, got: %s", capturedMessages[0].Content)
	}
	if capturedMessages[1].Content != "你好，我叫大明" || capturedMessages[2].Content != "你好大明，很高兴认识你！" {
		t.Fatalf("expected history turns preserved, got %v", capturedMessages[1:3])
	}
	if capturedMessages[3].Content != "你还记得我的名字吗？" {
		t.Fatalf("expected current query as last message, got %s", capturedMessages[3].Content)
	}
}

func TestServer_SecurityAuthBypassBlocked(t *testing.T) {
	tokenSvc := NewTokenService(TokenConfig{
		SecretKey: "security_test_secret_key_2026",
	})
	srv := NewCloudServer(tokenSvc)
	srv.SetAdminToken("admin_tok_123")
	handler := srv.Routes()

	// Issue two isolated sessions
	issue := func(uid, dev string) TokenResponse {
		b, _ := json.Marshal(TokenRequest{
			UserID:       uid,
			DeviceID:     dev,
			ClientType:   "pixel_10",
			CloudConsent: true,
		})
		w := httptest.NewRecorder()
		handler.ServeHTTP(w, httptest.NewRequest(http.MethodPost, "/api/v1/auth/token", bytes.NewReader(b)))
		if w.Code != http.StatusOK {
			t.Fatalf("issue token failed: %d", w.Code)
		}
		var res TokenResponse
		_ = json.Unmarshal(w.Body.Bytes(), &res)
		return res
	}

	sessA := issue("user_a", "dev_a")
	sessB := issue("user_b", "dev_b")

	// 1. Passing only session_id without Bearer token must be rejected with 401
	chatNoToken, _ := json.Marshal(ChatRequest{
		SessionID: sessA.SessionID,
		TurnID:    "t1",
		Message:   "hello",
	})
	w1 := httptest.NewRecorder()
	handler.ServeHTTP(w1, httptest.NewRequest(http.MethodPost, "/api/v1/chat", bytes.NewReader(chatNoToken)))
	if w1.Code != http.StatusUnauthorized {
		t.Fatalf("expected 401 when session_id supplied without token, got %d", w1.Code)
	}

	// 2. Using session B's token for session A must be rejected with 403
	w2 := httptest.NewRecorder()
	r2 := httptest.NewRequest(http.MethodPost, "/api/v1/chat", bytes.NewReader(chatNoToken))
	r2.Header.Set("Authorization", "Bearer "+sessB.Token)
	handler.ServeHTTP(w2, r2)
	if w2.Code != http.StatusForbidden {
		t.Fatalf("expected 403 when token session mismatches request session_id, got %d", w2.Code)
	}

	// 3. Spoofing device_id in body while presenting sessA token must be rejected with 403
	chatSpoofDev, _ := json.Marshal(ChatRequest{
		SessionID: sessA.SessionID,
		TurnID:    "t2",
		UserID:    "user_a",
		DeviceID:  "spoofed_device",
		Message:   "hello",
	})
	w3 := httptest.NewRecorder()
	r3 := httptest.NewRequest(http.MethodPost, "/api/v1/chat", bytes.NewReader(chatSpoofDev))
	r3.Header.Set("Authorization", "Bearer "+sessA.Token)
	handler.ServeHTTP(w3, r3)
	if w3.Code != http.StatusForbidden {
		t.Fatalf("expected 403 on spoofed device_id, got %d", w3.Code)
	}

	// 4. Interrupt & Close without token -> 401; with cross-session token -> 403
	intBody, _ := json.Marshal(InterruptRequest{SessionID: sessA.SessionID, TurnID: "t1", Reason: "barge_in"})
	wIntNoAuth := httptest.NewRecorder()
	handler.ServeHTTP(wIntNoAuth, httptest.NewRequest(http.MethodPost, "/api/v1/session/interrupt", bytes.NewReader(intBody)))
	if wIntNoAuth.Code != http.StatusUnauthorized {
		t.Fatalf("expected 401 on unauthenticated interrupt, got %d", wIntNoAuth.Code)
	}
	wIntCross := httptest.NewRecorder()
	rIntCross := httptest.NewRequest(http.MethodPost, "/api/v1/session/interrupt", bytes.NewReader(intBody))
	rIntCross.Header.Set("Authorization", "Bearer "+sessB.Token)
	handler.ServeHTTP(wIntCross, rIntCross)
	if wIntCross.Code != http.StatusForbidden {
		t.Fatalf("expected 403 on cross-session interrupt, got %d", wIntCross.Code)
	}

	closeBody, _ := json.Marshal(CloseRequest{SessionID: sessA.SessionID})
	wCloseNoAuth := httptest.NewRecorder()
	handler.ServeHTTP(wCloseNoAuth, httptest.NewRequest(http.MethodPost, "/api/v1/session/close", bytes.NewReader(closeBody)))
	if wCloseNoAuth.Code != http.StatusUnauthorized {
		t.Fatalf("expected 401 on unauthenticated close, got %d", wCloseNoAuth.Code)
	}
}

func TestServer_StreamingTokenMeteringAndShadowChars(t *testing.T) {
	upstreamSrv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		w.Header().Set("Content-Type", "text/event-stream")
		flusher := w.(http.Flusher)
		for _, tok := range []string{"这是一段较长的流式响应内容，", "用于验证Token计量与影子对比字符数统计是否生效。"} {
			_, _ = fmt.Fprintf(w, "data: {\"choices\":[{\"delta\":{\"content\":%q}}]}\n\n", tok)
			flusher.Flush()
		}
		_, _ = fmt.Fprintf(w, "data: {\"choices\":[],\"usage\":{\"prompt_tokens\":12,\"completion_tokens\":28,\"total_tokens\":40}}\n\n")
		_, _ = fmt.Fprint(w, "data: [DONE]\n\n")
		flusher.Flush()
	}))
	defer upstreamSrv.Close()

	shadowSrv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		w.Header().Set("Content-Type", "text/event-stream")
		_, _ = fmt.Fprint(w, "data: {\"choices\":[{\"delta\":{\"content\":\"影子答复\"}}]}\n\ndata: [DONE]\n\n")
	}))
	defer shadowSrv.Close()

	tokenSvc := NewTokenService(TokenConfig{SecretKey: "metering_secret_2026"})
	srv := NewCloudServer(tokenSvc)
	srv.SetLLM(llm.NewClient(upstreamSrv.URL, "k"), "primary-model")
	srv.SetShadowLLM(llm.NewClient(shadowSrv.URL, "k"), "shadow-model")

	tok, err := tokenSvc.IssueToken(TokenRequest{
		UserID:       "user_m",
		DeviceID:     "pixel_m",
		ClientType:   "pixel_10",
		CloudConsent: true,
	})
	if err != nil {
		t.Fatalf("issue token: %v", err)
	}

	body, _ := json.Marshal(ChatRequest{
		SessionID: tok.SessionID,
		TurnID:    "turn_meter_1",
		UserID:    "user_m",
		DeviceID:  "pixel_m",
		Message:   "请帮我测试流式Token计量",
		Stream:    true,
	})
	w := httptest.NewRecorder()
	r := httptest.NewRequest(http.MethodPost, "/api/v1/chat", bytes.NewReader(body))
	r.Header.Set("Authorization", "Bearer "+tok.Token)
	srv.Routes().ServeHTTP(w, r)

	if w.Code != http.StatusOK {
		t.Fatalf("expected 200 OK, got %d", w.Code)
	}
	if got := srv.GetTotalTokensUsed(); got != 40 {
		t.Fatalf("expected exact upstream total_tokens=40, got %d", got)
	}

	time.Sleep(100 * time.Millisecond)
	history := srv.GetShadowHistory()
	if len(history) != 1 || history[0].PrimaryLen == 0 {
		t.Fatalf("expected shadow comparison with PrimaryLen > 0, got %+v", history)
	}
}

func TestServer_FallbackIsGenericAndSignalsDegradation(t *testing.T) {
	tokenSvc := NewTokenService(TokenConfig{SecretKey: "fallback_secret_2026"})
	srv := NewCloudServer(tokenSvc) // no upstream LLM bound
	tok, err := tokenSvc.IssueToken(TokenRequest{
		UserID:       "user_fb",
		DeviceID:     "dev_fb",
		ClientType:   "eval",
		CloudConsent: true,
	})
	if err != nil {
		t.Fatalf("issue token: %v", err)
	}

	for _, prompt := range []string{"今天好累，老样子，帮我点个喝的吧。", "第三行代码到底是啥意思啊？"} {
		body, _ := json.Marshal(ChatRequest{
			SessionID: tok.SessionID,
			TurnID:    "turn_fb",
			UserID:    "user_fb",
			DeviceID:  "dev_fb",
			Message:   prompt,
			Persona:   "companion",
		})
		w := httptest.NewRecorder()
		r := httptest.NewRequest(http.MethodPost, "/api/v1/chat", bytes.NewReader(body))
		r.Header.Set("Authorization", "Bearer "+tok.Token)
		srv.Routes().ServeHTTP(w, r)

		if w.Code != http.StatusOK {
			t.Fatalf("expected 200, got %d", w.Code)
		}
		var res ChatResponse
		if err := json.Unmarshal(w.Body.Bytes(), &res); err != nil {
			t.Fatalf("decode response: %v", err)
		}
		if !res.Fallback || w.Header().Get("X-Avatar-Fallback") != "true" {
			t.Fatalf("expected fallback indicator when llmClient is nil, got fallback=%v header=%q", res.Fallback, w.Header().Get("X-Avatar-Fallback"))
		}
		if strings.Contains(res.Response, "冰美式") || strings.Contains(res.Response, "列表推导式") {
			t.Fatalf("fallback must not emit hardcoded eval answers, got: %s", res.Response)
		}
	}
}

func TestServer_ForwardsSystemPromptMemoriesAndHistory(t *testing.T) {
	var captured llm.ChatCompletionRequest
	upstreamSrv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		_ = json.NewDecoder(r.Body).Decode(&captured)
		w.Header().Set("Content-Type", "text/event-stream")
		_, _ = fmt.Fprint(w, "data: {\"choices\":[{\"delta\":{\"content\":\"收到\"}}]}\n\ndata: [DONE]\n\n")
	}))
	defer upstreamSrv.Close()

	tokenSvc := NewTokenService(TokenConfig{SecretKey: "ctx_forward_secret_2026"})
	srv := NewCloudServer(tokenSvc)
	srv.SetLLM(llm.NewClient(upstreamSrv.URL, "k"), "test-model")
	tok, err := tokenSvc.IssueToken(TokenRequest{
		UserID:       "user_ctx",
		DeviceID:     "dev_ctx",
		ClientType:   "eval",
		CloudConsent: true,
	})
	if err != nil {
		t.Fatalf("issue token: %v", err)
	}

	body, _ := json.Marshal(ChatRequest{
		SessionID:    tok.SessionID,
		TurnID:       "turn_ctx",
		UserID:       "user_ctx",
		DeviceID:     "dev_ctx",
		Message:      "第三行代码到底是啥意思啊？",
		Persona:      "companion",
		SystemPrompt: "自定义系统人设提示词",
		Memories:     []string{"coffee: 喜欢喝不加糖的冰美式咖啡"},
		History: []llm.Message{
			{Role: "assistant", Content: "上一轮云端展示了一段 Python 列表推导式代码"},
		},
	})
	w := httptest.NewRecorder()
	r := httptest.NewRequest(http.MethodPost, "/api/v1/chat", bytes.NewReader(body))
	r.Header.Set("Authorization", "Bearer "+tok.Token)
	srv.Routes().ServeHTTP(w, r)

	if w.Code != http.StatusOK {
		t.Fatalf("expected 200, got %d", w.Code)
	}
	var res ChatResponse
	if err := json.Unmarshal(w.Body.Bytes(), &res); err != nil {
		t.Fatalf("decode response: %v", err)
	}
	if res.Fallback {
		t.Fatalf("expected live upstream response, got fallback")
	}
	if len(captured.Messages) != 3 {
		t.Fatalf("expected 3 messages (system, history, user), got %d: %+v", len(captured.Messages), captured.Messages)
	}
	if !strings.Contains(captured.Messages[0].Content, "自定义系统人设提示词") ||
		!strings.Contains(captured.Messages[0].Content, "不加糖的冰美式咖啡") {
		t.Fatalf("expected system prompt + memories forwarded, got: %s", captured.Messages[0].Content)
	}
	if captured.Messages[1].Role != "assistant" || !strings.Contains(captured.Messages[1].Content, "列表推导式") {
		t.Fatalf("expected history forwarded, got: %+v", captured.Messages[1])
	}
}
