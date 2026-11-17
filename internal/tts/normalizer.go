package tts

import (
	"fmt"
	"regexp"
	"strconv"
	"strings"
	"unicode"
)

var (
	digitMap = map[rune]rune{
		'0': '零',
		'1': '一',
		'2': '二',
		'3': '三',
		'4': '四',
		'5': '五',
		'6': '六',
		'7': '七',
		'8': '八',
		'9': '九',
	}

	// 匹配时间 08:30 或 8:30
	timeRegex = regexp.MustCompile(`\b(\d{1,2}):(\d{2})\b`)

	// 匹配年份 如 2026年
	yearRegex = regexp.MustCompile(`\b(\d{4})年`)

	// 匹配温度 如 25℃, 25°C, -5℃
	tempRegex = regexp.MustCompile(`(-?\d+(?:\.\d+)?)\s*(?:℃|°C)`)

	// 匹配百分比 如 50%, 12.5%
	percentRegex = regexp.MustCompile(`(-?\d+(?:\.\d+)?)\s*%`)

	// 匹配货币 如 ¥100, ￥100, $50
	cnyRegex = regexp.MustCompile(`[¥￥]\s*(\d+(?:\.\d+)?)`)
	usdRegex = regexp.MustCompile(`\$\s*(\d+(?:\.\d+)?)`)

	// 匹配算术运算符 (加减乘除与等号)
	// 避免替换负数前缀，中间加减乘除等号转口语
	addRegex = regexp.MustCompile(`(\d+(?:\.\d+)?)\s*\+\s*(\d+(?:\.\d+)?)`)
	subRegex = regexp.MustCompile(`(\d+(?:\.\d+)?)\s*-\s*(\d+(?:\.\d+)?)`)
	mulRegex = regexp.MustCompile(`(\d+(?:\.\d+)?)\s*[*×]\s*(\d+(?:\.\d+)?)`)
	divRegex = regexp.MustCompile(`(\d+(?:\.\d+)?)\s*[/÷]\s*(\d+(?:\.\d+)?)`)
	eqRegex  = regexp.MustCompile(`\s*=\s*`)

	// 匹配浮点数
	decimalRegex = regexp.MustCompile(`\b(\d+)\.(\d+)\b`)

	// 匹配纯整数
	intRegex = regexp.MustCompile(`\b\d+\b`)
)

// NormalizeForSpeech 将口语文本中的阿拉伯数字、算术符号、百分比、时间、货币与度量衡
// 转换为标准中文发音字符，根治离线语音模型 (Sherpa-ONNX / Kokoro / VITS) 因词表中缺少数字与符号而静默丢字 (OOV) 的问题。
func NormalizeForSpeech(text string) string {
	if text == "" {
		return ""
	}

	// 1. 规整时间格式: 08:30 -> 八点三十分, 14:00 -> 十四点
	text = timeRegex.ReplaceAllStringFunc(text, func(m string) string {
		parts := strings.Split(m, ":")
		hour, _ := strconv.Atoi(parts[0])
		min, _ := strconv.Atoi(parts[1])
		hourStr := intToChinese(int64(hour)) + "点"
		if min == 0 {
			return hourStr
		}
		if min == 30 {
			return hourStr + "三十分"
		}
		return hourStr + intToChinese(int64(min)) + "分"
	})

	// 2. 规整年份: 2026年 -> 二零二六年 (年份逐字朗读)
	text = yearRegex.ReplaceAllStringFunc(text, func(m string) string {
		yearDigits := m[:4]
		return digitsToChinese(yearDigits) + "年"
	})

	// 3. 规整温度: 25℃ -> 二十五摄氏度, -5℃ -> 零下五摄氏度
	text = tempRegex.ReplaceAllStringFunc(text, func(m string) string {
		sub := tempRegex.FindStringSubmatch(m)
		if len(sub) < 2 {
			return m
		}
		valStr := sub[1]
		prefix := ""
		if strings.HasPrefix(valStr, "-") {
			prefix = "零下"
			valStr = strings.TrimPrefix(valStr, "-")
		}
		return prefix + normalizeNumberString(valStr) + "摄氏度"
	})

	// 4. 规整百分比: 50% -> 百分之五十, -5% -> 负百分之五
	text = percentRegex.ReplaceAllStringFunc(text, func(m string) string {
		sub := percentRegex.FindStringSubmatch(m)
		if len(sub) < 2 {
			return m
		}
		valStr := sub[1]
		prefix := ""
		if strings.HasPrefix(valStr, "-") {
			prefix = "负"
			valStr = strings.TrimPrefix(valStr, "-")
		}
		return prefix + "百分之" + normalizeNumberString(valStr)
	})

	// 5. 规整货币
	text = cnyRegex.ReplaceAllStringFunc(text, func(m string) string {
		sub := cnyRegex.FindStringSubmatch(m)
		if len(sub) < 2 {
			return m
		}
		return normalizeNumberString(sub[1]) + "元"
	})
	text = usdRegex.ReplaceAllStringFunc(text, func(m string) string {
		sub := usdRegex.FindStringSubmatch(m)
		if len(sub) < 2 {
			return m
		}
		return normalizeNumberString(sub[1]) + "美元"
	})

	// 6. 规整算术运算符 (多次循环替换以处理链式算式如 1+2+3)
	for {
		newText := addRegex.ReplaceAllString(text, "${1}加${2}")
		newText = subRegex.ReplaceAllString(newText, "${1}减${2}")
		newText = mulRegex.ReplaceAllString(newText, "${1}乘${2}")
		newText = divRegex.ReplaceAllString(newText, "${1}除以${2}")
		if newText == text {
			break
		}
		text = newText
	}
	text = eqRegex.ReplaceAllString(text, "等于")

	// 7. 规整小数 (如 3.14 -> 三点一四)
	text = decimalRegex.ReplaceAllStringFunc(text, func(m string) string {
		parts := strings.Split(m, ".")
		intPart, _ := strconv.ParseInt(parts[0], 10, 64)
		intStr := intToChinese(intPart)
		decStr := digitsToChinese(parts[1])
		return intStr + "点" + decStr
	})

	// 8. 规整剩余纯整数
	text = intRegex.ReplaceAllStringFunc(text, func(m string) string {
		// 长数字 (如电话、验证码 10086) 或以 0 开头的多位数逐字朗读
		if len(m) >= 5 || (len(m) > 1 && m[0] == '0') {
			return digitsToChinese(m)
		}
		n, err := strconv.ParseInt(m, 10, 64)
		if err != nil {
			return digitsToChinese(m)
		}
		return intToChinese(n)
	})

	// 9. 清理汉字之间多余的空格，保证连贯
	text = cleanSpacesBetweenChinese(text)

	return strings.TrimSpace(text)
}

func normalizeNumberString(s string) string {
	if strings.Contains(s, ".") {
		parts := strings.Split(s, ".")
		intPart, _ := strconv.ParseInt(parts[0], 10, 64)
		intStr := intToChinese(intPart)
		decStr := digitsToChinese(parts[1])
		return intStr + "点" + decStr
	}
	n, err := strconv.ParseInt(s, 10, 64)
	if err != nil {
		return digitsToChinese(s)
	}
	return intToChinese(n)
}

// digitsToChinese 将数字序列逐位转换为汉字 (例如 "10086" -> "一零零八六")
func digitsToChinese(s string) string {
	var sb strings.Builder
	for _, r := range s {
		if ch, ok := digitMap[r]; ok {
			sb.WriteRune(ch)
		} else {
			sb.WriteRune(r)
		}
	}
	return sb.String()
}

// intToChinese 将整数转换为标准中文口语数字表达 (0-999999999999)
func intToChinese(n int64) string {
	if n < 0 {
		return "负" + intToChinese(-n)
	}
	if n == 0 {
		return "零"
	}

	units := []string{"", "万", "亿"}
	var parts []string
	unitIdx := 0

	val := n
	for val > 0 && unitIdx < len(units) {
		section := val % 10000
		if section > 0 {
			secStr := sectionToChinese(int(section))
			parts = append([]string{secStr + units[unitIdx]}, parts...)
		} else if len(parts) > 0 && !strings.HasPrefix(parts[0], "零") {
			parts = append([]string{"零"}, parts...)
		}
		val /= 10000
		unitIdx++
	}

	result := strings.Join(parts, "")
	// 处理十开头的特例: "一十" -> "十" (例如 12 -> 十二, 而非一十二; 但 112 -> 一百一十二)
	if strings.HasPrefix(result, "一十") && n < 100 {
		result = strings.TrimPrefix(result, "一")
	}

	return result
}

// sectionToChinese 将 1-9999 之间的整数转为中文
func sectionToChinese(n int) string {
	var sb strings.Builder
	digits := []rune{'零', '一', '二', '三', '四', '五', '六', '七', '八', '九'}
	radixes := []string{"", "十", "百", "千"}

	str := fmt.Sprintf("%d", n)
	l := len(str)
	zeroPending := false

	for i, r := range str {
		d := int(r - '0')
		pos := l - i - 1

		if d == 0 {
			zeroPending = true
		} else {
			if zeroPending {
				sb.WriteRune('零')
				zeroPending = false
			}
			sb.WriteRune(digits[d])
			sb.WriteString(radixes[pos])
		}
	}

	res := sb.String()
	// 特殊处理两位数 10-19: "一十" -> "十"
	if strings.HasPrefix(res, "一十") && l == 2 {
		res = strings.TrimPrefix(res, "一")
	}
	return res
}

func cleanSpacesBetweenChinese(s string) string {
	runes := []rune(s)
	var sb strings.Builder
	for i := range runes {
		r := runes[i]
		if r == ' ' {
			// 如果空格前后都是中文字符或标点，则剔除空格
			if i > 0 && i < len(runes)-1 {
				prev := runes[i-1]
				next := runes[i+1]
				if isCJKOrPunct(prev) && isCJKOrPunct(next) {
					continue
				}
			}
		}
		sb.WriteRune(r)
	}
	return sb.String()
}

func isCJKOrPunct(r rune) bool {
	return unicode.Is(unicode.Han, r) ||
		r == '。' || r == '，' || r == '！' || r == '？' ||
		r == '：' || r == '；' || r == '“' || r == '”' ||
		r == '（' || r == '）' || r == '、'
}
