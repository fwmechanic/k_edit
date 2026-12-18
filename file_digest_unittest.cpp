#include "file_digest.h"

#include <array>

int main() {
   if( FileHasher().Finish() != 0 ) { return 1; }

   // Exercise all byte values, including embedded NUL and high-bit bytes.
   // Every split must agree with the bit-by-bit CRC of the complete input.
   std::array<char, 256> bytes{};
   for( std::size_t i = 0; i < bytes.size(); ++i ) {
      bytes[i] = static_cast<char>(i);
      }
   for( std::size_t split = 0; split <= bytes.size(); ++split ) {
      FileHasher hash;
      hash.Add( bytes.data(), split );
      hash.Add( bytes.data() + split, bytes.size() - split );
      if( hash.Finish() != 0x62B0DA1C1B130A91ULL ) { return 1; }
      }
   return 0;
   }
