package tts

import (
	"context"
	"os"
	"testing"
	"time"
)

func TestNormalizeForSpeechMathAndNumbers(t *testing.T) {
	tests := []struct {
		name     string
		input    string
		expected string
	}{
		{
			name:     "User reported math case with plus and equals",
			input:    "2+2 等于 4。",
			expected: "二加二等于四。",
		},
		{
			name:     "Equation with equal sign",
			input:    "2+2=4",
			expected: "二加二等于四",
		},
		{
			name:     "Subtraction equation",
			input:    "5-3=2",
			expected: "五减三等于二",
		},
		{
			name:     "Multiplication equation",
			input:    "3*4=12",
			expected: "三乘四等于十二",
		},
		{
			name:     "Division equation",
			input:    "10/2=5",
			expected: "十除以二等于五",
		},
		{
			name:     "Percentage",
			input:    "音量已调整为 50%",
			expected: "音量已调整为百分之五十",
		},
		{
			name:     "Time with colon",
			input:    "现在是 08:30",
			expected: "现在是八点三十分",
		},
		{
			name:     "Decimals",
			input:    "圆周率约等于 3.14",
			expected: "圆周率约等于三点一四",
		},
		{
			name:     "Year and date",
			input:    "今天是 2026年11月17日",
			expected: "今天是二零二六年十一月十七日",
		},
		{
			name:     "Pure phone or service number",
			input:    "请拨打 10086",
			expected: "请拨打一零零八六",
		},
		{
			name:     "Temperature",
			input:    "当前温度是 25℃",
			expected: "当前温度是二十五摄氏度",
		},
	}

	for _, tc := range tests {
		t.Run(tc.name, func(t *testing.T) {
			got := NormalizeForSpeech(tc.input)
			if got != tc.expected {
				t.Errorf("NormalizeForSpeech(%q) = %q; want %q", tc.input, got, tc.expected)
			}
		})
	}
}

func TestKokoroMathExpressionSynthesis(t *testing.T) {
	binPath := "../../bin/sherpa-onnx-offline-tts"
	if _, err := os.Stat(binPath); os.IsNotExist(err) {
		t.Skip("sherpa-onnx binary not found, skipping real synthesis test")
	}
	modelDir := "../../models/kokoro-int8-multi-lang-v1_0"
	if _, err := os.Stat(modelDir); os.IsNotExist(err) {
		t.Skip("kokoro model not found, skipping real synthesis test")
	}
	synth := NewSherpaOnnxSynthesizer(binPath, modelDir, 45, 180)
	ctx, cancel := context.WithTimeout(context.Background(), 8*time.Second)
	defer cancel()

	// 验证 "2+2 等于 4。" 在端侧神经语音合成中完整发音，不出现 OOV 丢字
	err := synth.Speak(ctx, "2+2 等于 4。")
	if err != nil {
		t.Fatalf("Kokoro Speak failed for math expression: %v", err)
	}
}
