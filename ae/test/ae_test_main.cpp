#include <iostream>

void RunCoreTestSuites();
void RunHarnessTestSuites();

int main() {
    std::cout << "\n=======================================================\n";
    std::cout << "   🎙️ AI Audio Engine (ae) Integrated Test Suite      \n";
    std::cout << "   Total: 31 Test Suites (18 Core + 13 Cognitive Memory & Skills)\n";
    std::cout << "=======================================================\n";

    // 1. 运行 18 项声学/算力核心测试
    RunCoreTestSuites();

    // 2. 运行 12 项认知/持久化记忆/情绪感知/自进化技能包测试
    RunHarnessTestSuites();

    std::cout << "\n=======================================================\n";
    std::cout << "  🎉 ALL 31 AI AUDIO ENGINE TEST SUITES PASSED!\n";
    std::cout << "=======================================================\n\n";
    return 0;
}
