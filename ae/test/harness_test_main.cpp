#include <cassert>
#include <iostream>
#include <memory>
#include <vector>
#include <string>
#include <filesystem>
#include <fstream>
#include <thread>
#include <chrono>

#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <unistd.h>
#include <atomic>
#include <condition_variable>
#include <mutex>
#include "Harness.hpp"
#include "MemoryStore.hpp"
#include "ExplicitMemoryHandler.hpp"
#include "CloudBridge.hpp"
#include "MemoryExtractor.hpp"
#include "ConversationRouter.hpp"
#include "SkillRegistry.hpp"
#include "CharacterRegistry.hpp"
#include "EmotionPerceptor.hpp"
#include "EvolutionWorker.hpp"
#include "PostSpeechClerk.hpp"
#include "ReflectionWorker.hpp"
#include "harness_c_api.h"
#include "platform/PosixFileSystem.hpp"
#include "platform/MockHttpClient.hpp"
#include "platform/PosixHttpClient.hpp"
#include "HttpLlmEngine.hpp"
#include "ae.h"

namespace fs = std::filesystem;
using namespace avatar_harness;

#define ASSERT_TRUE(expr) \
    do { \
        if (!(expr)) { \
            std::cerr << "[FAIL] Line " << __LINE__ << ": " #expr " is false!\n"; \
            std::exit(1); \
        } \
    } while(0)

#define ASSERT_FALSE(expr) \
    do { \
        if ((expr)) { \
            std::cerr << "[FAIL] Line " << __LINE__ << ": " #expr " is true!\n"; \
            std::exit(1); \
        } \
    } while(0)

#define ASSERT_EQ(a, b) \
    do { \
        if ((a) != (b)) { \
            std::cerr << "[FAIL] Line " << __LINE__ << ": " #a " != " #b "\n"; \
            std::exit(1); \
        } \
    } while(0)

static std::string GetTempTestDir() {
    std::string dir = "/tmp/avatar_harness_test_" + std::to_string(std::chrono::system_clock::now().time_since_epoch().count());
    fs::create_directories(dir);
    return dir;
}

// ----------------------------------------------------------------------------
// Test 1: MemoryStore Persistence (JSON Serialization & Deserialization)
// ----------------------------------------------------------------------------
void TestMemoryStorePersistence() {
    std::cout << "=== Running Test: MemoryStore Persistence ===" << std::endl;

    std::string test_dir = GetTempTestDir();
    auto posix_fs = std::make_shared<PosixFileSystem>(test_dir);
    std::string mem_file = "test_memory.json";

    {
        MemoryStore store(posix_fs, mem_file);
        store.SetProfile("identity", "name", "张三");
        store.SetProfile("preference", "drink", "美式咖啡");
        store.AddFact("用户每天早晨 7 点起床");
        store.AddFact("用户喜欢在静音模式下对话");
        store.AddEpisode("明天下午三点高管会议", {"work", "meeting"});

        bool saved = store.Save();
        ASSERT_TRUE(saved);
        ASSERT_TRUE(posix_fs->FileExists(test_dir + "/" + mem_file));
    }

    // 从磁盘重新加载验证
    {
        MemoryStore store_reloaded(posix_fs, mem_file);
        bool loaded = store_reloaded.Load();
        ASSERT_TRUE(loaded);

        ASSERT_EQ(store_reloaded.GetProfile("identity", "name"), "张三");
        ASSERT_EQ(store_reloaded.GetProfile("preference", "drink"), "美式咖啡");

        auto facts = store_reloaded.GetAllFactTexts();
        ASSERT_EQ(facts.size(), 2);
        ASSERT_EQ(facts[0], "用户每天早晨 7 点起床");
        ASSERT_EQ(facts[1], "用户喜欢在静音模式下对话");

        auto episodes = store_reloaded.GetRecentEpisodes(5);
        ASSERT_EQ(episodes.size(), 1);
        ASSERT_EQ(episodes[0].summary, "明天下午三点高管会议");

        std::string prompt = store_reloaded.FormatMemoryPrompt();
        ASSERT_TRUE(prompt.find("张三") != std::string::npos);
        ASSERT_TRUE(prompt.find("美式咖啡") != std::string::npos);
    }

    fs::remove_all(test_dir);
    std::cout << "[PASS] MemoryStore Persistence passed." << std::endl;
}

// ----------------------------------------------------------------------------
// Test 2: ExplicitMemoryHandler (Oral Memory Interception)
// ----------------------------------------------------------------------------
void TestExplicitMemoryHandler() {
    std::cout << "=== Running Test: ExplicitMemoryHandler ===" << std::endl;

    std::string test_dir = GetTempTestDir();
    auto posix_fs = std::make_shared<PosixFileSystem>(test_dir);
    auto store = std::make_shared<MemoryStore>(posix_fs, "test_mem.json");
    ExplicitMemoryHandler handler(store);

    // 1. "记住我叫李四"
    MemoryCommandResult r1;
    bool ok1 = handler.TryHandle("记住我叫李四", r1);
    ASSERT_TRUE(ok1);
    ASSERT_EQ(r1.action, "add_profile");
    ASSERT_EQ(r1.category, "identity");
    ASSERT_EQ(r1.key, "name");
    ASSERT_EQ(r1.value, "李四");
    ASSERT_TRUE(r1.feedback_speech.find("李四") != std::string::npos);
    ASSERT_EQ(store->GetProfile("identity", "name"), "李四");

    // 2. "记住我爱喝拿铁"
    MemoryCommandResult r2;
    bool ok2 = handler.TryHandle("记住我爱喝拿铁", r2);
    ASSERT_TRUE(ok2);
    ASSERT_EQ(r2.action, "add_profile");
    ASSERT_EQ(r2.category, "preference");
    ASSERT_EQ(r2.key, "drink");
    ASSERT_EQ(r2.value, "拿铁");
    ASSERT_EQ(store->GetProfile("preference", "drink"), "拿铁");

    // 3. "帮我记一下明天下午开会"
    MemoryCommandResult r3;
    bool ok3 = handler.TryHandle("帮我记一下明天下午开会", r3);
    ASSERT_TRUE(ok3);
    ASSERT_EQ(r3.action, "add_episode");
    auto ep = store->GetRecentEpisodes(1);
    ASSERT_EQ(ep.size(), 1);
    ASSERT_EQ(ep[0].summary, "明天下午开会");

    // 4. "忘掉拿铁"
    MemoryCommandResult r4;
    bool ok4 = handler.TryHandle("忘掉关于拿铁的记忆", r4);
    ASSERT_TRUE(ok4);
    ASSERT_EQ(r4.action, "delete");
    ASSERT_EQ(store->GetProfile("preference", "drink"), "");

    // 5. "清除所有记忆"
    MemoryCommandResult r5;
    bool ok5 = handler.TryHandle("清除所有记忆", r5);
    ASSERT_TRUE(ok5);
    ASSERT_EQ(r5.action, "clear");
    ASSERT_EQ(store->GetAllFacts().size(), 0);
    ASSERT_EQ(store->GetAllProfiles().size(), 0);

    fs::remove_all(test_dir);
    std::cout << "[PASS] ExplicitMemoryHandler passed." << std::endl;
}

// ----------------------------------------------------------------------------
// Test 3: ConversationRouter (Intent & DST Routing)
// ----------------------------------------------------------------------------
void TestConversationRouter() {
    std::cout << "=== Running Test: ConversationRouter ===" << std::endl;

    ConversationRouter router;

    // 显式记忆
    auto d1 = router.DecideRoute("记住我叫王五");
    ASSERT_EQ(d1.route, ExecutionRoute::LOCAL_MEMORY);

    // 人设切换
    auto d2 = router.DecideRoute("切换成管家模式");
    ASSERT_EQ(d2.route, ExecutionRoute::LOCAL_PERSONA);

    // 动作指令
    auto d3 = router.DecideRoute("站起来");
    ASSERT_EQ(d3.route, ExecutionRoute::LOCAL_ACTION);

    // 确定性工具调用
    auto d4 = router.DecideRoute("帮我定明天早上七点的闹钟");
    ASSERT_EQ(d4.route, ExecutionRoute::LOCAL_TOOL);

    // 槽位缺失追问
    auto d5 = router.DecideRoute("帮我定闹钟");
    ASSERT_EQ(d5.route, ExecutionRoute::SLOT_MISSING);

    // 简单端侧对话
    auto d6 = router.DecideRoute("讲个笑话吧");
    ASSERT_EQ(d6.route, ExecutionRoute::EDGE_SLM);

    // 复杂长查询 -> 云端慢环
    auto d7 = router.DecideRoute("请编写一段完整的支持并发的Go语言代码并深度分析它的时空复杂度");
    ASSERT_EQ(d7.route, ExecutionRoute::CLOUD_GATEWAY);

    // 离线强制兜底端侧
    auto d8 = router.DecideRoute("请编写一段代码", true, true /* offline */);
    ASSERT_EQ(d8.route, ExecutionRoute::EDGE_SLM);

    std::cout << "[PASS] ConversationRouter passed." << std::endl;
}

// ----------------------------------------------------------------------------
// Test 4: CloudBridge Multi-Turn Chat & SSE Streaming
// ----------------------------------------------------------------------------
void TestCloudBridgeMultiTurn() {
    std::cout << "=== Running Test: CloudBridge Multi-Turn Chat ===" << std::endl;

    auto http = std::make_shared<MockHttpClient>();
    http->SetMockTokens({"今天", "天气", "晴朗", "，", "温度", "22", "度", "。"});

    // 创建仿真 pipeline
    std::string test_dir = GetTempTestDir();
    auto posix_fs = std::make_shared<PosixFileSystem>(test_dir);
    auto harness = std::make_shared<Harness>(posix_fs, http);
    harness->Init();

    auto bridge = harness->GetCloudBridge();

    // 1. 验证多轮 Payload 格式拼接
    std::vector<audio_agent::DialogueTurn> history;
    history.push_back({"你好", "你好呀！很高兴为你服务。", false, 1000});
    history.push_back({"我叫小明", "好的小明，我记住了。", false, 2000});

    std::vector<std::string> facts = {"小明喜欢喝绿茶"};
    std::string body = bridge->BuildRequestBody("今天天气如何", "你是小助手", history, facts, "【用户画像】小明");

    ASSERT_TRUE(body.find("\"role\": \"system\"") != std::string::npos);
    ASSERT_TRUE(body.find("小明喜欢喝绿茶") != std::string::npos);
    ASSERT_TRUE(body.find("我叫小明") != std::string::npos);
    ASSERT_TRUE(body.find("好的小明，我记住了。") != std::string::npos);
    ASSERT_TRUE(body.find("今天天气如何") != std::string::npos);

    // 2. 模拟发起云端流式请求
    bool started = bridge->ExecuteCloudTurnAsync("今天天气如何", "你是小助手", history, facts, "");
    ASSERT_TRUE(started);

    // 等待后台流完成
    std::this_thread::sleep_for(std::chrono::milliseconds(100));

    // 验证 Pipeline 记忆被正确更新为多轮
    auto turns = harness->GetPipeline()->GetActiveTurns();
    bool found = false;
    for (const auto& t : turns) {
        if (t.user_query == "今天天气如何") {
            found = true;
            break;
        }
    }
    ASSERT_TRUE(found);

    harness->Stop();
    fs::remove_all(test_dir);
    std::cout << "[PASS] CloudBridge Multi-Turn Chat passed." << std::endl;
}

// ----------------------------------------------------------------------------
// Test 5: MemoryExtractor (Async Extraction from Dialogue)
// ----------------------------------------------------------------------------
void TestMemoryExtractor() {
    std::cout << "=== Running Test: MemoryExtractor ===" << std::endl;

    std::string test_dir = GetTempTestDir();
    auto posix_fs = std::make_shared<PosixFileSystem>(test_dir);
    auto store = std::make_shared<MemoryStore>(posix_fs, "ext_mem.json");

    std::mutex cb_mtx;
    std::vector<std::string> extracted_facts;
    MemoryExtractor extractor(store, [&](const audio_agent::MemoryFact& fact) {
        std::lock_guard<std::mutex> lk(cb_mtx);
        extracted_facts.push_back(fact.fact_text);
    });
    extractor.Start();

    // 投递用户对话：流露出喜好
    extractor.EnqueueTurn("我最喜欢听周杰伦的青花瓷了", "周董的青花瓷确实非常经典。");

    // 等待后台线程异步抽取
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    extractor.Stop();

    {
        std::lock_guard<std::mutex> lk(cb_mtx);
        ASSERT_FALSE(extracted_facts.empty());
        ASSERT_TRUE(extracted_facts[0].find("周杰伦") != std::string::npos);
    }

    auto stored_facts = store->GetAllFactTexts();
    ASSERT_FALSE(stored_facts.empty());

    fs::remove_all(test_dir);
    std::cout << "[PASS] MemoryExtractor passed." << std::endl;
}

// ----------------------------------------------------------------------------
// Test 6: Harness End-to-End Lifecycle & Memory Rollback
// ----------------------------------------------------------------------------
void TestHarnessEndToEnd() {
    std::cout << "=== Running Test: Harness End-to-End Lifecycle ===" << std::endl;

    std::string test_dir = GetTempTestDir();
    auto posix_fs = std::make_shared<PosixFileSystem>(test_dir);
    auto http = std::make_shared<MockHttpClient>();

    // 预热存储一些事实
    {
        MemoryStore s(posix_fs, "harness_mem.json");
        s.SetProfile("identity", "city", "上海");
        s.AddFact("用户习惯使用耳机播报");
        s.Save();
    }

    HarnessConfig cfg;
    cfg.memory_file = "harness_mem.json";

    auto harness = std::make_shared<Harness>(posix_fs, http);
    bool inited = harness->Init(cfg);
    ASSERT_TRUE(inited);

    // 验证 core 运行时灌入了冷启动事实
    auto core_facts = harness->GetPipeline()->GetAllFacts();
    ASSERT_FALSE(core_facts.empty());
    ASSERT_EQ(core_facts[0], "用户习惯使用耳机播报");

    std::string last_tts_sentence;
    std::string completed_query;
    std::string completed_response;
    std::string action_name_rec;
    std::string action_dir_rec;
    float action_dist_rec = 0.0f;

    audio_agent::PipelineObserver obs;
    obs.on_tts_sentence_start = [&](const std::string& s) {
        last_tts_sentence = s;
    };
    obs.on_turn_completed = [&](const std::string& q, const std::string& a, bool) {
        completed_query = q;
        completed_response = a;
    };
    obs.on_action_command = [&](const std::string& act, const std::string& dir, float dist) {
        action_name_rec = act;
        action_dir_rec = dir;
        action_dist_rec = dist;
    };
    harness->SetObserver(obs);

    bool started = harness->Start();
    ASSERT_TRUE(started);

    auto wait_until = [](std::function<bool()> pred, int timeout_ms = 500) {
        auto start = std::chrono::steady_clock::now();
        while (!pred()) {
            if (std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now() - start).count() > timeout_ms) {
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
    };

    // 1. 口语显式记忆指令提交 ("记住我喜欢喝冰美式")
    harness->SubmitQuery("记住我喜欢喝冰美式");
    ASSERT_EQ(harness->GetMemoryStore()->GetProfile("preference", "drink"), "冰美式");
    wait_until([&]() { return !last_tts_sentence.empty(); });
    // 验证立即直出 TTS 播报安抚确认话术，而非重入 LLM 幻觉
    ASSERT_EQ(last_tts_sentence, "好的，我记下了，您喜欢喝冰美式。");
    ASSERT_EQ(completed_response, "好的，我记下了，您喜欢喝冰美式。");

    // 2. 运动学动作指令路由 ("向左移动两步")
    last_tts_sentence.clear();
    harness->SubmitQuery("向左移动两步");
    wait_until([&]() { return !last_tts_sentence.empty(); });
    ASSERT_EQ(action_name_rec, "move_left");
    ASSERT_EQ(action_dir_rec, "left");
    ASSERT_TRUE(std::abs(action_dist_rec - (-35.0f)) < 1e-4);
    ASSERT_EQ(last_tts_sentence, "好的，马上执行。");

    // 3. 显式记忆清空指令 ("清除所有记忆")
    last_tts_sentence.clear();
    harness->SubmitQuery("清除所有记忆");
    wait_until([&]() { return !last_tts_sentence.empty(); });
    ASSERT_EQ(last_tts_sentence, "好的，所有记忆已为您彻底清空。");
    ASSERT_TRUE(harness->GetMemoryStore()->GetProfile("preference", "drink").empty());
    ASSERT_TRUE(harness->GetPipeline()->GetAllFacts().empty());

    // 4. 重新记录并验证持久化
    harness->SubmitQuery("记住我喜欢喝冰美式");
    ASSERT_EQ(harness->GetMemoryStore()->GetProfile("preference", "drink"), "冰美式");

    // 5. 模拟打断 Barge-in
    harness->TriggerBargeIn();

    // 6. 停止并保存
    harness->Stop();

    // 验证落盘文件包含新加的偏好
    {
        MemoryStore reloaded(posix_fs, "harness_mem.json");
        reloaded.Load();
        ASSERT_EQ(reloaded.GetProfile("preference", "drink"), "冰美式");
    }
    fs::remove_all(test_dir);
    std::cout << "[PASS] Harness End-to-End passed." << std::endl;
}

// ----------------------------------------------------------------------------
// Test 7: Pure C-API (harness_c_api.h) Full Lifecycle
// ----------------------------------------------------------------------------
void TestHarnessCApi() {
    std::cout << "=== Running Test: Pure C-API (harness_c_api.h) ===" << std::endl;

    std::string test_dir = GetTempTestDir();

    harness_callbacks_t cbs{};
    harness_t* handle = harness_create(test_dir.c_str(), "http://127.0.0.1:8080/api/v1/chat/completions", "你是测试伴侣", &cbs);
    ASSERT_TRUE(handle != nullptr);

    bool started = harness_start(handle);
    ASSERT_TRUE(started);

    harness_submit_query(handle, "记住我叫赵六");
    harness_trigger_barge_in(handle);

    char* prompt = harness_get_memory_prompt(handle);
    ASSERT_TRUE(prompt != nullptr);
    ASSERT_TRUE(std::string(prompt).find("赵六") != std::string::npos);
    harness_free_string(prompt);

    char* facts_json = harness_get_all_facts_json(handle);
    ASSERT_TRUE(facts_json != nullptr);
    ASSERT_TRUE(std::string(facts_json).find("赵六") != std::string::npos);
    harness_free_string(facts_json);

    bool saved = harness_save_memory(handle);
    ASSERT_TRUE(saved);

    harness_stop(handle);
    harness_destroy(handle);


    // 验证 C ABI ae_chunker 动作标签剥离与事件派发
    std::string chunk_sent;
    std::string chunk_act;
    auto* chunker = ae_chunker_create(
        [](const char* s, void* u) { *static_cast<std::string*>(u) = s; },
        nullptr,
        &chunk_sent
    );
    ae_chunker_set_action_cb(
        chunker,
        [](const char* name, const char*, float, void* u) { *static_cast<std::string*>(u) = name; },
        &chunk_act
    );
    std::string test_tok = "[ACTION:waving] 你好呀！";
    ae_chunker_push(chunker, test_tok.c_str(), test_tok.size());
    ae_chunker_flush(chunker);
    ASSERT_EQ(chunk_act, "waving");
    ASSERT_TRUE(chunk_sent.find("你好呀") != std::string::npos);
    ASSERT_TRUE(chunk_sent.find("[ACTION") == std::string::npos);
    ae_chunker_destroy(chunker);

    // 验证 ae_arbitrate_action 与 ae_get_device_affinity_info C-API
    char* act_json = ae_arbitrate_action("翻个跟头跳一下");
    ASSERT_TRUE(act_json != nullptr);
    ASSERT_TRUE(std::string(act_json).find("\"action\":\"jump\"") != std::string::npos);
    ae_free_string(act_json);

    char* affinity_json = ae_get_device_affinity_info();
    ASSERT_TRUE(affinity_json != nullptr);
    ASSERT_TRUE(std::string(affinity_json).find("big_cores") != std::string::npos);
    ae_free_string(affinity_json);
    fs::remove_all(test_dir);
    std::cout << "[PASS] Pure C-API passed." << std::endl;
}

// ----------------------------------------------------------------------------
// Test 8: SkillRegistry & Dynamic Skill Engine (goutoujunshi integration)
// ----------------------------------------------------------------------------
void TestSkillRegistryAndDynamicSkills() {
    std::cout << "=== Running Test: SkillRegistry & Goutoujunshi Dynamic Skill Engine ===" << std::endl;

    auto posix_fs = std::make_shared<PosixFileSystem>();
    SkillRegistry registry(posix_fs);

    // 1. 扫描真实 assets/skills 目录，验证是否成功加载 goutoujunshi
    std::string skills_dir = "assets/skills";
    if (!fs::exists(skills_dir)) {
        skills_dir = "../../assets/skills"; // 处理在 build 目录下运行的情况
    }
    ASSERT_TRUE(fs::exists(skills_dir));

    size_t loaded = registry.DiscoverAndLoad(skills_dir);
    ASSERT_TRUE(loaded >= 2);
    ASSERT_TRUE(registry.HasSkill("goutoujunshi"));
    ASSERT_TRUE(registry.HasSkill("serenechat"));

    SkillManifest goutou;
    bool found = registry.GetSkill("goutoujunshi", goutou);
    ASSERT_TRUE(found);
    ASSERT_EQ(goutou.id, "goutoujunshi");
    ASSERT_EQ(goutou.name, "狗头军师");
    ASSERT_TRUE(!goutou.system_prompt.empty());
    ASSERT_TRUE(goutou.triggers.size() > 0);

    SkillManifest serene;
    bool found_serene = registry.GetSkill("serenechat", serene);
    ASSERT_TRUE(found_serene);
    ASSERT_EQ(serene.id, "serenechat");
    ASSERT_TRUE(serene.name.find("小龙虾") != std::string::npos);
    ASSERT_TRUE(!serene.edge_prompt.empty());

    // 2. 口语触发词嗅探测试 (Intent Interception)
    std::string matched1 = registry.MatchTrigger("帮我看下这段聊天记录怎么回");
    ASSERT_EQ(matched1, "goutoujunshi");

    std::string matched2 = registry.MatchTrigger("切到军师模式");
    ASSERT_EQ(matched2, "goutoujunshi");

    std::string matched_serene = registry.MatchTrigger("切到虚拟女友模式");
    ASSERT_EQ(matched_serene, "serenechat");

    std::string matched3 = registry.MatchTrigger("打开客厅的空调");
    ASSERT_EQ(matched3, "");

    // 3. 渐进式知识检索装配测试 (Progressive Disclosure)
    // 3.1 云端慢环: 全量知识库 RAG 检索
    std::string cloud_prompt = registry.AssembleSkillPrompt("goutoujunshi", "我们吵架了，该怎么化解", 1500, /*is_edge_slm=*/false);
    ASSERT_TRUE(cloud_prompt.find("你是用户的恋爱军师") != std::string::npos);
    ASSERT_TRUE(cloud_prompt.find("吵架") != std::string::npos);

    // 3.2 端侧快环 (3B 小模型专属): 极致蒸馏 (<300 Tokens, 含 Few-shot 与微锦囊)
    std::string edge_prompt = registry.AssembleSkillPrompt("goutoujunshi", "我们吵架了，该怎么化解", 200, /*is_edge_slm=*/true);
    ASSERT_TRUE(!goutou.edge_prompt.empty());
    ASSERT_TRUE(edge_prompt.find("你是随身恋爱军师") != std::string::npos);
    ASSERT_TRUE(edge_prompt.find("【微锦囊】") != std::string::npos);
    ASSERT_TRUE(edge_prompt.find("先认对方情绪") != std::string::npos);
    // 验证 Token 预算保护：总字节数在 1200 字节以内 (大约 <= 350 字 / <= 280 Tokens)
    ASSERT_TRUE(edge_prompt.size() < 1200);

    // 3.3 SereneChat 端侧快环 (3B 极速): 贴心关怀微规则
    std::string serene_edge = registry.AssembleSkillPrompt("serenechat", "今天加班好累啊", 200, /*is_edge_slm=*/true);
    ASSERT_TRUE(serene_edge.find("小龙虾") != std::string::npos);
    ASSERT_TRUE(serene_edge.find("【女友贴心】") != std::string::npos);
    ASSERT_TRUE(serene_edge.find("给温柔安慰") != std::string::npos);
    ASSERT_TRUE(serene_edge.size() < 1200);

    // 4. 同步至伴侣人格中枢 (Sync to CompanionPersonaManager)
    audio_agent::CompanionPersonaManager persona_mgr;
    registry.SyncToPersonaManager(persona_mgr);

    std::string confirmation;
    audio_agent::PersonaSlot new_slot;
    bool switched = persona_mgr.TryInterceptPersonaSwitch("切到恋爱军师", confirmation, new_slot);
    ASSERT_TRUE(switched);
    ASSERT_EQ(new_slot.id, "goutoujunshi");
    ASSERT_TRUE(confirmation.find("军师已上线") != std::string::npos);

    bool switched_serene = persona_mgr.TryInterceptPersonaSwitch("切换女友", confirmation, new_slot);
    ASSERT_TRUE(switched_serene);
    ASSERT_EQ(new_slot.id, "serenechat");

    // 5. C API 技能扩展测试
    std::string test_dir = GetTempTestDir();
    harness_callbacks_t cbs{};
    harness_t* handle = harness_create(test_dir.c_str(), "http://127.0.0.1:8080/api/v1/chat/completions", "你是测试伴侣", &cbs);
    ASSERT_TRUE(handle != nullptr);

    size_t c_loaded = harness_load_skills(handle, skills_dir.c_str());
    ASSERT_TRUE(c_loaded >= 2);
    ASSERT_TRUE(harness_get_skill_count(handle) >= 2);

    bool set_ok = harness_set_active_skill(handle, "serenechat");
    ASSERT_TRUE(set_ok);

    size_t reloaded = harness_reload_skills(handle);
    ASSERT_TRUE(reloaded >= 2);

    harness_destroy(handle);
    fs::remove_all(test_dir);

    std::cout << "[PASS] SkillRegistry & Dynamic Skill Engine passed all tests." << std::endl;
}

void TestCharacterRegistryAndSoulEngine() {
    std::cout << "=== Running Test: CharacterRegistry & Baymax Soul Engine ===" << std::endl;

    auto posix_fs = std::make_shared<PosixFileSystem>();
    CharacterRegistry registry(posix_fs);

    // 1. 扫描 assets/characters 目录
    std::string chars_dir = "assets/characters";
    if (!fs::exists(chars_dir)) {
        chars_dir = "../../assets/characters";
    }
    ASSERT_TRUE(fs::exists(chars_dir));

    size_t loaded = registry.DiscoverAndLoad(chars_dir);
    ASSERT_TRUE(loaded >= 7);
    ASSERT_TRUE(registry.HasCharacter("baymax"));
    ASSERT_TRUE(registry.HasCharacter("whale"));
    ASSERT_TRUE(registry.HasCharacter("girlfriend"));
    ASSERT_TRUE(registry.HasCharacter("aries_enfp"));
    ASSERT_TRUE(registry.HasCharacter("pisces_infj"));
    ASSERT_TRUE(registry.HasCharacter("aquarius_entp"));
    ASSERT_TRUE(registry.HasCharacter("taurus_istj"));
    CharacterManifest baymax;
    bool found = registry.GetCharacter("baymax", baymax);
    ASSERT_TRUE(found);
    ASSERT_EQ(baymax.id, "baymax");
    ASSERT_TRUE(baymax.name.find("大白") != std::string::npos);
    ASSERT_EQ(baymax.badge, "🤖");
    ASSERT_TRUE(!baymax.system_prompt.empty());
    ASSERT_TRUE(!baymax.edge_prompt.empty());
    ASSERT_TRUE(baymax.speech_rate == 0.95f);

    // 2. 口语触发词嗅探测试
    std::string match1 = registry.MatchTrigger("大白你在吗");
    ASSERT_EQ(match1, "baymax");

    std::string match2 = registry.MatchTrigger("切换大白模式");
    ASSERT_EQ(match2, "baymax");

    std::string match3 = registry.MatchTrigger("切到大肥鱼");
    ASSERT_EQ(match3, "whale");

    std::string match_gf = registry.MatchTrigger("切换女友模式");
    ASSERT_EQ(match_gf, "girlfriend");
    std::string match_aries = registry.MatchTrigger("切换白羊模式");
    ASSERT_EQ(match_aries, "aries_enfp");
    std::string match_pisces = registry.MatchTrigger("浅汐在吗");
    ASSERT_EQ(match_pisces, "pisces_infj");
    std::string match_aqua = registry.MatchTrigger("切到水瓶");
    ASSERT_EQ(match_aqua, "aquarius_entp");
    std::string match_taurus = registry.MatchTrigger("呼叫金牛");
    ASSERT_EQ(match_taurus, "taurus_istj");
    // 2.1 智能角色解析测试 (序号、名称、ID、关键词模糊匹配)
    CharacterManifest resolved;
    ASSERT_TRUE(registry.ResolveCharacter("浅汐", resolved));
    ASSERT_EQ(resolved.id, "pisces_infj");

    ASSERT_TRUE(registry.ResolveCharacter("大白", resolved));
    ASSERT_EQ(resolved.id, "baymax");

    ASSERT_TRUE(registry.ResolveCharacter("1", resolved));
    ASSERT_TRUE(!resolved.id.empty());

    ASSERT_TRUE(registry.ResolveCharacter("2", resolved));
    ASSERT_TRUE(!resolved.id.empty());

    ASSERT_TRUE(registry.ResolveCharacter("pisces_infj", resolved));
    ASSERT_EQ(resolved.id, "pisces_infj");

    ASSERT_TRUE(registry.ResolveCharacter("aries", resolved));
    ASSERT_EQ(resolved.id, "aries_enfp");

    ASSERT_FALSE(registry.ResolveCharacter("non_existent_xyz", resolved));
    ASSERT_FALSE(registry.ResolveCharacter("9999", resolved));

    // 3. 端侧 3B 小模型专属交互协议与微规则测试
    // 3.1 情绪扫描协议 (用户表达疲惫/难过)
    std::string prompt_scan = registry.AssembleCharacterPrompt("baymax", "大白我今天上班好累啊", /*is_edge_slm=*/true);
    ASSERT_TRUE(prompt_scan.find("【交互协议触发-情绪扫描】") != std::string::npos);
    ASSERT_TRUE(prompt_scan.find("1 到 10 分") != std::string::npos);
    ASSERT_TRUE(prompt_scan.size() < 1400);

    // 3.2 物理安慰模拟 (用户表达需要安慰/抱抱)
    std::string prompt_hug = registry.AssembleCharacterPrompt("baymax", "抱抱我大白", /*is_edge_slm=*/true);
    ASSERT_TRUE(prompt_hug.find("【交互协议触发-物理安慰】") != std::string::npos);
    ASSERT_TRUE(prompt_hug.find("充气膨胀") != std::string::npos);

    // 3.3 结束协议 (用户说好多了/谢谢)
    std::string prompt_end = registry.AssembleCharacterPrompt("baymax", "好多了，谢谢大白", /*is_edge_slm=*/true);
    ASSERT_TRUE(prompt_end.find("【交互协议触发-结束协议】") != std::string::npos);
    ASSERT_TRUE(prompt_end.find("我很高兴你对我的护理感到满意") != std::string::npos);

    // 4. 同步至伴侣人格中枢 (Sync to CompanionPersonaManager)
    audio_agent::CompanionPersonaManager persona_mgr;
    registry.SyncToPersonaManager(persona_mgr);

    std::string confirmation;
    audio_agent::PersonaSlot new_slot;
    bool switched = persona_mgr.TryInterceptPersonaSwitch("呼叫大白", confirmation, new_slot);
    ASSERT_TRUE(switched);
    ASSERT_EQ(new_slot.id, "baymax");
    ASSERT_TRUE(confirmation.find("电量恢复") != std::string::npos);
    bool switched_aries = persona_mgr.TryInterceptPersonaSwitch("切换白羊模式", confirmation, new_slot);
    ASSERT_TRUE(switched_aries);
    ASSERT_EQ(new_slot.id, "aries_enfp");
    ASSERT_TRUE(confirmation.find("小炽") != std::string::npos);

    bool switched_pisces = persona_mgr.TryInterceptPersonaSwitch("呼叫浅汐", confirmation, new_slot);
    ASSERT_TRUE(switched_pisces);
    ASSERT_EQ(new_slot.id, "pisces_infj");
    ASSERT_TRUE(confirmation.find("浅汐") != std::string::npos || confirmation.find("世界很吵") != std::string::npos);

    // 5. C API 扩展测试
    std::string test_dir = GetTempTestDir();
    harness_callbacks_t cbs{};
    harness_t* handle = harness_create(test_dir.c_str(), "http://127.0.0.1:8080/api/v1/chat/completions", "你是测试伴侣", &cbs);
    ASSERT_TRUE(handle != nullptr);

    size_t c_loaded = harness_load_characters(handle, chars_dir.c_str());
    ASSERT_TRUE(c_loaded >= 2);
    ASSERT_TRUE(harness_get_character_count(handle) >= 2);

    bool set_ok = harness_set_active_character(handle, "baymax");
    ASSERT_TRUE(set_ok);

    size_t reloaded = harness_reload_characters(handle);
    ASSERT_TRUE(reloaded >= 2);

    // 6. Soul-as-Host + Skill-as-Plugin 动态复合装配测试 (宿主大白 + 技能插件)
    ASSERT_TRUE(harness_set_active_character(handle, "baymax"));
    size_t s_loaded = harness_load_skills(handle, (fs::exists("assets/skills") ? "assets/skills" : "../../assets/skills"));
    ASSERT_TRUE(s_loaded >= 2);

    // 大白作为宿主，提问命中狗头军师触发词
    char* prompt_c = harness_assemble_prompt(handle, "大白，她只回了个‘哦’，这段聊天记录怎么回？", /*is_edge_slm=*/true);
    ASSERT_TRUE(prompt_c != nullptr);
    std::string combined_edge(prompt_c);
    harness_free_string(prompt_c);

    // 验证第一层 (Soul): 必须保留大白身份与口语铁律
    ASSERT_TRUE(combined_edge.find("你是大白（Baymax）") != std::string::npos);
    ASSERT_TRUE(combined_edge.find("两句以内") != std::string::npos);
    // 验证第二层 (Skill Plugin): 动态叠加狗头军师策略
    ASSERT_TRUE(combined_edge.find("【辅助技能策略参考 (goutoujunshi)】") != std::string::npos);
    ASSERT_TRUE(combined_edge.find("降低回复频率") != std::string::npos);
    // 验证角色锚定指示
    ASSERT_TRUE(combined_edge.find("请始终保持你的角色身份") != std::string::npos);
    ASSERT_TRUE(combined_edge.size() < 1600);

    harness_destroy(handle);
    fs::remove_all(test_dir);

    std::cout << "[PASS] CharacterRegistry & Baymax Soul Engine passed all tests." << std::endl;
}

void TestEmotionPerceptorAndProsodyFusion() {
    std::cout << "=== Running Test: EmotionPerceptor & Prosody Fusion ===" << std::endl;
    audio_agent::EmotionPerceptor perceptor;

    // 1. 模拟平静/中立
    std::vector<float> quiet_pcm(512, 0.001f);
    perceptor.ProcessAudioFrame(quiet_pcm.data(), static_cast<int32_t>(quiet_pcm.size()), false);
    perceptor.UpdateRecognizedText("今天天气怎么样", true);
    auto aff = perceptor.GetAffectiveState();
    ASSERT_EQ(aff.mood, audio_agent::MoodTag::NEUTRAL);
    ASSERT_TRUE(aff.valence >= -0.2f && aff.valence <= 0.2f);

    // 2. 模拟焦躁/愤怒 (高能量 + 抱怨关键词)
    perceptor.ResetTurn();
    std::vector<float> loud_pcm(512, 0.45f);
    for (int i = 0; i < 5; ++i) {
        perceptor.ProcessAudioFrame(loud_pcm.data(), static_cast<int32_t>(loud_pcm.size()), true);
    }
    perceptor.UpdateRecognizedText("烦死了！太慢了！", true);
    aff = perceptor.GetAffectiveState();
    ASSERT_TRUE(aff.mood == audio_agent::MoodTag::FRUSTRATED || aff.mood == audio_agent::MoodTag::ANGRY);
    ASSERT_TRUE(aff.valence < -0.5f);
    ASSERT_TRUE(aff.arousal > 0.7f);

    // 3. 模拟喜悦/感谢
    perceptor.ResetTurn();
    std::vector<float> normal_pcm(512, 0.15f);
    for (int i = 0; i < 5; ++i) {
        perceptor.ProcessAudioFrame(normal_pcm.data(), static_cast<int32_t>(normal_pcm.size()), true);
    }
    perceptor.UpdateRecognizedText("谢谢你，太棒了哈哈！", true);
    aff = perceptor.GetAffectiveState();
    ASSERT_TRUE(aff.mood == audio_agent::MoodTag::HAPPY || aff.mood == audio_agent::MoodTag::EXCITED);
    ASSERT_TRUE(aff.valence > 0.6f);

    // 4. 模拟连续打断 (Barge-in Behavior)
    perceptor.ResetTurn();
    perceptor.RecordBargeIn();
    perceptor.RecordBargeIn();
    aff = perceptor.GetAffectiveState();
    ASSERT_EQ(aff.mood, audio_agent::MoodTag::FRUSTRATED);
    ASSERT_EQ(aff.consecutive_barge_ins, 2);

    std::cout << "[PASS] EmotionPerceptor & Prosody Fusion passed." << std::endl;
}

void TestSkillDynamicPatchAndCuratorRollback() {
    std::cout << "=== Running Test: Skill Dynamic Patch & Curator Rollback ===" << std::endl;
    std::string test_dir = GetTempTestDir();
    std::string skill_dir = test_dir + "/goutoujunshi";
    fs::create_directories(skill_dir);

    std::string initial_skill_md = "---\nname: goutoujunshi\ndescription: 职场与博弈军师\nversion: 1.0.0\nmood_triggers: [\"FRUSTRATED\", \"ANXIOUS\"]\n---\n# 军师策略\n面对冷淡，绝不秒回。\n";
    {
        std::ofstream ofs(skill_dir + "/SKILL.md");
        ofs << initial_skill_md;
    }

    auto posix_fs = std::make_shared<PosixFileSystem>();
    SkillRegistry registry(posix_fs);
    ASSERT_EQ(registry.DiscoverAndLoad(test_dir), 1);
    ASSERT_TRUE(registry.HasSkill("goutoujunshi"));

    // 1. 验证 Compact Catalog
    std::string catalog = registry.GetCompactCatalogPrompt();
    ASSERT_TRUE(catalog.find("- goutoujunshi: 职场与博弈军师") != std::string::npos);

    // 2. 验证情绪敏感触发 (Mood Match)
    audio_agent::AffectiveState aff;
    aff.mood = audio_agent::MoodTag::FRUSTRATED;
    std::string matched = registry.MatchTriggerWithMood("我今天好难办", aff);
    ASSERT_EQ(matched, "goutoujunshi");

    // 3. 验证动态打补丁 (ApplySkillPatch)
    bool patched = registry.ApplySkillPatch("goutoujunshi", "面对冷淡，绝不秒回。", "面对冷淡，先静观其变，三思后行。", "纯口语铁律：静观其变。");
    ASSERT_TRUE(patched);

    // 验证 .bak 快照存在
    std::string bak_path = skill_dir + "/SKILL.md.bak";
    ASSERT_TRUE(posix_fs->FileExists(bak_path));
    ASSERT_TRUE(posix_fs->ReadFile(bak_path).find("绝不秒回") != std::string::npos);

    // 验证新文件已更新
    ASSERT_TRUE(posix_fs->ReadFile(skill_dir + "/SKILL.md").find("先静观其变") != std::string::npos);
    SkillManifest sm;
    ASSERT_TRUE(registry.GetSkill("goutoujunshi", sm));
    ASSERT_EQ(sm.version, "2.0.0");

    // 4. 验证防劣化策展器 (SkillCurator): 三振出局自动回滚快照
    bool rb1 = registry.RecordSkillOutcome("goutoujunshi", -0.4f, false);
    ASSERT_FALSE(rb1);
    bool rb2 = registry.RecordSkillOutcome("goutoujunshi", -0.5f, true);
    ASSERT_FALSE(rb2);
    bool rb3 = registry.RecordSkillOutcome("goutoujunshi", -0.35f, false);
    ASSERT_TRUE(rb3); // 触发三振出局自动回退！

    // 验证已自动回滚为原版本
    std::string reverted_content = posix_fs->ReadFile(skill_dir + "/SKILL.md");
    ASSERT_TRUE(reverted_content.find("绝不秒回") != std::string::npos);

    // 5. 验证自主创建新技能 (CreateEvolvedSkill)
    SkillManifest evolved_m;
    evolved_m.id = "evolved_meeting";
    evolved_m.name = "会议速记";
    evolved_m.description = "极速会议提炼";
    bool created = registry.CreateEvolvedSkill(evolved_m, "---\nname: evolved_meeting\ndescription: 极速会议提炼\n---\n提取Action items");
    ASSERT_TRUE(created);
    ASSERT_TRUE(registry.HasSkill("evolved_meeting"));

    // 6. 验证生命周期流转 (RunCuratorMaintenance)
    registry.GetSkill("evolved_meeting", evolved_m);
    evolved_m.last_used_timestamp_ms = 1000;
    evolved_m.is_evolved = true;
    registry.RegisterSkill(evolved_m);

    // 模拟 15 天后
    int64_t after_15_days = 1000 + 15LL * 24 * 3600 * 1000;
    registry.RunCuratorMaintenance(after_15_days);
    registry.GetSkill("evolved_meeting", evolved_m);
    ASSERT_EQ(evolved_m.status, "stale");

    // Stale 技能应自动移出 Compact Catalog
    std::string new_catalog = registry.GetCompactCatalogPrompt();
    ASSERT_TRUE(new_catalog.find("evolved_meeting") == std::string::npos);

    fs::remove_all(test_dir);
    std::cout << "[PASS] Skill Dynamic Patch & Curator Rollback passed." << std::endl;
}

void TestHonchoAffectiveProfileAndEvolutionWorker() {
    std::cout << "=== Running Test: Honcho Affective Profile & EvolutionWorker ===" << std::endl;
    std::string test_dir = GetTempTestDir();
    auto posix_fs = std::make_shared<PosixFileSystem>();

    // 1. 测试 MemoryStore 情感画像
    std::string mem_file = test_dir + "/memory.json";
    auto store = std::make_shared<MemoryStore>(posix_fs, mem_file);
    store->AddAntiPattern("不要对我说'你要冷静'");
    store->AddStressor("代码死锁Bug");
    store->AddSoothingAnchor("提到家里的小猫");
    store->Save();

    std::string aff_prompt = store->FormatAffectivePrompt();
    ASSERT_TRUE(aff_prompt.find("不要对我说'你要冷静'") != std::string::npos);
    ASSERT_TRUE(aff_prompt.find("代码死锁Bug") != std::string::npos);
    ASSERT_TRUE(aff_prompt.find("提到家里的小猫") != std::string::npos);

    // 重新加载验证序列化
    auto reload_store = std::make_shared<MemoryStore>(posix_fs, mem_file);
    reload_store->Load();
    auto prof = reload_store->GetAffectiveProfile();
    ASSERT_EQ(prof.anti_patterns.size(), 1);
    ASSERT_EQ(prof.stressors.size(), 1);
    ASSERT_EQ(prof.soothing_anchors.size(), 1);

    // 2. 测试 EvolutionWorker 启发式抽取与自进化闭环
    auto registry = std::make_shared<SkillRegistry>(posix_fs);
    registry->DiscoverAndLoad(test_dir);
    EvolutionWorker worker(store, registry, nullptr);
    worker.Start();

    // 投递用户纠错指令："以后遇到这种情况要先安抚情绪，禁止长篇大论"
    worker.EnqueueTurn(
        "以后遇到这种情况要先安抚情绪，禁止长篇大论",
        "收到，我记住了。",
        false,
        audio_agent::AffectiveState{},
        audio_agent::AffectiveState{}
    );

    // 留出后台线程消费时间
    std::this_thread::sleep_for(std::chrono::milliseconds(250));
    worker.Stop();

    // 验证陪伴型原则：不凭空新建零碎技能，而是沉淀进用户心智画像 (USER.md / AffectiveProfile)
    ASSERT_FALSE(registry->HasSkill("evolved_custom_rule"));
    std::string prompt_check = store->FormatAffectivePrompt();
    ASSERT_TRUE(prompt_check.find("先安抚情绪") != std::string::npos);
    fs::remove_all(test_dir);
    std::cout << "[PASS] Honcho Affective Profile & EvolutionWorker passed." << std::endl;
}
void TestPosixHttpClientAndHttpLlmEngine() {
    std::cout << "\n=== Running Test: PosixHttpClient & HttpLlmEngine ===" << std::endl;

    // 1. URL parsing test
    auto p1 = PosixHttpClient::ParseUrl("http://127.0.0.1:1234/v1/chat/completions");
    ASSERT_TRUE(p1.valid);
    ASSERT_EQ(p1.host, "127.0.0.1");
    ASSERT_EQ(p1.port, 1234);
    ASSERT_EQ(p1.path, "/v1/chat/completions");

    auto p2 = PosixHttpClient::ParseUrl("http://localhost:11434");
    ASSERT_TRUE(p2.valid);
    ASSERT_EQ(p2.host, "localhost");
    ASSERT_EQ(p2.port, 11434);
    ASSERT_EQ(p2.path, "/");

    auto p3 = PosixHttpClient::ParseUrl("http://[::1]:8080/api");
    ASSERT_TRUE(p3.valid);
    ASSERT_EQ(p3.host, "::1");
    ASSERT_EQ(p3.port, 8080);

    auto p4 = PosixHttpClient::ParseUrl("invalid-schema://foo");
    ASSERT_FALSE(p4.valid);

    // 2. HttpLlmEngine with Mock HTTP Client
    auto mock_http = std::make_shared<MockHttpClient>();
    mock_http->SetMockTokens({"嗨", "！", "我是", "小炽", "，", "准备", "出发", "！[ACTION:jumping]"});

    audio_agent::HttpLlmConfig cfg;
    cfg.base_url = "http://127.0.0.1:1234/v1";
    cfg.model = "qwen2.5-1.5b-instruct";
    cfg.fallback_to_rules = true;

    audio_agent::HttpLlmEngine engine(mock_http, cfg);
    std::ostringstream ss;
    std::string prompt = "<|im_start|>system\n你是小炽。<|im_end|>\n<|im_start|>user\n你好<|im_end|>\n<|im_start|>assistant\n";
    engine.ResponseStream(prompt, &ss);

    std::string resp = ss.str();
    ASSERT_TRUE(!resp.empty());
    ASSERT_TRUE(resp.find("小炽") != std::string::npos);

    // 3. Fallback rule generation across multiple turns
    audio_agent::HttpLlmConfig offline_cfg;
    offline_cfg.base_url = "http://127.0.0.1:9999/v1"; // unreachable
    offline_cfg.fallback_to_rules = true;
    auto dead_http = std::make_shared<PosixHttpClient>(100);
    audio_agent::HttpLlmEngine fallback_engine(dead_http, offline_cfg);

    std::ostringstream ss_greet;
    fallback_engine.ResponseStream("<|im_start|>user\n你好<|im_end|>\n", &ss_greet);
    ASSERT_TRUE(ss_greet.str().find("小炽") != std::string::npos);
    ASSERT_TRUE(ss_greet.str().find("你好") != std::string::npos || ss_greet.str().find("哈喽") != std::string::npos);

    std::ostringstream ss_name;
    fallback_engine.ResponseStream("<|im_start|>user\n怎么称呼<|im_end|>\n", &ss_name);
    ASSERT_TRUE(ss_name.str().find("叫我小炽") != std::string::npos || ss_name.str().find("小炽") != std::string::npos);

    // Different queries yield different replies
    ASSERT_TRUE(ss_greet.str() != ss_name.str());

    std::cout << "[PASS] PosixHttpClient & HttpLlmEngine passed." << std::endl;
}

// ----------------------------------------------------------------------------
// Test 14: Prompt Cache Friendly Assembly (4-Layer Separation)
// ----------------------------------------------------------------------------
void TestPromptCacheFriendlyAssembly() {
    std::cout << "=== Running Test: Prompt Cache Friendly 4-Layer Assembly ===" << std::endl;

    auto mock_http = std::make_shared<MockHttpClient>();
    CloudBridge bridge(mock_http, nullptr, CloudBridgeConfig{});

    std::string static_sys = "你是伴侣小炽，说话简短自然。";
    std::string profile = "【用户画像】: 叫张三";
    std::vector<audio_agent::DialogueTurn> history = {
        {"你好", "嗨！今天怎么样？", false, 1000}
    };

    TurnEnvelope env1;
    env1.exact_time_str = "2026-11-27 13:55";
    env1.relevant_facts = {"用户喝美式不加糖（原话：「我每天喝美式不加糖」）"};
    env1.reflection_hint = "用户今天有点累，语气更温柔些";

    TurnEnvelope env2;
    env2.exact_time_str = "2026-11-27 14:02";
    env2.relevant_facts = {"明天去杭州（原话：「明天要坐高铁去杭州」）"};
    env2.delivered_tools = {"[weather] 杭州明天小雨 16℃"};

    std::string body1 = bridge.BuildRequestBodyCacheFriendly("帮我点杯咖啡", static_sys, history, env1, profile);
    std::string body2 = bridge.BuildRequestBodyCacheFriendly("明天杭州天气呢", static_sys, history, env2, profile);

    // 验证 system message 字节级完全一致（不包含每轮易变事实/时间/提示）
    auto extract_sys = [](const std::string& body) {
        size_t p1 = body.find("{\"role\": \"system\"");
        size_t p2 = body.find("}", p1);
        return body.substr(p1, p2 - p1 + 1);
    };
    ASSERT_EQ(extract_sys(body1), extract_sys(body2));
    ASSERT_TRUE(extract_sys(body1).find("13:55") == std::string::npos);
    ASSERT_TRUE(extract_sys(body1).find("喝美式不加糖") == std::string::npos);

    // 验证瞬态信封只出现在最后的 user 消息中
    ASSERT_TRUE(body1.find("<turn_context>") != std::string::npos);
    ASSERT_TRUE(body1.find("喝美式不加糖") != std::string::npos);
    ASSERT_TRUE(body2.find("[weather] 杭州明天小雨 16℃") != std::string::npos);

    std::cout << "[PASS] Prompt Cache Friendly 4-Layer Assembly passed." << std::endl;
}

// ----------------------------------------------------------------------------
// Test 15: Evidence Memory (Raw Quote Check + .f32 Sidecar + Hybrid Retrieval)
// ----------------------------------------------------------------------------
void TestEvidenceMemoryAndSidecar() {
    std::cout << "=== Running Test: Evidence Memory & .f32 Vector Sidecar ===" << std::endl;

    std::string test_dir = GetTempTestDir();
    auto posix_fs = std::make_shared<PosixFileSystem>(test_dir);
    std::string mem_file = "evidence_memory.json";

    {
        MemoryStore store(posix_fs, mem_file);

        // 1. 幻觉原话应被拒收
        EvidenceItem bad_ev;
        bad_ev.claim = "用户喜欢吃榴莲";
        bad_ev.raw_quote = "我超爱吃榴莲";
        ASSERT_FALSE(store.AddEvidence(bad_ev, "我每天早上喝美式咖啡，不加糖。"));
        ASSERT_EQ(store.GetAllEvidences().size(), 0);

        // 2. 真实原话（含标点差异）应通过校验并写入 .f32 向量侧车
        EvidenceItem ev1;
        ev1.claim = "用户喝美式咖啡不加糖";
        ev1.raw_quote = "每天早上喝美式咖啡不加糖";
        ev1.tags = {"drink", "coffee"};
        ASSERT_TRUE(store.AddEvidence(ev1, "我每天早上喝美式咖啡，不加糖。", {1.0f, 0.0f, 0.0f}));

        EvidenceItem ev2;
        ev2.claim = "用户明天坐高铁去杭州";
        ev2.raw_quote = "明天要坐高铁去杭州出差";
        ev2.tags = {"travel", "hangzhou"};
        ASSERT_TRUE(store.AddEvidence(ev2, "对了，明天要坐高铁去杭州出差。", {0.0f, 1.0f, 0.0f}));

        ASSERT_EQ(store.GetAllEvidences().size(), 2);
        ASSERT_EQ(store.GetVectorDims(), 3);
        ASSERT_TRUE(store.Save());
        ASSERT_TRUE(posix_fs->FileExists(test_dir + "/" + mem_file + ".vectors.f32"));
    }

    // 重新加载并验证混合召回
    {
        MemoryStore reloaded(posix_fs, mem_file);
        ASSERT_TRUE(reloaded.Load());
        ASSERT_EQ(reloaded.GetAllEvidences().size(), 2);
        ASSERT_EQ(reloaded.GetVectorDims(), 3);

        // 向量指向 ev2 (杭州)
        auto res = reloaded.RetrieveRelevantEvidence("出差", 1, {0.0f, 1.0f, 0.0f});
        ASSERT_EQ(res.size(), 1);
        ASSERT_EQ(res[0].claim, "用户明天坐高铁去杭州");

        // 纯 BM25 降级召回 ev1 (咖啡)
        auto res_bm25 = reloaded.RetrieveRelevantEvidence("美式咖啡", 1);
        ASSERT_EQ(res_bm25.size(), 1);
        ASSERT_EQ(res_bm25[0].claim, "用户喝美式咖啡不加糖");
    }

    std::cout << "[PASS] Evidence Memory & .f32 Vector Sidecar passed." << std::endl;
}

// ----------------------------------------------------------------------------
// Test 16: PostSpeechClerk (Quote Check + Policy) & ReflectionWorker (SpeechDone)
// ----------------------------------------------------------------------------
void TestPostSpeechClerkAndReflection() {
    std::cout << "=== Running Test: PostSpeechClerk & ReflectionWorker ===" << std::endl;

    PostSpeechClerk clerk;
    clerk.RegisterTool("query_weather", ToolPolicy::AUTO, [](const std::string& args) {
        return "杭州明天小雨 16℃ (" + args + ")";
    });
    clerk.RegisterTool("send_email", ToolPolicy::CONFIRM, [](const std::string& args) {
        return "邮件已发送: " + args;
    });

    clerk.SetExtractor([](const std::string& /*uq*/, const std::string& /*ar*/) {
        return std::vector<ToolCallRequest>{
            {"query_weather", "{\"city\":\"杭州\"}", "帮我查下明天杭州天气"},
            {"send_email", "{\"to\":\"boss\"}", "帮我给老板发个请假邮件"} // 伪造原话，应被拦截
        };
    });

    // 1. 被打断或主动轮次应被忽略
    ASSERT_EQ(clerk.ProcessTurnSync({"t0", "帮我查下明天杭州天气", "好的", true, false}), 0);
    ASSERT_EQ(clerk.ProcessTurnSync({"t1", "帮我查下明天杭州天气", "好的", false, true}), 0);

    // 2. 正常轮次：weather 通过原话校验执行，伪造的 send_email 被拦截
    size_t accepted = clerk.ProcessTurnSync({"t2", "帮我查下明天杭州天气", "好呀，我帮你查一下", false, false});
    ASSERT_EQ(accepted, 1);
    ASSERT_EQ(clerk.GetRejectedQuoteCount(), 1);

    auto pending = clerk.GetPendingDeliveries();
    ASSERT_EQ(pending.size(), 1);
    ASSERT_EQ(pending[0].tool_name, "query_weather");
    ASSERT_TRUE(pending[0].result.find("杭州明天小雨") != std::string::npos);

    // 模拟 Barge-in 打断未传达 -> 仍在 pending 中；直到 MarkDelivered 才清除
    ASSERT_EQ(clerk.GetPendingDeliveries().size(), 1);
    clerk.MarkDelivered(pending[0].job_id);
    ASSERT_EQ(clerk.GetPendingDeliveries().size(), 0);

    // 3. ReflectionWorker 严格锚定 SpeechDone
    ReflectionWorker reflection;
    reflection.SetCustomThresholdMs(30000);
    std::string spoken;
    reflection.SetProactiveSpeakCallback([&](const std::string& text) { spoken = text; });
    reflection.SetEvaluator([](int64_t elapsed) {
        if (elapsed >= 30000) {
            return ReflectionDecision{ReflectionAction::SPEAK, "好久没说话啦，在忙什么呢？"};
        }
        return ReflectionDecision{ReflectionAction::SILENT, ""};
    });

    reflection.OnSpeechDone(100000);
    // 未超时不触发
    ASSERT_EQ(static_cast<int>(reflection.PollSilence(120000).action), static_cast<int>(ReflectionAction::SILENT));
    ASSERT_TRUE(spoken.empty());

    // 用户开嗓重置计时器
    reflection.OnUserSpeechStart();
    ASSERT_EQ(static_cast<int>(reflection.PollSilence(150000).action), static_cast<int>(ReflectionAction::SILENT));

    // 重新 SpeechDone 并超时 -> 触发主动关怀
    reflection.OnSpeechDone(200000);
    auto dec = reflection.PollSilence(235000);
    ASSERT_EQ(static_cast<int>(dec.action), static_cast<int>(ReflectionAction::SPEAK));
    ASSERT_EQ(spoken, "好久没说话啦，在忙什么呢？");

    std::cout << "[PASS] PostSpeechClerk & ReflectionWorker passed." << std::endl;
}

void TestPosixHttpSseAbortEdgeCacheAndCApi() {
    std::cout << "=== Running Test: PosixHttpClient SSE Abort, EDGE_SLM Cache Prefix, RollbackTokens & C ABI ===" << std::endl;

    // 1. Real loopback TCP SSE: header + body coalesced in a single write()
    {
        int srv = socket(AF_INET, SOCK_STREAM, 0);
        ASSERT_TRUE(srv >= 0);
        int reuse = 1;
        setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = 0;
        ASSERT_TRUE(bind(srv, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0);
        ASSERT_TRUE(listen(srv, 1) == 0);
        socklen_t alen = sizeof(addr);
        ASSERT_TRUE(getsockname(srv, reinterpret_cast<sockaddr*>(&addr), &alen) == 0);
        int port = ntohs(addr.sin_port);

        std::thread server_thread([srv]() {
            int cli = accept(srv, nullptr, nullptr);
            if (cli >= 0) {
                char reqbuf[1024];
                (void)recv(cli, reqbuf, sizeof(reqbuf), 0);
                const std::string resp =
                    "HTTP/1.1 200 OK\r\n"
                    "Content-Type: text/event-stream\r\n"
                    "Connection: close\r\n\r\n"
                    "data: {\"choices\":[{\"delta\":{\"content\":\"你好\"}}]}\n\n"
                    "data: {\"choices\":[{\"delta\":{\"content\":\"世界\"}}]}\n\n"
                    "data: [DONE]\n\n";
                (void)send(cli, resp.data(), resp.size(), 0);
                close(cli);
            }
            close(srv);
        });

        PosixHttpClient http(3000);
        std::string collected;
        int done_count = 0;
        int err_count = 0;
        bool ok = http.StreamSSE(
            "http://127.0.0.1:" + std::to_string(port) + "/v1/chat/completions",
            "{}",
            "{\"stream\":true}",
            [&](const std::string& tok) { collected += tok; },
            [&]() { done_count++; },
            [&](const std::string&) { err_count++; }
        );
        server_thread.join();
        ASSERT_TRUE(ok);
        ASSERT_EQ(collected, "你好世界");
        ASSERT_EQ(done_count, 1);
        ASSERT_EQ(err_count, 0);
    }

    // 2. Real loopback TCP SSE: stalled stream aborted mid-flight via AbortStream()
    {
        int srv = socket(AF_INET, SOCK_STREAM, 0);
        ASSERT_TRUE(srv >= 0);
        int reuse = 1;
        setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = 0;
        ASSERT_TRUE(bind(srv, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0);
        ASSERT_TRUE(listen(srv, 1) == 0);
        socklen_t alen = sizeof(addr);
        ASSERT_TRUE(getsockname(srv, reinterpret_cast<sockaddr*>(&addr), &alen) == 0);
        int port = ntohs(addr.sin_port);

        std::atomic<bool> stop_server{false};
        std::thread server_thread([srv, &stop_server]() {
            int cli = accept(srv, nullptr, nullptr);
            if (cli >= 0) {
                char reqbuf[1024];
                (void)recv(cli, reqbuf, sizeof(reqbuf), 0);
                const std::string resp =
                    "HTTP/1.1 200 OK\r\n"
                    "Content-Type: text/event-stream\r\n\r\n"
                    "data: {\"choices\":[{\"delta\":{\"content\":\"正在\"}}]}\n\n";
                (void)send(cli, resp.data(), resp.size(), 0);
                for (int i = 0; i < 100 && !stop_server.load(); ++i) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(20));
                }
                close(cli);
            }
            close(srv);
        });

        PosixHttpClient http(5000);
        std::atomic<bool> got_first{false};
        std::atomic<int> done_count{0};
        std::atomic<bool> stream_ok{true};
        auto t0 = std::chrono::steady_clock::now();

        std::thread client_thread([&]() {
            stream_ok.store(http.StreamSSE(
                "http://127.0.0.1:" + std::to_string(port) + "/v1/chat/completions",
                "{}",
                "{\"stream\":true}",
                [&](const std::string& tok) {
                    if (tok == "正在") got_first.store(true);
                },
                [&]() { done_count.fetch_add(1); },
                [&](const std::string&) {}
            ));
        });

        for (int i = 0; i < 100 && !got_first.load(); ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        ASSERT_TRUE(got_first.load());
        auto abort_t0 = std::chrono::steady_clock::now();
        http.AbortStream();
        client_thread.join();
        double abort_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - abort_t0).count();
        (void)t0;
        stop_server.store(true);
        server_thread.join();

        ASSERT_FALSE(stream_ok.load());
        ASSERT_EQ(done_count.load(), 0);
        ASSERT_TRUE(abort_ms < 400.0);
    }

    // 3. RollbackTokens UTF-8 token estimation (Chinese must not pass 3x byte count)
    {
        ASSERT_EQ(audio_agent::AudioAgentPipeline::EstimateTokenCount(""), 0u);
        std::string zh = "你好世界，今天天气真不错"; // 12 CJK/punct chars = 36 UTF-8 bytes
        ASSERT_EQ(zh.size(), 36u);
        size_t zh_tokens = audio_agent::AudioAgentPipeline::EstimateTokenCount(zh);
        ASSERT_EQ(zh_tokens, 12u);
        ASSERT_TRUE(zh_tokens < zh.size());
        ASSERT_EQ(audio_agent::AudioAgentPipeline::EstimateTokenCount("hello world"), 2u);
        ASSERT_EQ(audio_agent::AudioAgentPipeline::EstimateTokenCount("Hello 你好"), 3u);
    }

    // 4. EDGE_SLM 4-layer Cache-Friendly prefix stability + clean L1 history
    {
        class CaptureLlm : public audio_agent::ILlmEngine {
        public:
            std::mutex mtx;
            std::condition_variable cv;
            std::vector<std::string> prompts;
            size_t last_rollback_tokens{999999};
            bool WarmupPrefix(const std::string&) override { return true; }
            void RollbackTokens(size_t n) override { last_rollback_tokens = n; }
            void ResponseStream(const std::string& prompt, std::ostream* out) override {
                {
                    std::lock_guard<std::mutex> lk(mtx);
                    prompts.push_back(prompt);
                }
                cv.notify_all();
                if (out) {
                    *out << "好的，我记住了。";
                    out->flush();
                }
            }
        };
        class SilentTts : public audio_agent::ISpeechSynthesisEngine {
        public:
            bool SynthesizeStreaming(const std::string&, AudioChunkCallback cb) override {
                std::vector<float> pcm(480, 0.0f);
                return cb(pcm.data(), 480, 1.0f) != 0;
            }
            int32_t GetSampleRate() const override { return 24000; }
        };
        class NullPerception : public audio_agent::ISpeechPerceptionEngine {
        public:
            bool AcceptAudioChunk(const float*, int32_t) override { return false; }
            bool IsEndpointDetected() override { return false; }
            std::string GetRecognizedText(bool) override { return ""; }
            void Reset() override {}
        };

        std::string tmp_dir = "/tmp/avatar_edge_cache_test_" + std::to_string(getpid());
        fs::remove_all(tmp_dir);
        auto pfs = std::make_shared<PosixFileSystem>(tmp_dir);
        auto http = std::make_shared<MockHttpClient>();
        auto llm = std::make_shared<CaptureLlm>();
        auto pipe = std::make_shared<audio_agent::AudioAgentPipeline>(
            std::make_shared<NullPerception>(), llm, std::make_shared<SilentTts>()
        );
        Harness harness(pfs, http, pipe);
        HarnessConfig cfg;
        cfg.app_data_dir = tmp_dir;
        cfg.cloud_enabled = false;
        cfg.is_offline = true;
        ASSERT_TRUE(harness.Init(cfg));
        ASSERT_TRUE(harness.Start());

        harness.SubmitQuery("今天有点累");
        {
            std::unique_lock<std::mutex> lk(llm->mtx);
            llm->cv.wait_for(lk, std::chrono::milliseconds(1000), [&]() { return llm->prompts.size() >= 1; });
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(60));

        // Add a dynamic fact between turns; static system prefix must remain byte-identical!
        pipe->AddFact("用户喜欢喝冰美式咖啡");
        harness.SubmitQuery("我想喝咖啡");
        {
            std::unique_lock<std::mutex> lk(llm->mtx);
            llm->cv.wait_for(lk, std::chrono::milliseconds(1000), [&]() { return llm->prompts.size() >= 2; });
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(60));

        ASSERT_EQ(llm->prompts.size(), 2u);
        auto extract_sys = [](const std::string& p) {
            size_t end = p.find("<|im_end|>");
            return end == std::string::npos ? std::string() : p.substr(0, end);
        };
        ASSERT_EQ(extract_sys(llm->prompts[0]), extract_sys(llm->prompts[1]));
        ASSERT_TRUE(llm->prompts[1].find("用户喜欢喝冰美式咖啡") != std::string::npos);
        ASSERT_TRUE(extract_sys(llm->prompts[1]).find("用户喜欢喝冰美式咖啡") == std::string::npos);

        // L1 history must stay clean (no TurnEnvelope tags persisted in user_query)
        auto turns = pipe->GetActiveTurns();
        ASSERT_TRUE(!turns.empty());
        for (const auto& t : turns) {
            ASSERT_TRUE(t.user_query.find("本轮动态上下文") == std::string::npos);
        }

        harness.Stop();
        fs::remove_all(tmp_dir);
    }

    // 5. C ABI: ae_abi_version() & audio_agent_pipeline_fail_cloud_turn()
    {
        ASSERT_EQ(ae_abi_version(), 1u);
        int barge_in_count = 0;
        audio_agent_callbacks_t cbs{};
        cbs.on_barge_in = [](const char*, void* ud) {
            (*static_cast<int*>(ud))++;
        };
        cbs.user_data = &barge_in_count;
        audio_agent_pipeline_t* h = audio_agent_pipeline_create("测试助手", &cbs);
        ASSERT_TRUE(h != nullptr);
        ASSERT_TRUE(audio_agent_pipeline_start(h));
        audio_agent_pipeline_start_cloud_turn(h, "测试网络中断");
        audio_agent_pipeline_push_cloud_token(h, "未成句", strlen("未成句"));
        audio_agent_pipeline_fail_cloud_turn(h);
        ASSERT_EQ(barge_in_count, 0);
        ASSERT_EQ(audio_agent_pipeline_get_state(h), AUDIO_AGENT_STATE_LISTENING);
        audio_agent_pipeline_stop(h);
        audio_agent_pipeline_destroy(h);
    }

    std::cout << "[PASS] PosixHttpClient SSE Abort, EDGE_SLM Cache Prefix, RollbackTokens & C ABI passed." << std::endl;
}

void RunHarnessTestSuites() {
    std::cout << "=======================================================\n";
    std::cout << "  Avatar Harness C++ Multi-Turn & Memory Unit Tests    \n";
    std::cout << "=======================================================\n\n";

    TestMemoryStorePersistence();
    TestExplicitMemoryHandler();
    TestConversationRouter();
    TestCloudBridgeMultiTurn();
    TestMemoryExtractor();
    TestHarnessEndToEnd();
    TestHarnessCApi();
    TestSkillRegistryAndDynamicSkills();
    TestCharacterRegistryAndSoulEngine();
    TestEmotionPerceptorAndProsodyFusion();
    TestSkillDynamicPatchAndCuratorRollback();
    TestHonchoAffectiveProfileAndEvolutionWorker();
    TestPosixHttpClientAndHttpLlmEngine();
    TestPromptCacheFriendlyAssembly();
    TestEvidenceMemoryAndSidecar();
    TestPostSpeechClerkAndReflection();
    TestPosixHttpSseAbortEdgeCacheAndCApi();

    std::cout << "\nALL 17 HARNESS TEST SUITES PASSED SUCCESSFULLY!\n";
}
