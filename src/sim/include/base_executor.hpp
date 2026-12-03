#pragma once

#include <cstdint>

#include "isa.hpp"
#include "instr.hpp"
#include "cpu_state.hpp"

class BaseExecutor
{  
public:
  BaseExecutor();

  virtual int run(bool count_instr = false) = 0;
  std::uint64_t instr_count() const { return m_instr_count; }

  void load_bytes(Word addr, const char* bytes, std::size_t size);
  void fill_bytes(Word addr, std::size_t size, Byte value);
  void set_page_permissions(Word page_base, PagePermissions permissions);
  void set_entry(Word addr);

  virtual ~BaseExecutor();

protected:
  CpuState* m_cpu;
  bool m_count_instr = false;
  std::uint64_t m_instr_count = 0;

  void record_instr() {
    if (m_count_instr) {
      ++m_instr_count;
    }
  }

  Reg pc() const { return m_cpu->pc(); }

  Word fetch();
  Instr decode(Word enc);
};
