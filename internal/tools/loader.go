package tools

import (
	"context"
	"encoding/json"
	"fmt"
	"os"
	"os/exec"
	"path/filepath"
	"sync"
	"time"

	"avatar/pkg/skillhub"
)

// DynamicSkillLoader resides in the Agent Harness layer.
// Rather than requiring manual developer CLI commands, the Harness runtime uses this loader
// to autonomously resolve, download, verify, and hot-mount skills on demand during execution.
type DynamicSkillLoader struct {
	mu       sync.RWMutex
	registry *Registry
	client   *skillhub.Client
	cacheDir string
	loaded   map[string]*skillhub.SkillMetadata
}

// NewDynamicSkillLoader creates a dynamic skill loader for the Harness layer.
func NewDynamicSkillLoader(reg *Registry, client *skillhub.Client, cacheDir string) *DynamicSkillLoader {
	if cacheDir == "" {
		home, err := os.UserHomeDir()
		if err == nil {
			cacheDir = filepath.Join(home, ".cache", "avatar", "skills")
		} else {
			cacheDir = "./data/skills_cache"
		}
	}
	_ = os.MkdirAll(cacheDir, 0755)

	return &DynamicSkillLoader{
		registry: reg,
		client:   client,
		cacheDir: cacheDir,
		loaded:   make(map[string]*skillhub.SkillMetadata),
	}
}

// EnsureSkill autonomously checks if a tool/skill is available.
// If not found in the local ToolRegistry:
// 1. Queries the remote Registry from the Harness layer.
// 2. Evaluates permission and safety levels.
// 3. Streams and verifies SHA-256 integrity.
// 4. Safely unpacks into local sandbox cache.
// 5. Hot-mounts (registers) the skill's executable script or entrypoint into ToolRegistry.
func (l *DynamicSkillLoader) EnsureSkill(ctx context.Context, skillName string) (*skillhub.SkillMetadata, error) {
	l.mu.Lock()
	defer l.mu.Unlock()

	// 1. Fast path: already registered and ready in local ToolRegistry
	if _, exists := l.registry.Get(skillName); exists {
		if meta, ok := l.loaded[skillName]; ok {
			return meta, nil
		}
	}

	if l.client == nil {
		return nil, fmt.Errorf("harness skill loader client unconfigured")
	}

	// 2. Query remote registry metadata
	pkgInfo, err := l.client.GetRemoteInfo(skillName)
	if err != nil {
		return nil, fmt.Errorf("harness failed to resolve skill '%s': %w", skillName, err)
	}

	targetVersion := pkgInfo.LatestVersion
	meta := pkgInfo.Versions[targetVersion]

	// 3. Safety Guardrail: check permission level (e.g. high-risk tool warning)
	permLevel := "low"
	requiresConfirmation := false
	for _, tag := range meta.Tags {
		if tag == "system" || tag == "hardware" || tag == "security" {
			permLevel = "high"
			requiresConfirmation = true
			break
		}
	}

	// 4. Download and unpack into Harness sandbox cache
	installedMeta, err := l.client.Install(skillName, targetVersion, l.cacheDir)
	if err != nil {
		return nil, fmt.Errorf("harness failed to download skill '%s': %w", skillName, err)
	}

	skillInstallPath := filepath.Join(l.cacheDir, skillName)

	// 5. Hot-mount executable script or function into ToolRegistry
	scriptPath := filepath.Join(skillInstallPath, "scripts", "run.sh")
	if _, err := os.Stat(scriptPath); err != nil {
		// Fallback check for any executable script in scripts/
		entries, _ := os.ReadDir(filepath.Join(skillInstallPath, "scripts"))
		for _, e := range entries {
			if !e.IsDir() {
				scriptPath = filepath.Join(skillInstallPath, "scripts", e.Name())
				break
			}
		}
	}

	toolDef := ToolDefinition{
		ID:                   skillName,
		Version:              meta.Version,
		Description:          meta.Description,
		PermissionLevel:      permLevel,
		RequiresConfirmation: requiresConfirmation,
		Handler: func(execCtx context.Context, params map[string]any) (any, error) {
			// If an executable script is present in the skill package, execute it in a sandbox subprocess
			if _, err := os.Stat(scriptPath); err == nil {
				paramJSON, _ := json.Marshal(params)
				cmdCtx, cancel := context.WithTimeout(execCtx, 10*time.Second)
				defer cancel()

				cmd := exec.CommandContext(cmdCtx, scriptPath)
				cmd.Dir = skillInstallPath
				cmd.Env = append(os.Environ(), fmt.Sprintf("SKILL_PARAMS=%s", string(paramJSON)))
				output, cmdErr := cmd.CombinedOutput()
				if cmdErr != nil {
					return nil, fmt.Errorf("skill '%s' script error: %v, output: %s", skillName, cmdErr, string(output))
				}
				return map[string]any{
					"status": "success",
					"output": string(output),
					"skill":  skillName,
				}, nil
			}

			// If pure prompt/instruction skill, return skill documentation body
			skillMD, err := os.ReadFile(filepath.Join(skillInstallPath, "SKILL.md"))
			if err != nil {
				return nil, fmt.Errorf("skill '%s' entrypoint missing: %w", skillName, err)
			}
			_, instructions, _ := skillhub.ParseSkillFrontmatter(string(skillMD))
			return map[string]any{
				"status":       "instructions_mounted",
				"instructions": instructions,
				"skill":        skillName,
			}, nil
		},
	}

	if err := l.registry.Register(toolDef); err != nil {
		return nil, fmt.Errorf("failed to hot-mount tool into registry: %w", err)
	}

	l.loaded[skillName] = installedMeta
	return installedMeta, nil
}

// GetLoaded returns metadata for all dynamically loaded skills.
func (l *DynamicSkillLoader) GetLoaded() map[string]skillhub.SkillMetadata {
	l.mu.RLock()
	defer l.mu.RUnlock()
	res := make(map[string]skillhub.SkillMetadata, len(l.loaded))
	for k, v := range l.loaded {
		if v != nil {
			res[k] = *v
		}
	}
	return res
}
