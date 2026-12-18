#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>

// Zero is a valid CRC, including for an empty file. Only a missing value
// means that the disk contents could not be verified.
using FileDigest = std::optional<std::uint64_t>;

class FileHasher {
   std::uint64_t crc = 0;
public:
   void Add( const char *data, std::size_t bytes ) noexcept;
   std::uint64_t Finish() const noexcept { return crc; }
   };
