#include <cassert>
#include <iostream>
#include <memory>
#include <vector>
#include <string>
#include <filesystem>
#include <thread>
#include <chrono>

#include "Harness.hpp"
#include "MemoryStore.hpp"
#include "ExplicitMemoryHandler.hpp"
#include "CloudBridge.hpp"
#include "MemoryExtractor.hpp"
#include "ConversationRouter.hpp"
#include "harness_c_api.h"
#include "platform/PosixFileSystem.hpp"
#include "platform/MockHttpClient.hpp"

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

    bool started = harness->Start();
    ASSERT_TRUE(started);

    // 1. 口语记忆指令提交
    harness->SubmitQuery("记住我喜欢喝冰美式");
    ASSERT_EQ(harness->GetMemoryStore()->GetProfile("preference", "drink"), "冰美式");

    // 2. 模拟打断 Barge-in
    harness->TriggerBargeIn();

    // 3. 停止并保存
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

    fs::remove_all(test_dir);
    std::cout << "[PASS] Pure C-API passed." << std::endl;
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

    std::cout << "\nALL 7 HARNESS TEST SUITES PASSED SUCCESSFULLY!\n";
}
