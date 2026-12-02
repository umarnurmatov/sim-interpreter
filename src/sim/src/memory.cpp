#include "memory.hpp"

#include <algorithm>
#include <cstring>
#include <stdexcept>

Memory::Memory()
{
  static_assert(Isa::kRamSize % kPageSize == 0);
  m_pagetable.resize(m_ram.size() / kPageSize);
  for (std::size_t i = 0; i < m_pagetable.size(); ++i)
    m_pagetable[i] = {static_cast<Word>(i * kPageSize), {true, true, false}};
}

void Memory::load_bytes(std::uint32_t addr, const std::vector<std::byte>& bytes)
{
  load_bytes(addr, reinterpret_cast<const char*>(bytes.data()), bytes.size());
}

void Memory::load_bytes(std::uint32_t addr, const char* bytes, std::size_t size)
{
  check_bounds(addr, size);
  for (std::size_t copied = 0; copied < size;) {
    const auto current = static_cast<Word>(addr + copied);
    const auto chunk = std::min(size - copied, kPageSize - current % kPageSize);
    std::memcpy(m_ram.data() + physical_address(current), bytes + copied, chunk);
    copied += chunk;
  }
}

void Memory::fill_bytes(std::uint32_t addr, std::size_t size, Byte value)
{
  check_bounds(addr, size);
  for (std::size_t filled = 0; filled < size;) {
    const auto current = static_cast<Word>(addr + filled);
    const auto chunk = std::min(size - filled, kPageSize - current % kPageSize);
    std::memset(m_ram.data() + physical_address(current), value, chunk);
    filled += chunk;
  }
}

void Memory::set_page_permissions(std::uint32_t page_base, PagePermissions permissions)
{
  if (page_base % kPageSize != 0)
    throw std::runtime_error("memory: misaligned page address");
  check_bounds(page_base, kPageSize);
  m_pagetable[page_base / kPageSize].permissions = permissions;
}

Word Memory::load(std::uint32_t addr) const
{
  return read_word(addr, &PagePermissions::r);
}

Word Memory::fetch(std::uint32_t addr) const
{
  return read_word(addr, &PagePermissions::x);
}

Word Memory::read_word(std::uint32_t addr, bool PagePermissions::*permission) const
{
  check_alignment(addr);
  check_bounds(addr, sizeof(Word));
  if (!(page_entry(addr).permissions.*permission))
    throw std::runtime_error("memory: permission denied");

  Word value{};
  std::memcpy(&value, m_ram.data() + physical_address(addr), sizeof(value));
  return value;
}

void Memory::store(std::uint32_t addr, Word value)
{
  check_alignment(addr);
  check_bounds(addr, sizeof(Word));
  const auto& page = page_entry(addr);
  if (!page.permissions.w)
    throw std::runtime_error("memory: permission denied");
  std::memcpy(m_ram.data() + physical_address(addr), &value, sizeof(value));
}

void Memory::check_bounds(std::uint32_t addr, std::size_t range) const
{
  if (addr > m_ram.size() || range > m_ram.size() - addr)
    throw std::runtime_error("memory: access out of bounds");
}

void Memory::check_alignment(std::uint32_t addr) const
{
  if (addr % sizeof(Word) != 0)
    throw std::runtime_error("memory: misaligned access");
}

const PTE& Memory::page_entry(std::uint32_t addr) const
{
  return m_pagetable[addr / kPageSize];
}

std::size_t Memory::physical_address(std::uint32_t addr) const
{
  return page_entry(addr).pa + addr % kPageSize;
}
