package sidecar

import (
	"context"
	"fmt"
	"net/http"
	"os"
	"os/exec"
	"path/filepath"
	"strings"
	"sync"
	"syscall"
	"time"
)

type LlamaManager struct {
	serverBin     string
	modelPath     string
	port          int
	cmd           *exec.Cmd
	mu            sync.Mutex
	stopRequested bool
	restartCount  int
	maxRestarts   int
	watchdogStop  chan struct{}
}

func NewLlamaManager(serverBin, modelPath string, port int) *LlamaManager {
	if port <= 0 {
		port = 50088
	}
	return &LlamaManager{
		serverBin:   serverBin,
		modelPath:   modelPath,
		port:        port,
		maxRestarts: 3,
	}
}

// IsPortActive 检查目标端口是否已有服务在监听响应
func (m *LlamaManager) IsPortActive(ctx context.Context) bool {
	client := &http.Client{Timeout: 800 * time.Millisecond}
	req, err := http.NewRequestWithContext(ctx, "GET", fmt.Sprintf("http://127.0.0.1:%d/health", m.port), nil)
	if err != nil {
		return false
	}
	resp, err := client.Do(req)
	if err != nil {
		return false
	}
	defer resp.Body.Close()
	return resp.StatusCode == http.StatusOK
}

// Start 启动后台伴生 llama-server，配置独立进程组并启动崩溃自恢复看门狗
func (m *LlamaManager) Start(ctx context.Context) error {
	m.mu.Lock()
	defer m.mu.Unlock()

	if m.cmd != nil && m.cmd.Process != nil {
		return nil
	}

	m.stopRequested = false

	// 端口如果已经有活跃服务，直接复用
	if m.IsPortActive(ctx) {
		return nil
	}

	// 检查 binary 和 model 文件是否存在
	binPath, err := filepath.Abs(m.serverBin)
	if err != nil {
		return fmt.Errorf("resolve llama-server path: %w", err)
	}
	if _, err := os.Stat(binPath); os.IsNotExist(err) {
		return fmt.Errorf("llama-server binary not found at %s", binPath)
	}

	modelPath, err := filepath.Abs(m.modelPath)
	if err != nil {
		return fmt.Errorf("resolve model path: %w", err)
	}
	if _, err := os.Stat(modelPath); os.IsNotExist(err) {
		return fmt.Errorf("model file not found at %s", modelPath)
	}

	return m.spawnProcessLocked(ctx, binPath, modelPath)
}

func (m *LlamaManager) spawnProcessLocked(ctx context.Context, binPath, modelPath string) error {
	cmd := exec.Command(binPath,
		"-m", modelPath,
		"--port", fmt.Sprintf("%d", m.port),
		"-ngl", "99",
		"-c", "2048",
	)

	// 配置独立的进程组 ID，确保清理时整组进程彻底销毁，杜绝僵尸进程
	cmd.SysProcAttr = &syscall.SysProcAttr{
		Setpgid: true,
	}

	cmd.Stdout = os.Stdout
	cmd.Stderr = os.Stderr

	if err := cmd.Start(); err != nil {
		return fmt.Errorf("start llama-server: %w", err)
	}
	m.cmd = cmd
	m.watchdogStop = make(chan struct{})

	// 启动后台看门狗监控进程异常崩溃
	go m.watchdogLoop(cmd, binPath, modelPath, m.watchdogStop)

	// 等待端口就绪，最多等待 10 秒
	deadline := time.Now().Add(10 * time.Second)
	for time.Now().Before(deadline) {
		if m.IsPortActive(ctx) {
			return nil
		}
		time.Sleep(300 * time.Millisecond)
	}

	return nil
}

func (m *LlamaManager) watchdogLoop(cmd *exec.Cmd, binPath, modelPath string, stopChan chan struct{}) {
	err := cmd.Wait()

	select {
	case <-stopChan:
		return // 正常主动退出，无需自拉起
	default:
	}

	m.mu.Lock()
	if m.stopRequested {
		m.mu.Unlock()
		return
	}

	m.cmd = nil
	if m.restartCount < m.maxRestarts {
		m.restartCount++
		count := m.restartCount
		m.mu.Unlock()

		fmt.Printf("[LlamaManager 看门狗] 检测到 llama-server 异常退出 (%v)，正在执行第 %d 次自动重启...\n", err, count)
		time.Sleep(time.Duration(count) * 500 * time.Millisecond)

		m.mu.Lock()
		if !m.stopRequested {
			ctx, cancel := context.WithTimeout(context.Background(), 10*time.Second)
			defer cancel()
			_ = m.spawnProcessLocked(ctx, binPath, modelPath)
		}
		m.mu.Unlock()
	} else {
		m.mu.Unlock()
		fmt.Printf("[LlamaManager 看门狗] 伴生服务已连续崩溃 %d 次，超过自愈上限，已暂停重试保护系统算力。\n", m.maxRestarts)
	}
}

// Stop 停止后台伴生服务，向进程组发送 SIGTERM 并超时 SIGKILL
func (m *LlamaManager) Stop() {
	m.mu.Lock()
	defer m.mu.Unlock()

	m.stopRequested = true
	if m.watchdogStop != nil {
		close(m.watchdogStop)
		m.watchdogStop = nil
	}

	if m.cmd != nil && m.cmd.Process != nil {
		pid := m.cmd.Process.Pid
		// 向进程组发送优雅终止信号 SIGTERM
		_ = syscall.Kill(-pid, syscall.SIGTERM)

		done := make(chan error, 1)
		go func() {
			done <- m.cmd.Wait()
		}()

		select {
		case <-done:
		case <-time.After(1 * time.Second):
			// 超时未退出，强制 KILL 进程组
			_ = syscall.Kill(-pid, syscall.SIGKILL)
			<-done
		}
		m.cmd = nil
	}
}

// FindLocalGGUFModels 自动嗅探指定目录树及常见位置下的可用 GGUF 模型文件
func FindLocalGGUFModels(searchDirs ...string) []string {
	var candidates []string

	defaultLocations := []string{
		"models",
		"bin",
	}
	if home, err := os.UserHomeDir(); err == nil {
		defaultLocations = append(defaultLocations,
			filepath.Join(home, ".avatar", "models"),
			filepath.Join(home, ".cache", "lm-studio", "models"),
			filepath.Join(home, ".ollama", "models"),
		)
	}

	allDirs := append(searchDirs, defaultLocations...)
	seen := make(map[string]bool)

	for _, dir := range allDirs {
		if _, err := os.Stat(dir); err != nil {
			continue
		}
		_ = filepath.Walk(dir, func(path string, info os.FileInfo, err error) error {
			if err != nil || info == nil {
				return nil
			}
			if !info.IsDir() && strings.HasSuffix(strings.ToLower(info.Name()), ".gguf") {
				absP, _ := filepath.Abs(path)
				if !seen[absP] {
					seen[absP] = true
					candidates = append(candidates, absP)
				}
			}
			return nil
		})
	}
	return candidates
}
