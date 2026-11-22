package tts

import (
	"context"
	"os"
	"testing"
	"time"
)

func TestResidentTinyVocaSynthesizer(t *testing.T) {
	weightsDir := "/Users/fx/wk/github/tiny-voca-zh/weights"
	if _, err := os.Stat(weightsDir); os.IsNotExist(err) {
		t.Skip("tiny-voca-zh weights not present, skipping test")
	}

	synth, err := NewResidentTinyVocaSynthesizer("", weightsDir)
	if err != nil {
		t.Fatalf("failed to create resident tiny-voca synthesizer: %v", err)
	}
	defer synth.Close()

	// Verify voice and rate configuration
	synth.SetVoice("whale")
	if synth.GetVoice() != "F3" {
		t.Errorf("expected voice F3 for whale, got %s", synth.GetVoice())
	}

	synth.SetVoice("companion")
	if synth.GetVoice() != "F2" {
		t.Errorf("expected voice F2 for companion, got %s", synth.GetVoice())
	}

	synth.SetRate(180)

	// Test Speak with timeout
	ctx, cancel := context.WithTimeout(context.Background(), 8*time.Second)
	defer cancel()

	err = synth.Speak(ctx, "你好，测试常驻语音合成。")
	if err != nil {
		t.Fatalf("speak failed: %v", err)
	}

	// Test immediate Stop
	synth.Stop()
}
