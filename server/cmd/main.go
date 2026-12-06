package main

import (
	"context"
	"crypto/rand"
	"encoding/hex"
	"log"
	"net/http"
	"os"
	"os/signal"
	"strconv"
	"strings"
	"syscall"
	"time"

	"avatar/internal/llm"
	"avatar/pkg/skillhub"
	"avatar/server"
)

const (
	knownInsecureDefaultSecret  = "secret_avatar_gateway_key_2026"
	defaultMaxDailyReqPerDevice = 200
	defaultGlobalTokenBudget    = int64(5_000_000)
)

func randomHex(numBytes int) string {
	buf := make([]byte, numBytes)
	if _, err := rand.Read(buf); err != nil {
		return strconv.FormatInt(time.Now().UnixNano(), 16)
	}
	return hex.EncodeToString(buf)
}

func envInt(key string, fallback int) int {
	raw := strings.TrimSpace(os.Getenv(key))
	if raw == "" {
		return fallback
	}
	v, err := strconv.Atoi(raw)
	if err != nil || v < 0 {
		return fallback
	}
	return v
}

func envInt64(key string, fallback int64) int64 {
	raw := strings.TrimSpace(os.Getenv(key))
	if raw == "" {
		return fallback
	}
	v, err := strconv.ParseInt(raw, 10, 64)
	if err != nil || v < 0 {
		return fallback
	}
	return v
}

func main() {
	port := os.Getenv("PORT")
	if port == "" {
		port = "8088"
	}

	envMode := strings.ToLower(strings.TrimSpace(os.Getenv("GATEWAY_ENV")))
	isProd := envMode == "production" || envMode == "prod"

	secretKey := strings.TrimSpace(os.Getenv("GATEWAY_SECRET_KEY"))
	if secretKey == "" || secretKey == knownInsecureDefaultSecret {
		if isProd {
			log.Fatalf("[Cloud Gateway] FATAL: GATEWAY_SECRET_KEY must be set to a non-default secret in production")
		}
		secretKey = randomHex(32)
		log.Printf("[Cloud Gateway] WARNING: GATEWAY_SECRET_KEY unset or default; generated ephemeral dev signing key")
	}

	adminToken := strings.TrimSpace(os.Getenv("GATEWAY_ADMIN_TOKEN"))
	if adminToken == "" {
		if isProd {
			log.Fatalf("[Cloud Gateway] FATAL: GATEWAY_ADMIN_TOKEN must be set in production")
		}
		adminToken = randomHex(16)
		log.Printf("[Cloud Gateway] WARNING: GATEWAY_ADMIN_TOKEN unset; generated ephemeral dev admin token: %s", adminToken)
	}

	tokenSvc := server.NewTokenService(server.TokenConfig{
		SecretKey: secretKey,
		TokenTTL:  5 * time.Minute,
	})

	cloudSrv := server.NewCloudServer(tokenSvc)
	cloudSrv.SetAdminToken(adminToken)
	quotaCfg := server.QuotaConfig{
		MaxDailyRequestsPerDevice: envInt("MAX_DAILY_REQUESTS_PER_DEVICE", defaultMaxDailyReqPerDevice),
		GlobalTokenBudgetLimit:    envInt64("GLOBAL_TOKEN_BUDGET_LIMIT", defaultGlobalTokenBudget),
	}
	cloudSrv.SetQuotaConfig(quotaCfg)
	log.Printf("[Cloud Gateway] Quota guardrails active: daily_per_device=%d, global_token_budget=%d",
		quotaCfg.MaxDailyRequestsPerDevice, quotaCfg.GlobalTokenBudgetLimit)

	// Mount Skill Registry onto the unified Cloud Gateway port
	skillDataDir := os.Getenv("SKILL_DATA_DIR")
	if skillDataDir == "" {
		skillDataDir = "./data/skillhub"
	}
	if skillHub, err := skillhub.NewServer(skillDataDir); err == nil {
		publishToken := strings.TrimSpace(os.Getenv("SKILLHUB_PUBLISH_TOKEN"))
		if publishToken == "" {
			publishToken = adminToken
		}
		skillHub.SetPublishToken(publishToken)
		cloudSrv.SetSkillHub(skillHub)
		log.Printf("[Cloud Gateway] Skill Registry mounted on /api/v1/skills (Data: %s, publish auth enabled)", skillDataDir)
	} else {
		log.Printf("[Cloud Gateway] Warning: Failed to mount Skill Registry: %v", err)
	}

	llmBaseURL := os.Getenv("LLM_BASE_URL")
	llmAPIKey := os.Getenv("LLM_API_KEY")
	llmModel := os.Getenv("LLM_MODEL")

	if llmBaseURL == "" {
		llmBaseURL = "http://127.0.0.1:1234/v1" // 默认对接宿主机 LM Studio
	}
	if llmModel == "" {
		llmModel = "default"
	}

	ctxProbe, cancelProbe := context.WithTimeout(context.Background(), 800*time.Millisecond)
	if llm.ProbeEndpoint(ctxProbe, llmBaseURL, llmAPIKey) {
		if firstModel, err := llm.FetchFirstModel(ctxProbe, llmBaseURL, llmAPIKey); err == nil && firstModel != "" && llmModel == "default" {
			llmModel = firstModel
		}
		llmCli := llm.NewClient(llmBaseURL, llmAPIKey)
		cloudSrv.SetLLM(llmCli, llmModel)
		log.Printf("[Cloud Gateway] Upstream LLM bound: %s (model: %s)", llmBaseURL, llmModel)
	} else if detectedURL, detectedModel, ok := llm.AutoDetectEndpoint(ctxProbe); ok {
		llmCli := llm.NewClient(detectedURL, "")
		cloudSrv.SetLLM(llmCli, detectedModel)
		log.Printf("[Cloud Gateway] Auto-detected local LLM: %s (model: %s)", detectedURL, detectedModel)
	} else {
		llmCli := llm.NewClient(llmBaseURL, llmAPIKey)
		cloudSrv.SetLLM(llmCli, llmModel)
		log.Printf("[Cloud Gateway] Upstream LLM configured to %s (model: %s)", llmBaseURL, llmModel)
	}
	cancelProbe()

	httpSrv := &http.Server{
		Addr:              ":" + port,
		Handler:           cloudSrv.Routes(),
		ReadHeaderTimeout: 10 * time.Second,
		IdleTimeout:       120 * time.Second,
	}

	go func() {
		log.Printf("[Cloud Gateway] Listening on :%s (Mode: Realtime Text Streaming & Unified Edge TTS)", port)
		if err := httpSrv.ListenAndServe(); err != nil && err != http.ErrServerClosed {
			log.Fatalf("Server exited: %v", err)
		}
	}()

	sigCh := make(chan os.Signal, 1)
	signal.Notify(sigCh, os.Interrupt, syscall.SIGTERM)
	<-sigCh

	log.Printf("[Cloud Gateway] Shutting down gracefully...")
	shutdownCtx, cancelShutdown := context.WithTimeout(context.Background(), 10*time.Second)
	defer cancelShutdown()
	if err := httpSrv.Shutdown(shutdownCtx); err != nil {
		log.Printf("[Cloud Gateway] Shutdown error: %v", err)
	}
	cloudSrv.Close()
	log.Printf("[Cloud Gateway] Shutdown complete")
}
