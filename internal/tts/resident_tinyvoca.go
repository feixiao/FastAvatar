package tts

import (
	"bufio"
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"os"
	"os/exec"
	"path/filepath"
	"strings"
	"sync"
	"sync/atomic"
	"time"
)

var (
	ErrSynthesizerClosed = errors.New("resident synthesizer is closed")
	ErrSynthesisTimeout  = errors.New("resident synthesis timed out")
)

type workerEvent struct {
	Event       string  `json:"event"`
	ID          string  `json:"id"`
	Error       string  `json:"error,omitempty"`
	SynthMS     float64 `json:"synth_ms,omitempty"`
	DurationS   float64 `json:"duration_s,omitempty"`
	Interrupted bool    `json:"interrupted,omitempty"`
}

// ResidentTinyVocaSynthesizer maintains a persistent tiny-voca-zh worker daemon,
// avoiding per-sentence process fork overhead and enabling sub-30ms TTS synthesis.
type ResidentTinyVocaSynthesizer struct {
	pythonBin   string
	scriptPath  string
	weightsDir  string
	voice       string
	speed       float64
	cmd         *exec.Cmd
	stdin       io.WriteCloser
	stdout      *bufio.Reader
	mu          sync.Mutex
	isClosed    bool
	reqCounter  uint64
	activeReqID string
	activeChan  chan workerEvent
}

// NewResidentTinyVocaSynthesizer creates and starts a resident tiny-voca-zh synthesis engine.
func NewResidentTinyVocaSynthesizer(pythonBin, weightsDir string) (*ResidentTinyVocaSynthesizer, error) {
	if pythonBin == "" {
		// Prefer tiny-voca-zh venv python if available
		venvPython := "/Users/fx/wk/github/tiny-voca-zh/.venv/bin/python"
		if _, err := os.Stat(venvPython); err == nil {
			pythonBin = venvPython
		} else {
			pythonBin = "python3"
		}
	}
	if weightsDir == "" {
		weightsDir = "/Users/fx/wk/github/tiny-voca-zh/weights"
	}

	// Find worker script in multiple common locations
	scriptCandidates := []string{
		"tiny_voca_worker.py",
		"internal/tts/tiny_voca_worker.py",
		"../../internal/tts/tiny_voca_worker.py",
		filepath.Join(".", "internal", "tts", "tiny_voca_worker.py"),
	}
	var scriptPath string
	for _, p := range scriptCandidates {
		absP, _ := filepath.Abs(p)
		if _, err := os.Stat(absP); err == nil {
			scriptPath = absP
			break
		}
	}
	if scriptPath == "" {
		scriptPath = "internal/tts/tiny_voca_worker.py"
	}

	s := &ResidentTinyVocaSynthesizer{
		pythonBin:  pythonBin,
		scriptPath: scriptPath,
		weightsDir: weightsDir,
		voice:      "F1",
		speed:      1.0,
	}

	if err := s.startDaemon(); err != nil {
		return nil, fmt.Errorf("failed to start tiny-voca resident daemon: %w", err)
	}

	return s, nil
}

func (s *ResidentTinyVocaSynthesizer) startDaemon() error {
	cmd := exec.Command(s.pythonBin, s.scriptPath, s.weightsDir)
	stdin, err := cmd.StdinPipe()
	if err != nil {
		return err
	}
	stdoutPipe, err := cmd.StdoutPipe()
	if err != nil {
		stdin.Close()
		return err
	}
	cmd.Stderr = os.Stderr

	if err := cmd.Start(); err != nil {
		stdin.Close()
		stdoutPipe.Close()
		return err
	}

	s.cmd = cmd
	s.stdin = stdin
	s.stdout = bufio.NewReader(stdoutPipe)

	// Wait for {"event": "ready"}
	readyChan := make(chan error, 1)
	go func() {
		line, err := s.stdout.ReadString('\n')
		if err != nil {
			readyChan <- fmt.Errorf("read ready event failed: %w", err)
			return
		}
		var ev workerEvent
		if err := json.Unmarshal([]byte(strings.TrimSpace(line)), &ev); err != nil {
			readyChan <- fmt.Errorf("invalid ready json: %w", err)
			return
		}
		if ev.Event != "ready" {
			readyChan <- fmt.Errorf("unexpected event: %s", ev.Event)
			return
		}
		readyChan <- nil
	}()

	select {
	case err := <-readyChan:
		if err != nil {
			_ = s.stopDaemon()
			return err
		}
	case <-time.After(10 * time.Second):
		_ = s.stopDaemon()
		return errors.New("timed out waiting for tiny-voca daemon ready event")
	}

	// Start background reader loop
	go s.readerLoop()

	return nil
}

func (s *ResidentTinyVocaSynthesizer) readerLoop() {
	for {
		line, err := s.stdout.ReadString('\n')
		if err != nil {
			s.mu.Lock()
			ch := s.activeChan
			s.activeChan = nil
			s.mu.Unlock()
			if ch != nil {
				ch <- workerEvent{Event: "error", Error: "worker exited unexpectedly"}
				close(ch)
			}
			return
		}

		line = strings.TrimSpace(line)
		if line == "" {
			continue
		}

		var ev workerEvent
		if err := json.Unmarshal([]byte(line), &ev); err != nil {
			continue
		}

		s.mu.Lock()
		if s.activeChan != nil && (ev.ID == "" || ev.ID == s.activeReqID) {
			s.activeChan <- ev
			if ev.Event == "done" || ev.Event == "error" || ev.Event == "stopped" {
				close(s.activeChan)
				s.activeChan = nil
				s.activeReqID = ""
			}
		}
		s.mu.Unlock()
	}
}

func (s *ResidentTinyVocaSynthesizer) stopDaemon() error {
	if s.stdin != nil {
		_ = json.NewEncoder(s.stdin).Encode(map[string]interface{}{"cmd": "quit"})
		_ = s.stdin.Close()
	}
	if s.cmd != nil && s.cmd.Process != nil {
		_ = s.cmd.Process.Kill()
		_ = s.cmd.Wait()
	}
	return nil
}

// Speak synthesizes text using the resident daemon and plays audio.
func (s *ResidentTinyVocaSynthesizer) Speak(ctx context.Context, text string) error {
	text = strings.TrimSpace(text)
	if text == "" {
		return nil
	}
	text = NormalizeForSpeech(text)
	if text == "" {
		return nil
	}

	s.mu.Lock()
	if s.isClosed {
		s.mu.Unlock()
		return ErrSynthesizerClosed
	}

	// Auto-restart if dead
	if s.cmd == nil || s.cmd.ProcessState != nil && s.cmd.ProcessState.Exited() {
		if err := s.startDaemon(); err != nil {
			s.mu.Unlock()
			return fmt.Errorf("failed to restart worker: %w", err)
		}
	}

	reqID := fmt.Sprintf("req_%d", atomic.AddUint64(&s.reqCounter, 1))
	respChan := make(chan workerEvent, 2)
	s.activeReqID = reqID
	s.activeChan = respChan
	curVoice := s.voice
	curSpeed := s.speed

	payload := map[string]interface{}{
		"cmd":   "speak",
		"id":    reqID,
		"text":  text,
		"voice": curVoice,
		"speed": curSpeed,
	}

	reqBytes, _ := json.Marshal(payload)
	_, err := s.stdin.Write(append(reqBytes, '\n'))
	s.mu.Unlock()

	if err != nil {
		return fmt.Errorf("write to tts worker: %w", err)
	}

	select {
	case <-ctx.Done():
		s.Stop()
		return ctx.Err()
	case ev, ok := <-respChan:
		if !ok {
			return nil
		}
		if ev.Event == "error" {
			return errors.New(ev.Error)
		}
		return nil
	}
}

// Stop interrupts currently playing audio immediately without killing the daemon.
func (s *ResidentTinyVocaSynthesizer) Stop() {
	s.mu.Lock()
	defer s.mu.Unlock()

	if s.stdin != nil && s.activeReqID != "" {
		stopPayload, _ := json.Marshal(map[string]interface{}{
			"cmd": "stop",
			"id":  s.activeReqID,
		})
		_, _ = s.stdin.Write(append(stopPayload, '\n'))
	}
}

// SetVoice sets speaker by persona or voice name.
func (s *ResidentTinyVocaSynthesizer) SetVoice(voice string) {
	s.mu.Lock()
	defer s.mu.Unlock()
	v := strings.TrimSpace(voice)
	switch strings.ToLower(v) {
	case "whale", "f3", "shaonv":
		s.voice = "F3"
	case "companion", "f2", "yujie":
		s.voice = "F2"
	case "girlfriend", "f1", "sweet", "ting-ting", "tingting":
		s.voice = "F1"
	case "jarvis", "m1", "male":
		s.voice = "M1"
	case "roaster":
		s.voice = "ROASTER"
	default:
		s.voice = v
	}
}

// SetRate adjusts speed from speech rate.
func (s *ResidentTinyVocaSynthesizer) SetRate(rate int) {
	s.mu.Lock()
	defer s.mu.Unlock()
	s.speed = mapRateToSpeed(rate)
}

func (s *ResidentTinyVocaSynthesizer) GetVoice() string {
	s.mu.Lock()
	defer s.mu.Unlock()
	return s.voice
}

func (s *ResidentTinyVocaSynthesizer) GetRate() int {
	s.mu.Lock()
	defer s.mu.Unlock()
	return int(175 + (s.speed-1.0)/0.003)
}

// Close gracefully terminates the worker.
func (s *ResidentTinyVocaSynthesizer) Close() error {
	s.mu.Lock()
	defer s.mu.Unlock()
	s.isClosed = true
	return s.stopDaemon()
}
