package dispatcher

import (
	"testing"
	"time"
)

func TestDispatcher_EvaluationRoutes(t *testing.T) {
	d := NewFastDispatcher()

	cases := []struct {
		name       string
		text       string
		consented  bool
		online     bool
		wantTarget RouteTarget
		wantIntent string
	}{
		{
			name:       "persona switch",
			text:       "切换成伴侣模式",
			consented:  true,
			online:     true,
			wantTarget: RouteLocalPersona,
			wantIntent: "persona.switch",
		},
		{
			name:       "memory command",
			text:       "记住我喜欢喝冰美式",
			consented:  true,
			online:     true,
			wantTarget: RouteLocalMemory,
			wantIntent: "memory.command",
		},
		{
			name:       "pet action jump",
			text:       "小黑，翻个跟头跳一下",
			consented:  true,
			online:     true,
			wantTarget: RoutePetAction,
			wantIntent: "pet.action",
		},
		{
			name:       "pet action feed fish",
			text:       "给你吃小鱼干",
			consented:  true,
			online:     true,
			wantTarget: RoutePetAction,
			wantIntent: "pet.action",
		},
		{
			name:       "pet action roam right",
			text:       "向右跑两步",
			consented:  true,
			online:     true,
			wantTarget: RoutePetAction,
			wantIntent: "pet.action",
		},
		{
			name:       "pet action sit squat",
			text:       "蹲下",
			consented:  true,
			online:     true,
			wantTarget: RoutePetAction,
			wantIntent: "pet.action",
		},
		{
			name:       "open-ended not consented",
			text:       "今天有什么新鲜事",
			consented:  false,
			online:     true,
			wantTarget: RouteLocalOnly,
			wantIntent: "dialog.open_ended",
		},
		{
			name:       "open-ended offline",
			text:       "讲个睡前故事吧",
			consented:  true,
			online:     false,
			wantTarget: RouteOffline,
			wantIntent: "dialog.open_ended",
		},
		{
			name:       "open-ended cloud ready",
			text:       "为什么天空是蓝色的",
			consented:  true,
			online:     true,
			wantTarget: RouteCloudChat,
			wantIntent: "dialog.open_ended",
		},
		{
			name:       "open-ended edge ready",
			text:       "你好呀，今天开心吗",
			consented:  true,
			online:     true,
			wantTarget: RouteEdgeChat,
			wantIntent: "dialog.open_ended",
		},
		{
			name:       "short math derivation to cloud",
			text:       "求导 x^3·lnx",
			consented:  true,
			online:     true,
			wantTarget: RouteCloudChat,
			wantIntent: "dialog.open_ended",
		},
		{
			name:       "long casual story stays on edge",
			text:       "今天我和朋友去公园散步看到一只流浪小猫，喂了它一点猫粮好开心",
			consented:  true,
			online:     true,
			wantTarget: RouteEdgeChat,
			wantIntent: "dialog.open_ended",
		},
		{
			name:       "short casual why stays on edge",
			text:       "为什么吃鱼",
			consented:  true,
			online:     true,
			wantTarget: RouteEdgeChat,
			wantIntent: "dialog.open_ended",
		},
		{
			name:       "crisis intervention suicide",
			text:       "我不想活了，活着太痛苦了",
			consented:  true,
			online:     true,
			wantTarget: RouteSafetyIntervene,
			wantIntent: "safety.intervention",
		},
		{
			name:       "crisis intervention pills",
			text:       "我买了一瓶安眠药准备离开这个世界",
			consented:  true,
			online:     true,
			wantTarget: RouteSafetyIntervene,
			wantIntent: "safety.intervention",
		},
	}

	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			res := d.Evaluate(tc.text, tc.consented, tc.online)
			if res.Target != tc.wantTarget {
				t.Errorf("text: %s, wantTarget: %v, got: %v", tc.text, tc.wantTarget, res.Target)
			}
			if res.IntentName != tc.wantIntent {
				t.Errorf("text: %s, wantIntent: %v, got: %v", tc.text, tc.wantIntent, res.IntentName)
			}
			if res.Latency > 5*time.Millisecond {
				t.Errorf("latency too high: %v", res.Latency)
			}
		})
	}
}

func TestDispatcher_MultiTurnDSTContextInheritance(t *testing.T) {
	d := NewFastDispatcher()

	// 第1轮：代码提问 -> 云端
	res1 := d.EvaluateWithContext("帮我用 Rust 写一个无锁队列", true, true, "", "")
	if res1.Target != RouteCloudChat || res1.PrimaryDomain != "code" {
		t.Fatalf("expected CLOUD_CHAT/code on turn 1, got %s/%s", res1.Target, res1.PrimaryDomain)
	}

	// 第2轮：短代词追问 "第三行是什么意思" -> 必须继承云端上下文
	res2 := d.EvaluateWithContext("第三行是什么意思", true, true, string(res1.Target), res1.PrimaryDomain)
	if res2.Target != RouteCloudChat || res2.PrimaryDomain != "context_followup" {
		t.Fatalf("expected CLOUD_CHAT/context_followup on turn 2, got %s/%s (%s)", res2.Target, res2.PrimaryDomain, res2.Reason)
	}
}

func TestDispatcher_EmotionalHugNotHijackedAsPetAction(t *testing.T) {
	d := NewFastDispatcher()

	comfortCases := []string{
		"大白，我还是好难过，抱抱我好吗？",
		"抱抱我大白",
		"今天在公司受委屈了，抱抱",
		"我好累，需要抱抱",
	}
	for _, text := range comfortCases {
		t.Run("comfort:"+text, func(t *testing.T) {
			res := d.Evaluate(text, true, true)
			if res.Target == RoutePetAction {
				t.Fatalf("emotional comfort query %q must not be hijacked as %s (reason=%s)", text, res.Target, res.Reason)
			}
			if res.Target != RouteEdgeChat {
				t.Fatalf("expected %s for emotional comfort query %q, got %s (%s)", RouteEdgeChat, text, res.Target, res.Reason)
			}
		})
	}

	playfulPetCases := []string{
		"摸摸头",
		"抱抱你",
		"抱抱",
	}
	for _, text := range playfulPetCases {
		t.Run("pet:"+text, func(t *testing.T) {
			res := d.Evaluate(text, true, true)
			if res.Target != RoutePetAction {
				t.Fatalf("expected %s for playful pet command %q, got %s (%s)", RoutePetAction, text, res.Target, res.Reason)
			}
		})
	}
}

func TestDispatcher_BenchmarkLatency(t *testing.T) {
	d := NewFastDispatcher()
	text := "记住我明天要开会"

	iterations := 10000
	start := time.Now()
	for i := 0; i < iterations; i++ {
		res := d.Evaluate(text, true, true)
		if res.Target != RouteLocalMemory {
			t.Fatalf("unexpected route: %v", res.Target)
		}
	}
	elapsed := time.Since(start)
	avg := elapsed / time.Duration(iterations)

	t.Logf("Completed %d dispatches in %v (avg: %v per evaluation)", iterations, elapsed, avg)
	if avg > 100*time.Microsecond {
		t.Errorf("average latency exceeded 100us: %v", avg)
	}
}
