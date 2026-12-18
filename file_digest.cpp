#include "file_digest.h"

#include <array>
#include <string_view>

namespace {
using std::uint64_t;

// CRC-64/ECMA-182, most significant bit first, initial and final XOR zero.
consteval auto MakeCrcTable() {
   constexpr uint64_t polynomial = 0x42F0E1EBA9EA3693ULL;
   std::array<uint64_t, 256> table{};
   for( uint64_t i = 0; i < table.size(); ++i ) {
      auto r = i << 56;
      for( int bit = 0; bit < 8; ++bit ) {
         r = (r << 1) ^ ((r >> 63) ? polynomial : 0);
         }
      table[i] = r;
      }
   return table;
   }

constexpr auto crcTable = MakeCrcTable();

constexpr uint64_t ExtendCrc( uint64_t crc, std::string_view data ) {
   for( unsigned char byte : data ) {
      crc = (crc << 8) ^ crcTable[(crc >> 56) ^ byte];
      }
   return crc;
   }

static_assert( sizeof(crcTable) == 2048 );
static_assert( ExtendCrc( 0, "123456789" ) == 0x6C40DF5F0B497347ULL );
}

void FileHasher::Add( const char *data, std::size_t bytes ) noexcept {
   crc = ExtendCrc( crc, {data, bytes} );
   }
