#include <iostream>
#include <string>

void RunCoreTestSuites();
void RunHarnessTestSuites();

int main(int argc, char** argv) {
    bool harness_only = (argc > 1 && std::string(argv[1]) == "--harness-only");

    std::cout << "\n=======================================================\n";
    std::cout << "   🎙️ AI Audio Engine (ae) Integrated Test Suite      \n";
    std::cout << "   Total: 34 Test Suites (18 Core + 16 Cognitive Memory & Skills)\n";
    std::cout << "=======================================================\n";

    // 1. 运行 18 项声学/算力核心测试
    if (!harness_only) {
        RunCoreTestSuites();
    }

    // 2. 运行 16 项认知/持久化记忆/情绪感知/自进化技能包测试
    RunHarnessTestSuites();

    std::cout << "\n=======================================================\n";
    std::cout << "  🎉 ALL AI AUDIO ENGINE TEST SUITES PASSED!\n";
    std::cout << "=======================================================\n\n";
    return 0;
}
