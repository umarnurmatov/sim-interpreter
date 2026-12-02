#pragma once

#include "isa.hpp"
#include "instr.hpp"
#include "cpu_state.hpp"

class BaseExecutor
{  
public:
  BaseExecutor();

  virtual int run() = 0;

  void load_bytes(Word addr, const char* bytes, std::size_t size);
  void fill_bytes(Word addr, std::size_t size, Byte value);
  void set_page_permissions(Word page_base, PagePermissions permissions);
  void set_entry(Word addr);

  virtual ~BaseExecutor();

protected:
  CpuState* m_cpu;

  Reg pc() const { return m_cpu->pc(); }

  Word fetch();
  Instr decode(Word enc);
};
