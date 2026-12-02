#include "loader.hpp"
#include "elfio/elf_types.hpp"

int Loader::load_elf(BaseExecutor *exec, std::string filename)
{
  ELFIO::elfio reader;

  if (!reader.load(filename)) {
    std::cerr << "Loader: could not load file " << filename << '\n';
    return 1;
  }

  if (reader.get_class() != ELFIO::ELFCLASS32) {
    std::cerr << "Loader: elf class must be ELFCLASS32\n";
    return 1;
  }
  
  if (reader.get_encoding() != ELFIO::ELFDATA2LSB) {
    std::cerr << "Loader: elf encoding must be little-endian\n";
    return 1;
  }

  const auto entry = reader.get_entry();
  if (entry >= Isa::kRamSize || entry % sizeof(Word) != 0) {
    std::cerr << "Loader: invalid entry point\n";
    return 1;
  }
  const auto entry_page = entry - entry % Memory::kPageSize;
  bool entry_executable = false;

  for (const auto& seg : reader.segments) {
    if (seg->get_type() != ELFIO::PT_LOAD || seg->get_memory_size() == 0)
      continue;

    const auto addr = seg->get_virtual_address();
    const auto file_size = seg->get_file_size();
    const auto mem_size = seg->get_memory_size();
    exec->load_bytes(static_cast<Word>(addr), seg->get_data(), file_size);
    if (file_size < mem_size)
      exec->fill_bytes(static_cast<Word>(addr + file_size), mem_size - file_size, 0);

    const auto flags = seg->get_flags();
    const PagePermissions permissions{
      (flags & ELFIO::PF_R) != 0,
      (flags & ELFIO::PF_W) != 0,
      (flags & ELFIO::PF_X) != 0
    };
    for (auto page = addr - addr % Memory::kPageSize;
         page < addr + mem_size; page += Memory::kPageSize) {
      exec->set_page_permissions(static_cast<Word>(page), permissions);
      if (page == entry_page)
        entry_executable = permissions.x;
    }
  }

  if (!entry_executable) {
    std::cerr << "Loader: entry point is not executable\n";
    return 1;
  }

  exec->set_entry(static_cast<Word>(entry));
  return 0;
}
