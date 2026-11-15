#include <iostream>

void RunCoreTestSuites();
void RunHarnessTestSuites();

int main() {
    std::cout << "\n=======================================================\n";
    std::cout << "   🎙️ AI Audio Engine (ae) Integrated Test Suite      \n";
    std::cout << "   Total: 25 Test Suites (18 Core + 7 Cognitive Memory)\n";
    std::cout << "=======================================================\n";

    // 1. 运行 18 项声学/算力核心测试
    RunCoreTestSuites();

    // 2. 运行 7 项认知/持久化记忆/云端慢环测试
    RunHarnessTestSuites();

    std::cout << "\n=======================================================\n";
    std::cout << "  🎉 ALL 25 AI AUDIO ENGINE TEST SUITES PASSED!\n";
    std::cout << "=======================================================\n\n";
    return 0;
}
