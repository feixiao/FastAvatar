#include "Harness.hpp"
#include "SherpaOnnxPerceptionEngine.hpp"
#include "MockCloudLlmEngine.hpp"

namespace avatar_harness {

class DefaultTtsSynthesisEngine : public audio_agent::ISpeechSynthesisEngine {
public:
    bool SynthesizeStreaming(const std::string&, AudioChunkCallback callback) override {
        std::vector<float> pcm(480, 0.0f);
        return callback(pcm.data(), static_cast<int32_t>(pcm.size()), 1.0f) != 0;
    }
    int32_t GetSampleRate() const override { return 24000; }
};

Harness::Harness(
    std::shared_ptr<IFileSystem> fs,
    std::shared_ptr<IHttpClient> http,
    std::shared_ptr<audio_agent::AudioAgentPipeline> pipeline,
    std::shared_ptr<IAudioDevice> audio_device
) : fs_(std::move(fs)),
    http_(std::move(http)),
    pipeline_(std::move(pipeline)),
    audio_device_(std::move(audio_device)) {

    // 若未传入底层 pipeline，创建默认 pipeline 实例
    if (!pipeline_) {
        auto perception = std::make_shared<audio_agent::SherpaOnnxPerceptionEngine>();
        auto llm = std::make_shared<audio_agent::MockCloudLlmEngine>();
        auto tts = std::make_shared<DefaultTtsSynthesisEngine>();
        pipeline_ = std::make_shared<audio_agent::AudioAgentPipeline>(perception, llm, tts);
    }
}

Harness::~Harness() {
    Stop();
}

bool Harness::Init(const HarnessConfig& config) {
    config_ = config;

    // 1. 初始化持久化存储
    memory_store_ = std::make_shared<MemoryStore>(fs_, config_.memory_file);
    memory_store_->Load();

    // 2. 将持久化事实批量灌入 core 运行时 L3 事实库
    if (pipeline_) {
        pipeline_->InjectFacts(memory_store_->GetAllFacts());

        // 监听 core 运行时间接生成的 L3 事实 (如闲暇归纳 L2->L3)，实时落盘
        pipeline_->SetOnFactAdded([this](const audio_agent::MemoryFact& fact) {
            if (memory_store_) {
                memory_store_->AddFact(fact.fact_text, fact.created_at_ms);
                memory_store_->Save();
            }
        });
    }

    // 3. 初始化口语显式记忆指令处理器
    memory_handler_ = std::make_shared<ExplicitMemoryHandler>(memory_store_);

    // 4. 初始化云端多轮桥接器
    cloud_bridge_ = std::make_shared<CloudBridge>(http_, pipeline_, config_.cloud_config);

    // 5. 初始化异步记忆抽取器 (并在抽取到新事实时即时同步给 core)
    memory_extractor_ = std::make_shared<MemoryExtractor>(
        memory_store_,
        [this](const audio_agent::MemoryFact& fact) {
            if (pipeline_) {
                pipeline_->AddFact(fact.fact_text);
            }
        }
    );

    // 6. 初始化对话状态跟踪与多轮路由器
    router_ = std::make_shared<ConversationRouter>();

    // 7. 初始化技能注册中枢并扫描加载外部技能包
    skill_registry_ = std::make_shared<SkillRegistry>(fs_);
    if (!config_.skills_dir.empty()) {
        skill_registry_->DiscoverAndLoad(config_.skills_dir);
        if (pipeline_) {
            skill_registry_->SyncToPersonaManager(pipeline_->GetPersonaManager());
        }
    }

    // 8. 初始化角色灵魂注册中枢并扫描加载角色包
    character_registry_ = std::make_shared<CharacterRegistry>(fs_);
    if (!config_.characters_dir.empty()) {
        character_registry_->DiscoverAndLoad(config_.characters_dir);
        if (pipeline_) {
            character_registry_->SyncToPersonaManager(pipeline_->GetPersonaManager());
        }
    }

    // 9. 配置 PipelineObserver 级联回调
    audio_agent::PipelineObserver obs = observer_;
    auto user_on_turn_completed = obs.on_turn_completed;

    obs.on_turn_completed = [this, user_on_turn_completed](
        const std::string& user_query,
        const std::string& assistant_response,
        bool was_interrupted
    ) {
        // 自动入队触发异步记忆提取
        if (memory_extractor_) {
            memory_extractor_->EnqueueTurn(user_query, assistant_response, was_interrupted);
        }
        if (user_on_turn_completed) {
            user_on_turn_completed(user_query, assistant_response, was_interrupted);
        }
    };

    pipeline_->SetObserver(obs);

    if (!config_.system_prompt.empty()) {
        pipeline_->SetSystemPrompt(config_.system_prompt);
    }

    return true;
}

bool Harness::Start() {
    if (is_running_.load(std::memory_order_acquire)) return true;
    is_running_.store(true, std::memory_order_release);

    if (memory_extractor_) {
        memory_extractor_->Start();
    }

    if (pipeline_) {
        return pipeline_->Start();
    }
    return true;
}

void Harness::Stop() {
    if (cloud_bridge_) {
        cloud_bridge_->Abort();
    }

    if (memory_extractor_) {
        memory_extractor_->Stop();
    }

    if (pipeline_) {
        pipeline_->Stop();
    }

    if (is_running_.load(std::memory_order_acquire)) {
        is_running_.store(false, std::memory_order_release);
        SaveMemory();
    }
}

std::string Harness::AssembleCombinedPrompt(const std::string& query, bool is_edge_slm) const {
    if (!pipeline_) return "";

    auto active_slot = pipeline_->GetPersonaManager().GetActiveSlot();
    std::string char_id = active_slot.id;
    std::string prompt;

    // 1. 第一层：宿主灵魂 (Soul Layer)
    // 优先从 CharacterRegistry 获取角色基底；若未注册则从 PersonaSlot 或系统默认回退
    if (character_registry_ && character_registry_->HasCharacter(char_id)) {
        prompt = character_registry_->AssembleCharacterPrompt(char_id, query, is_edge_slm);
    } else if (skill_registry_ && skill_registry_->HasSkill(char_id)) {
        prompt = skill_registry_->AssembleSkillPrompt(char_id, query, is_edge_slm ? 200 : 1500, is_edge_slm);
    } else {
        prompt = pipeline_->GetMemory().GetSystemPrompt();
        if (prompt.empty()) {
            prompt = active_slot.system_prompt;
        }
    }

    // 2. 第二层：动态外挂技能叠加 (Skill Plugin Layer)
    if (skill_registry_) {
        std::string matched_skill = skill_registry_->MatchTrigger(query);
        // 如果命中外部技能且该技能不是当前角色本我
        if (!matched_skill.empty() && matched_skill != char_id) {
            size_t budget = is_edge_slm ? 250 : 1200;
            std::string skill_snippet = skill_registry_->ExtractSkillAdvice(matched_skill, query, budget, is_edge_slm);
            if (!skill_snippet.empty()) {
                if (is_edge_slm) {
                    prompt += "\n\n【辅助技能策略参考 (" + matched_skill + ")】:\n" + skill_snippet +
                              "\n重要指示：请始终保持你的角色身份、语气与字数铁律输出该建议。";
                } else {
                    prompt += "\n\n【外部领域技能知识库参考 (" + matched_skill + ")】:\n" + skill_snippet +
                              "\n注意：请始终以你当前的角色身份与说话风格组织语言，严禁跳出角色。";
                }
            }
        }
    }

    return prompt;
}

void Harness::SubmitQuery(const std::string& query) {
    if (query.empty() || !pipeline_) return;

    // 1. 路由器判定执行流向
    auto decision = router_->DecideRoute(query, config_.cloud_enabled, config_.is_offline);

    // 2. 命中显式口语记忆指令 ("记住我叫小明"、"忘掉关于咖啡的记忆")
    if (decision.route == ExecutionRoute::LOCAL_MEMORY) {
        MemoryCommandResult res;
        if (memory_handler_->TryHandle(query, res)) {
            // 同步给 pipeline 运行时内存
            pipeline_->GetMemory().AddTurn(query, res.feedback_speech, false);
            // 立即送 TTS 播报确认语音
            pipeline_->SubmitUserQuery(query); // 触发内部状态流转
            return;
        }
    }

    // 3. 命中云端大模型慢环 (携带完整多轮对话历史与相关事实)
    if (decision.route == ExecutionRoute::CLOUD_GATEWAY) {
        auto history = pipeline_->GetActiveTurns();
        auto relevant_facts = pipeline_->GetMemory().RetrieveRelevantFacts(query, 3);
        std::string profile_prompt = memory_store_ ? memory_store_->FormatMemoryPrompt() : "";

        // 动态装配宿主灵魂与外挂技能复合 Prompt
        std::string sys_prompt = AssembleCombinedPrompt(query, /*is_edge_slm=*/false);

        cloud_bridge_->ExecuteCloudTurnAsync(query, sys_prompt, history, relevant_facts, profile_prompt);
        return;
    }

    // 4. 端侧 SLM 快环或系统指令 (若处于角色/技能模式，注入专为 3B 深度蒸馏的复合 Prompt 与交互协议)
    if (decision.route == ExecutionRoute::EDGE_SLM) {
        std::string edge_prompt = AssembleCombinedPrompt(query, /*is_edge_slm=*/true);
        pipeline_->GetMemory().SetSystemPrompt(edge_prompt);
    }
    pipeline_->SubmitUserQuery(query);
}

void Harness::TriggerBargeIn() {
    if (cloud_bridge_) {
        cloud_bridge_->Abort();
    }
    if (pipeline_) {
        pipeline_->TriggerBargeIn();
    }
}

size_t Harness::PushMicPcm(const float* data, size_t count) {
    if (!pipeline_) return 0;
    return pipeline_->PushMicAudio(data, count);
}

size_t Harness::PullSpeakerPcm(float* dest, size_t count) {
    if (!pipeline_) return 0;
    return pipeline_->PullSpeakerAudio(dest, count);
}

size_t Harness::GetSpeakerAvailableSamples() const {
    if (!pipeline_) return 0;
    return pipeline_->GetSpeakerAvailableSamples();
}

bool Harness::SaveMemory() {
    if (!memory_store_) return false;
    return memory_store_->Save();
}

bool Harness::LoadMemory() {
    if (!memory_store_) return false;
    bool ok = memory_store_->Load();
    if (ok && pipeline_) {
        pipeline_->InjectFacts(memory_store_->GetAllFacts());
    }
    return ok;
}

void Harness::SetObserver(audio_agent::PipelineObserver observer) {
    observer_ = std::move(observer);
    if (pipeline_) {
        pipeline_->SetObserver(observer_);
    }
}

} // namespace avatar_harness
