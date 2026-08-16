//
// Copyright 2015-2022 by Kevin L. Goodwin [fwmechanic@gmail.com]; All rights reserved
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


#include "ed_main.h"

#include <cerrno>
#include <cstring>
#include <filesystem>

void AssertDialog_( PCChar function, PCChar file, int line ) {
   fprintf( stderr, "Assertion failed, %s @ %s L %d", function, file, line );
   abort();
   }

Path::str_t Path::GetCwd_() {
   // called ONLY by Path::SetCwd() (which caches retval)...
   // ...and will, if necessary, synchronize access to said cache.
   // Needed because many underlying APIs are shared-buffer based, with NO clear
   // definition regarding max buffer size.  Here we have a loop that searches on
   // the requisite buffer size (by retrying the call to getcwd() with
   // successively larger buffer until it succeeds).  Win32 impl may be similar.
   STATIC_VAR Path::str_t s_cwdbuf; // dedicated static-dynamic buffer avoids per-call buffer malloc
   // bizarrely, the capacity() of a default-contructed std::string is "an unspecified value" http://stackoverflow.com/a/17738729
   constexpr size_t BUFINCR( 512 );
   if( 0 == s_cwdbuf.size() ) {    // first call?  size() _is 0_, capacity() is "an unspecified value"
      s_cwdbuf.reserve( BUFINCR ); // define capacity()
      }
   while( !getcwd( &s_cwdbuf[0], s_cwdbuf.capacity() ) ) {
      s_cwdbuf.reserve( BUFINCR + s_cwdbuf.capacity() );
      }                                           0 && DBG( "%s -> %s", __func__, s_cwdbuf.c_str() );
 //return s_cwdbuf;                // BROKEN (rtns empty string) on ubuntu 16.04.1
 //return Path::str_t( s_cwdbuf ); // BROKEN (rtns empty string) on ubuntu 16.04.1
   return s_cwdbuf.c_str();        // works  on ubuntu 16.04.1
   }

PCChar OsVerStr()  { return ""; }

Path::str_t Path::Absolutize( PCChar pszFilename ) {  enum { SD = 0 };
   // note that this handles the case where some trailing part does not exist
   // contrast with canonical() which requires that the passed name exists
                                                  SD && DBG( "%s +in '%s'", __func__, pszFilename );
   try {
      const auto src( std::filesystem::absolute( std::filesystem::path( pszFilename ) ) ); // src = absolutized copy of pszFilename
                                                  SD && DBG( "%s -src'%s' -> '%s'", __func__, pszFilename, src.c_str() );
      //--- Get canonical version of the existing part of src (canonical only works on existing paths)
      auto it( src.begin() );
      auto rv( *it++ );       // leading element
      for( ; it != src.end() ; ++it ) {
         const auto appendNxt( rv / *it );        SD && DBG( "%s +inc'%s'", __func__, appendNxt.c_str() );
         if( !std::filesystem::exists( appendNxt ) ) { break; }
         rv = appendNxt;
         }                                        SD && DBG( "%s +can'%s'", __func__, rv.c_str() );
      rv = std::filesystem::canonical(rv);        SD && DBG( "%s -can'%s'", __func__, rv.c_str() );
      //--- now blindly append nonexistent elements, handling "." and ".."
      for( ; it != src.end(); ++it ) {
         if      (*it == "..") { rv = rv.parent_path(); } // "cancels" trailing rv element
         else if (*it == "." ) {}                         // nop
         else                  { rv /= *it; }             // else cat
         }

      Path::str_t destgs( rv.generic_string() );  SD && DBG( "%s gs '%s' -> '%s'", __func__, pszFilename, destgs.c_str() );
//    Path::str_t dests ( rv.string()         );  SD && DBG( "%s s  '%s' -> '%s'", __func__, pszFilename, dests .c_str() );
      return destgs;
      }

   catch( const std::filesystem::filesystem_error & /*exc*/ ) {
      // occurs (Linux) when permissions prevent access to path elements
      Msg( "%s caught std::filesystem::filesystem_error on %s", __func__, pszFilename );
      return "";
      };
   }

#include <glob.h>

STIL bool KeepMatch_( const WildCardMatchMode want, const struct stat &sbuf, stref name ) {
   const auto fFileOk( ToBOOL(want & ONLY_FILES) );
   const auto fDirOk ( ToBOOL(want & ONLY_DIRS ) );
   const auto fIsDir ( FileMode::IsDir(sbuf.st_mode) );
   const auto fIsFile( FileMode::IsFile(sbuf.st_mode) );

   if( fDirOk && fIsDir ) { return !Path::IsDot( name ); }
   return fFileOk && fIsFile;
   }

bool DirMatches::KeepMatch() {
   const auto name( (*d_globsIt).c_str() );
   if( stat( name, &d_sbuf ) != 0 ) {
      const auto errorCode( errno );
      0 && DBG( "stat FAILED: '%s'", name );
      if( errorCode != ENOENT ) {
         d_error = "cannot inspect wildcard match '" + std::string(name) + "': " + std::strerror(errorCode);
         }
      return false;
      }

   const auto rv( KeepMatch_( d_wcMode, d_sbuf, name ) );

   0 && DBG( "want %c%c, have %X '%s' rv=%d"
           , (d_wcMode & ONLY_DIRS ) ? 'D':'d'
           , (d_wcMode & ONLY_FILES) ? 'F':'f'
           , d_sbuf.st_mode
           , name
           , rv
           );

   return rv;
   }

const Path::str_t DirMatches::GetNext() {
   if( Failed() ) {
      return Path::str_t("");
      }
   if( d_globsIt == d_globs.cend() ) { // already hit no-more-matches condition?
      return Path::str_t("");
      }
   for( ; d_globsIt != d_globs.cend() ; ++d_globsIt ) {
      if( KeepMatch() ) {
         break;
         }
      if( Failed() ) {
         return Path::str_t("");
         }
      }
   if( d_globsIt == d_globs.cend() ) { //         hit no-more-matches condition?
      return Path::str_t("");
      }
   d_buf = *d_globsIt++;
   // if( ToBOOL(d_sbuf.st_mode & S_IFDIR) ) // GLOB_MARK does this for us
   //    d_buf.append( DIRSEP_STR );
   0 && DBG( "DirMatches::GetNext: '%s' (%X)", d_buf.c_str(), d_sbuf.st_mode );
   return d_buf;
   }

DirMatches::~DirMatches() {}

DirMatches::DirMatches( PCChar pszPrefix, PCChar pszSuffix, WildCardMatchMode wcMode, bool fAbsolutize )
   : d_wcMode( wcMode )
   , d_buf( Path::str_t(pszPrefix ? pszPrefix : "") + Path::str_t(pszSuffix ? pszSuffix : "") )
   { // prep the buffer
   if( fAbsolutize ) {
      d_buf = Path::Absolutize( d_buf.c_str() );
      }
   glob_t globResult{};
   const auto globRv( ::glob(d_buf.c_str(), GLOB_ERR | GLOB_TILDE_CHECK | GLOB_MARK | GLOB_PERIOD, nullptr, &globResult) );
   if( globRv == 0 ) {
      for( size_t ix=0 ; ix < globResult.gl_pathc ; ++ix ) {
         d_globs.emplace_back( globResult.gl_pathv[ix] );
         }
      }
   else if( globRv != GLOB_NOMATCH ) {
      PCChar reason( "unknown error" );
      if( globRv == GLOB_NOSPACE ) { reason = "out of memory"; }
      if( globRv == GLOB_ABORTED ) { reason = "filesystem read failed"; }
      d_error = "cannot enumerate wildcard '" + d_buf + "': " + reason;
      }
   globfree( &globResult );
   // for( const auto &st : d_globs ) { DBG( "glob[%d] %s", ix++, st.c_str() ); }
   d_globsIt = d_globs.cbegin();
   }

bool FileOrDirExists( PCChar pszFileName ) {
   struct stat sbuf;
   if( stat( pszFileName, &sbuf ) != 0 ) {
      return false;
      }
   return true; // basically, anything by this name gets in the way of a file write
   }

PCChar OsErrStr( stbuf dest ) {
   if( dest.empty() ) {
      return dest.data();
      }
   return strerror_r( errno, dest.data(), dest.size() );
   }

int ThisProcessInfo::umask() { const auto rv( ::umask( 0 ) ); ::umask( rv ); return rv; }

void FBufRead_Assign_OsInfo( PFBUF pFBuf ) {
   pFBuf->FmtLastLine( "#-------------------- %s\n%s@%s\numask=%03o\nTERM=%s", "Linux Status", ThisProcessInfo::euname(), ThisProcessInfo::hostname(), ThisProcessInfo::umask(), getenv("TERM") );
   }
