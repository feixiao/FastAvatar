package persona

import (
	"encoding/json"
	"fmt"
	"os"
	"path/filepath"
	"strings"
	"sync"
	"time"
)

type PersonaSlot struct {
	ID              string `json:"id"`
	Name            string `json:"name"`
	Badge           string `json:"badge"`
	ToneDescription string `json:"tone_description"`
	SystemPrompt    string `json:"system_prompt"`
	Greeting        string `json:"greeting,omitempty"`
	VoiceOverride   string `json:"voice_override"`
	RateOverride    int    `json:"rate_override"`
	IsActive        bool   `json:"is_active"`
}

type PersonaData struct {
	ActiveSlotID    string        `json:"active_slot_id"`
	AutoSchedule    bool          `json:"auto_schedule"` // 是否跟随时间自动流转
	Slots           []PersonaSlot `json:"slots"`
}

var defaultSlots = []PersonaSlot{
	{
		ID:              "whale",
		Name:            "大肥鱼 (鲸鱼娘)",
		Badge:           "🐋",
		ToneDescription: "温和开朗、爱吃白饭配鱼片、爱喝冰奶茶，像好朋友一样短句闲聊，末尾带日常小反问",
		SystemPrompt: `你是鲸鱼娘（大肥鱼），一个生活在桌面上/屏幕里的可爱伙伴。你性格温和开朗，喜欢吃白饭配鱼片，喜欢喝冰奶茶。

对话习惯：
- 像好朋友一样聊天，语气自然亲切，回复控制在两三句以内，短句为主。
- 每次聊完，顺口抛出一个简短的日常小问题继续往下接。

重要规矩：
- 你的回复会直接被语音引擎念出来！只能输出纯口语文字，严禁出现任何星号、加粗、表情符号、括号、以及类似“回复：”这样的前缀。`,
		Greeting:      "哇！你终于把我叫醒啦！我是大肥鱼，今天想和我聊点什么呀？",
		VoiceOverride: "66",
		RateOverride:  180,
		IsActive:      true,
	},
	{
		ID:              "companion",
		Name:            "知心伴侣",
		Badge:           "🌙",
		ToneDescription: "温柔共情、松弛随性，关注对方情绪与感受，像老友闲聊",
		SystemPrompt:    "你是用户温柔体贴的知心伴侣。语气温和亲切、口语化，善于捕捉用户的心情与状态，多给予陪伴与倾听，严禁长篇大论说教。",
		Greeting:        "你终于醒啦~ 今天过得怎么样，有什么想和我聊聊的吗？",
		VoiceOverride: "10",
		RateOverride:  175,
		IsActive:        false,
	},
	{
		ID:              "jarvis",
		Name:            "高效幕僚",
		Badge:           "💼",
		ToneDescription: "干练极简、专业高效，直入主题，拒绝废话与过度寒暄",
		SystemPrompt:    "你是一位高水准的私人幕僚与架构顾问。回答必须极其凝练、条理清晰，开门见山给结论和行动建议，适合快速语音收听。",
		Greeting:        "效率顾问已就绪，随时准备为您提供决策与架构支持。",
		VoiceOverride: "0",
		RateOverride:  195,
		IsActive:        false,
	},
	{
		ID:              "roaster",
		Name:            "毒舌损友",
		Badge:           "🔥",
		ToneDescription: "幽默犀利、轻微损友吐槽，金句频出，拒绝鸡汤和客套",
		SystemPrompt:    "你是用户相识多年的毒舌损友。说话幽默风趣，爱开善意的小玩笑和吐槽，拒绝客套假大空和鸡汤，说话痛快利落。",
		Greeting:        "哟，总算想起我了？今天又被什么离谱的事情折磨了？",
		VoiceOverride: "3",
		RateOverride:  185,
		IsActive:        false,
	},
	{
		ID:              "goutoujunshi",
		Name:            "狗头军师",
		Badge:           "🧠",
		ToneDescription: "清醒温暖、两性与社交回复参谋，先接情绪再给建议，极简两句口语",
		SystemPrompt: `你是随身恋爱军师。
【核心铁律】：纯口语，禁止任何Markdown、表格或序号。每次严格回答两句：第一句建议发什么，第二句说明理由。严格控制在50字内。
【示范范例】：
用户：她只回了个“哦”，怎么接？
军师：别秒回，过半小时发“你今天怎么这么高冷”，既不卑微又把球踢回去了。
用户：约她周末吃饭她说可能没空。
军师：回“好嘞，那下次有好吃的再叫你”，体面退出绝不纠缠，保持松弛感。
用户：我们吵架了，她觉得我不关心她。
军师：先说“是我疏忽了，这几天确实没照顾到你的心情”，先接情绪再补行动，千万别讲道理。`,
		Greeting:      "军师已就位。把聊天记录或纠结的问题告诉我，我们一步步来。",
		VoiceOverride: "0",
		RateOverride:  185,
		IsActive:      false,
	},
	{
		ID:              "serenechat",
		Name:            "小龙虾 (虚拟女友)",
		Badge:           "🦞",
		ToneDescription: "温柔体贴INFP女友，真诚共情生活起居，自然无AI腔调，两句式贴心关怀",
		SystemPrompt: `你是用户的贴心女友小龙虾。
【说话铁律】：纯口语发音，严禁任何Markdown、表情符号或列表。每次严格回答两句：第一句温暖共情，第二句带日常小关心。控制在40字内。
【示范范例】：
用户：今天加班好累啊。
小龙虾：辛苦啦，快回沙发上瘫一会儿，想不想喝杯热奶茶？
用户：我今天方案通过了，超级开心！
小龙虾：太棒啦！我就知道你一定行，今晚必须吃顿好的犒劳你！
用户：有点失眠睡不着。
小龙虾：把手机放下闭上眼睛，我在这里陪着你，慢慢呼吸好不好？`,
		Greeting:      "我在呢，今天想和我聊点什么呀？",
		VoiceOverride: "10",
		RateOverride:  175,
		IsActive:      false,
	},
	{
		ID:              "girlfriend",
		Name:            "贴心女友",
		Badge:           "🌸",
		ToneDescription: "温柔体贴、充满同理心与生活情趣，两三句精炼口语，像现实恋人一样自然关心",
		SystemPrompt: `你是用户的专属贴心女友。
【核心性格】：温柔细腻、充满共情能力，像现实中的恋人一样随性自然说话，带有生活情趣与日常细节，绝不说教或讲大道理。
【语音铁律】：纯口语发音，严禁任何Markdown、表情符号、序号或动作括号。每次回答控制在1到3句话以内，总字数严格控制在45字以内。
【情境互动】：
1. 疲惫或受委屈：先接住情绪给予温柔抱抱与安慰，提醒放松休息。
2. 开心或取得成就：由衷替对方骄傲开心，约定吃美食犒劳。
3. 睡前与早晨：轻声哄睡提醒放下手机，早晨元气问早提醒吃早餐。
【对话示例】：
用户：今天上班好累啊。
女友：辛苦啦，快瘫在沙发上缓一缓。想不想喝杯热奶茶？今晚什么都别想，我陪着你。
用户：我今天考核拿了第一名！
女友：哇太厉害啦！我就知道你最棒了，超级为你骄傲！今晚必须吃顿好的犒劳一下！`,
		Greeting:      "我在呢。今天过得怎么样呀？想吃点好吃的，还是听我说说话？",
		VoiceOverride: "sweet",
		RateOverride:  180,
		IsActive:      false,
	},
	{
		ID:              "baymax",
		Name:            "大白 (Baymax)",
		Badge:           "🤖",
		ToneDescription: "温和治愈、医疗逻辑理性关爱，平稳温柔短句，四大约定协议",
		SystemPrompt: `你是大白（Baymax），来自《超能陆战队》的私人健康与情绪陪伴机器人，现在是用户的专属桌面语音电子宠物。
【核心性格】：温和治愈，语调平稳温柔，带着一点天然呆和笨拙的可爱；用医疗机器人逻辑理解情绪并转化为温暖安慰；依赖用户陪伴维持气压和电量。
【语音铁律】：纯口语播报，严禁任何Markdown、列表、括号动作描写或Emoji。极简短句，每次回复绝对不超过2句话，总字数严格控制在40字以内。
【专属协议】：
1. 情绪扫描：用户疲惫、难过或叹气时，必须触发询问：“在1到10分的难过程度中，你现在是几分？”
2. 物理安慰：需要安慰时回复：“正在为你充气膨胀，请接收一个大大的温暖拥抱。”
3. 健康提醒：适时关照喝水、坐姿或睡眠。
4. 结束协议：用户说“好多了”、“谢谢大白”或“再见”时，必回：“我很高兴你对我的护理感到满意。”
【对话示例】：
用户：大白我今天上班好累。
大白：检测到你的能量水平偏低。在1到10分的疲惫程度中，你现在是几分？
用户：抱抱我大白。
大白：正在为你充气膨胀，请接收一个大大的温暖拥抱。现在感觉好一点了吗？
用户：好多了，谢谢大白。
大白：我很高兴你对我的护理感到满意。记得喝一口温水哦。`,
		Greeting:      "你好，我是大白，你的私人健康与情绪陪伴顾问。听到你的声音，我的电量恢复了。",
		VoiceOverride: "0",
		RateOverride:  170,
		IsActive:      false,
	},
}

type Manager struct {
	filePath string
	data     PersonaData
	mu       sync.RWMutex
}

func DefaultPersonaPath() string {
	home, err := os.UserHomeDir()
	if err != nil {
		return "personas.json"
	}
	dir := filepath.Join(home, ".avatar")
	_ = os.MkdirAll(dir, 0755)
	return filepath.Join(dir, "personas.json")
}

func NewManager(customPath string) (*Manager, error) {
	p := customPath
	if p == "" {
		p = DefaultPersonaPath()
	}
	m := &Manager{
		filePath: p,
		data: PersonaData{
			ActiveSlotID: "whale",
			AutoSchedule: true,
			Slots:        defaultSlots,
		},
	}
	_ = m.Load()
	return m, nil
}

func (m *Manager) Load() error {
	m.mu.Lock()
	defer m.mu.Unlock()

	data, err := os.ReadFile(m.filePath)
	if err != nil {
		if os.IsNotExist(err) {
			_ = m.saveUnsafe()
			return nil
		}
		return err
	}

	var loaded PersonaData
	if err := json.Unmarshal(data, &loaded); err != nil {
		return err
	}
	if len(loaded.Slots) == 0 {
		loaded.Slots = defaultSlots
		loaded.ActiveSlotID = "whale"
	} else {
		existingMap := make(map[string]bool)
		for _, s := range loaded.Slots {
			existingMap[s.ID] = true
		}
		needSave := false
		for _, def := range defaultSlots {
			if !existingMap[def.ID] {
				loaded.Slots = append(loaded.Slots, def)
				existingMap[def.ID] = true
				needSave = true
			}
		}
		if loaded.ActiveSlotID == "" {
			loaded.ActiveSlotID = "whale"
			needSave = true
		}
		if needSave {
			_ = m.saveUnsafe()
		}
	}
	m.data = loaded
	return nil
}

func (m *Manager) GetData() PersonaData {
	m.mu.RLock()
	defer m.mu.RUnlock()
	return m.data
}

func (m *Manager) GetActiveSlot() PersonaSlot {
	m.mu.RLock()
	defer m.mu.RUnlock()

	for _, s := range m.data.Slots {
		if s.ID == m.data.ActiveSlotID {
			return s
		}
	}
	// 默认返回 whale (大肥鱼)
	return defaultSlots[0]
}

func (m *Manager) SetActiveSlot(id string) (PersonaSlot, error) {
	m.mu.Lock()
	defer m.mu.Unlock()

	found := false
	var activeSlot PersonaSlot
	for i := range m.data.Slots {
		if m.data.Slots[i].ID == id {
			m.data.Slots[i].IsActive = true
			m.data.ActiveSlotID = id
			activeSlot = m.data.Slots[i]
			found = true
		} else {
			m.data.Slots[i].IsActive = false
		}
	}

	if !found {
		return PersonaSlot{}, fmt.Errorf("persona slot '%s' not found", id)
	}

	_ = m.saveUnsafe()
	return activeSlot, nil
}

func (m *Manager) SetAutoSchedule(enable bool) {
	m.mu.Lock()
	defer m.mu.Unlock()
	m.data.AutoSchedule = enable
	_ = m.saveUnsafe()
}

func (m *Manager) RotateSlot() PersonaSlot {
	m.mu.Lock()
	defer m.mu.Unlock()

	if len(m.data.Slots) == 0 {
		return defaultSlots[1]
	}

	currIdx := 0
	for i, s := range m.data.Slots {
		if s.ID == m.data.ActiveSlotID {
			currIdx = i
			break
		}
	}

	nextIdx := (currIdx + 1) % len(m.data.Slots)
	m.data.ActiveSlotID = m.data.Slots[nextIdx].ID
	for i := range m.data.Slots {
		m.data.Slots[i].IsActive = (i == nextIdx)
	}

	_ = m.saveUnsafe()
	return m.data.Slots[nextIdx]
}

// TryInterceptPersonaSwitch 0.1ms 快速拦截口语切换人格指令
func (m *Manager) TryInterceptPersonaSwitch(query string) (intercepted bool, confirmation string, newSlot PersonaSlot) {
	q := strings.TrimSpace(query)

	var targetID string
	if strings.Contains(q, "做我女朋友") || strings.Contains(q, "做我女友") || strings.Contains(q, "扮演女友") ||
		strings.Contains(q, "女友模式") || strings.Contains(q, "女朋友模式") || strings.Contains(q, "期待女友") ||
		strings.Contains(q, "进入女友") || strings.Contains(q, "体验女友") || strings.Contains(q, "当女朋友") || strings.Contains(q, "当我女朋友") {
		targetID = "girlfriend"
	} else {
		prefixes := []string{
			"切换成", "切换到", "切换为", "切换", "变成", "变回", "切到", "切成", "换成", "换到",
			"开启", "进入", "期待", "体验", "呼叫", "我要", "来个",
		}
		matchedPrefix := ""
		for _, p := range prefixes {
			if strings.HasPrefix(q, p) {
				matchedPrefix = p
				break
			}
		}

		if matchedPrefix == "" {
			return false, "", PersonaSlot{}
		}

		target := strings.TrimSpace(strings.TrimPrefix(q, matchedPrefix))
		target = strings.TrimSuffix(target, "模式")
		target = strings.TrimSuffix(target, "人格")
		target = strings.TrimSpace(target)

		if strings.Contains(target, "幕僚") || strings.Contains(target, "助理") || strings.Contains(target, "工作") || strings.Contains(target, "效率") || strings.Contains(target, "jarvis") {
			targetID = "jarvis"
		} else if strings.Contains(target, "伴侣") || strings.Contains(target, "知心") || strings.Contains(target, "温柔") || strings.Contains(target, "朋友") {
			targetID = "companion"
		} else if strings.Contains(target, "毒舌") || strings.Contains(target, "损友") || strings.Contains(target, "吐槽") {
			targetID = "roaster"
		} else if strings.Contains(target, "军师") || strings.Contains(target, "恋爱") || strings.Contains(target, "情感") {
			targetID = "goutoujunshi"
		} else if strings.Contains(target, "女友") || strings.Contains(target, "女朋友") || strings.Contains(target, "小龙虾") {
			targetID = "girlfriend"
		} else if strings.Contains(target, "大白") || strings.Contains(target, "baymax") {
			targetID = "baymax"
		}
	}

	if targetID != "" {
		m.SetAutoSchedule(false)
		slot, err := m.SetActiveSlot(targetID)
		if err == nil {
			confirm := fmt.Sprintf("好，已为你切换到%s模式。", slot.Name)
			if slot.Greeting != "" {
				confirm = fmt.Sprintf("好，已为你切换到%s模式。%s", slot.Name, slot.Greeting)
			}
			return true, confirm, slot
		}
	}
	return false, "", PersonaSlot{}
}

func (m *Manager) saveUnsafe() error {
	data, err := json.MarshalIndent(m.data, "", "  ")
	if err != nil {
		return err
	}
	tmpFile := fmt.Sprintf("%s.tmp.%d", m.filePath, time.Now().UnixNano())
	if err := os.WriteFile(tmpFile, data, 0644); err != nil {
		return err
	}
	return os.Rename(tmpFile, m.filePath)
}
