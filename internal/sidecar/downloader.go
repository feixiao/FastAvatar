package sidecar

import (
	"context"
	"crypto/sha256"
	"encoding/hex"
	"errors"
	"fmt"
	"io"
	"net/http"
	"os"
	"path/filepath"
	"strings"
	"sync"
	"time"
)

// ProgressCallback reports bytes downloaded, total expected bytes, and progress percentage (0.0 to 100.0).
type ProgressCallback func(downloaded, total int64, percent float64)

// Downloader manages model downloads with resume support and integrity verification.
type Downloader struct {
	client *http.Client
	mu     sync.Mutex
}

// NewDownloader creates a new Downloader instance with reasonable timeouts.
func NewDownloader(client *http.Client) *Downloader {
	if client == nil {
		client = &http.Client{
			Timeout: 0, // Streaming downloads need unbounded timeout governed by Context
		}
	}
	return &Downloader{client: client}
}

// Download fetches a file from url and saves it to destPath.
// If .part file exists, it attempts a resumable HTTP Range download.
// If expectedSHA256 is provided (non-empty), it verifies SHA-256 after completion.
func (d *Downloader) Download(ctx context.Context, url string, destPath string, expectedSHA256 string, onProgress ProgressCallback) error {
	if url == "" {
		return errors.New("download url cannot be empty")
	}
	if destPath == "" {
		return errors.New("destination path cannot be empty")
	}

	destDir := filepath.Dir(destPath)
	if err := os.MkdirAll(destDir, 0755); err != nil {
		return fmt.Errorf("failed to create destination directory: %w", err)
	}

	partPath := destPath + ".part"

	var existingBytes int64 = 0
	if fi, err := os.Stat(partPath); err == nil {
		existingBytes = fi.Size()
	}

	req, err := http.NewRequestWithContext(ctx, http.MethodGet, url, nil)
	if err != nil {
		return fmt.Errorf("failed to create request: %w", err)
	}

	isRangeRequest := false
	if existingBytes > 0 {
		req.Header.Set("Range", fmt.Sprintf("bytes=%d-", existingBytes))
		isRangeRequest = true
	}

	resp, err := d.client.Do(req)
	if err != nil {
		return fmt.Errorf("download request failed: %w", err)
	}
	defer resp.Body.Close()

	var file *os.File
	var totalBytes int64 = -1

	if isRangeRequest && resp.StatusCode == http.StatusPartialContent {
		// Server accepts Range request
		totalBytes = existingBytes + resp.ContentLength
		file, err = os.OpenFile(partPath, os.O_WRONLY|os.O_APPEND, 0644)
		if err != nil {
			return fmt.Errorf("failed to open part file for append: %w", err)
		}
	} else if resp.StatusCode == http.StatusOK {
		// Server does not support range, or starting fresh download
		existingBytes = 0
		totalBytes = resp.ContentLength
		file, err = os.OpenFile(partPath, os.O_WRONLY|os.O_CREATE|os.O_TRUNC, 0644)
		if err != nil {
			return fmt.Errorf("failed to create part file: %w", err)
		}
	} else {
		return fmt.Errorf("unexpected HTTP status %d: %s", resp.StatusCode, resp.Status)
	}
	defer file.Close()

	downloaded := existingBytes
	buf := make([]byte, 64*1024) // 64KB buffer for high-throughput streaming
	lastProgressTime := time.Now()

	for {
		select {
		case <-ctx.Done():
			return ctx.Err()
		default:
		}

		n, rErr := resp.Body.Read(buf)
		if n > 0 {
			if _, wErr := file.Write(buf[:n]); wErr != nil {
				return fmt.Errorf("failed writing to part file: %w", wErr)
			}
			downloaded += int64(n)

			if onProgress != nil && (time.Since(lastProgressTime) > 100*time.Millisecond || rErr != nil) {
				var pct float64 = 0
				if totalBytes > 0 {
					pct = (float64(downloaded) / float64(totalBytes)) * 100.0
					if pct > 100.0 {
						pct = 100.0
					}
				}
				onProgress(downloaded, totalBytes, pct)
				lastProgressTime = time.Now()
			}
		}

		if rErr != nil {
			if rErr == io.EOF {
				break
			}
			return fmt.Errorf("error reading response stream: %w", rErr)
		}
	}

	_ = file.Close()

	// Verify SHA-256 if requested
	if strings.TrimSpace(expectedSHA256) != "" {
		computedHash, err := ComputeFileSHA256(partPath)
		if err != nil {
			return fmt.Errorf("failed to compute file SHA256: %w", err)
		}
		if !strings.EqualFold(computedHash, strings.TrimSpace(expectedSHA256)) {
			_ = os.Remove(partPath)
			return fmt.Errorf("SHA-256 integrity check failed: expected %s, got %s", expectedSHA256, computedHash)
		}
	}

	// Atomically rename .part to final target
	if err := os.Rename(partPath, destPath); err != nil {
		return fmt.Errorf("failed to move completed file to destination: %w", err)
	}

	return nil
}

// ComputeFileSHA256 calculates the hexadecimal SHA256 hash of a file on disk.
func ComputeFileSHA256(filePath string) (string, error) {
	f, err := os.Open(filePath)
	if err != nil {
		return "", err
	}
	defer f.Close()

	hasher := sha256.New()
	if _, err := io.Copy(hasher, f); err != nil {
		return "", err
	}
	return hex.EncodeToString(hasher.Sum(nil)), nil
}
