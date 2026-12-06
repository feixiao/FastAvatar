package asr

import (
	"bytes"
	"context"
	"encoding/json"
	"io"
	"strings"
	"sync"
	"testing"
	"time"
)

type writeBufferCloser struct {
	mu  sync.Mutex
	buf bytes.Buffer
}

func (w *writeBufferCloser) Write(p []byte) (int, error) {
	w.mu.Lock()
	defer w.mu.Unlock()
	return w.buf.Write(p)
}

func (w *writeBufferCloser) Close() error { return nil }

func (w *writeBufferCloser) String() string {
	w.mu.Lock()
	defer w.mu.Unlock()
	return w.buf.String()
}

func TestNativeMacReadLoop_EmptyTextBargeInAndAudioDone(t *testing.T) {
	eng := NewNativeMacEngine("zh-CN", "hands_free")

	var gotBargeIn bool
	var gotText string
	var gotTs int64
	var gotMute float64
	var gotState string

	eng.SetBargeInCallback(func(text string, tsMs int64, muteMs float64) {
		gotBargeIn = true
		gotText = text
		gotTs = tsMs
		gotMute = muteMs
	})
	eng.SetStateCallback(func(s string) {
		gotState = s
	})

	doneCh := make(chan struct{}, 1)
	eng.mu.Lock()
	eng.audioDoneCh = doneCh
	eng.mu.Unlock()

	stream := strings.Join([]string{
		`{"event":"barge_in","text":"","ts_ms":123456,"mute_ms":1.75}`,
		`{"event":"audio_done","cancelled":true,"ts_ms":123457}`,
		`{"event":"state","state":"listening"}`,
	}, "\n") + "\n"

	eng.readLoop(strings.NewReader(stream))

	if !gotBargeIn {
		t.Fatalf("expected empty-text barge_in event to invoke onBargeIn callback")
	}
	if gotText != "" || gotTs != 123456 || gotMute != 1.75 {
		t.Fatalf("unexpected barge_in payload: text=%q ts=%d mute=%v", gotText, gotTs, gotMute)
	}
	select {
	case <-doneCh:
	default:
		t.Fatalf("expected audio_done event to signal audioDoneCh")
	}
	if gotState != "listening" {
		t.Fatalf("expected state=listening, got %q", gotState)
	}
}

func TestNativeMacPlayWavAndStopAudioCommands(t *testing.T) {
	eng := NewNativeMacEngine("zh-CN", "hands_free")
	stdinBuf := &writeBufferCloser{}

	eng.mu.Lock()
	eng.running = true
	eng.stdin = stdinBuf
	eng.mu.Unlock()

	ctx, cancel := context.WithTimeout(context.Background(), 2*time.Second)
	defer cancel()

	errCh := make(chan error, 1)
	go func() {
		errCh <- eng.PlayWav(ctx, "/tmp/test_tinyvoca.wav")
	}()

	// Wait until PlayWav sets audioDoneCh, then simulate audio_done from avatar-asr
	deadline := time.Now().Add(500 * time.Millisecond)
	for time.Now().Before(deadline) {
		eng.mu.Lock()
		ch := eng.audioDoneCh
		eng.mu.Unlock()
		if ch != nil {
			ch <- struct{}{}
			break
		}
		time.Sleep(5 * time.Millisecond)
	}

	if err := <-errCh; err != nil {
		t.Fatalf("PlayWav returned unexpected error: %v", err)
	}

	if err := eng.StopAudio(); err != nil {
		t.Fatalf("StopAudio returned unexpected error: %v", err)
	}

	lines := strings.Split(strings.TrimSpace(stdinBuf.String()), "\n")
	if len(lines) != 2 {
		t.Fatalf("expected 2 JSON commands, got %d: %q", len(lines), stdinBuf.String())
	}

	var playCmd, stopCmd map[string]interface{}
	if err := json.Unmarshal([]byte(lines[0]), &playCmd); err != nil {
		t.Fatalf("unmarshal play command: %v", err)
	}
	if playCmd["cmd"] != "play_wav" || playCmd["path"] != "/tmp/test_tinyvoca.wav" {
		t.Fatalf("unexpected play command: %+v", playCmd)
	}
	if err := json.Unmarshal([]byte(lines[1]), &stopCmd); err != nil {
		t.Fatalf("unmarshal stop command: %v", err)
	}
	if stopCmd["cmd"] != "stop_audio" {
		t.Fatalf("unexpected stop command: %+v", stopCmd)
	}
	_ = io.EOF
}
