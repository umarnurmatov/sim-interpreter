#include <gtest/gtest.h>

#include <string>

#include "interp_executor.hpp"
#include "jit_executor.hpp"
#include "loader.hpp"
#include "thread_executor.hpp"

namespace {

class InstructionTest : public testing::TestWithParam<std::string> {
 protected:
  void run_program(BaseExecutor& executor) {
    const std::string path = TEST_BUILD_DIR "/test_" + GetParam() + ".o";
    ASSERT_EQ(Loader::load_elf(&executor, path), 0) << path;
    EXPECT_EQ(executor.run(), 0) << path;
  }
};

TEST_P(InstructionTest, Interpreter) {
  InterpExecutor executor{InterpExecutor::kLinear};
  run_program(executor);
}

TEST_P(InstructionTest, Cached) {
  InterpExecutor executor{InterpExecutor::kCached};
  run_program(executor);
}

TEST_P(InstructionTest, Threaded) {
  ThreadExecutor executor;
  run_program(executor);
}

TEST_P(InstructionTest, Jit) {
  JitExecutor executor{0};
  run_program(executor);
}

INSTANTIATE_TEST_SUITE_P(
    Programs, InstructionTest,
    testing::Values("fibonacci", "bdep", "add", "nor", "cls", "ssat", "cbit",
                    "addi", "li", "beq", "j", "jalr", "ld", "st", "stp",
                    "syscall"),
    [](const testing::TestParamInfo<std::string>& info) { return info.param; });

}  // namespace
