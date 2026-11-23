package sidecar

import (
	"bufio"
	"bytes"
	"os"
	"os/exec"
	"runtime"
	"strconv"
	"strings"
)

// DeviceTier represents hardware memory and computing capability.
type DeviceTier string

const (
	TierEntry  DeviceTier = "TIER_ENTRY"  // < 8 GB RAM: mobile / thin client (0.5B model)
	TierMedium DeviceTier = "TIER_MEDIUM" // 8 - 16 GB RAM: standard laptop / M1/M2 8GB (1.5B model)
	TierHigh   DeviceTier = "TIER_HIGH"   // 16 - 32 GB RAM: pro workstation (3B model)
	TierUltra  DeviceTier = "TIER_ULTRA"  // >= 32 GB RAM: max/studio rig (7B model)
)

// ModelInfo describes a downloadable quantized GGUF model package.
type ModelInfo struct {
	ID          string     `json:"id"`
	Name        string     `json:"name"`
	Tier        DeviceTier `json:"tier"`
	Filename    string     `json:"filename"`
	SizeMB      int64      `json:"size_mb"`
	SHA256      string     `json:"sha256,omitempty"`
	DownloadURL string     `json:"download_url"`
}

// DeviceProfile holds detected system capability and model recommendation.
type DeviceProfile struct {
	OS               string      `json:"os"`
	Arch             string      `json:"arch"`
	NumCPU           int         `json:"num_cpu"`
	TotalMemoryBytes uint64      `json:"total_memory_bytes"`
	TotalMemoryGB    float64     `json:"total_memory_gb"`
	Tier             DeviceTier  `json:"tier"`
	RecommendedModel ModelInfo   `json:"recommended_model"`
}

// DetectDeviceProfile probes the current host's hardware and computes the optimal model tier.
func DetectDeviceProfile() DeviceProfile {
	totalMem := detectTotalMemoryBytes()
	totalGB := float64(totalMem) / (1024 * 1024 * 1024)

	var tier DeviceTier
	switch {
	case totalGB >= 31.0:
		tier = TierUltra
	case totalGB >= 15.0:
		tier = TierHigh
	case totalGB >= 7.0:
		tier = TierMedium
	default:
		tier = TierEntry
	}

	catalog := GetModelCatalog()
	recModel, ok := catalog[tier]
	if !ok {
		recModel = catalog[TierMedium]
	}

	return DeviceProfile{
		OS:               runtime.GOOS,
		Arch:             runtime.GOARCH,
		NumCPU:           runtime.NumCPU(),
		TotalMemoryBytes: totalMem,
		TotalMemoryGB:    totalGB,
		Tier:             tier,
		RecommendedModel: recModel,
	}
}

// GetModelCatalog returns production-tested GGUF models mapped to hardware tiers.
func GetModelCatalog() map[DeviceTier]ModelInfo {
	return map[DeviceTier]ModelInfo{
		TierEntry: {
			ID:          "qwen2.5-0.5b-instruct-q4_k_m",
			Name:        "Qwen2.5 0.5B Instruct (Q4_K_M)",
			Tier:        TierEntry,
			Filename:    "qwen2.5-0.5b-instruct-q4_k_m.gguf",
			SizeMB:      398,
			DownloadURL: "https://modelscope.cn/models/qwen/Qwen2.5-0.5B-Instruct-GGUF/resolve/master/qwen2.5-0.5b-instruct-q4_k_m.gguf",
		},
		TierMedium: {
			ID:          "qwen2.5-1.5b-instruct-q4_k_m",
			Name:        "Qwen2.5 1.5B Instruct (Q4_K_M)",
			Tier:        TierMedium,
			Filename:    "qwen2.5-1.5b-instruct-q4_k_m.gguf",
			SizeMB:      986,
			DownloadURL: "https://modelscope.cn/models/qwen/Qwen2.5-1.5B-Instruct-GGUF/resolve/master/qwen2.5-1.5b-instruct-q4_k_m.gguf",
		},
		TierHigh: {
			ID:          "qwen2.5-3b-instruct-q4_k_m",
			Name:        "Qwen2.5 3B Instruct (Q4_K_M)",
			Tier:        TierHigh,
			Filename:    "qwen2.5-3b-instruct-q4_k_m.gguf",
			SizeMB:      1920,
			DownloadURL: "https://modelscope.cn/models/qwen/Qwen2.5-3B-Instruct-GGUF/resolve/master/qwen2.5-3b-instruct-q4_k_m.gguf",
		},
		TierUltra: {
			ID:          "qwen2.5-7b-instruct-q4_k_m",
			Name:        "Qwen2.5 7B Instruct (Q4_K_M)",
			Tier:        TierUltra,
			Filename:    "qwen2.5-7b-instruct-q4_k_m.gguf",
			SizeMB:      4680,
			DownloadURL: "https://modelscope.cn/models/qwen/Qwen2.5-7B-Instruct-GGUF/resolve/master/qwen2.5-7b-instruct-q4_k_m.gguf",
		},
	}
}

func detectTotalMemoryBytes() uint64 {
	switch runtime.GOOS {
	case "darwin":
		out, err := exec.Command("sysctl", "-n", "hw.memsize").Output()
		if err == nil {
			if val, err := strconv.ParseUint(strings.TrimSpace(string(out)), 10, 64); err == nil {
				return val
			}
		}
	case "linux", "android":
		f, err := os.Open("/proc/meminfo")
		if err == nil {
			defer f.Close()
			scanner := bufio.NewScanner(f)
			for scanner.Scan() {
				line := scanner.Text()
				if strings.HasPrefix(line, "MemTotal:") {
					fields := strings.Fields(line)
					if len(fields) >= 2 {
						if kb, err := strconv.ParseUint(fields[1], 10, 64); err == nil {
							return kb * 1024
						}
					}
				}
			}
		}
	case "windows":
		// Windows wmic or fallback
		out, err := exec.Command("wmic", "computersystem", "get", "totalphysicalmemory").Output()
		if err == nil {
			lines := bytes.Split(out, []byte("\n"))
			for _, l := range lines {
				trimmed := strings.TrimSpace(string(l))
				if val, err := strconv.ParseUint(trimmed, 10, 64); err == nil {
					return val
				}
			}
		}
	}

	// Conservative fallback: 8GB
	return 8 * 1024 * 1024 * 1024
}
