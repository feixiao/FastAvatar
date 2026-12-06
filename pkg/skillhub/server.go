package skillhub

import (
	"archive/tar"
	"bytes"
	"compress/gzip"
	"crypto/sha256"
	"crypto/subtle"
	"encoding/hex"
	"encoding/json"
	"fmt"
	"io"
	"net/http"
	"os"
	"path/filepath"
	"regexp"
	"strings"
	"sync"
	"time"
)

const maxSkillUploadBytes = 16 << 20 // 16 MiB max upload size

var (
	validSkillNameRe    = regexp.MustCompile(`^[a-zA-Z0-9][a-zA-Z0-9._-]{0,63}$`)
	validSkillVersionRe = regexp.MustCompile(`^[a-zA-Z0-9][a-zA-Z0-9._+-]{0,31}$`)
)

func isSafeSkillSegment(val string, re *regexp.Regexp) bool {
	if val == "" || strings.Contains(val, "..") || strings.ContainsAny(val, `/\`) {
		return false
	}
	return re.MatchString(val)
}

// Server implements the Skill Registry HTTP API.
type Server struct {
	storageDir   string
	packagesDir  string
	indexFile    string
	publishToken string
	mu           sync.RWMutex
	skills       map[string]*SkillPackage
}

// SetPublishToken sets an optional bearer token required to publish skills.
func (s *Server) SetPublishToken(token string) {
	s.mu.Lock()
	defer s.mu.Unlock()
	s.publishToken = token
}
// NewServer initializes a Skill Registry server with local filesystem persistence.
func NewServer(storageDir string) (*Server, error) {
	if storageDir == "" {
		storageDir = "./data/skillhub"
	}
	packagesDir := filepath.Join(storageDir, "packages")
	if err := os.MkdirAll(packagesDir, 0755); err != nil {
		return nil, fmt.Errorf("failed to create registry storage: %w", err)
	}

	s := &Server{
		storageDir:  storageDir,
		packagesDir: packagesDir,
		indexFile:   filepath.Join(storageDir, "index.json"),
		skills:      make(map[string]*SkillPackage),
	}

	if err := s.loadIndex(); err != nil {
		return nil, fmt.Errorf("failed to load registry index: %w", err)
	}

	return s, nil
}

func (s *Server) loadIndex() error {
	data, err := os.ReadFile(s.indexFile)
	if os.IsNotExist(err) {
		return nil
	}
	if err != nil {
		return err
	}

	var loaded map[string]*SkillPackage
	if err := json.Unmarshal(data, &loaded); err != nil {
		return err
	}
	s.skills = loaded
	return nil
}

func (s *Server) saveIndexLocked() error {
	data, err := json.MarshalIndent(s.skills, "", "  ")
	if err != nil {
		return err
	}
	return os.WriteFile(s.indexFile, data, 0644)
}

// RegisterRoutes attaches the HTTP endpoints to the provided ServeMux.
func (s *Server) RegisterRoutes(mux *http.ServeMux) {
	mux.HandleFunc("/api/v1/health", s.handleHealth)
	mux.HandleFunc("/api/v1/skills", s.handleSkills)
	mux.HandleFunc("/api/v1/skills/", s.handleSkillItem)
	mux.HandleFunc("/api/v1/skills/publish", s.handlePublish)
}

func (s *Server) handleHealth(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodGet {
		http.Error(w, "Method not allowed", http.StatusMethodNotAllowed)
		return
	}
	w.Header().Set("Content-Type", "application/json")
	_ = json.NewEncoder(w).Encode(map[string]any{
		"status":    "ok",
		"service":   "skill-registry",
		"timestamp": time.Now().UTC().Format(time.RFC3339),
	})
}

// handleSkills handles listing/searching: GET /api/v1/skills?q=...&tag=...
func (s *Server) handleSkills(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodGet {
		http.Error(w, "Method not allowed", http.StatusMethodNotAllowed)
		return
	}

	query := strings.ToLower(strings.TrimSpace(r.URL.Query().Get("q")))
	filterTag := strings.ToLower(strings.TrimSpace(r.URL.Query().Get("tag")))

	s.mu.RLock()
	defer s.mu.RUnlock()

	results := make([]SkillMetadata, 0, len(s.skills))
	for _, pkg := range s.skills {
		latest, ok := pkg.Versions[pkg.LatestVersion]
		if !ok {
			continue
		}

		if query != "" {
			nameMatch := strings.Contains(strings.ToLower(latest.Name), query)
			descMatch := strings.Contains(strings.ToLower(latest.Description), query)
			if !nameMatch && !descMatch {
				continue
			}
		}

		if filterTag != "" {
			hasTag := false
			for _, t := range latest.Tags {
				if strings.ToLower(t) == filterTag {
					hasTag = true
					break
				}
			}
			if !hasTag {
				continue
			}
		}

		results = append(results, latest)
	}

	w.Header().Set("Content-Type", "application/json")
	_ = json.NewEncoder(w).Encode(results)
}

// handleSkillItem dispatches /api/v1/skills/{name} and /api/v1/skills/{name}/download
func (s *Server) handleSkillItem(w http.ResponseWriter, r *http.Request) {
	path := strings.TrimPrefix(r.URL.Path, "/api/v1/skills/")
	if path == "publish" {
		s.handlePublish(w, r)
		return
	}

	parts := strings.Split(path, "/")
	if len(parts) == 0 || parts[0] == "" {
		http.NotFound(w, r)
		return
	}
	skillName := parts[0]
	if !isSafeSkillSegment(skillName, validSkillNameRe) {
		http.Error(w, "invalid skill name", http.StatusBadRequest)
		return
	}

	if len(parts) == 1 {
		// GET /api/v1/skills/{name}
		if r.Method != http.MethodGet {
			http.Error(w, "Method not allowed", http.StatusMethodNotAllowed)
			return
		}

		s.mu.RLock()
		pkg, exists := s.skills[skillName]
		s.mu.RUnlock()

		if !exists {
			http.Error(w, fmt.Sprintf("skill '%s' not found", skillName), http.StatusNotFound)
			return
		}

		w.Header().Set("Content-Type", "application/json")
		_ = json.NewEncoder(w).Encode(pkg)
		return
	}

	action := parts[1]
	if action == "download" {
		// GET /api/v1/skills/{name}/download?version=1.0.0
		if r.Method != http.MethodGet {
			http.Error(w, "Method not allowed", http.StatusMethodNotAllowed)
			return
		}

		version := r.URL.Query().Get("version")

		s.mu.RLock()
		pkg, exists := s.skills[skillName]
		if !exists {
			s.mu.RUnlock()
			http.Error(w, fmt.Sprintf("skill '%s' not found", skillName), http.StatusNotFound)
			return
		}

		if version == "" || version == "latest" {
			version = pkg.LatestVersion
		}

		if !isSafeSkillSegment(version, validSkillVersionRe) {
			s.mu.RUnlock()
			http.Error(w, "invalid skill version", http.StatusBadRequest)
			return
		}

		meta, hasVer := pkg.Versions[version]
		s.mu.RUnlock()

		if !hasVer {
			http.Error(w, fmt.Sprintf("version '%s' not found for skill '%s'", version, skillName), http.StatusNotFound)
			return
		}

		pkgFileName := fmt.Sprintf("%s-%s.tar.gz", skillName, version)
		pkgFilePath := filepath.Clean(filepath.Join(s.packagesDir, pkgFileName))
		cleanBase := filepath.Clean(s.packagesDir) + string(filepath.Separator)
		if !strings.HasPrefix(pkgFilePath, cleanBase) {
			http.Error(w, "invalid package path", http.StatusBadRequest)
			return
		}

		tarData, err := os.ReadFile(pkgFilePath)
		if err != nil {
			http.Error(w, "package archive missing on server storage", http.StatusInternalServerError)
			return
		}

		w.Header().Set("Content-Type", "application/gzip")
		w.Header().Set("Content-Disposition", fmt.Sprintf("attachment; filename=\"%s\"", pkgFileName))
		w.Header().Set("X-Checksum-SHA256", meta.SHA256)
		w.Header().Set("X-Skill-Version", version)
		w.WriteHeader(http.StatusOK)
		_, _ = w.Write(tarData)
		return
	}

	http.NotFound(w, r)
}

// handlePublish handles POST /api/v1/skills/publish
func (s *Server) handlePublish(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodPost {
		http.Error(w, "Method not allowed", http.StatusMethodNotAllowed)
		return
	}

	s.mu.RLock()
	expectedToken := s.publishToken
	s.mu.RUnlock()
	if expectedToken != "" {
		authHeader := r.Header.Get("Authorization")
		provided := strings.TrimSpace(strings.TrimPrefix(authHeader, "Bearer "))
		if !strings.HasPrefix(authHeader, "Bearer ") || subtle.ConstantTimeCompare([]byte(provided), []byte(expectedToken)) != 1 {
			http.Error(w, "unauthorized skill publish", http.StatusUnauthorized)
			return
		}
	}

	r.Body = http.MaxBytesReader(w, r.Body, maxSkillUploadBytes)

	// Read multipart form file or raw body
	var archiveBytes []byte
	var err error

	contentType := r.Header.Get("Content-Type")
	if strings.HasPrefix(contentType, "multipart/form-data") {
		err = r.ParseMultipartForm(maxSkillUploadBytes)
		if err != nil {
			http.Error(w, "invalid or oversized multipart form", http.StatusBadRequest)
			return
		}
		file, _, err := r.FormFile("package")
		if err != nil {
			http.Error(w, "missing 'package' file field in form", http.StatusBadRequest)
			return
		}
		defer file.Close()
		archiveBytes, err = io.ReadAll(io.LimitReader(file, maxSkillUploadBytes+1))
		if err != nil {
			http.Error(w, "failed to read uploaded file", http.StatusBadRequest)
			return
		}
	} else {
		archiveBytes, err = io.ReadAll(io.LimitReader(r.Body, maxSkillUploadBytes+1))
		if err != nil {
			http.Error(w, "failed to read archive body", http.StatusRequestEntityTooLarge)
			return
		}
	}

	if len(archiveBytes) == 0 {
		http.Error(w, "empty package payload", http.StatusBadRequest)
		return
	}
	if len(archiveBytes) > maxSkillUploadBytes {
		http.Error(w, "package payload exceeds maximum size", http.StatusRequestEntityTooLarge)
		return
	}

	// Validate tarball and extract SKILL.md
	meta, err := extractAndValidateSkillMD(archiveBytes)
	if err != nil {
		http.Error(w, fmt.Sprintf("invalid skill package: %v", err), http.StatusBadRequest)
		return
	}
	if !isSafeSkillSegment(meta.Name, validSkillNameRe) || !isSafeSkillSegment(meta.Version, validSkillVersionRe) {
		http.Error(w, "invalid skill name or version in SKILL.md", http.StatusBadRequest)
		return
	}

	// Compute SHA256 of uploaded package
	hasher := sha256.New()
	hasher.Write(archiveBytes)
	archiveSHA256 := hex.EncodeToString(hasher.Sum(nil))

	meta.SHA256 = archiveSHA256
	meta.Size = int64(len(archiveBytes))
	meta.CreatedAt = time.Now().UTC()

	// Store archive to packages/
	pkgFileName := fmt.Sprintf("%s-%s.tar.gz", meta.Name, meta.Version)
	pkgFilePath := filepath.Clean(filepath.Join(s.packagesDir, pkgFileName))
	cleanBase := filepath.Clean(s.packagesDir) + string(filepath.Separator)
	if !strings.HasPrefix(pkgFilePath, cleanBase) {
		http.Error(w, "invalid target package path", http.StatusBadRequest)
		return
	}
	if err := os.WriteFile(pkgFilePath, archiveBytes, 0644); err != nil {
		http.Error(w, fmt.Sprintf("failed to save package: %v", err), http.StatusInternalServerError)
		return
	}
	s.mu.Lock()
	pkg, exists := s.skills[meta.Name]
	if !exists {
		pkg = &SkillPackage{
			Name:     meta.Name,
			Versions: make(map[string]SkillMetadata),
		}
		s.skills[meta.Name] = pkg
	}
	pkg.Versions[meta.Version] = *meta
	pkg.LatestVersion = meta.Version
	pkg.UpdatedAt = time.Now().UTC()

	if err := s.saveIndexLocked(); err != nil {
		s.mu.Unlock()
		http.Error(w, fmt.Sprintf("failed to persist index: %v", err), http.StatusInternalServerError)
		return
	}
	s.mu.Unlock()

	w.Header().Set("Content-Type", "application/json")
	w.WriteHeader(http.StatusCreated)
	_ = json.NewEncoder(w).Encode(map[string]any{
		"success": true,
		"meta":    meta,
	})
}

// extractAndValidateSkillMD searches for SKILL.md inside tarball and parses its frontmatter.
func extractAndValidateSkillMD(archiveBytes []byte) (*SkillMetadata, error) {
	gr, err := gzip.NewReader(bytes.NewReader(archiveBytes))
	if err != nil {
		return nil, fmt.Errorf("decompression failed: %w", err)
	}
	defer gr.Close()

	tr := tar.NewReader(gr)
	for {
		header, err := tr.Next()
		if err == io.EOF {
			break
		}
		if err != nil {
			return nil, fmt.Errorf("tar read error: %w", err)
		}

		baseName := filepath.Base(filepath.FromSlash(header.Name))
		if baseName == "SKILL.md" {
			data, err := io.ReadAll(tr)
			if err != nil {
				return nil, fmt.Errorf("failed reading SKILL.md: %w", err)
			}
			meta, _, err := ParseSkillFrontmatter(string(data))
			if err != nil {
				return nil, err
			}
			return meta, nil
		}
	}

	return nil, fmt.Errorf("SKILL.md not found in package root or subdirectories")
}
