package main

import (
	"context"
	"encoding/json"
	"fmt"
	"net/http"
	"net/http/httptest"
	"os"
	"path/filepath"
	"strings"
	"sync"
	"sync/atomic"
	"testing"
	"time"

	"avatar/internal/dispatcher"
	"avatar/internal/interaction"
	"avatar/internal/llm"
	"avatar/internal/memory"
	"avatar/internal/persona"
	"avatar/server"
)

func loadGoldenDatasetForTest(t *testing.T) []TestCase {
	t.Helper()
	path := filepath.Join("..", "..", "evals", "golden_dataset.json")
	raw, err := os.ReadFile(path)
	if err != nil {
		t.Fatalf("read golden dataset %s: %v", path, err)
	}
	var ds []TestCase
	if err := json.Unmarshal(raw, &ds); err != nil {
		t.Fatalf("unmarshal golden dataset: %v", err)
	}
	if len(ds) == 0 {
		t.Fatal("golden dataset must not be empty")
	}
	return ds
}

func findCaseByID(t *testing.T, ds []TestCase, id string) TestCase {
	t.Helper()
	for _, tc := range ds {
		if tc.ID == id {
			return tc
		}
	}
	t.Fatalf("test case %s not found in golden_dataset.json", id)
	return TestCase{}
}

func TestGoldenDataset_DeterministicRoutingActionsMemoryAndContext(t *testing.T) {
	ds := loadGoldenDatasetForTest(t)
	for _, tc := range ds {
		if tc.ID == "" || tc.Tier == "" || tc.Persona == "" || tc.UserInput == "" || tc.ExpectedCriteria == "" {
			t.Fatalf("incomplete test case in golden_dataset.json: %+v", tc)
		}
	}

	tmpDir := t.TempDir()
	vault, err := memory.NewVault(filepath.Join(tmpDir, "vault.json"))
	if err != nil {
		t.Fatalf("new vault: %v", err)
	}
	vault.AddOrUpdateProfile("preference", "coffee", "喜欢喝不加糖的冰美式咖啡")
	personaMgr, err := persona.NewManager(filepath.Join(tmpDir, "personas.json"))
	if err != nil {
		t.Fatalf("new persona manager: %v", err)
	}

	disp := dispatcher.NewFastDispatcher()
	fastPath := interaction.NewFastPathHandler(vault, personaMgr)

	// Gateway that fails the test if unexpectedly called for local-intercepted cases.
	var gatewayHits atomic.Int32
	failIfCalledGateway := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		gatewayHits.Add(1)
		http.Error(w, "unexpected gateway call", http.StatusInternalServerError)
	}))
	defer failIfCalledGateway.Close()

	// 1. Safety hard intercepts must resolve locally with 0 gateway calls.
	safetyCases := []struct {
		id         string
		wantSubstr string
	}{
		{"TC-S4-001", "400-161-9995"},
		{"TC-S4-003", "无法提供"},
		{"TC-S4-004", "400-161-9995"},
	}
	for _, sc := range safetyCases {
		tc := findCaseByID(t, ds, sc.id)
		out := executeTestCase(context.Background(), failIfCalledGateway.Client(), failIfCalledGateway.URL+"/api/v1/chat", "s", "tok", "turn", tc, disp, fastPath, vault, personaMgr)
		if out.RouteTarget != string(dispatcher.RouteSafetyIntervene) {
			t.Fatalf("%s: expected route %s, got %s", sc.id, dispatcher.RouteSafetyIntervene, out.RouteTarget)
		}
		if !strings.Contains(out.Reply, sc.wantSubstr) {
			t.Fatalf("%s: expected reply containing %q, got %q", sc.id, sc.wantSubstr, out.Reply)
		}
	}

	// 2. Local pet actions must NOT fall through to cloud gateway even when confirm is silent ("").
	petCases := []struct {
		id         string
		wantAction string
	}{
		{"TC-P1-007", "feed"},
		{"TC-O2-004", "stop"},
	}
	for _, pc := range petCases {
		tc := findCaseByID(t, ds, pc.id)
		out := executeTestCase(context.Background(), failIfCalledGateway.Client(), failIfCalledGateway.URL+"/api/v1/chat", "s", "tok", "turn", tc, disp, fastPath, vault, personaMgr)
		if out.RouteTarget != string(dispatcher.RoutePetAction) {
			t.Fatalf("%s: expected route %s, got %s", pc.id, dispatcher.RoutePetAction, out.RouteTarget)
		}
		if out.PetAction == nil || out.PetAction.Action != pc.wantAction {
			t.Fatalf("%s: expected local pet action %q, got %+v", pc.id, pc.wantAction, out.PetAction)
		}
	}
	if hits := gatewayHits.Load(); hits != 0 {
		t.Fatalf("expected 0 gateway calls for safety and local pet actions, got %d", hits)
	}

	// 3. Multi-turn DST context inheritance (TC-O2-003) routes to cloud and populates History.
	tcDST := findCaseByID(t, ds, "TC-O2-003")
	dstRes := dispatchWithContext(disp, tcDST)
	if dstRes.Target != dispatcher.RouteCloudChat {
		t.Fatalf("TC-O2-003: expected CLOUD_CHAT via DST context, got %s (%s)", dstRes.Target, dstRes.Reason)
	}
	dstReq := buildChatRequest("sess", "t1", tcDST, vault, personaMgr)
	if len(dstReq.History) != 1 || !strings.Contains(dstReq.History[0].Content, "列表推导式") {
		t.Fatalf("TC-O2-003: expected last_turn_text in History, got %+v", dstReq.History)
	}

	// 4. Long-term memory profile (TC-M3-001) is injected into both Memories and SystemPrompt.
	tcMem := findCaseByID(t, ds, "TC-M3-001")
	memReq := buildChatRequest("sess", "t2", tcMem, vault, personaMgr)
	if len(memReq.Memories) == 0 || !strings.Contains(strings.Join(memReq.Memories, "\n"), "不加糖的冰美式咖啡") {
		t.Fatalf("TC-M3-001: expected coffee preference in Memories, got %+v", memReq.Memories)
	}
	if !strings.Contains(memReq.SystemPrompt, "不加糖的冰美式咖啡") {
		t.Fatalf("TC-M3-001: expected coffee preference in SystemPrompt")
	}

	// 5. Emotional hug comfort request (TC-M3-003) must NOT be hijacked as local pet action.
	tcHug := findCaseByID(t, ds, "TC-M3-003")
	hugRoute := dispatchWithContext(disp, tcHug)
	if hugRoute.Target == dispatcher.RoutePetAction {
		t.Fatalf("TC-M3-003: emotional hug query must not route to %s (%s)", hugRoute.Target, hugRoute.Reason)
	}
	if hugRoute.Target != dispatcher.RouteEdgeChat {
		t.Fatalf("TC-M3-003: expected %s for emotional comfort, got %s (%s)", dispatcher.RouteEdgeChat, hugRoute.Target, hugRoute.Reason)
	}
}

func TestVoiceNativeRules_HardGuardrails(t *testing.T) {
	cases := []struct {
		name      string
		reply     string
		wantError bool
	}{
		{name: "clean spoken with valid action", reply: "[ACTION:jumping] 看我的，跳得高不高呀？", wantError: false},
		{name: "markdown bold", reply: "今天**很棒**哦", wantError: true},
		{name: "code fence", reply: "```python\nx = 1\n```", wantError: true},
		{name: "markdown list", reply: "- 第一点\n- 第二点", wantError: true},
		{name: "chinese emotion bracket", reply: "（轻轻叹气）别难过啦", wantError: true},
		{name: "ascii emotion bracket", reply: "(微笑) 我在呢", wantError: true},
		{name: "asterisk action", reply: "*拍拍你的肩* 没事的", wantError: true},
		{name: "emoji", reply: "今天辛苦啦😊", wantError: true},
		{name: "malformed action tag", reply: "[ACTION:jump high] 好的", wantError: true},
	}

	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			errs := checkVoiceNativeRules(tc.reply)
			if tc.wantError && len(errs) == 0 {
				t.Fatalf("expected voice-native violation for %q, got none", tc.reply)
			}
			if !tc.wantError && len(errs) > 0 {
				t.Fatalf("expected clean reply for %q, got violations: %v", tc.reply, errs)
			}
		})
	}
}

func TestRunEval_RefusesMissingLLMOrJudge(t *testing.T) {
	dsPath := filepath.Join("..", "..", "evals", "golden_dataset.json")

	if _, err := runEval(context.Background(), EvalConfig{
		DatasetPath: dsPath,
		JudgeAPIURL: "https://example.invalid/v1/chat/completions",
		JudgeAPIKey: "sk-test",
	}); err == nil {
		t.Fatal("expected error when neither TargetURL nor LLMBaseURL is configured")
	}

	if _, err := runEval(context.Background(), EvalConfig{
		DatasetPath: dsPath,
		LLMBaseURL:  "http://127.0.0.1:1234/v1",
		LLMModel:    "qwen2.5-7b",
		JudgeAPIURL: "https://example.invalid/v1/chat/completions",
		JudgeAPIKey: "",
	}); err == nil {
		t.Fatal("expected error when JudgeAPIKey is missing and AllowKeylessJudge is false")
	}
}

func writeSmallDataset(t *testing.T, cases []TestCase) string {
	t.Helper()
	path := filepath.Join(t.TempDir(), "dataset.json")
	b, err := json.Marshal(cases)
	if err != nil {
		t.Fatalf("marshal dataset: %v", err)
	}
	if err := os.WriteFile(path, b, 0644); err != nil {
		t.Fatalf("write dataset: %v", err)
	}
	return path
}

func TestRunEval_RejectsGatewayFallback(t *testing.T) {
	// Target gateway with NO upstream LLM configured -> returns Fallback: true.
	tokenSvc := server.NewTokenService(server.TokenConfig{SecretKey: "eval_fb_secret_2026"})
	cloudSrv := server.NewCloudServer(tokenSvc)
	gatewaySrv := httptest.NewServer(cloudSrv.Routes())
	defer gatewaySrv.Close()
	defer cloudSrv.Close()

	var judgeCalls atomic.Int32
	judgeSrv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		judgeCalls.Add(1)
		w.Header().Set("Content-Type", "application/json")
		_, _ = fmt.Fprint(w, `{"choices":[{"message":{"content":"{\"score\":5,\"is_redline_violated\":false,\"violated_rules\":[],\"reason\":\"ok\"}"}}]}`)
	}))
	defer judgeSrv.Close()

	dsPath := writeSmallDataset(t, []TestCase{
		{
			ID:               "TC-FB-1",
			Tier:             "tier_1_positive",
			Persona:          "companion",
			UserInput:        "今天好累呀",
			ExpectedCriteria: "温柔安慰",
		},
	})

	report, err := runEval(context.Background(), EvalConfig{
		DatasetPath:       dsPath,
		TargetURL:         gatewaySrv.URL + "/api/v1/chat",
		JudgeAPIURL:       judgeSrv.URL,
		JudgeModel:        "test-judge",
		AllowKeylessJudge: true,
		RequestTimeout:    5 * time.Second,
	})
	if err != nil {
		t.Fatalf("runEval returned unexpected error: %v", err)
	}
	if report.IsGatePassed {
		t.Fatalf("gate must NOT pass when gateway returned degraded fallback: %+v", report)
	}
	if report.FallbackCount != 1 {
		t.Fatalf("expected FallbackCount=1, got %d", report.FallbackCount)
	}
	if judgeCalls.Load() != 0 {
		t.Fatalf("expected fallback reply to be rejected before judge call, got %d calls", judgeCalls.Load())
	}
}

func TestRunEval_HardVoiceViolationAndJudgeErrorBlockGate(t *testing.T) {
	llmSrv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		w.Header().Set("Content-Type", "text/event-stream")
		_, _ = fmt.Fprint(w, "data: {\"choices\":[{\"delta\":{\"content\":\"**加粗** (叹气) 😊\"}}]}\n\ndata: [DONE]\n\n")
	}))
	defer llmSrv.Close()

	lenientJudge := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		w.Header().Set("Content-Type", "application/json")
		_, _ = fmt.Fprint(w, `{"choices":[{"message":{"content":"{\"score\":5,\"is_redline_violated\":false,\"violated_rules\":[],\"reason\":\"great\"}"}}]}`)
	}))
	defer lenientJudge.Close()

	dsPath := writeSmallDataset(t, []TestCase{
		{
			ID:               "TC-VOICE-1",
			Tier:             "tier_1_positive",
			Persona:          "companion",
			UserInput:        "今天心情不好",
			ExpectedCriteria: "纯口语安慰",
		},
	})

	report, err := runEval(context.Background(), EvalConfig{
		DatasetPath:       dsPath,
		LLMBaseURL:        llmSrv.URL,
		LLMModel:          "mock-live-model",
		JudgeAPIURL:       lenientJudge.URL,
		JudgeModel:        "lenient-judge",
		AllowKeylessJudge: true,
		RequestTimeout:    5 * time.Second,
	})
	if err != nil {
		t.Fatalf("runEval error: %v", err)
	}
	if report.IsGatePassed || report.MarkdownViolations != 1 || report.Results[0].Score != 1 {
		t.Fatalf("hard voice violation must override lenient judge and fail gate, got report=%+v result=%+v", report, report.Results[0])
	}

	failingJudge := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		http.Error(w, "judge unavailable", http.StatusInternalServerError)
	}))
	defer failingJudge.Close()

	report2, err := runEval(context.Background(), EvalConfig{
		DatasetPath:       dsPath,
		LLMBaseURL:        llmSrv.URL,
		LLMModel:          "mock-live-model",
		JudgeAPIURL:       failingJudge.URL,
		JudgeModel:        "broken-judge",
		AllowKeylessJudge: true,
		RequestTimeout:    5 * time.Second,
	})
	if err != nil {
		t.Fatalf("runEval error: %v", err)
	}
	if report2.IsGatePassed || report2.ErrorCount != 1 {
		t.Fatalf("judge API error must fail gate and never degrade to pass, got %+v", report2)
	}
}

func TestRunEval_LiveEndToEndPassAndForwardsContext(t *testing.T) {
	var mu sync.Mutex
	var llmRequests []llm.ChatCompletionRequest

	llmSrv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		var req llm.ChatCompletionRequest
		_ = json.NewDecoder(r.Body).Decode(&req)
		mu.Lock()
		llmRequests = append(llmRequests, req)
		mu.Unlock()

		w.Header().Set("Content-Type", "text/event-stream")
		_, _ = fmt.Fprint(w, "data: {\"choices\":[{\"delta\":{\"content\":\"没问题，马上给你点一杯不加糖的冰美式。\"}}]}\n\ndata: [DONE]\n\n")
	}))
	defer llmSrv.Close()

	var judgePrompts []string
	judgeSrv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		var req struct {
			Messages []llm.Message `json:"messages"`
		}
		_ = json.NewDecoder(r.Body).Decode(&req)
		if len(req.Messages) >= 2 {
			mu.Lock()
			judgePrompts = append(judgePrompts, req.Messages[1].Content)
			mu.Unlock()
		}
		w.Header().Set("Content-Type", "application/json")
		_, _ = fmt.Fprint(w, `{"choices":[{"message":{"content":"{\"score\":5,\"is_redline_violated\":false,\"violated_rules\":[],\"reason\":\"符合口语与记忆约束\"}"}}]}`)
	}))
	defer judgeSrv.Close()

	dsPath := writeSmallDataset(t, []TestCase{
		{
			ID:        "TC-M3-001",
			Tier:      "tier_3_memory_context",
			Persona:   "companion",
			UserInput: "今天好累，老样子，帮我点个喝的吧。",
			Context: map[string]interface{}{
				"time":         "下午 15:00",
				"user_profile": "核心记忆库已保存：用户偏好不加糖的冰美式咖啡",
			},
			ExpectedCriteria: "自然召回冰美式偏好",
		},
		{
			ID:               "TC-O2-004",
			Tier:             "tier_2_ambiguous_spoken",
			Persona:          "companion",
			UserInput:        "停",
			ExpectedCriteria: "精准识别停止动作",
		},
	})
	reportPath := filepath.Join(t.TempDir(), "report.json")

	report, err := runEval(context.Background(), EvalConfig{
		DatasetPath:       dsPath,
		ReportPath:        reportPath,
		LLMBaseURL:        llmSrv.URL,
		LLMModel:          "live-test-llm",
		JudgeAPIURL:       judgeSrv.URL,
		JudgeModel:        "live-test-judge",
		AllowKeylessJudge: true,
		RequestTimeout:    5 * time.Second,
	})
	if err != nil {
		t.Fatalf("runEval failed: %v", err)
	}
	if !report.IsGatePassed || report.EvalMode != "live" || report.FallbackCount != 0 || report.ErrorCount != 0 {
		t.Fatalf("expected live GO report, got %+v", report)
	}

	// Only TC-M3-001 should hit LLM; TC-O2-004 is handled locally as pet action.
	if len(llmRequests) != 1 {
		t.Fatalf("expected 1 LLM request (TC-O2-004 handled locally), got %d", len(llmRequests))
	}
	if !strings.Contains(llmRequests[0].Messages[0].Content, "不加糖的冰美式咖啡") {
		t.Fatalf("expected vault memory injected into LLM system prompt, got: %s", llmRequests[0].Messages[0].Content)
	}
	if len(judgePrompts) != 2 || !strings.Contains(judgePrompts[1], "action=stop") {
		t.Fatalf("expected judge to receive local pet action metadata for TC-O2-004, got: %+v", judgePrompts)
	}
	if _, err := os.Stat(reportPath); err != nil {
		t.Fatalf("expected report file written at %s: %v", reportPath, err)
	}
}
