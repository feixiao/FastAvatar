package memory

import (
	"fmt"
	"math"
	"sort"
	"strings"
	"time"
)

type ScoredEpisode struct {
	Item  EpisodeItem
	Score float64
}

// tokenize extracts Chinese characters, word n-grams, and alphanumeric terms.
func tokenize(text string) []string {
	var tokens []string
	clean := strings.ToLower(strings.TrimSpace(text))
	runes := []rune(clean)
	n := len(runes)

	for i := 0; i < n; i++ {
		// Single character unigram
		r := runes[i]
		if r > 32 {
			tokens = append(tokens, string(r))
		}
		// Bigram for adjacent characters
		if i+1 < n && runes[i+1] > 32 {
			tokens = append(tokens, string(runes[i:i+2]))
		}
	}
	return tokens
}

// RetrieveRelevantEpisodes 根据 BM25 倒排匹配与时间衰减召回 Top-K 相关事件
func (v *Vault) RetrieveRelevantEpisodes(query string, topK int) []EpisodeItem {
	v.mu.RLock()
	episodes := make([]EpisodeItem, len(v.data.Episodes))
	copy(episodes, v.data.Episodes)
	v.mu.RUnlock()

	if len(episodes) == 0 || topK <= 0 {
		return nil
	}

	queryTokens := tokenize(query)
	if len(queryTokens) == 0 {
		return nil
	}

	queryLower := strings.ToLower(query)
	now := time.Now().Unix()
	numDocs := float64(len(episodes))

	// 1. 预计算每个文档的 Token 列表与平均文档长度
	docTokensList := make([][]string, len(episodes))
	docTokenFreqs := make([]map[string]int, len(episodes))
	totalLen := 0
	docFreq := make(map[string]int)

	for i, ep := range episodes {
		tokens := tokenize(ep.Content)
		for _, tag := range ep.Tags {
			tokens = append(tokens, strings.ToLower(tag))
		}
		docTokensList[i] = tokens
		totalLen += len(tokens)

		tfMap := make(map[string]int)
		seenInDoc := make(map[string]bool)
		for _, tok := range tokens {
			tfMap[tok]++
			if !seenInDoc[tok] {
				seenInDoc[tok] = true
				docFreq[tok]++
			}
		}
		docTokenFreqs[i] = tfMap
	}

	avgDocLen := float64(totalLen) / numDocs
	if avgDocLen == 0 {
		avgDocLen = 1.0
	}

	const (
		k1 = 1.2
		b  = 0.75
	)

	var scored []ScoredEpisode

	for i, ep := range episodes {
		docLen := float64(len(docTokensList[i]))
		tfMap := docTokenFreqs[i]
		var bm25Score float64

		// 1. 计算 Query Tokens 的 BM25 得分
		querySeen := make(map[string]bool)
		for _, qTok := range queryTokens {
			if querySeen[qTok] {
				continue
			}
			querySeen[qTok] = true

			tf := float64(tfMap[qTok])
			if tf == 0 {
				continue
			}

			// IDF = ln(1 + (N - df + 0.5) / (df + 0.5))
			df := float64(docFreq[qTok])
			idf := math.Log(1.0 + (numDocs-df+0.5)/(df+0.5))
			if idf < 0.1 {
				idf = 0.1
			}

			// TF saturation with length normalization
			tfNorm := (tf * (k1 + 1.0)) / (tf + k1*(1.0-b+b*(docLen/avgDocLen)))
			bm25Score += idf * tfNorm
		}

		// 2. 标签精确匹配权重加成
		for _, tag := range ep.Tags {
			if strings.Contains(queryLower, strings.ToLower(tag)) {
				bm25Score += 3.0
			}
		}

		// 3. 完整短语包含加成
		contentLower := strings.ToLower(ep.Content)
		if strings.Contains(contentLower, queryLower) || strings.Contains(queryLower, contentLower) {
			bm25Score += 2.0
		}

		// 4. 若有命中，施加时间半衰期衰减 (基于自然对数平滑衰减，优先近期事件)
		if bm25Score > 0 {
			ageDays := float64(now-ep.CreatedAt) / 86400.0
			if ageDays < 0 {
				ageDays = 0
			}
			timeDecay := 1.0 / (1.0 + math.Log1p(ageDays))
			finalScore := bm25Score * timeDecay

			scored = append(scored, ScoredEpisode{
				Item:  ep,
				Score: finalScore,
			})
		}
	}

	sort.Slice(scored, func(i, j int) bool {
		return scored[i].Score > scored[j].Score
	})

	limit := topK
	if len(scored) < limit {
		limit = len(scored)
	}

	result := make([]EpisodeItem, limit)
	for i := range limit {
		result[i] = scored[i].Item
	}
	return result
}

// FormatEpisodesForPrompt 将召回的事件格式化为 Prompt 上下文
func FormatEpisodesForPrompt(episodes []EpisodeItem) string {
	if len(episodes) == 0 {
		return ""
	}

	var sb strings.Builder
	sb.WriteString("【相关近期事件与记忆】:\n")
	for _, ep := range episodes {
		t := time.Unix(ep.CreatedAt, 0).Format("01月02日")
		tagStr := ""
		if len(ep.Tags) > 0 {
			tagStr = fmt.Sprintf("[%s] ", strings.Join(ep.Tags, ", "))
		}
		sb.WriteString(fmt.Sprintf("- %s%s: %s\n", tagStr, t, ep.Content))
	}
	return sb.String()
}
