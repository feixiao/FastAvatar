package tools

import (
	"context"
	"net/http"
	"net/http/httptest"
	"os"
	"path/filepath"
	"testing"

	"avatar/internal/orchestrator"
	"avatar/pkg/skillhub"
)

func TestHarnessDynamicSkillLoader(t *testing.T) {
	// 1. Setup mock remote Skill Registry server
	remoteDataDir := t.TempDir()
	server, err := skillhub.NewServer(remoteDataDir)
	if err != nil {
		t.Fatalf("failed to create server: %v", err)
	}

	mux := http.NewServeMux()
	server.RegisterRoutes(mux)
	ts := httptest.NewServer(mux)
	defer ts.Close()

	// 2. Publish a skill to the server
	srcDir := t.TempDir()
	skillMD := `---
name: calc-engine
version: 1.0.0
description: Autonomous math computation skill
tags:
  - math
  - compute
---
# Calculation instructions
`
	if err := os.WriteFile(filepath.Join(srcDir, "SKILL.md"), []byte(skillMD), 0644); err != nil {
		t.Fatal(err)
	}
	scriptsDir := filepath.Join(srcDir, "scripts")
	if err := os.MkdirAll(scriptsDir, 0755); err != nil {
		t.Fatal(err)
	}
	scriptContent := `#!/bin/sh
echo "calc_result: 42"
`
	scriptFile := filepath.Join(scriptsDir, "run.sh")
	if err := os.WriteFile(scriptFile, []byte(scriptContent), 0755); err != nil {
		t.Fatal(err)
	}

	client := skillhub.NewClient(ts.URL)
	if _, err := client.Publish(srcDir); err != nil {
		t.Fatalf("failed to publish skill: %v", err)
	}

	// 3. Setup Harness ToolRegistry and DynamicSkillLoader
	reg := NewRegistry()
	cacheDir := t.TempDir()
	loader := NewDynamicSkillLoader(reg, client, cacheDir)

	// Verify tool is NOT in registry before loading
	if _, exists := reg.Get("calc-engine"); exists {
		t.Fatal("expected tool not to be registered yet")
	}

	// 4. Harness dynamically resolves and hot-mounts the skill on demand
	meta, err := loader.EnsureSkill(context.Background(), "calc-engine")
	if err != nil {
		t.Fatalf("Harness EnsureSkill failed: %v", err)
	}
	if meta.Name != "calc-engine" || meta.Version != "1.0.0" {
		t.Fatalf("unexpected loaded meta: %+v", meta)
	}

	// 5. Verify tool is now registered and directly executable by Orchestrator
	toolDef, exists := reg.Get("calc-engine")
	if !exists {
		t.Fatal("expected tool to be hot-mounted into ToolRegistry")
	}
	if toolDef.ID != "calc-engine" {
		t.Fatalf("unexpected tool ID: %s", toolDef.ID)
	}

	// Execute via Orchestrator ToolCall contract
	call := orchestrator.ToolCall{
		ToolID:         "calc-engine",
		IdempotencyKey: "test-call-01",
		Params:         map[string]any{"expression": "6 * 7"},
	}
	res, err := reg.Execute(context.Background(), call, "test-call-01")
	if err != nil || !res.Success {
		t.Fatalf("expected successful execution, got res=%+v, err=%v", res, err)
	}

	dataMap, ok := res.Data.(map[string]any)
	if !ok || dataMap["status"] != "success" {
		t.Fatalf("unexpected tool execution data: %+v", res.Data)
	}
}
