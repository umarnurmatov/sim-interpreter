#pragma once

#include <cstddef>
#include <array>
#include <cstdint>
#include <stdexcept>
#include <vector>

#include "isa.hpp"

struct PagePermissions
{
  bool r, w, x;

  bool operator==(const PagePermissions&) const = default;
};

struct PTE
{
  std::uint32_t pa;
  PagePermissions permissions;
};

enum class MemoryFaultCode { Misaligned, OutOfBounds, PermissionDenied };

class MemoryFault : public std::runtime_error
{
public:
  MemoryFault(MemoryFaultCode code, Word address);

  MemoryFaultCode code() const { return m_code; }
  Word address() const { return m_address; }

private:
  MemoryFaultCode m_code;
  Word m_address;
};

class Memory
{
public:
  static constexpr std::size_t kPageSize = 1u << 12;

  // Initializes pagetable
  Memory();

  Word load(std::uint32_t addr) const;
  Word fetch(std::uint32_t addr) const;
  // Returns true when the successful write touched an executable page.
  bool store(std::uint32_t addr, Word value);

  void load_bytes(std::uint32_t addr, const std::vector<std::byte>& bytes);
  void load_bytes(std::uint32_t addr, const char* bytes, std::size_t size);

  void fill_bytes(std::uint32_t addr, std::size_t size, Byte value);
  void set_page_permissions(std::uint32_t page_base,
                            PagePermissions permissions);

  const std::uint8_t* get_data() const { return m_ram.data(); }

private:
  // check if range (in bytes) that start from addr fits memory
  void check_bounds(std::uint32_t addr, std::size_t range) const;

  // check if address is aligned by 2^2
  void check_alignment(std::uint32_t addr) const;

  const PTE& page_entry(std::uint32_t addr) const;
  std::size_t physical_address(std::uint32_t addr) const;
  Word read_word(std::uint32_t addr, bool PagePermissions::*permission) const;

  std::array<std::uint8_t, Isa::kRamSize> m_ram{};

  std::vector<PTE> m_pagetable;
};
