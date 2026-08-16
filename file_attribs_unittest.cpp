//
// Copyright 2026 by Kevin L. Goodwin [fwmechanic@gmail.com]; All rights reserved
//
// This file is part of K.
//
// K is free software: you can redistribute it and/or modify it under the
// terms of the GNU General Public License as published by the Free Software
// Foundation, either version 3 of the License, or (at your option) any later
// version.
//

#include "ed_main.h"

#include <cassert>

#include <unistd.h>

int main() {
   char tempName[] = "/tmp/k-file-attribs-test.XXXXXX";
   const auto tempDir( mkdtemp(tempName) );
   assert( tempDir );

   const std::string regularName( std::string(tempDir) + "/regular" );
   const std::string directoryName( std::string(tempDir) + "/directory" );
   const std::string fifoName( std::string(tempDir) + "/fifo" );

   const auto file( std::fopen(regularName.c_str(), "w") );
   assert( file );
   assert( std::fclose(file) == 0 );
   assert( mkdir(directoryName.c_str(), 0700) == 0 );

   assert( mkfifo(fifoName.c_str(), 0600) == 0 );

   const FileAttribs regular( regularName.c_str() );
   assert( regular.Exists() && regular.IsFile() && !regular.IsDir() );
   const FileAttribs directory( directoryName.c_str() );
   assert( directory.Exists() && directory.IsDir() && !directory.IsFile() );
   const FileAttribs fifo( fifoName.c_str() );
   assert( !fifo.Exists() );
   assert( !FileMode::Exists(S_IFSOCK | 0600) );

   assert( unlink(fifoName.c_str()) == 0 );
   assert( unlink(regularName.c_str()) == 0 );
   assert( rmdir(directoryName.c_str()) == 0 );
   assert( rmdir(tempDir) == 0 );
   return 0;
   }
