package sidecar

import (
	"context"
	"crypto/sha256"
	"encoding/hex"
	"fmt"
	"net/http"
	"net/http/httptest"
	"os"
	"path/filepath"
	"strconv"
	"strings"
	"testing"
	"time"
)

func TestDownloader_FullAndResumableDownload(t *testing.T) {
	// 1. Prepare sample binary payload (512KB)
	content := make([]byte, 512*1024)
	for i := range content {
		content[i] = byte(i % 256)
	}
	hasher := sha256.New()
	hasher.Write(content)
	expectedHash := hex.EncodeToString(hasher.Sum(nil))

	rangeHeaderSeen := false

	// 2. Setup mock HTTP server supporting Accept-Ranges
	ts := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		rangeHeader := r.Header.Get("Range")
		if rangeHeader != "" {
			rangeHeaderSeen = true
			var start int64
			_, _ = fmt.Sscanf(rangeHeader, "bytes=%d-", &start)
			if start > int64(len(content)) {
				http.Error(w, "Range Not Satisfiable", http.StatusRequestedRangeNotSatisfiable)
				return
			}
			w.Header().Set("Content-Range", fmt.Sprintf("bytes %d-%d/%d", start, len(content)-1, len(content)))
			w.Header().Set("Content-Length", strconv.Itoa(len(content)-int(start)))
			w.WriteHeader(http.StatusPartialContent)
			_, _ = w.Write(content[start:])
			return
		}

		w.Header().Set("Accept-Ranges", "bytes")
		w.Header().Set("Content-Length", strconv.Itoa(len(content)))
		w.WriteHeader(http.StatusOK)
		_, _ = w.Write(content)
	}))
	defer ts.Close()

	tmpDir := t.TempDir()
	targetPath := filepath.Join(tmpDir, "models", "test_model.gguf")

	// 3. Test Full Download
	dl := NewDownloader(ts.Client())
	var lastPct float64
	err := dl.Download(context.Background(), ts.URL+"/model.gguf", targetPath, expectedHash, func(dl, tot int64, pct float64) {
		lastPct = pct
	})
	if err != nil {
		t.Fatalf("full download failed: %v", err)
	}

	if lastPct < 99.9 {
		t.Errorf("expected final progress ~100%%, got %.2f%%", lastPct)
	}

	readBack, err := os.ReadFile(targetPath)
	if err != nil {
		t.Fatalf("failed reading downloaded file: %v", err)
	}
	if len(readBack) != len(content) {
		t.Fatalf("size mismatch: got %d, expected %d", len(readBack), len(content))
	}

	// 4. Test Resumable Download
	_ = os.Remove(targetPath)
	partPath := targetPath + ".part"
	// Create partial file (first 128KB)
	if err := os.WriteFile(partPath, content[:128*1024], 0644); err != nil {
		t.Fatalf("failed writing initial part file: %v", err)
	}

	rangeHeaderSeen = false
	err = dl.Download(context.Background(), ts.URL+"/model.gguf", targetPath, expectedHash, nil)
	if err != nil {
		t.Fatalf("resumable download failed: %v", err)
	}

	if !rangeHeaderSeen {
		t.Error("expected server to receive Range header for resuming download")
	}

	readBackResumed, err := os.ReadFile(targetPath)
	if err != nil {
		t.Fatalf("failed reading resumed file: %v", err)
	}
	if len(readBackResumed) != len(content) {
		t.Fatalf("resumed size mismatch: got %d, expected %d", len(readBackResumed), len(content))
	}
}

func TestDownloader_SHA256Mismatch(t *testing.T) {
	ts := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		_, _ = w.Write([]byte("malicious or corrupted model payload"))
	}))
	defer ts.Close()

	tmpDir := t.TempDir()
	targetPath := filepath.Join(tmpDir, "corrupted.gguf")

	dl := NewDownloader(ts.Client())
	err := dl.Download(context.Background(), ts.URL, targetPath, "0000000000000000000000000000000000000000000000000000000000000000", nil)
	if err == nil {
		t.Fatal("expected SHA-256 integrity check failure, got nil error")
	}

	if !strings.Contains(err.Error(), "integrity check failed") {
		t.Errorf("unexpected error message: %v", err)
	}

	// Verify corrupted part file is deleted
	if _, statErr := os.Stat(targetPath + ".part"); !os.IsNotExist(statErr) {
		t.Error("corrupted part file should have been removed on SHA256 mismatch")
	}
}

func TestDownloader_ContextCancel(t *testing.T) {
	ts := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		w.Header().Set("Content-Length", "1000000")
		w.WriteHeader(http.StatusOK)
		// Slow stream
		for i := 0; i < 10; i++ {
			_, _ = w.Write(make([]byte, 1024))
			if f, ok := w.(http.Flusher); ok {
				f.Flush()
			}
			time.Sleep(50 * time.Millisecond)
		}
	}))
	defer ts.Close()

	ctx, cancel := context.WithTimeout(context.Background(), 80*time.Millisecond)
	defer cancel()

	tmpDir := t.TempDir()
	targetPath := filepath.Join(tmpDir, "canceled.gguf")

	dl := NewDownloader(ts.Client())
	err := dl.Download(ctx, ts.URL, targetPath, "", nil)
	if err == nil {
		t.Fatal("expected context deadline error, got nil")
	}
}

func TestDeviceProfile_Detection(t *testing.T) {
	profile := DetectDeviceProfile()
	t.Logf("Detected Device Profile: OS=%s Arch=%s CPUs=%d Mem=%.2fGB Tier=%s RecModel=%s",
		profile.OS, profile.Arch, profile.NumCPU, profile.TotalMemoryGB, profile.Tier, profile.RecommendedModel.Name)

	if profile.NumCPU <= 0 {
		t.Errorf("expected positive NumCPU, got %d", profile.NumCPU)
	}
	if profile.TotalMemoryBytes == 0 {
		t.Error("expected positive total memory bytes")
	}
	if profile.Tier == "" {
		t.Error("expected non-empty device tier")
	}
	if profile.RecommendedModel.ID == "" {
		t.Error("expected non-empty recommended model")
	}
}
