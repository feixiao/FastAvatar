package skillhub

import (
	"bytes"
	"encoding/json"
	"fmt"
	"io"
	"mime/multipart"
	"net/http"
	"net/url"
	"os"
	"path/filepath"
	"strings"
	"time"
)

// Client interacts with a remote Skill Registry server and manages local installations.
type Client struct {
	RegistryURL string
	HTTPClient  *http.Client
}

// NewClient creates a new Skill Registry client.
func NewClient(registryURL string) *Client {
	if registryURL == "" {
		registryURL = "http://localhost:8090"
	}
	registryURL = strings.TrimRight(registryURL, "/")

	return &Client{
		RegistryURL: registryURL,
		HTTPClient: &http.Client{
			Timeout: 30 * time.Second,
		},
	}
}

// ListRemote queries the registry for available skills matching query or tag.
func (c *Client) ListRemote(query, tag string) ([]SkillMetadata, error) {
	u, err := url.Parse(c.RegistryURL + "/api/v1/skills")
	if err != nil {
		return nil, err
	}

	q := u.Query()
	if query != "" {
		q.Set("q", query)
	}
	if tag != "" {
		q.Set("tag", tag)
	}
	u.RawQuery = q.Encode()

	resp, err := c.HTTPClient.Get(u.String())
	if err != nil {
		return nil, fmt.Errorf("registry connection failed: %w", err)
	}
	defer resp.Body.Close()

	if resp.StatusCode != http.StatusOK {
		body, _ := io.ReadAll(resp.Body)
		return nil, fmt.Errorf("registry returned %d: %s", resp.StatusCode, string(body))
	}

	var results []SkillMetadata
	if err := json.NewDecoder(resp.Body).Decode(&results); err != nil {
		return nil, fmt.Errorf("failed to decode response: %w", err)
	}

	return results, nil
}

// GetRemoteInfo gets detailed metadata for a specific skill.
func (c *Client) GetRemoteInfo(name string) (*SkillPackage, error) {
	reqURL := fmt.Sprintf("%s/api/v1/skills/%s", c.RegistryURL, url.PathEscape(name))
	resp, err := c.HTTPClient.Get(reqURL)
	if err != nil {
		return nil, fmt.Errorf("registry connection failed: %w", err)
	}
	defer resp.Body.Close()

	if resp.StatusCode == http.StatusNotFound {
		return nil, fmt.Errorf("skill '%s' not found on registry", name)
	}
	if resp.StatusCode != http.StatusOK {
		body, _ := io.ReadAll(resp.Body)
		return nil, fmt.Errorf("registry returned %d: %s", resp.StatusCode, string(body))
	}

	var pkg SkillPackage
	if err := json.NewDecoder(resp.Body).Decode(&pkg); err != nil {
		return nil, fmt.Errorf("failed to decode package info: %w", err)
	}

	return &pkg, nil
}

// Install downloads a skill package from registry, validates SHA256, and extracts it to targetBaseDir/<name>.
func (c *Client) Install(name, version, targetBaseDir string) (*SkillMetadata, error) {
	pkgInfo, err := c.GetRemoteInfo(name)
	if err != nil {
		return nil, err
	}

	if version == "" || version == "latest" {
		version = pkgInfo.LatestVersion
	}

	meta, ok := pkgInfo.Versions[version]
	if !ok {
		return nil, fmt.Errorf("version '%s' of skill '%s' does not exist in registry", version, name)
	}

	// Download tar.gz
	downloadURL := fmt.Sprintf("%s/api/v1/skills/%s/download?version=%s", c.RegistryURL, url.PathEscape(name), url.QueryEscape(version))
	resp, err := c.HTTPClient.Get(downloadURL)
	if err != nil {
		return nil, fmt.Errorf("download failed: %w", err)
	}
	defer resp.Body.Close()

	if resp.StatusCode != http.StatusOK {
		body, _ := io.ReadAll(resp.Body)
		return nil, fmt.Errorf("download failed with status %d: %s", resp.StatusCode, string(body))
	}

	archiveBytes, err := io.ReadAll(resp.Body)
	if err != nil {
		return nil, fmt.Errorf("failed reading downloaded stream: %w", err)
	}

	destDir := filepath.Join(targetBaseDir, name)

	// Clean existing skill directory if present
	if _, err := os.Stat(destDir); err == nil {
		_ = os.RemoveAll(destDir)
	}

	// Unpack with strict security and SHA-256 verification
	if err := UnpackSkill(archiveBytes, destDir, meta.SHA256); err != nil {
		return nil, fmt.Errorf("install failed: %w", err)
	}

	return &meta, nil
}

// Publish packages a local skill directory and uploads it to the remote registry.
func (c *Client) Publish(skillDir string) (*SkillMetadata, error) {
	archiveBytes, meta, err := PackageSkill(skillDir)
	if err != nil {
		return nil, fmt.Errorf("package preparation failed: %w", err)
	}

	var body bytes.Buffer
	writer := multipart.NewWriter(&body)

	part, err := writer.CreateFormFile("package", fmt.Sprintf("%s-%s.tar.gz", meta.Name, meta.Version))
	if err != nil {
		return nil, err
	}
	if _, err := part.Write(archiveBytes); err != nil {
		return nil, err
	}
	if err := writer.Close(); err != nil {
		return nil, err
	}

	publishURL := fmt.Sprintf("%s/api/v1/skills/publish", c.RegistryURL)
	req, err := http.NewRequest(http.MethodPost, publishURL, &body)
	if err != nil {
		return nil, err
	}
	req.Header.Set("Content-Type", writer.FormDataContentType())

	resp, err := c.HTTPClient.Do(req)
	if err != nil {
		return nil, fmt.Errorf("publish request failed: %w", err)
	}
	defer resp.Body.Close()

	if resp.StatusCode != http.StatusCreated && resp.StatusCode != http.StatusOK {
		respBody, _ := io.ReadAll(resp.Body)
		return nil, fmt.Errorf("publish failed (%d): %s", resp.StatusCode, string(respBody))
	}

	var result struct {
		Success bool           `json:"success"`
		Meta    *SkillMetadata `json:"meta"`
	}
	if err := json.NewDecoder(resp.Body).Decode(&result); err != nil {
		return nil, fmt.Errorf("failed to decode publish response: %w", err)
	}

	return result.Meta, nil
}

// ListLocal inspects a local directory for installed skills.
func (c *Client) ListLocal(baseDir string) ([]SkillMetadata, error) {
	entries, err := os.ReadDir(baseDir)
	if os.IsNotExist(err) {
		return []SkillMetadata{}, nil
	}
	if err != nil {
		return nil, err
	}

	var installed []SkillMetadata
	for _, entry := range entries {
		if !entry.IsDir() {
			continue
		}
		skillPath := filepath.Join(baseDir, entry.Name(), "SKILL.md")
		data, err := os.ReadFile(skillPath)
		if err != nil {
			continue // Not a skill directory
		}
		meta, _, err := ParseSkillFrontmatter(string(data))
		if err == nil && meta != nil {
			installed = append(installed, *meta)
		}
	}

	return installed, nil
}

// Sync scans local installed skills and updates any that have newer versions in registry.
func (c *Client) Sync(baseDir string) ([]string, error) {
	localSkills, err := c.ListLocal(baseDir)
	if err != nil {
		return nil, err
	}

	var updated []string
	for _, local := range localSkills {
		remoteInfo, err := c.GetRemoteInfo(local.Name)
		if err != nil {
			continue // Remote doesn't have it or network issue
		}

		if remoteInfo.LatestVersion != local.Version {
			_, err := c.Install(local.Name, remoteInfo.LatestVersion, baseDir)
			if err == nil {
				updated = append(updated, fmt.Sprintf("%s (%s -> %s)", local.Name, local.Version, remoteInfo.LatestVersion))
			}
		}
	}

	return updated, nil
}
