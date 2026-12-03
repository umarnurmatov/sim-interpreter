#include <gtest/gtest.h>

#include <initializer_list>
#include <utility>

#include "jit_executor.hpp"

namespace {

constexpr Word immediate(Word opcode, Word dest, Word base, Word value)
{
  return (opcode << 26) | (base << 21) | (dest << 16) | value;
}

constexpr Word li(Word dest, Word value)
{
  return immediate(Isa::kOpcodeLi, dest, 0, value);
}

constexpr Word jump(Word addr)
{
  return (Word{Isa::kOpcodeJ} << 26) | (addr / sizeof(Word));
}

constexpr Word store_pair(Word first, Word second, Word base) {
  return (Word{Isa::kOpcodeStp} << 26) | (base << 21) | (first << 16) |
         (second << 11);
}

class TestJit : public JitExecutor {
public:
  using JitExecutor::JitExecutor;

  CpuState& cpu() { return *m_cpu; }

  void load_code(Word addr, std::initializer_list<Word> words)
  {
    load_bytes(addr, reinterpret_cast<const char*>(words.begin()),
               words.size() * sizeof(Word));
  }
};

class JitMemoryTest : public testing::TestWithParam<std::size_t> {};

TEST_P(JitMemoryTest, ReplacesTheNextInstructionInTheRunningBlock)
{
  TestJit jit(GetParam());
  jit.set_page_permissions(0, {true, true, true});
  jit.load_code(
      0, {immediate(Isa::kOpcodeSt, 1, 2, 0), li(0, 1), Isa::kOpcodeSyscall});
  jit.cpu().set_reg(1, li(0, 42));
  jit.cpu().set_reg(2, sizeof(Word));
  jit.cpu().set_reg(Isa::x8, Isa::kSyscallExit);

  EXPECT_EQ(jit.run(true), 42);
  EXPECT_EQ(jit.instr_count(), 3u);
}

TEST_P(JitMemoryTest, InvalidatesTheBlockContainingAnInteriorWrite)
{
  TestJit jit(GetParam());
  jit.set_page_permissions(0, {true, true, true});
  jit.load_code(0, {immediate(Isa::kOpcodeSt, 1, 2, 0), jump(16)});
  jit.load_code(16, {li(0, 1), li(0, 2), li(0, 3), Isa::kOpcodeSyscall});
  jit.cpu().set_reg(Isa::x8, Isa::kSyscallExit);
  for (std::size_t i = 0; i <= GetParam(); ++i) {
    jit.set_entry(16);
    ASSERT_EQ(jit.run(), 3);
  }
  jit.set_entry(20);
  ASSERT_EQ(jit.run(), 3);
  jit.set_entry(16);
  ASSERT_EQ(jit.run(), 3);

  jit.set_entry(0);
  jit.cpu().set_reg(1, li(0, 42));
  jit.cpu().set_reg(2, 24);
  EXPECT_EQ(jit.run(), 42);
}

TEST_P(JitMemoryTest, InvalidatesTheFirstStoreWhenTheSecondStoreFaults)
{
  TestJit jit(GetParam());
  constexpr Word page = Memory::kPageSize;
  constexpr Word last_word = page - sizeof(Word);
  jit.set_page_permissions(0, {true, true, true});
  jit.set_page_permissions(page, {true, false, true});
  jit.load_code(0, {li(0, 27), store_pair(1, 2, 3), Isa::kOpcodeSyscall});
  jit.load_code(32, {Isa::kOpcodeSyscall});
  jit.load_code(last_word, {jump(32), Isa::kOpcodeSyscall});
  jit.cpu().set_reg(Isa::x8, Isa::kSyscallExit);
  for (std::size_t i = 0; i <= GetParam(); ++i) {
    jit.set_entry(last_word);
    ASSERT_EQ(jit.run(), 0);
  }

  jit.set_entry(0);
  jit.cpu().set_reg(1, li(0, 42));
  jit.cpu().set_reg(2, li(0, 99));
  jit.cpu().set_reg(3, last_word);
  try {
    jit.run();
    FAIL() << "Expected the second store to fault";
  } catch (const MemoryFault& fault) {
    EXPECT_EQ(fault.code(), MemoryFaultCode::PermissionDenied);
    EXPECT_EQ(fault.address(), page);
    EXPECT_EQ(jit.cpu().pc(), sizeof(Word));
  }
  EXPECT_EQ(jit.cpu().mem().load(page), Isa::kOpcodeSyscall);

  jit.set_entry(last_word);
  EXPECT_EQ(jit.run(), 42);
}

TEST_P(JitMemoryTest, InvalidatesBothBlocksWrittenByAStorePair) {
  TestJit jit(GetParam());
  constexpr Word first = 16;
  constexpr Word second = first + sizeof(Word);
  constexpr Word first_target = 32;
  constexpr Word second_target = 40;
  jit.set_page_permissions(0, {true, true, true});
  jit.load_code(0, {store_pair(1, 2, 3), Isa::kOpcodeSyscall});
  jit.load_code(first, {Isa::kOpcodeSyscall, Isa::kOpcodeSyscall});
  jit.load_code(first_target, {li(0, 42), Isa::kOpcodeSyscall});
  jit.load_code(second_target, {li(0, 99), Isa::kOpcodeSyscall});
  jit.cpu().set_reg(Isa::x8, Isa::kSyscallExit);

  for (Word addr : {first, second}) {
    for (std::size_t i = 0; i <= GetParam(); ++i) {
      jit.set_entry(addr);
      ASSERT_EQ(jit.run(), 0);
    }
  }

  jit.cpu().set_reg(1, jump(first_target));
  jit.cpu().set_reg(2, jump(second_target));
  jit.cpu().set_reg(3, first);
  jit.set_entry(0);
  ASSERT_EQ(jit.run(), 0);

  jit.set_entry(first);
  EXPECT_EQ(jit.run(), 42);
  jit.set_entry(second);
  EXPECT_EQ(jit.run(), 99);
}

TEST_P(JitMemoryTest, ReportsLoadFaultWithoutChangingTheDestination)
{
  TestJit jit(GetParam());
  jit.set_page_permissions(0, {true, false, true});
  jit.load_code(
      0, {li(0, 27), immediate(Isa::kOpcodeLd, 0, 1, 0), Isa::kOpcodeSyscall});

  for (const auto& [address, code] : {
           std::pair{Word{1}, MemoryFaultCode::Misaligned},
           std::pair{Word{Isa::kRamSize}, MemoryFaultCode::OutOfBounds}}) {
    jit.set_entry(0);
    jit.cpu().set_reg(1, address);
    try {
      jit.run();
      FAIL() << "Expected the load to fault";
    } catch (const MemoryFault& fault) {
      EXPECT_EQ(fault.code(), code);
      EXPECT_EQ(fault.address(), address);
      EXPECT_EQ(jit.cpu().pc(), sizeof(Word));
      EXPECT_EQ(jit.cpu().get_reg(0), 27);
    }
  }
}

INSTANTIATE_TEST_SUITE_P(Thresholds, JitMemoryTest, testing::Values(0, 1));

}
