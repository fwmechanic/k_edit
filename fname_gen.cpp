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

#include "fname_gen.h"

// UserNameDelimChars are characters which the user may use to surround
// (delimit) filenames; they are typicaly only used when a filename contains
// spaces.  Multiple UserNameDelimChars are offered in case a filename contains
// a certain UserNameDelimChar (an unusual case indeed).
//
STATIC_FXN char IsUserFnmDelimChar( char ch ) {
   switch( ch ) {
      default     : return 0;
      case chQuot2: return ch;
      case chQuot1: return ch;
      case '|'    : return ch;
      }
   }

STATIC_FXN bool IsolateFilename( sridx *pMin, sridx *pMax, stref rl ) {
   // could add: lots and lots o special per-FileType code to extract
   //    filenames from various language-specific include statements
   sridx ixStart, ixEnd;
   if(   IsUserFnmDelimChar( rl[0] )
         // Next match of rl[0] is assumed to be closing one; since WE
         // (in <files>, etc.) _generate_ the delim, and in so doing
         // choose a delim which isn't found in the filename itself,
         // it's a reasonable assumption to make.
         //
      && ((ixEnd=rl.find( rl[0], 1 )), ixEnd != eosr)
     ) {
      ixStart = 1;
      }
   else {
      ixStart = FirstNonBlankOrEnd( rl, 0         );
      ixEnd   = FirstBlankOrEnd   ( rl, ixStart+1 );
      }
   if( ixStart >= ixEnd ) { return false; }
   *pMin = ixStart;
   *pMax = ixEnd  ;
   return true;
   }

int FBOP::GetLineIsolateFilename( PCFBUF fb, Path::str_t &st, LINE yLine, COL xCol ) {
   if( yLine > fb->LastLine() ) {
      return -1;
      }
   auto rl( fb->PeekRawLine( yLine ) );
   if( 0==rl.length() ) {
      return -1;
      }
   const auto ixCol( FreeIdxOfCol( fb->TabWidth(), rl, xCol ) );  0 && DBG( "ixCol %" PR_SIZET ", rl.length() %" PR_SIZET, ixCol, rl.length() );
   if( ixCol > rl.length()-1 ) {
      return -1;
      }
   rl.remove_prefix( ixCol );
   sridx oMin, oMax;
   if( !IsolateFilename( &oMin, &oMax, rl ) ) {
      return 0;
      }
   st.assign( rl.data()+oMin, oMax-oMin );
   return 1;
   }

// multi-file grep/replace file selection:
//
// There are two forms for specifying files: a macro (one of { "mfspec_", "mfspec" }), or
// the contents of a buffer named by macro "mffile" (e.g. "mffile:=<tagged-files>")
//
// The macro forms are a string value containing an array of Path::chEnvSep-separated
// entries, each of which is a CFX ...  arg "CFX" help
//
// The buffer forms interpret each line as a macro-form string.
//
// Clearly this offers a surprising amount of semantic content in a
// "syntactically minimalist" package, so I think it's useful to preserve this
// syntatic option, while adding other filename source types.
//
// How?  By defining variants of the interface class StringGenerator:
//
//  * WildcardFilenameGenerator  (takes simple wildcard specifier)
//  * CfxFilenameGenerator (takes string having CFX semantics)
//  * FilelistCfxFilenameGenerator  (takes FBUF containing 1 CFX per line)
//
// Instances of any of these generators could be passed to (or even _created_ by
// variants of) objects which process multiple files.
//
// The StringGenerator type of class/object is basically the "turning on its
// head" of the current procedural code: automatic variables that now live
// safely on the stack in the procedureal model will now have to live inside the
// ...Generator object
//

PathGenNext WildcardFilenameGenerator::VGetNextName( Path::str_t &dest ) { enum { SD=0 };
   if( ExecutionHaltRequested() ) {
      dest.clear();
      return PathGenNext::cancelled;
      }
   dest = d_dm.GetNext();  SD && DBG( "%s '%s'", __PRETTY_FUNCTION__, dest.c_str() );
   if( !dest.empty() ) {
      return PathGenNext::item;
      }
   if( d_dm.Failed() ) {
      SetError( d_dm.Error() );
      return PathGenNext::error;
      }
   return PathGenNext::end;
   }

PathGenNext FilelistCfxFilenameGenerator::VGetNextName( Path::str_t &dest ) {
   dest.clear();
   while( true ) {
      if( d_pCfxGen ) {
         const auto next( d_pCfxGen->VGetNextName(dest) );
         if( next == PathGenNext::item ) {
            return next;
            }
         if( next == PathGenNext::cancelled ) {
            return next;
            }
         if( next == PathGenNext::error ) {
            SetError( d_pCfxGen->Error() );
            return next;
            }
         d_pCfxGen.reset();
         }
      if( ExecutionHaltRequested() ) {
         return PathGenNext::cancelled;
         }
      const auto glif_rv( FBOP::GetLineIsolateFilename( d_pFBuf, d_sbuf, d_curLine++, 0 ) );
      if( glif_rv < 0 ) { return PathGenNext::end; }
      if( glif_rv > 0 ) { d_pCfxGen = std::make_unique<CfxFilenameGenerator>( __PRETTY_FUNCTION__, d_sbuf, ONLY_FILES ); }
      }
   }

#ifdef fn_cfx
// $PATH:\%USERNAME%\*.exe  $PATH:${}$(PATH)*.exe  %USERPROFILE%\\\* $PATH:*.exe
// %TAGZ%\*.h;%TAGZ%*.hpp;$(TAGZ)*.hxx;$TAGZ:*.kh;$(TAGZ)*.c;$TAGZ:*.cpp;$TAGZ:*.cc;$TAGZ:*.cxx;$TAGZ:*.kc
// mfspec:=".\*.h;.\*.hpp;$(TAGZ)*.hxx;$TAGZ:*.kh;$(TAGZ)*.c;$TAGZ:*.cpp;$TAGZ:*.cc;$TAGZ:*.cxx;$TAGZ:*.kc"
// %PATH%\*.bat;${USERPROFILE}\Application Data\k_edit\*.$(lua|tmp)

bool ARG::cfx() {
   switch( d_argType ) {
      break;default:       return BadArg();
      break;case TEXTARG:
   }
   DBG( "[-] %s", d_textarg.pText );
   CfxQueryPlan query( d_textarg.pText );
   Path::str_t pbuf;
   auto ix(0);
   while( query.Next(pbuf) == FileQueryNext::item ) {
      DBG( "[%d] %s", ix++, pbuf.c_str() );
      }
   if( !query.Valid() ) { return ErrorDialogBeepf( "%s", query.Error().c_str() ); }
   return true;
   }
#endif

PathGenNext DirListGenerator::VGetNextName( Path::str_t &dest ) {
   if( ExecutionHaltRequested() ) {
      dest.clear();
      return PathGenNext::cancelled;
      }
   switch( d_query.Next(dest) ) {
      case FileQueryNext::item: return PathGenNext::item;
      case FileQueryNext::end:  return PathGenNext::end;
      case FileQueryNext::error:
         SetError( d_query.Error() );
         return PathGenNext::error;
      }
   Assert( 0 );
   return PathGenNext::error;
   }

DirListGenerator::DirListGenerator( std::string src, PCChar dirName )
   : PathStrGenerator( std::move(src) )
   , d_query( dirName ? dirName : Path::GetCwd(), g_fWcShowDotDir )
   {}

#ifdef fn_wct  // testbed for code used in setfile
bool ARG::wct() {
   pathbuf searchSpec;
   switch( d_argType ) {
      break;default:      return BadArg();
      break;case NOARG:   bcpy( searchSpec, "*" )  ;
      break;case TEXTARG: bcpy( searchSpec, d_textarg.pText );
      }
   DirListGenerator dirs( __PRETTY_FUNCTION__ );
   pathbuf pbuf;
   const auto pF( g_CurFBuf() );
   while( dirs.VGetNextName( span{pbuf} ) == PathGenNext::item ) {
      // if( !Path::IsDotOrDotDot( pbuf.c_str() ) )
      //    pF->FmtLastLine( pbuf );
      WildcardFilenameGenerator wcg( FmtStr<MAX_PATH>( "%s" DIRSEP_STR "%s", pbuf, searchSpec ), ONLY_FILES );
      pathbuf fbuf;
      while( wcg.VGetNextName( span{fbuf} ) == PathGenNext::item ) {
         pF->PutLastLineRaw( fbuf );
         }
      }
   return true;
   }
#endif

enum { MFSPEC_DB=0 };

CfxFilenameGenerator::CfxFilenameGenerator( std::string src, stref macroText, WildCardMatchMode matchMode )
   : PathStrGenerator( std::move(src) )
   , d_plan( macroText )
   , d_matchMode( matchMode )
   {
   MFSPEC_DB && DBG( "%s::'%" PR_BSR "'", __func__, BSR(macroText) );
   if( !d_plan.Valid() ) {
      SetError( d_plan.Error() );
      }
   }

CfxFilenameGenerator::~CfxFilenameGenerator() = default;

PathGenNext CfxFilenameGenerator::VGetNextName( Path::str_t &dest ) {
   dest.clear();
   if( !Error().empty() ) {
      return PathGenNext::error;
      }
   while( true ) {
      if( ExecutionHaltRequested() ) {
         return PathGenNext::cancelled;
         }
      if( d_pWcGen ) {
         const auto next( d_pWcGen->VGetNextName(dest) );
         if( next == PathGenNext::item ) {
            MFSPEC_DB && DBG( "%s+ '%s'", __func__, dest.c_str() );
            return next;
            }
         if( next == PathGenNext::cancelled ) {
            return next;
            }
         if( next == PathGenNext::error ) {
            SetError( d_pWcGen->Error() );
            return next;
            }
         d_pWcGen.reset();
         }
      const auto next( d_plan.Next(dest) );
      if( next == FileQueryNext::end ) {
         MFSPEC_DB && DBG( "%s- Exhausted", __func__ );
         return PathGenNext::end;
         }
      if( next == FileQueryNext::error ) {
         SetError( d_plan.Error() );
         return PathGenNext::error;
         }
      MFSPEC_DB && DBG( "%s+ WcGen <= '%s'", __func__, dest.c_str() );
      d_pWcGen = std::make_unique<WildcardFilenameGenerator>( __PRETTY_FUNCTION__, dest.c_str(), d_matchMode );
      }
   }

//
// the current problem:
//
// We would LIKE to be able to use SearchEnvDirListForFile to open files,
// HOWEVER:
//
// setfile takes some special parameter values
//  - pseudofile, e.g. "<ascii>"
//  - wildcard  , e.g. "*.*"
//
// PSEUDOFILE:
//    If a pseudofile is passed to CfxFilenameGenerator, it will return no
//    filenames (since pseudofile names are invalid OS filenames).  So this is
//    not a problem.
//
// WILDCARD:
//    This is a problem, since wildcards are quite valid to be passed to
//    CfxFilenameGenerator.  In this case, CfxFilenameGenerator will
//    return filenames that are a series of matches of the wildcard.  So we call
//    mfg.VGetNextName() ONCE and use the result (or lack thereof) directly.
//
//    The problem is that in cases (directly analogous to searching PATH
//    for a executable file), we want this behavior: for example
//    "$GUIDIFF:;$PATH:kdiff3.exe".  The first match is used.
//
//    BUT in other cases, we want to use CfxFilenameGenerator only to resolve
//    any embedded envvarspecs as a prerequisite to absolutizing the path part
//    of the argument, but not to expand any wildcards present in the NAME part
//    of the argument string (in this case, we'll subsequently be opening a new
//    WC-pseudofile which contains all WC matches of the argument string using
//    Fileread_Wildcard).  If we allow CfxFilenameGenerator to expand all WCs
//    in its argument, no WC chars will be present in any of
//    CfxFilenameGenerator's output (which prevents later WC expansion).
//
//    Further: in two cases, CfxFilenameGenerator will not be able to
//    provide a single path-expansion of its argument:
//
//    1) single-string argument containing WC chars with ENVVAR-prefix where ENVVAR expands to a LIST.
//    2) multi-string argument containing WC chars.
//
//    In either of these cases, if we're setfile'ing on the argument, the only
//    reason we're calling this function is to obtain as unambiguous a NAME for
//    the to-be-created WC-pseudofile which is going to be filled by
//    Fileread_Wildcard.  So maybe the best thing to do is return the argument
//    unaltered, and let Fileread_Wildcard do its thing.
//
//    So how do we tell the difference between the two cases above vs.  cases
//    where the path resolution is unambiguous?
//
//
// We DO want ENVIRONMENT VARIABLE expansion
//
// Current matrix
// --------------
//
// path        name        action               OK?
// ----        ----        ------               ---
// constant    constant    constant              Y      %PATH%\ls.*
// constant    wildcard    first WC match        N      $PATH:\ls.*
// envvar      constant    constant              Y      $(PATH)\ls.*
// envvar      wildcard    first WC match        N
// envlist     constant
// envlist     wildcard
//
// We need a "keep name-wildcard" option, and then need to SPLIT the pszSrc
// parameter into
//

STATIC_FXN void SearchEnvDirListForFile( Path::str_t &dest, const PCChar pszSrc, bool fKeepNameWildcard ) { enum { VERBOSE=0 };
#if defined(_WIN32)
   if( fKeepNameWildcard ) {
      if(  ToBOOL( strchr( pszSrc, Path::chEnvSep ) )  // presence of Path::chEnvSep overrides fKeepNameWildcard (since what
        || FBUF::FnmIsPseudo( pszSrc )                 // follows only makes sense if pszSrc is a single filename)
        ) {                                                                           VERBOSE && DBG( "%s *** '%s'", __func__, pszSrc );
         goto OUTPUT_EQ_INPUT;
         }
      const auto fname( Path::RefFnameExt( pszSrc ) );                                VERBOSE && DBG( "%s *** '%s' name='%" PR_BSR "'", __func__, pszSrc, BSR(fname) );
      if( HasWildcard( fname ) ) {
         goto OUTPUT_EQ_INPUT;
         }
      auto path( Path::RefDirnm( pszSrc ) );                                          VERBOSE && DBG( "%s *** '%s' path='%" PR_BSR "'", __func__, pszSrc, BSR(path) );
      if( path.empty() ) {
#if defined(_WIN32)
         path = ".";   // supply "." so CfxFilenameGenerator works
#endif
         }
      else {
         if( path.length() > WL( 3, 1 ) && Path::IsDirSepCh( path.back() ) ) {
            path.remove_suffix( 1 );  // remove the trailing PathSepCh so CfxFilenameGenerator works
            }
         }
      CfxFilenameGenerator mfg( std::string( __PRETTY_FUNCTION__ ) + " ONLY_DIRS", path, ONLY_DIRS );
      const auto next( mfg.VGetNextName(dest) );
      if( next == PathGenNext::item ) { // only care about FIRST match
         dest.append( fname );                                                        VERBOSE && DBG( "%s '%s' =.> '%s'"     , __func__, pszSrc, dest.c_str() );
         return;
         }
      if( next == PathGenNext::error ) {
         ErrorDialogBeepf( "%s", mfg.Error().c_str() );
         }
      const auto abs_pb( Path::Absolutize( pszSrc ) );
      if( abs_pb.empty() ) {                                                          VERBOSE && DBG( "%s '%s' =;> '%s'"     , __func__, pszSrc, abs_pb.c_str() );
         return;
         }
      dest = abs_pb;
      }
   else { // normal expansion
#if defined(_WIN32)
      CfxFilenameGenerator mfg( std::string( __PRETTY_FUNCTION__ ) + " ONLY_FILES", pszSrc, ONLY_FILES );
      const auto next( mfg.VGetNextName(dest) );
      if( next == PathGenNext::item ) {  /* only care about FIRST match */            VERBOSE && DBG( "%s '%s' =:> '%s'"     , __func__, pszSrc, dest.c_str() );
         return;
         }
      if( next == PathGenNext::error ) {
         ErrorDialogBeepf( "%s", mfg.Error().c_str() );
         }
#else
      dest = pszSrc;  /* FIXME FIXME FIXME FIXME FIXME FIXME FIXME FIXME FIXME */     VERBOSE && DBG( "%s '%s' =:> '%s'"     , __func__, pszSrc, dest.c_str() );
      return;
#endif
      }
OUTPUT_EQ_INPUT:
#endif
   dest = pszSrc;                                                                     VERBOSE && DBG( "%s '%s' => NO MATCH!", __func__, pszSrc );
   }

void SearchEnvDirListForFile( Path::str_t &st, bool fKeepNameWildcard ) {
   ALLOCA_STRDUP( tmp, srcLen, st.c_str(), st.length() );
   SearchEnvDirListForFile( st, tmp, fKeepNameWildcard );
   }

Path::str_t CompletelyExpandFName_wEnvVars( PCChar pszSrc ) { enum { SD=0 };
   if( FBUF::FnmIsPseudo( pszSrc ) ) {                               SD && DBG( "%s- (FnmIsPseudo) '%s'", __func__, pszSrc );
      return pszSrc;
      }
   Path::str_t st( pszSrc );
   if( LuaCtxt_Edit::ExpandEnvVarsOk( st ) ) {                       SD && DBG( "%s post-Lua expansion='%s'->'%s'", __func__, pszSrc, st.c_str() );
      }
   else {
      if( '$' == pszSrc[0] ) { SearchEnvDirListForFile( st ); }
      else                   { st = pszSrc; }
      }                                                              SD && DBG( "%s post-expansion='%s'", __func__, st.c_str() );
   if( isQuotedStr( st ) ) {  // Path::Absolutize misbehaves when given a quoted filename, so flag and give up
      ErrorDialogBeepf( "%s internal error: quoted '%s'", __func__, st.c_str() );
      return pszSrc;
      }
   st = Path::Absolutize( st.c_str() );                              SD && DBG( "%s- '%s'", __func__, st.c_str() );
   return st;
   }
