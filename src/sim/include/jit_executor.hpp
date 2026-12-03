#pragma once

#include <array>
#include <map>
#include <unordered_map>
#include <vector>

#include <asmjit/x86.h>

#include "base_interp_executor.hpp"

constexpr std::size_t kThresholdDefault = 0;

class AsmJitException : public std::exception {
public:
  asmjit::Error err;
  std::string message;
 
  AsmJitException(asmjit::Error err, const char* message) noexcept
    : err(err),
      message(message) {}
 
  const char* what() const noexcept override { 
    return message.c_str(); 
  }
};
 
class AsmjitErrorHandler : public asmjit::ErrorHandler {
public:
  void handle_error(asmjit::Error err, 
                    const char* message, 
                    asmjit::BaseEmitter* origin) override {
    throw AsmJitException(err, message);
  }
};

enum BlkExitCode : int {
  kExitSuccess,
  kSyscall,
  kMemoryFault,
  kExecutableWrite
};

struct MemoryAccessResult {
  MemoryFaultCode fault{};
  Word fault_addr{};
  std::array<Word, 2> executable_writes{};
  std::size_t write_count{};
};

class JitExecutor : public BaseInterpExecutor
{
public:
  JitExecutor(std::size_t threshold = kThresholdDefault);

  int run(bool count_instr = false) override;

private:
  using JitBlk = BlkExitCode (*)();

  struct JitCompilerData {
    JitCompilerData(asmjit::x86::Compiler& cc_);

    // call after function attached to cc
    void init(CpuState* cpu, MemoryAccessResult* result);

    asmjit::x86::Compiler& cc;

    asmjit::x86::Gp tmp1;
    asmjit::x86::Gp tmp2;
    asmjit::x86::Gp tmp3;

    // for PC folding optimization
    asmjit::x86::Gp pc_inc; 

    asmjit::x86::Gp access_addr;
    asmjit::Imm access_result;
    asmjit::x86::Gp pc_addr;
    asmjit::x86::Gp reg_file_addr;
  };

  struct BasicBlk {
    std::vector<Instr> instructions;
    std::size_t exec_cnt;
  };

  void handle_blk_on_exit(BlkExitCode blk_exit_code);

  void emit_memory_exit(const JitCompilerData& cdat);

  JitBlk translate(const BasicBlk& blk);

  void translate_instr(const Instr& inst,
                       const JitCompilerData& cdat);

#define DECLARE_TRANSLATE_FUNC_(cmd)                \
  void translate_##cmd(const Instr& inst,           \
                       const JitCompilerData& cdat)

  DECLARE_TRANSLATE_FUNC_(bdep);
  DECLARE_TRANSLATE_FUNC_(nor);
  DECLARE_TRANSLATE_FUNC_(cls);
  DECLARE_TRANSLATE_FUNC_(syscall);
  DECLARE_TRANSLATE_FUNC_(add);
  DECLARE_TRANSLATE_FUNC_(ssat);
  DECLARE_TRANSLATE_FUNC_(beq);
  DECLARE_TRANSLATE_FUNC_(ld);
  DECLARE_TRANSLATE_FUNC_(cbit);
  DECLARE_TRANSLATE_FUNC_(j);
  DECLARE_TRANSLATE_FUNC_(addi);
  DECLARE_TRANSLATE_FUNC_(jalr);
  DECLARE_TRANSLATE_FUNC_(st);
  DECLARE_TRANSLATE_FUNC_(stp);
  DECLARE_TRANSLATE_FUNC_(li);

#undef DECLARE_TRANSLATE_FUNC_

  void interpret(const BasicBlk& blk);

  BasicBlk prefetch_basic_block(Reg begin, Reg end);
  void invalidate_at(Word addr);

  asmjit::JitRuntime m_runtime;

  AsmjitErrorHandler m_err_handler;

  std::unordered_map<Reg, JitBlk>   m_bt_cache;
  std::unordered_map<Reg, BasicBlk> m_bb_cache;

  // Block boundaries: 
  // m_bbounds[blk_start_addr] = blk_end_addr
  std::map<Reg, Reg> m_bbounds;

  MemoryAccessResult m_access_result;
  std::size_t m_threshold;
};
