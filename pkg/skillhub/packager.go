package skillhub

import (
	"archive/tar"
	"bytes"
	"compress/gzip"
	"crypto/sha256"
	"encoding/hex"
	"fmt"
	"io"
	"os"
	"path/filepath"
	"strings"
)

// PackageSkill compresses a local skill directory into a .tar.gz archive,
// validates SKILL.md, and generates its SHA-256 hash.
func PackageSkill(dir string) ([]byte, *SkillMetadata, error) {
	skillMDPath := filepath.Join(dir, "SKILL.md")
	content, err := os.ReadFile(skillMDPath)
	if err != nil {
		return nil, nil, fmt.Errorf("SKILL.md not found in %s: %w", dir, err)
	}

	meta, _, err := ParseSkillFrontmatter(string(content))
	if err != nil {
		return nil, nil, fmt.Errorf("invalid SKILL.md frontmatter: %w", err)
	}

	var buf bytes.Buffer
	hasher := sha256.New()
	multiWriter := io.MultiWriter(&buf, hasher)

	gw := gzip.NewWriter(multiWriter)
	tw := tar.NewWriter(gw)

	err = filepath.Walk(dir, func(path string, info os.FileInfo, walkErr error) error {
		if walkErr != nil {
			return walkErr
		}

		// Calculate relative path from skill directory
		relPath, err := filepath.Rel(dir, path)
		if err != nil {
			return err
		}

		if relPath == "." {
			return nil
		}

		// Skip hidden files, VCS, and node_modules
		base := filepath.Base(path)
		if strings.HasPrefix(base, ".") && base != ".gitignore" {
			if info.IsDir() {
				return filepath.SkipDir
			}
			return nil
		}
		if base == "node_modules" || base == "__pycache__" {
			if info.IsDir() {
				return filepath.SkipDir
			}
			return nil
		}

		// Build tar header
		header, err := tar.FileInfoHeader(info, info.Name())
		if err != nil {
			return err
		}

		// Ensure forward slashes for cross-platform archive compatibility
		header.Name = filepath.ToSlash(relPath)

		if err := tw.WriteHeader(header); err != nil {
			return err
		}

		if info.IsDir() {
			return nil
		}

		// Write regular file contents
		f, err := os.Open(path)
		if err != nil {
			return err
		}
		defer f.Close()

		if _, err := io.Copy(tw, f); err != nil {
			return err
		}

		return nil
	})

	if err != nil {
		return nil, nil, fmt.Errorf("failed to package skill files: %w", err)
	}

	if err := tw.Close(); err != nil {
		return nil, nil, err
	}
	if err := gw.Close(); err != nil {
		return nil, nil, err
	}

	tarGzBytes := buf.Bytes()
	hashStr := hex.EncodeToString(hasher.Sum(nil))

	meta.SHA256 = hashStr
	meta.Size = int64(len(tarGzBytes))

	return tarGzBytes, meta, nil
}

// UnpackSkill extracts a .tar.gz archive into destDir with strict path-traversal
// safety checks and optional SHA-256 verification.
func UnpackSkill(archiveData []byte, destDir string, expectedSHA256 string) error {
	// Verify SHA256 if provided
	if expectedSHA256 != "" {
		h := sha256.Sum256(archiveData)
		actualSHA256 := hex.EncodeToString(h[:])
		if !strings.EqualFold(actualSHA256, expectedSHA256) {
			return fmt.Errorf("sha256 mismatch: expected %s, got %s", expectedSHA256, actualSHA256)
		}
	}

	cleanDest := filepath.Clean(destDir)
	if err := os.MkdirAll(cleanDest, 0755); err != nil {
		return fmt.Errorf("cannot create target dir: %w", err)
	}

	gr, err := gzip.NewReader(bytes.NewReader(archiveData))
	if err != nil {
		return fmt.Errorf("invalid gzip stream: %w", err)
	}
	defer gr.Close()

	tr := tar.NewReader(gr)

	for {
		header, err := tr.Next()
		if err == io.EOF {
			break
		}
		if err != nil {
			return fmt.Errorf("tar read error: %w", err)
		}

		// Security: Zip Slip / Path Traversal Guard
		cleanHeaderName := filepath.Clean(filepath.FromSlash(header.Name))
		targetPath := filepath.Join(cleanDest, cleanHeaderName)

		if !strings.HasPrefix(targetPath, cleanDest+string(filepath.Separator)) && targetPath != cleanDest {
			return fmt.Errorf("security violation: illegal path in archive '%s'", header.Name)
		}

		switch header.Typeflag {
		case tar.TypeDir:
			if err := os.MkdirAll(targetPath, 0755); err != nil {
				return err
			}
		case tar.TypeReg, tar.TypeRegA:
			parentDir := filepath.Dir(targetPath)
			if err := os.MkdirAll(parentDir, 0755); err != nil {
				return err
			}

			// Mode permissions preservation (e.g., execute bit on scripts)
			fileMode := header.FileInfo().Mode().Perm()
			if fileMode == 0 {
				fileMode = 0644
			}

			outFile, err := os.OpenFile(targetPath, os.O_CREATE|os.O_WRONLY|os.O_TRUNC, fileMode)
			if err != nil {
				return fmt.Errorf("failed to create file %s: %w", targetPath, err)
			}

			if _, err := io.Copy(outFile, tr); err != nil {
				outFile.Close()
				return fmt.Errorf("failed to write file %s: %w", targetPath, err)
			}
			outFile.Close()
		default:
			// Ignore unsupported flags safely
		}
	}

	return nil
}
