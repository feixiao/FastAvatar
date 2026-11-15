package skillhub

import (
	"bufio"
	"fmt"
	"strings"
	"time"
)

// SkillMetadata defines the canonical manifest and provenance of a Skill.
type SkillMetadata struct {
	Name        string    `json:"name"`
	Version     string    `json:"version"`
	Description string    `json:"description"`
	Author      string    `json:"author,omitempty"`
	License     string    `json:"license,omitempty"`
	Tags        []string  `json:"tags,omitempty"`
	Entrypoint  string    `json:"entrypoint,omitempty"` // Default: "SKILL.md"
	SHA256      string    `json:"sha256"`
	Size        int64     `json:"size"`
	CreatedAt   time.Time `json:"created_at"`
}

// SkillPackage stores the version registry for a single named skill.
type SkillPackage struct {
	Name          string                   `json:"name"`
	LatestVersion string                   `json:"latest_version"`
	Versions      map[string]SkillMetadata `json:"versions"`
	UpdatedAt     time.Time                `json:"updated_at"`
}

// ParseSkillFrontmatter extracts YAML-style frontmatter from SKILL.md.
// It parses the block between leading `---` and trailing `---`.
func ParseSkillFrontmatter(content string) (*SkillMetadata, string, error) {
	scanner := bufio.NewScanner(strings.NewReader(content))
	var lines []string
	for scanner.Scan() {
		lines = append(lines, scanner.Text())
	}

	if len(lines) == 0 {
		return nil, "", fmt.Errorf("empty SKILL.md")
	}

	// Must begin with "---"
	firstLine := strings.TrimSpace(lines[0])
	if firstLine != "---" {
		return nil, "", fmt.Errorf("SKILL.md missing frontmatter header '---'")
	}

	endIdx := -1
	for i := 1; i < len(lines); i++ {
		if strings.TrimSpace(lines[i]) == "---" {
			endIdx = i
			break
		}
	}

	if endIdx == -1 {
		return nil, "", fmt.Errorf("SKILL.md frontmatter unclosed, missing ending '---'")
	}

	meta := &SkillMetadata{
		Entrypoint: "SKILL.md",
		CreatedAt:  time.Now().UTC(),
		Tags:       make([]string, 0),
	}

	inTagsList := false
	for i := 1; i < endIdx; i++ {
		rawLine := lines[i]
		trimmed := strings.TrimSpace(rawLine)
		if trimmed == "" || strings.HasPrefix(trimmed, "#") {
			continue
		}

		// Handle multiline tag items like:
		// tags:
		//   - test
		//   - code
		if inTagsList {
			if strings.HasPrefix(trimmed, "- ") {
				tagVal := strings.TrimSpace(strings.TrimPrefix(trimmed, "- "))
				tagVal = strings.Trim(tagVal, "\"'")
				if tagVal != "" {
					meta.Tags = append(meta.Tags, tagVal)
				}
				continue
			} else if strings.Contains(trimmed, ":") {
				inTagsList = false
			}
		}

		parts := strings.SplitN(trimmed, ":", 2)
		if len(parts) != 2 {
			continue
		}
		key := strings.ToLower(strings.TrimSpace(parts[0]))
		val := strings.TrimSpace(parts[1])
		val = strings.Trim(val, "\"'")

		switch key {
		case "name":
			meta.Name = val
		case "version":
			meta.Version = val
		case "description":
			meta.Description = val
		case "author":
			meta.Author = val
		case "license":
			meta.License = val
		case "tags":
			if val == "" {
				inTagsList = true
			} else {
				// Inline format: [tag1, tag2] or tag1, tag2
				val = strings.TrimPrefix(val, "[")
				val = strings.TrimSuffix(val, "]")
				tagItems := strings.Split(val, ",")
				for _, t := range tagItems {
					t = strings.TrimSpace(strings.Trim(t, "\"'"))
					if t != "" {
						meta.Tags = append(meta.Tags, t)
					}
				}
			}
		}
	}

	if meta.Name == "" {
		return nil, "", fmt.Errorf("frontmatter missing required field 'name'")
	}
	if meta.Version == "" {
		meta.Version = "1.0.0"
	}

	// Remaining markdown instructions
	bodyLines := lines[endIdx+1:]
	body := strings.Join(bodyLines, "\n")

	return meta, strings.TrimSpace(body), nil
}
