#include "jit_executor.hpp"

#include <iostream>
#include <stdexcept>

#include "asmjit/core/code_holder.h"
#include "asmjit/x86/x86_operand.h"

#include "bitops.hpp"
#include "cpu_state.hpp"
#include "syscall.hpp"


JitExecutor::JitExecutor(std::size_t threshold)
  : m_threshold{ threshold }
{
}

JitExecutor::JitCompilerData::JitCompilerData(asmjit::x86::Compiler& cc_)
  : cc{ cc_ }
{
}

void JitExecutor::JitCompilerData::init(CpuState* cpu)
{
  tmp1 = cc.new_gp32();
  tmp2 = cc.new_gp32();
  tmp3 = cc.new_gp32();

  pc_inc = cc.new_gp32();

  pc_addr       = cc.new_gp_ptr();
  reg_file_addr = cc.new_gp_ptr();

  asmjit::Imm reg_file_addr_imm = 
    asmjit::imm(reinterpret_cast<std::size_t>(&cpu->get_reg(0)));

  asmjit::Imm pc_addr_imm = 
    asmjit::imm(reinterpret_cast<std::size_t>(&cpu->pc()));

  cc.mov(pc_inc, 0);

  cc.mov(pc_addr,       pc_addr_imm);
  cc.mov(reg_file_addr, reg_file_addr_imm);
}

int JitExecutor::run()
{
  bool halted = false;
  int exit_code = 0;

  while (!halted) {
    try {
      auto bt_cache_it = m_bt_cache.find(pc());
      if (bt_cache_it != m_bt_cache.end()) {
        handle_blk_on_exit(bt_cache_it->second());
        continue;
      }

      auto bb_cache_it = m_bb_cache.find(pc());

      if (bb_cache_it == m_bb_cache.end()) {
        BasicBlk blk;
        prefetch_basic_block(blk);
        bb_cache_it = m_bb_cache.insert({ pc(), blk }).first;
      }

      if (bb_cache_it->second.exec_cnt >= m_threshold) {
        JitBlk blk = translate(bb_cache_it->second);
        m_bt_cache[pc()] = blk;
        handle_blk_on_exit(blk());
      }
      else {
        bb_cache_it->second.exec_cnt++;
        interpret(bb_cache_it->second);
      }
    }
    catch (const SyscallTrap& trap) {
      SyscallRet ret = handle_syscall(trap);
      exit_code = ret.exit_code;
      halted = ret.halted;
    }
  }

  return exit_code;
}

void JitExecutor::handle_blk_on_exit(BlkExitCode blk_exit_code)
{
  switch (blk_exit_code) {
    case kExitSuccess: break;
    case kSyscall: {
      SyscallTrap trap {};
      trap.num = m_cpu->get_reg(Isa::x8);
      for (std::size_t i = 0; i < Isa::kSyscallArgCnt; ++i)
        trap.args[i] = m_cpu->get_reg(i);
      throw trap;
    }
    case kMemoryFault:
      throw std::runtime_error("memory: guest access fault");

    default: break;
  }
}

JitExecutor::JitBlk JitExecutor::translate(const BasicBlk& blk)
{
  std::cout << "translating block" << std::endl;
  asmjit::CodeHolder code; 
  code.init(m_runtime.environment(), 
            m_runtime.cpu_features());
  code.set_error_handler(&m_err_handler);

  asmjit::x86::Compiler cc{ &code };

  JitCompilerData compiler_dat{ cc };

  cc.add_func(asmjit::FuncSignature::build<BlkExitCode>());
  compiler_dat.init(m_cpu);

  for (const auto& instr : blk.instructions)
    translate_instr(instr, compiler_dat);

  if (!IS_CONTROL_INSTRUCTION(blk.instructions.back())) {
    cc.add(asmjit::x86::dword_ptr(compiler_dat.pc_addr), compiler_dat.pc_inc);
    cc.mov(compiler_dat.tmp1, kExitSuccess);
    cc.ret(compiler_dat.tmp1);
  }

  cc.end_func();
  cc.finalize();

  JitBlk fn = nullptr;

  asmjit::Error runtime_err = m_runtime.add(&fn, &code);
  if (runtime_err != asmjit::Error::kOk) {
    throw std::runtime_error(
      asmjit::stringify_error(runtime_err));
  }

  return fn;
}

#define CASE_TRANSLATE_INSTR_(cmd)                    \
  {                                                   \
    translate_##cmd(inst, cdat);                      \
    break;                                            \
  }

void JitExecutor::translate_instr(const Instr& inst,
                                  const JitCompilerData& cdat)
{
  switch(inst.opc) {
    case Opcode::kBdep:    CASE_TRANSLATE_INSTR_(bdep);
    case Opcode::kNor:     CASE_TRANSLATE_INSTR_(nor);
    case Opcode::kCls:     CASE_TRANSLATE_INSTR_(cls);
    case Opcode::kSyscall: CASE_TRANSLATE_INSTR_(syscall);
    case Opcode::kAdd:     CASE_TRANSLATE_INSTR_(add);
    case Opcode::kSsat:    CASE_TRANSLATE_INSTR_(ssat);
    case Opcode::kBeq:     CASE_TRANSLATE_INSTR_(beq);
    case Opcode::kLd:     CASE_TRANSLATE_INSTR_(memory);
    case Opcode::kCbit:    CASE_TRANSLATE_INSTR_(cbit);
    case Opcode::kJ:       CASE_TRANSLATE_INSTR_(j);
    case Opcode::kAddi:    CASE_TRANSLATE_INSTR_(addi);
    case Opcode::kJalr:    CASE_TRANSLATE_INSTR_(jalr);
    case Opcode::kSt:     CASE_TRANSLATE_INSTR_(memory);
    case Opcode::kStp:     CASE_TRANSLATE_INSTR_(memory);
    case Opcode::kLi:      CASE_TRANSLATE_INSTR_(li);
    default:
      throw std::runtime_error("exec: unknown instr");
      break;
  }
}

#undef CASE_TRANSLATE_INSTR_

#define OPC_TO_INT_(opc) \
  (static_cast<std::uint8_t>(opc))

#define REG_TO_DWORD_PTR_(reg) \
  asmjit::x86::dword_ptr(cdat.reg_file_addr, reg * sizeof(Reg))

#define PC_TO_DWORD_PTR_ \
  asmjit::x86::dword_ptr(cdat.pc_addr)

void JitExecutor::translate_bdep(const Instr& inst,
                                 const JitCompilerData& cdat)
{
  cdat.cc.mov(cdat.tmp1, REG_TO_DWORD_PTR_(inst.f1));
  cdat.cc.mov(cdat.tmp2, REG_TO_DWORD_PTR_(inst.f2));
  cdat.cc.pdep(cdat.tmp3, cdat.tmp2, cdat.tmp1);
  cdat.cc.mov(REG_TO_DWORD_PTR_(inst.f3), cdat.tmp3);

  cdat.cc.add(cdat.pc_inc, sizeof(Word));
}

void JitExecutor::translate_nor(const Instr& inst,
                                const JitCompilerData& cdat)
{
  cdat.cc.mov(cdat.tmp1, REG_TO_DWORD_PTR_(inst.f2));
  cdat.cc.mov(cdat.tmp2, REG_TO_DWORD_PTR_(inst.f3));
  cdat.cc.or_(cdat.tmp1, cdat.tmp2);
  cdat.cc.not_(cdat.tmp1);
  cdat.cc.mov(REG_TO_DWORD_PTR_(inst.f1), cdat.tmp1);

  cdat.cc.add(cdat.pc_inc, sizeof(Word));
}

void JitExecutor::translate_cls(const Instr& inst,
                                const JitCompilerData& cdat)
{
  cdat.cc.mov(cdat.tmp1, REG_TO_DWORD_PTR_(inst.f1));
  cdat.cc.not_(cdat.tmp1);
  cdat.cc.lzcnt(cdat.tmp1, cdat.tmp1);
  cdat.cc.mov(REG_TO_DWORD_PTR_(inst.f2), cdat.tmp1);

  cdat.cc.add(cdat.pc_inc, sizeof(Word));
}

void JitExecutor::translate_syscall(const Instr& inst,
                                    const JitCompilerData& cdat)
{
  cdat.cc.mov(cdat.tmp3, PC_TO_DWORD_PTR_);
  cdat.cc.add(cdat.tmp3, cdat.pc_inc);
  cdat.cc.add(cdat.tmp3, sizeof(Word));
  cdat.cc.mov(PC_TO_DWORD_PTR_, cdat.tmp3);

  cdat.cc.mov(cdat.tmp1, kSyscall); 
  cdat.cc.ret(cdat.tmp1);
}

void JitExecutor::translate_add(const Instr& inst,
                                const JitCompilerData& cdat)
{
  cdat.cc.mov(cdat.tmp1, REG_TO_DWORD_PTR_(inst.f2));
  cdat.cc.mov(cdat.tmp2, REG_TO_DWORD_PTR_(inst.f3));
  cdat.cc.add(cdat.tmp1, cdat.tmp2);
  cdat.cc.mov(REG_TO_DWORD_PTR_(inst.f1), cdat.tmp1);

  cdat.cc.add(cdat.pc_inc, sizeof(Word));
}

void JitExecutor::translate_ssat(const Instr& inst,
                                const JitCompilerData& cdat)
{
  // if (inst.f3 == 0 || inst.f3 >= Isa::kWordWidth)
  //   throw std::runtime_error("translate_ssat: invalid saturation width");

  const auto magnitude = std::int32_t{1} << (inst.f3 - 1);
  const auto lower = -magnitude;
  const auto upper = magnitude - 1;

  // just dissasembled sng_satr()
  cdat.cc.mov(cdat.tmp1, REG_TO_DWORD_PTR_(inst.f1));
  cdat.cc.mov(cdat.tmp2, lower);
  cdat.cc.cmp(cdat.tmp1, cdat.tmp2);
  cdat.cc.cmovl(cdat.tmp1, cdat.tmp2);
  cdat.cc.mov(cdat.tmp3, upper);
  cdat.cc.cmp(cdat.tmp1, cdat.tmp3);
  cdat.cc.cmovg(cdat.tmp1, cdat.tmp3);
  cdat.cc.mov(REG_TO_DWORD_PTR_(inst.f2), cdat.tmp1);

  cdat.cc.add(cdat.pc_inc, sizeof(Word));
}

void JitExecutor::translate_beq(const Instr& inst,
                                const JitCompilerData& cdat)
{
  Word ofst = sgn_extend(
    inst.f3 << 2,
    kInstrEnc[OPC_TO_INT_(Opcode::kBeq)].f3.width + 2);

  asmjit::Label branch_taken = cdat.cc.new_label();
  
  // propagated increase of PC
  cdat.cc.mov(cdat.tmp3, PC_TO_DWORD_PTR_);
  cdat.cc.add(cdat.tmp3, cdat.pc_inc);

  cdat.cc.mov(cdat.tmp1, REG_TO_DWORD_PTR_(inst.f1));
  cdat.cc.mov(cdat.tmp2, REG_TO_DWORD_PTR_(inst.f2));
  cdat.cc.cmp(cdat.tmp1, cdat.tmp2);
  cdat.cc.je(branch_taken);

  cdat.cc.add(cdat.tmp3, sizeof(Word));
  cdat.cc.mov(PC_TO_DWORD_PTR_, cdat.tmp3);
  cdat.cc.mov(cdat.tmp1, kExitSuccess);
  cdat.cc.ret(cdat.tmp1);

  cdat.cc.bind(branch_taken);
  
  cdat.cc.add(cdat.tmp3, ofst);
  cdat.cc.mov(PC_TO_DWORD_PTR_, cdat.tmp3);
  cdat.cc.mov(cdat.tmp1, kExitSuccess);
  cdat.cc.ret(cdat.tmp1);
}

void JitExecutor::translate_cbit(const Instr& inst,
                                 const JitCompilerData& cdat)
{
  cdat.cc.mov(cdat.tmp1, REG_TO_DWORD_PTR_(inst.f2));
  cdat.cc.and_(cdat.tmp1, ~(Word{1} << inst.f3)); // clr bit
  cdat.cc.mov(REG_TO_DWORD_PTR_(inst.f1), cdat.tmp1);

  cdat.cc.add(cdat.pc_inc, sizeof(Word));
}

void JitExecutor::translate_j(const Instr& inst,
                              const JitCompilerData& cdat)
{
  // propagated increase of PC
  cdat.cc.mov(cdat.tmp1, PC_TO_DWORD_PTR_);
  cdat.cc.add(cdat.tmp1, cdat.pc_inc);

  cdat.cc.and_(cdat.tmp1, 0xf0000000);
  cdat.cc.or_(cdat.tmp1, inst.f3 << 2);

  cdat.cc.mov(PC_TO_DWORD_PTR_, cdat.tmp1);
  cdat.cc.mov(cdat.tmp1, kExitSuccess);
  cdat.cc.ret(cdat.tmp1);
}

void JitExecutor::translate_addi(const Instr& inst,
                                 const JitCompilerData& cdat)
{
  Word imm = sgn_extend(
    inst.f3,
    kInstrEnc[OPC_TO_INT_(Opcode::kAddi)].f3.width);

  cdat.cc.mov(cdat.tmp1, REG_TO_DWORD_PTR_(inst.f2));
  cdat.cc.add(cdat.tmp1, imm);
  cdat.cc.mov(REG_TO_DWORD_PTR_(inst.f1), cdat.tmp1);

  cdat.cc.add(cdat.pc_inc, sizeof(Word));
}

void JitExecutor::translate_jalr(const Instr& inst,
                                 const JitCompilerData& cdat)
{
  // propagated increase of PC
  cdat.cc.mov(cdat.tmp1, PC_TO_DWORD_PTR_);
  cdat.cc.add(cdat.tmp1, cdat.pc_inc);

  cdat.cc.mov(cdat.tmp2, cdat.tmp1);
  cdat.cc.add(cdat.tmp2, sizeof(Word)); // link

  Word imm = sgn_extend(
    inst.f3,
    kInstrEnc[OPC_TO_INT_(Opcode::kJalr)].f3.width);

  cdat.cc.mov(cdat.tmp1, REG_TO_DWORD_PTR_(inst.f2));
  cdat.cc.add(cdat.tmp1, imm);
  cdat.cc.and_(cdat.tmp1, 0xfffffffe);
  cdat.cc.mov(PC_TO_DWORD_PTR_, cdat.tmp1);
  cdat.cc.mov(REG_TO_DWORD_PTR_(inst.f1), cdat.tmp2);

  cdat.cc.mov(cdat.tmp1, kExitSuccess);
  cdat.cc.ret(cdat.tmp1);
}

JitExecutor::BlkExitCode JitExecutor::exec_memory(
    JitExecutor* executor, Word opcode, Word f1, Word f2, Word f3, Word f4) noexcept
{
  try {
    executor->exec({static_cast<Opcode>(opcode), f1, f2, f3, f4});
    return kExitSuccess;
  } catch (const std::runtime_error&) {
    return kMemoryFault;
  }
}

void JitExecutor::translate_memory(const Instr& inst, const JitCompilerData& cdat)
{
  auto& cc = cdat.cc;
  cc.add(PC_TO_DWORD_PTR_, cdat.pc_inc);
  cc.mov(cdat.pc_inc, 0);

  asmjit::InvokeNode* call = nullptr;
  cc.invoke(asmjit::Out(call), reinterpret_cast<std::uintptr_t>(&exec_memory),
            asmjit::FuncSignature::build<BlkExitCode, JitExecutor*,
                                         Word, Word, Word, Word, Word>());
  call->set_arg(0, asmjit::imm(reinterpret_cast<std::uintptr_t>(this)));
  call->set_arg(1, asmjit::imm(static_cast<Word>(inst.opc)));
  call->set_arg(2, asmjit::imm(inst.f1));
  call->set_arg(3, asmjit::imm(inst.f2));
  call->set_arg(4, asmjit::imm(inst.f3));
  call->set_arg(5, asmjit::imm(inst.f4));
  call->set_ret(0, cdat.tmp1);
  const auto success = cc.new_label();
  cc.cmp(cdat.tmp1, kExitSuccess);
  cc.je(success);
  cc.ret(cdat.tmp1);
  cc.bind(success);
}

void JitExecutor::translate_li(const Instr& inst,
                               const JitCompilerData& cdat)
{
  Word imm = sgn_extend(
    inst.f3,
    kInstrEnc[OPC_TO_INT_(Opcode::kLi)].f3.width);

  cdat.cc.mov(REG_TO_DWORD_PTR_(inst.f1), imm);

  cdat.cc.add(cdat.pc_inc, sizeof(Word));
}

#undef OPC_TO_INT_
#undef REG_TO_DWORD_PTR_
#undef PC_TO_DWORD_PTR_

void JitExecutor::interpret(const BasicBlk& blk)
{
  for (const auto& instr : blk.instructions)
    exec(instr);
}

Reg JitExecutor::prefetch_basic_block(BasicBlk &blk)
{
  blk.exec_cnt = 0;
  Reg pc_begin_blk = pc();
  Instr instr { .opc = Opcode::kUnknown };
  do {
    instr = decode(fetch());
    blk.instructions.push_back(instr);
    m_cpu->increment_pc(sizeof(Word));
  } while (!IS_CONTROL_INSTRUCTION(instr) && pc() % Memory::kPageSize != 0);
  m_cpu->set_pc(pc_begin_blk);
  return pc_begin_blk;
}
