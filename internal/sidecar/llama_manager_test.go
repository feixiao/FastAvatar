package sidecar

import (
	"context"
	"net"
	"net/http"
	"os"
	"path/filepath"
	"testing"
	"time"
)

func TestLlamaManager_IsPortActive(t *testing.T) {
	// Start mock health listener
	listener, err := net.Listen("tcp", "127.0.0.1:0")
	if err != nil {
		t.Fatalf("failed to listen: %v", err)
	}
	defer listener.Close()

	port := listener.Addr().(*net.TCPAddr).Port
	mux := http.NewServeMux()
	mux.HandleFunc("/health", func(w http.ResponseWriter, r *http.Request) {
		w.WriteHeader(http.StatusOK)
		_, _ = w.Write([]byte(`{"status":"ok"}`))
	})
	srv := &http.Server{Handler: mux}
	go func() { _ = srv.Serve(listener) }()
	defer srv.Close()

	mgr := NewLlamaManager("llama-server", "model.gguf", port)
	ctx, cancel := context.WithTimeout(context.Background(), 2*time.Second)
	defer cancel()

	if !mgr.IsPortActive(ctx) {
		t.Fatal("expected port to be active")
	}

	inactiveMgr := NewLlamaManager("llama-server", "model.gguf", port+1)
	if inactiveMgr.IsPortActive(ctx) {
		t.Fatal("expected unused port to be inactive")
	}
}

func TestLlamaManager_FindLocalGGUFModels(t *testing.T) {
	tmpDir := t.TempDir()
	model1 := filepath.Join(tmpDir, "qwen-0.5b-q4_k_m.gguf")
	model2 := filepath.Join(tmpDir, "deepseek-1.5b.GGUF")
	other := filepath.Join(tmpDir, "readme.txt")

	_ = os.WriteFile(model1, []byte("dummy"), 0644)
	_ = os.WriteFile(model2, []byte("dummy"), 0644)
	_ = os.WriteFile(other, []byte("dummy"), 0644)

	found := FindLocalGGUFModels(tmpDir)
	if len(found) < 2 {
		t.Fatalf("expected at least 2 models found, got %d: %v", len(found), found)
	}
}

func TestLlamaManager_StopWithoutStart(t *testing.T) {
	mgr := NewLlamaManager("nonexistent-bin", "nonexistent-model", 59999)
	mgr.Stop() // Should not panic or crash
}
