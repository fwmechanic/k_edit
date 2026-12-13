//
// Copyright 2015-2021 by Kevin L. Goodwin [fwmechanic@gmail.com]; All rights reserved
//
// This file is part of K.
//
// K is free software: you can redistribute it and/or modify it under the
// terms of the GNU General Public License as published by the Free Software
// Foundation, either version 3 of the License, or (at your option) any later
// version.
//
// K is distributed in the hope that it will be useful, but WITHOUT ANY
// WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS
// FOR A PARTICULAR PURPOSE.  See the GNU General Public License for more
// details.
//
// You should have received a copy of the GNU General Public License along
// with K.  If not, see <http://www.gnu.org/licenses/>.
//

//  FileIO System-call wrappers
//

#include "ed_main.h"
#include "my_fio.h"
#if defined(_WIN32)
#include "win32_base.h"
#include <share.h>
#endif
#include "my_log.h"
#include <sys/stat.h>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <limits>
#if defined(_WIN32)
#include <process.h>
#else
#include <unistd.h>
#endif

STATIC_FXN int openFailed( PCChar pszFileName, int flags, int create_mode ) {
   create_mode &= 0777;  // mask bits extraneous to our use (e.g. from stat st_mode)
#if defined(_WIN32)
   flags |= O_BINARY;
#else
   // A FIFO can block in open before we get a chance to check its type.
   flags |= O_NONBLOCK | O_NOCTTY;
#endif
   const auto fh( WL( _sopen, open )( pszFileName, flags
#if defined(_WIN32)
      , _SH_DENYNO
#endif
      , create_mode // permissions relevant iff _O_CREAT specified (and subject to umask anyway)
      ) );
   if( fh == -1 ) {
      return fh;
      }
   0 && DBG( "%s [%d] %c mode=%03o '%s'", __func__, fh, (flags&(O_WRONLY|O_RDWR))?'W':'w', create_mode, pszFileName );
   // A successful exclusive create already guarantees a new regular file.
   if( (flags & (O_CREAT | O_EXCL)) == (O_CREAT | O_EXCL) ) { return fh; }
   struct_stat stat;
   const bool statOk( func_fstat( fh, &stat ) == 0 );
   if( !statOk || WL( (stat.st_mode & _S_IFMT) != _S_IFREG, !FileMode::IsFile(stat.st_mode) ) ) {
      const int error( statOk ? EINVAL : errno );
      WL( _close, close )( fh );
      errno = error;
      return -1;
      }
   return fh;
   }

bool fio::OpenFileFailed( int *pfh, PCChar pszFileName, bool fWrAccess, int create_mode ) {
   // Read-side creation follows a missing-file prompt. Never treat a file
   // created by another writer in the meantime as an empty new buffer.
   int flags = fWrAccess ? O_WRONLY | O_TRUNC : O_RDONLY;
   if( create_mode ) { flags |= fWrAccess ? O_CREAT : O_CREAT | O_EXCL; }
   const auto fh( openFailed( pszFileName, flags, create_mode ) );
   if( fh != -1 ) {
      *pfh = fh;
      }
   return fh == -1;
   }

bool fio::ReadOk( int fh, PVoid pBuffer, size_t bytes ) {
   auto dst( static_cast<unsigned char *>(pBuffer) );
   while( bytes != 0 ) {
      const auto chunk( static_cast<unsigned int>( std::min( bytes, size_t(std::numeric_limits<int>::max()) ) ) );
      const auto rv( WL( _read, read )( fh, dst, chunk ) );
      if( rv > 0 ) {
         dst += rv;
         bytes -= static_cast<size_t>(rv);
         continue;
         }
      if( rv < 0 && errno == EINTR ) {
         continue;
         }
      return false;
      }
   return true;
   }

bool fio::WriteOk( int fh, PCVoid pBuffer, size_t bytes ) {
   auto src( static_cast<const unsigned char *>(pBuffer) );
   while( bytes != 0 ) {
      const auto chunk( static_cast<unsigned int>( std::min( bytes, size_t(std::numeric_limits<int>::max()) ) ) );
      const auto rv( WL( _write, write )( fh, src, chunk ) );  0 && DBG( "%s [%d]: %u -> %" WL( "d", "ld" ), __func__, fh, chunk, rv );
      if( rv > 0 ) {
         src += rv;
         bytes -= static_cast<size_t>(rv);
         continue;
         }
      if( rv < 0 && errno == EINTR ) {
         continue;
         }
      return false;
      }
   return true;
   }

//-----------------

STATIC_FXN bool MoveFileOk( PCChar source, PCChar destination, ExistingFile policy ) {
#if defined(_WIN32)
   if( Win32::MoveFileExA( source, destination, policy == ExistingFile::Replace ? MOVEFILE_REPLACE_EXISTING : 0 ) ) {
      return true;
      }
   const auto code( Win32::GetLastError() );
   if( code == ERROR_ALREADY_EXISTS || code == ERROR_FILE_EXISTS ) {
      errno = EEXIST;
      return false;
      }
   const std::error_code error( code, std::system_category() );
   const auto condition( error.default_error_condition() );
   errno = condition.category() == std::generic_category() ? condition.value() : EIO;
   return false;
#else
   if( policy == ExistingFile::Keep ) {
      return renameat2( AT_FDCWD, source, AT_FDCWD, destination, RENAME_NOREPLACE ) == 0;
      }
   // Save As and .bak can replace a path without ever opening it.
   struct stat dest;
   if( stat(destination, &dest) == 0 ) {
      if( !S_ISREG(dest.st_mode) ) {
         errno = EINVAL;
         return false;
         }
      }
   else if( errno != ENOENT ) { return false; }
   return rename( source, destination ) == 0;
#endif
   }

bool unlinkOk_( PCChar filename, PCChar caller ) {
   const auto err( WL( _unlink, unlink )( filename ) == -1 );
   if( err ) { WL(0,1) && DBG( "!!! unlink (by %s) of '%s' failed, emsg='%s'", caller, filename, strerror( errno ) ); }
   else      { 0 && DBG( "unlink (by %s) of '%s' OK", caller, filename ); }
   return !err;
   }

STATIC_FXN std::string TempLeaf() {
   STATIC_VAR std::atomic<uint64_t> s_tempSequence;
   const auto processId( WL( _getpid, getpid )() );
   const auto tick( std::chrono::steady_clock::now().time_since_epoch().count() );
   const auto sequence( s_tempSequence.fetch_add( 1, std::memory_order_relaxed ) );
   char leaf[96];
   snprintf( BSOB(leaf), "k-%x-%" PRIx64 "-%" PRIx64 ".tmp", unsigned(processId), uint64_t(tick), sequence );
   return leaf;
   }

STATIC_FXN std::string TempSibling( stref destination ) {
   return std::string( destination.substr( 0, destination.find_last_of(DIRSEP_SRCH_STR) + 1 ) ) + TempLeaf();
   }

StagedFile::StagedFile( PCChar destination, int mode ) {
#if defined(_WIN32)
   // Windows cannot remove an abandoned read-only temporary file.
   mode = _S_IREAD | _S_IWRITE;
#endif
   for( int attempt=0 ; attempt<100 ; ++attempt ) {
      auto path( TempSibling(destination) );
      d_fd = openFailed( path.c_str(), O_WRONLY | O_CREAT | O_EXCL, mode );
      if( d_fd >= 0 ) {
         d_path = std::move(path);
         return;
         }
      if( errno != EEXIST ) { return; }
      }
   }

StagedFile::~StagedFile() {
   const int error( errno );
   if( d_fd >= 0 ) { fio::Close( d_fd ); }
   if( !d_path.empty() ) { unlinkOk( d_path.c_str() ); }
   errno = error;
   }

bool StagedFile::Finish() {
   if( fio::Fsync( d_fd ) != 0 ) { return false; }
   return fio::Close( std::exchange(d_fd, -1) ) == 0;
   }

bool StagedFile::Publish( PCChar destination, ExistingFile policy ) {
   if( !MoveFileOk( d_path.c_str(), destination, policy ) ) { return false; }
   d_path.clear();
   return true;
   }

bool BackupFileOk( PCChar source, PCChar backup, int mode, PCChar bufferName, ExistingFile policy ) {
   std::error_code ec;
   // A retry after a failed publish can already have this exact backup.
   // In that case POSIX rename would leave both hard links in place.
   if( !std::filesystem::is_symlink(backup, ec) && std::filesystem::equivalent(source, backup, ec) ) {
      return true;
      }
   // Save As must never replace the buffer's original file with a backup
   // of the destination (e.g. saving doc.bak as doc.txt in bak mode).
   if( std::filesystem::equivalent( bufferName, backup, ec ) ) {
      errno = EEXIST;
      return false;
      }

   // Keep the original reachable until the completed save replaces it.
   // A new generation can be linked directly. A .bak needs a temporary
   // name so the previous backup survives until the link is ready.
#if defined(_WIN32)
   if( !(mode & _S_IWRITE) ) { return CopyFileManuallyOk( source, backup, mode, policy ); }
#endif
   const auto linkName( policy == ExistingFile::Keep ? std::string(backup) : TempSibling(backup) );
   std::filesystem::create_hard_link( source, linkName, ec );
   if( !ec ) {
      if( policy == ExistingFile::Keep || MoveFileOk( linkName.c_str(), backup, policy ) ) {
         return true;
         }
      const auto error( errno );
      unlinkOk( linkName.c_str() );
      errno = error;
      return false;
      }
   if( policy == ExistingFile::Keep && ec == std::errc::file_exists ) {
      errno = EEXIST;
      return false;
      }

   // Some volumes do not support hard links.
   return CopyFileManuallyOk( source, backup, mode, policy );
   }

bool CopyFileManuallyOk( PCChar source, PCChar destination, int mode, ExistingFile policy ) {
   auto input( fopen_ptr( source, "rb" ) );
   if( !input ) { return false; }
   StagedFile copy( destination, mode );
   if( copy.fd() < 0 ) { return false; }
   char bytes[32 * 1024];
   while( const auto count = fread( bytes, 1, sizeof bytes, input.get() ) ) {
      if( !fio::WriteOk( copy.fd(), bytes, count ) ) { return false; }
      }
   if( ferror(input.get()) ) { return false; }
   input.reset();
   return copy.Finish() && copy.Publish( destination, policy );
   }

tempfile::tempfile( PCChar mode )
   {
   const auto tempPath( std::filesystem::temp_directory_path() );
   for( auto ix=0 ; ix<100 ; ++ix ) {
      const auto pathString( (tempPath / TempLeaf()).string() );
      const auto fd( openFailed( pathString.c_str(), O_RDWR | O_CREAT | O_EXCL, S_IRWXU ) );
      if( fd != -1 ) {
         d_fh.reset( fdopen( fd, mode ) );
         if( !d_fh ) {                                         0 && DBG( "%s fdopen w/mode='%s' FAILED: %s", __func__, mode, strerror( errno ) );
            ::close( fd );
            return;
            }
         d_name.assign( pathString );
         return;
         }
      }
   }

#pragma GCC diagnostic pop

#ifdef fn_wrtempfile

// this is a development-assist fn; not useful to users
//
//  wrtempfile:alt+t
//
bool ARG::wrtempfile() {
   auto tf( std::make_unique<tempfile>( "w" ) );
   if( !tf->fh() ) {
      Msg( "tempfile failed" );
      return false;
      }
   fprintf( tf->fh(), "hello %s\n", "world" );
   fflush( tf->fh() );
   Msg( "tempfile %s", tf->name() );
   SleepMs( 20000 );
   return true;
   }

#endif
