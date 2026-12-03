#include "jit_executor.hpp"

#include <iostream>
#include <stdexcept>
#include <utility>

#include "asmjit/core/code_holder.h"
#include "asmjit/x86/x86_operand.h"

#include "bitops.hpp"
#include "cpu_state.hpp"
#include "syscall.hpp"


static BlkExitCode load_word(CpuState* cpu, 
                             Word addr, Word dest, 
                             MemoryAccessResult* result) noexcept;

static BlkExitCode store_word(Memory* mem, 
                              Word addr, Word value, 
                              MemoryAccessResult* result) noexcept;

static BlkExitCode store_pair(Memory* mem, Word addr, 
                              Word first, Word second,
                              MemoryAccessResult* result) noexcept;

JitExecutor::JitExecutor(std::size_t threshold) : m_threshold(threshold) {}

JitExecutor::JitCompilerData::JitCompilerData(asmjit::x86::Compiler& cc_)
  : cc{ cc_ }
{
}

void JitExecutor::JitCompilerData::init(CpuState* cpu,
                                        MemoryAccessResult* result)
{
  tmp1 = cc.new_gp32();
  tmp2 = cc.new_gp32();
  tmp3 = cc.new_gp32();

  pc_inc = cc.new_gp32();

  access_addr   = cc.new_gp32();
  access_result = asmjit::imm(reinterpret_cast<std::uintptr_t>(result));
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

int JitExecutor::run(bool count_instr)
{
  if (m_count_instr != count_instr) {
    // The native blocks were emitted with the previous counting setting.
    for (const auto& entry : m_bt_cache) {
      m_runtime.release(entry.second);
    }
    m_bt_cache.clear();
    m_count_instr = count_instr;
  }
  m_instr_count = 0;
  bool halted = false;
  int exit_code = 0;

  while (!halted) {
    m_access_result = {};
    try {
      auto bt_cache_it = m_bt_cache.find(pc());
      if (bt_cache_it != m_bt_cache.end()) {
        handle_blk_on_exit(bt_cache_it->second());
        continue;
      }

      const auto start = pc();
      auto bb_cache_it = m_bb_cache.find(start);

      if (bb_cache_it == m_bb_cache.end()) {
        // A jump into an existing block makes this address a new block entry.
        invalidate_at(start);
        const auto next = m_bbounds.upper_bound(start);
        const auto limit =
            next == m_bbounds.end() ? Isa::kRamSize : next->first;
        auto blk = prefetch_basic_block(start, limit);
        const auto end =
            static_cast<Reg>(start + blk.instructions.size() * sizeof(Word));
        bb_cache_it = m_bb_cache.emplace(start, std::move(blk)).first;
        try {
          m_bbounds.emplace(start, end);
        } catch (...) {
          m_bb_cache.erase(bb_cache_it);
          throw;
        }
      }

      if (bb_cache_it->second.exec_cnt >= m_threshold) {
        auto cached = m_bt_cache.emplace(start, nullptr).first;
        try {
          cached->second = translate(bb_cache_it->second);
        } catch (...) {
          m_bt_cache.erase(cached);
          throw;
        }
        handle_blk_on_exit(cached->second());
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

void JitExecutor::invalidate_at(Word addr)
{
  auto range = m_bbounds.upper_bound(addr);
  if (range == m_bbounds.begin())
    return;
  --range;
  if (addr >= range->second)
    return;

  const auto start = range->first;
  if (const auto compiled = m_bt_cache.find(start);
      compiled != m_bt_cache.end()) {
    m_runtime.release(compiled->second);
    m_bt_cache.erase(compiled);
  }
  m_bb_cache.erase(start);
  m_bbounds.erase(range);
}

void JitExecutor::handle_blk_on_exit(BlkExitCode blk_exit_code)
{
  for (std::size_t i = 0; i < m_access_result.write_count; ++i)
    invalidate_at(m_access_result.executable_writes[i]);

  switch (blk_exit_code) {
    case kExitSuccess:
    case kExecutableWrite: break;
    case kSyscall: {
      SyscallTrap trap {};
      trap.num = m_cpu->get_reg(Isa::x8);
      for (std::size_t i = 0; i < Isa::kSyscallArgCnt; ++i)
        trap.args[i] = m_cpu->get_reg(i);
      throw trap;
    }
    case kMemoryFault:
      throw MemoryFault(m_access_result.fault, m_access_result.fault_addr);

    default: break;
  }
}

JitExecutor::JitBlk JitExecutor::translate(const BasicBlk& blk)
{
  asmjit::CodeHolder code; 
  code.init(m_runtime.environment(), 
            m_runtime.cpu_features());
  code.set_error_handler(&m_err_handler);

  asmjit::x86::Compiler cc{ &code };

  JitCompilerData compiler_dat{ cc };

  cc.add_func(asmjit::FuncSignature::build<BlkExitCode>());
  compiler_dat.init(m_cpu, &m_access_result);

  asmjit::x86::Gp instr_count_addr;
  if (m_count_instr) {
    instr_count_addr = cc.new_gp_ptr();
    cc.mov(instr_count_addr,
           asmjit::imm(reinterpret_cast<std::uintptr_t>(&m_instr_count)));
  }

  for (const auto& instr : blk.instructions) {
    if (m_count_instr) {
      cc.inc(asmjit::x86::qword_ptr(instr_count_addr));
    }
    translate_instr(instr, compiler_dat);
  }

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

#define CASE_TRANSLATE_INSTR_(cmd) \
  {                                \
    translate_##cmd(inst, cdat);   \
    break;                         \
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
    case Opcode::kLd:      CASE_TRANSLATE_INSTR_(ld);
    case Opcode::kCbit:    CASE_TRANSLATE_INSTR_(cbit);
    case Opcode::kJ:       CASE_TRANSLATE_INSTR_(j);
    case Opcode::kAddi:    CASE_TRANSLATE_INSTR_(addi);
    case Opcode::kJalr:    CASE_TRANSLATE_INSTR_(jalr);
    case Opcode::kSt:      CASE_TRANSLATE_INSTR_(st);
    case Opcode::kStp:     CASE_TRANSLATE_INSTR_(stp);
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

void JitExecutor::emit_memory_exit(const JitCompilerData& cdat)
{
  auto& cc = cdat.cc;
  const auto success = cc.new_label();
  const auto fault = cc.new_label();

  cc.cmp(cdat.tmp1, kExitSuccess);
  cc.je(success);
  cc.add(PC_TO_DWORD_PTR_, cdat.pc_inc);
  cc.cmp(cdat.tmp1, kMemoryFault);
  cc.je(fault);
  cc.add(PC_TO_DWORD_PTR_, sizeof(Word));
  cc.bind(fault);
  cc.ret(cdat.tmp1);

  cc.bind(success);
  cc.add(cdat.pc_inc, sizeof(Word));
}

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

void JitExecutor::translate_ld(const Instr& inst,
                               const JitCompilerData& cdat)
{
  const Word offset =
      sgn_extend(inst.f3, kInstrEnc[OPC_TO_INT_(Opcode::kLd)].f3.width);
  auto& cc = cdat.cc;
  cc.mov(cdat.access_addr, REG_TO_DWORD_PTR_(inst.f2));
  cc.add(cdat.access_addr, offset);

  asmjit::InvokeNode* call = nullptr;
  cc.invoke(
      asmjit::Out(call), reinterpret_cast<std::uintptr_t>(&load_word),
      asmjit::FuncSignature::build<BlkExitCode, CpuState*, Word, Word,
                                   MemoryAccessResult*>());
  call->set_arg(0, asmjit::imm(reinterpret_cast<std::uintptr_t>(m_cpu)));
  call->set_arg(1, cdat.access_addr);
  call->set_arg(2, asmjit::imm(inst.f1));
  call->set_arg(3, cdat.access_result);
  call->set_ret(0, cdat.tmp1);
  emit_memory_exit(cdat);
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

void JitExecutor::translate_st(const Instr& inst,
                               const JitCompilerData& cdat)
{
  const Word offset =
      sgn_extend(inst.f3, kInstrEnc[OPC_TO_INT_(Opcode::kSt)].f3.width);
  auto& cc = cdat.cc;
  cc.mov(cdat.access_addr, REG_TO_DWORD_PTR_(inst.f2));
  cc.add(cdat.access_addr, offset);
  cc.mov(cdat.tmp2, REG_TO_DWORD_PTR_(inst.f1));

  asmjit::InvokeNode* call = nullptr;
  cc.invoke(
      asmjit::Out(call), reinterpret_cast<std::uintptr_t>(&store_word),
      asmjit::FuncSignature::build<BlkExitCode, Memory*, Word, Word,
                                   MemoryAccessResult*>());
  call->set_arg(
      0, asmjit::imm(reinterpret_cast<std::uintptr_t>(&m_cpu->mem())));
  call->set_arg(1, cdat.access_addr);
  call->set_arg(2, cdat.tmp2);
  call->set_arg(3, cdat.access_result);
  call->set_ret(0, cdat.tmp1);
  emit_memory_exit(cdat);
}

void JitExecutor::translate_stp(const Instr& inst,
                                const JitCompilerData& cdat)
{
  const Word offset =
      sgn_extend(inst.f4, kInstrEnc[OPC_TO_INT_(Opcode::kStp)].f4.width);
  auto& cc = cdat.cc;
  cc.mov(cdat.access_addr, REG_TO_DWORD_PTR_(inst.f3));
  cc.add(cdat.access_addr, offset);
  cc.mov(cdat.tmp2, REG_TO_DWORD_PTR_(inst.f1));
  cc.mov(cdat.tmp3, REG_TO_DWORD_PTR_(inst.f2));

  asmjit::InvokeNode* call = nullptr;
  cc.invoke(
      asmjit::Out(call), reinterpret_cast<std::uintptr_t>(&store_pair),
      asmjit::FuncSignature::build<BlkExitCode, Memory*, Word, Word, Word,
                                   MemoryAccessResult*>());
  call->set_arg(
      0, asmjit::imm(reinterpret_cast<std::uintptr_t>(&m_cpu->mem())));
  call->set_arg(1, cdat.access_addr);
  call->set_arg(2, cdat.tmp2);
  call->set_arg(3, cdat.tmp3);
  call->set_arg(4, cdat.access_result);
  call->set_ret(0, cdat.tmp1);
  emit_memory_exit(cdat);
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
  for (const auto& instr : blk.instructions) {
    record_instr();
    const auto& encoding = kInstrEnc[static_cast<std::uint8_t>(instr.opc)];
    BlkExitCode exit;
    switch (instr.opc) {
      case Opcode::kLd: {
        const Word addr =
            m_cpu->get_reg(instr.f2) + sgn_extend(instr.f3, encoding.f3.width);
        exit = load_word(m_cpu, addr, instr.f1, &m_access_result);
        break;
      }
      case Opcode::kSt: {
        const Word addr =
            m_cpu->get_reg(instr.f2) + sgn_extend(instr.f3, encoding.f3.width);
        exit = store_word(&m_cpu->mem(), addr, m_cpu->get_reg(instr.f1),
                          &m_access_result);
        break;
      }
      case Opcode::kStp: {
        const Word addr =
            m_cpu->get_reg(instr.f3) + sgn_extend(instr.f4, encoding.f4.width);
        exit = store_pair(&m_cpu->mem(), addr, m_cpu->get_reg(instr.f1),
                          m_cpu->get_reg(instr.f2), &m_access_result);
        break;
      }
      default:
        exec(instr);
        continue;
    }

    if (exit != kMemoryFault)
      m_cpu->increment_pc(sizeof(Word));
    if (exit != kExitSuccess) {
      handle_blk_on_exit(exit);
      return;
    }
  }
}

JitExecutor::BasicBlk JitExecutor::prefetch_basic_block(Reg begin, Reg end)
{
  BasicBlk blk{};
  Instr instr;
  do {
    instr = decode(m_cpu->mem().fetch(begin));
    blk.instructions.push_back(instr);
    begin += sizeof(Word);
  } while (!IS_CONTROL_INSTRUCTION(instr) && begin < end &&
           begin % Memory::kPageSize != 0);
  return blk;
}

static BlkExitCode load_word(
    CpuState* cpu, Word addr, Word dest, MemoryAccessResult* result) noexcept
{
  try {
    cpu->set_reg(dest, cpu->mem().load(addr));
    return kExitSuccess;
  } catch (const MemoryFault& fault) {
    result->fault = fault.code();
    result->fault_addr = fault.address();
    return kMemoryFault;
  }
}

static BlkExitCode store_word(
    Memory* mem, Word addr, Word value, MemoryAccessResult* result) noexcept
{
  try {
    if (mem->store(addr, value)) {
      result->executable_writes[result->write_count++] = addr;
      return kExecutableWrite;
    }
    return kExitSuccess;
  } catch (const MemoryFault& fault) {
    result->fault = fault.code();
    result->fault_addr = fault.address();
    return kMemoryFault;
  }
}

static BlkExitCode store_pair(Memory* mem, Word addr, Word first, Word second,
                              MemoryAccessResult* result) noexcept
{
  const auto first_exit = store_word(mem, addr, first, result);
  if (first_exit == kMemoryFault)
    return first_exit;

  const auto second_exit = store_word(mem, addr + sizeof(Word), second, result);
  return second_exit == kExitSuccess ? first_exit : second_exit;
}
