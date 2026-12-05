#include "interp_executor.hpp"

#include <utility>

#include "syscall.hpp"

int InterpExecutor::run(bool count_instr)
{  
  m_count_instr = count_instr;
  m_instr_count = 0;
  bool halted = false;
  int exit_code = 0;

  while (!halted) {
    try {
      if (m_mode == kLinear) {
        const auto instr = decode(fetch());
        record_instr();
        exec(instr);
      }
      else if (m_mode == kCached) {
        auto block = m_cache.find(pc());
        if (block == m_cache.end()) {
          BasicBlk decoded;
          const Reg start = prefetch_basic_block(decoded);
          block = m_cache.emplace(start, std::move(decoded)).first;
        }
        exec_block(block->second);
      }
    }
    catch (const SyscallTrap &trap) {
      SyscallRet ret = handle_syscall(trap);
      halted = ret.halted;
      exit_code = ret.exit_code;
    }
  }

  return exit_code;
}

Reg InterpExecutor::prefetch_basic_block(BasicBlk &blk)
{
  Reg pc_begin_blk = pc();
  Instr instr { .opc = Opcode::kUnknown };
  do {
    instr = decode(fetch());
    blk.push_back(instr);
    m_cpu->increment_pc(sizeof(Word));
  } while (!IS_CONTROL_INSTRUCTION(instr) && pc() % Memory::kPageSize != 0);
  m_cpu->set_pc(pc_begin_blk);
  return pc_begin_blk;
}

void InterpExecutor::exec_block(const BasicBlk& blk)
{
  for (const auto& instr : blk) {
    record_instr();
    exec(instr);
  }
}
