package skillhub

import (
	"archive/tar"
	"bytes"
	"compress/gzip"
	"net/http"
	"net/http/httptest"
	"os"
	"path/filepath"
	"testing"
)

func TestParseSkillFrontmatter(t *testing.T) {
	content := `---
name: code-review
version: 1.2.0
description: Autonomous code review skill
author: Google DeepMind
license: MIT
tags:
  - review
  - quality
  - linter
---
# Code Review Guide
Follow these guidelines to review code...
`
	meta, body, err := ParseSkillFrontmatter(content)
	if err != nil {
		t.Fatalf("unexpected error: %v", err)
	}

	if meta.Name != "code-review" {
		t.Errorf("expected name 'code-review', got '%s'", meta.Name)
	}
	if meta.Version != "1.2.0" {
		t.Errorf("expected version '1.2.0', got '%s'", meta.Version)
	}
	if len(meta.Tags) != 3 {
		t.Errorf("expected 3 tags, got %d", len(meta.Tags))
	}
	if meta.Tags[0] != "review" || meta.Tags[1] != "quality" || meta.Tags[2] != "linter" {
		t.Errorf("tags mismatch: %v", meta.Tags)
	}
	if body == "" {
		t.Errorf("expected non-empty body")
	}
}

func TestZipSlipSecurityGuard(t *testing.T) {
	// Craft an evil tar.gz with ../evil.sh
	var buf bytes.Buffer
	gw := gzip.NewWriter(&buf)
	tw := tar.NewWriter(gw)

	evilHeader := &tar.Header{
		Name:     "../evil.sh",
		Mode:     0755,
		Size:     14,
		Typeflag: tar.TypeReg,
	}
	if err := tw.WriteHeader(evilHeader); err != nil {
		t.Fatal(err)
	}
	if _, err := tw.Write([]byte("#!/bin/sh\necho")); err != nil {
		t.Fatal(err)
	}
	_ = tw.Close()
	_ = gw.Close()

	destDir := t.TempDir()
	err := UnpackSkill(buf.Bytes(), destDir, "")
	if err == nil {
		t.Fatalf("expected security error when unpacking malicious tar with path traversal, but got nil")
	}
}

func TestFullSkillHubLifecycle(t *testing.T) {
	// 1. Create a mock source skill directory
	srcSkillDir := t.TempDir()
	skillMD := `---
name: mock-linter
version: 1.0.0
description: A mock linter skill
author: Antigravity
tags:
  - lint
---
# Mock Linter Instructions
Use this to lint projects.
`
	if err := os.WriteFile(filepath.Join(srcSkillDir, "SKILL.md"), []byte(skillMD), 0644); err != nil {
		t.Fatal(err)
	}
	scriptsDir := filepath.Join(srcSkillDir, "scripts")
	if err := os.MkdirAll(scriptsDir, 0755); err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(filepath.Join(scriptsDir, "lint.sh"), []byte("#!/bin/sh\necho lint ok\n"), 0755); err != nil {
		t.Fatal(err)
	}

	// 2. Start Test Server
	registryDataDir := t.TempDir()
	server, err := NewServer(registryDataDir)
	if err != nil {
		t.Fatalf("failed to create server: %v", err)
	}

	mux := http.NewServeMux()
	server.RegisterRoutes(mux)
	ts := httptest.NewServer(mux)
	defer ts.Close()

	// 3. Client publish
	client := NewClient(ts.URL)
	pubMeta, err := client.Publish(srcSkillDir)
	if err != nil {
		t.Fatalf("publish failed: %v", err)
	}
	if pubMeta.Name != "mock-linter" || pubMeta.Version != "1.0.0" {
		t.Fatalf("unexpected publish meta: %+v", pubMeta)
	}

	// 4. Client List & Search
	skills, err := client.ListRemote("linter", "")
	if err != nil {
		t.Fatalf("list remote failed: %v", err)
	}
	if len(skills) != 1 || skills[0].Name != "mock-linter" {
		t.Fatalf("expected 1 skill matching 'linter', got %d", len(skills))
	}

	// Search by tag
	skillsTag, err := client.ListRemote("", "lint")
	if err != nil || len(skillsTag) != 1 {
		t.Fatalf("search by tag failed, got %d skills", len(skillsTag))
	}

	// 5. Client Install
	clientInstallDir := t.TempDir()
	installedMeta, err := client.Install("mock-linter", "1.0.0", clientInstallDir)
	if err != nil {
		t.Fatalf("install failed: %v", err)
	}
	if installedMeta.SHA256 != pubMeta.SHA256 {
		t.Errorf("sha mismatch: %s vs %s", installedMeta.SHA256, pubMeta.SHA256)
	}

	// Verify installed files exist
	installedMD := filepath.Join(clientInstallDir, "mock-linter", "SKILL.md")
	if _, err := os.Stat(installedMD); err != nil {
		t.Fatalf("installed SKILL.md missing: %v", err)
	}
	installedScript := filepath.Join(clientInstallDir, "mock-linter", "scripts", "lint.sh")
	if info, err := os.Stat(installedScript); err != nil {
		t.Fatalf("installed script missing: %v", err)
	} else if info.Mode().Perm()&0111 == 0 {
		t.Errorf("expected script to have executable permissions, got %v", info.Mode().Perm())
	}

	// 6. Test Local Listing
	localSkills, err := client.ListLocal(clientInstallDir)
	if err != nil {
		t.Fatalf("list local failed: %v", err)
	}
	if len(localSkills) != 1 || localSkills[0].Name != "mock-linter" {
		t.Fatalf("expected local skill 'mock-linter', got %v", localSkills)
	}

	// 7. Publish version 1.1.0 and test Sync
	updatedMD := `---
name: mock-linter
version: 1.1.0
description: A mock linter skill v2
author: Antigravity
tags:
  - lint
---
# Mock Linter Instructions v2
`
	if err := os.WriteFile(filepath.Join(srcSkillDir, "SKILL.md"), []byte(updatedMD), 0644); err != nil {
		t.Fatal(err)
	}
	v2Meta, err := client.Publish(srcSkillDir)
	if err != nil {
		t.Fatalf("publish v1.1.0 failed: %v", err)
	}
	if v2Meta.Version != "1.1.0" {
		t.Fatalf("expected published v1.1.0, got %s", v2Meta.Version)
	}

	// Run Sync
	updates, err := client.Sync(clientInstallDir)
	if err != nil {
		t.Fatalf("sync failed: %v", err)
	}
	if len(updates) != 1 {
		t.Fatalf("expected 1 update during sync, got %d", len(updates))
	}

	// Check that local skill is now 1.1.0
	localAfterSync, err := client.ListLocal(clientInstallDir)
	if err != nil || len(localAfterSync) == 0 {
		t.Fatalf("failed reading local skills after sync: %v", err)
	}
	if localAfterSync[0].Version != "1.1.0" {
		t.Fatalf("expected updated local version '1.1.0', got '%s'", localAfterSync[0].Version)
	}
}

func TestSkillHub_SecurityGuards(t *testing.T) {
	srv, err := NewServer(t.TempDir())
	if err != nil {
		t.Fatalf("new server: %v", err)
	}
	srv.SetPublishToken("pub_secret_123")

	mux := http.NewServeMux()
	srv.RegisterRoutes(mux)

	// 1. Unauthenticated publish must be rejected with 401
	wNoAuth := httptest.NewRecorder()
	mux.ServeHTTP(wNoAuth, httptest.NewRequest(http.MethodPost, "/api/v1/skills/publish", bytes.NewReader([]byte("dummy"))))
	if wNoAuth.Code != http.StatusUnauthorized {
		t.Fatalf("expected 401 on unauthenticated publish, got %d", wNoAuth.Code)
	}

	// 2. Path traversal skill name in SKILL.md must be rejected
	var buf bytes.Buffer
	gw := gzip.NewWriter(&buf)
	tw := tar.NewWriter(gw)
	evilSkillMD := []byte("---\nname: ../escape\nversion: 1.0.0\n---\n# evil\n")
	_ = tw.WriteHeader(&tar.Header{Name: "SKILL.md", Mode: 0644, Size: int64(len(evilSkillMD)), Typeflag: tar.TypeReg})
	_, _ = tw.Write(evilSkillMD)
	_ = tw.Close()
	_ = gw.Close()

	wTraversal := httptest.NewRecorder()
	rTraversal := httptest.NewRequest(http.MethodPost, "/api/v1/skills/publish", bytes.NewReader(buf.Bytes()))
	rTraversal.Header.Set("Authorization", "Bearer pub_secret_123")
	mux.ServeHTTP(wTraversal, rTraversal)
	if wTraversal.Code != http.StatusBadRequest {
		t.Fatalf("expected 400 on traversal skill name, got %d: %s", wTraversal.Code, wTraversal.Body.String())
	}

	// 3. Invalid version query on download must be rejected
	wBadVer := httptest.NewRecorder()
	mux.ServeHTTP(wBadVer, httptest.NewRequest(http.MethodGet, "/api/v1/skills/foo/download?version=../../etc", nil))
	if wBadVer.Code != http.StatusNotFound && wBadVer.Code != http.StatusBadRequest {
		t.Fatalf("expected 400 or 404 on invalid version, got %d", wBadVer.Code)
	}
}
