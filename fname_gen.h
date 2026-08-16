//
// Copyright 2015,2021 by Kevin L. Goodwin [fwmechanic@gmail.com]; All rights reserved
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

#pragma once

#include "ed_main.h"
#include "file_query.h"

#include <utility>

enum class PathGenNext { item, end, cancelled, error };

class PathStrGenerator {  // interface class
   NO_COPYCTOR(PathStrGenerator);
   NO_ASGN_OPR(PathStrGenerator);
   std::string d_src;
   std::string d_error;
protected:
   void SetError( std::string error ) { d_error = std::move(error); }
public:
   explicit PathStrGenerator( std::string src ) : d_src( std::move(src) ) {}
   virtual PathGenNext VGetNextName( Path::str_t &dest ) = 0;
   stref srSrc() const { return d_src; }
   const std::string &Error() const { return d_error; }
   virtual ~PathStrGenerator() = default;
   };

class WildcardFilenameGenerator : public PathStrGenerator {
   NO_COPYCTOR(WildcardFilenameGenerator);
   NO_ASGN_OPR(WildcardFilenameGenerator);
   DirMatches d_dm;
public:
   WildcardFilenameGenerator( std::string src, PCChar string, WildCardMatchMode matchMode=ONLY_FILES )
      : PathStrGenerator( std::move(src) )
      , d_dm( string, nullptr, matchMode )
      {}
   // DTOR auto-generated
   PathGenNext VGetNextName( Path::str_t &dest ) override;
   };

class DirListGenerator : public PathStrGenerator {
   NO_COPYCTOR( DirListGenerator );
   NO_ASGN_OPR( DirListGenerator );
   DirectoryTreeQuery d_query;
public:
   DirListGenerator( std::string src, PCChar dirName=nullptr );
   ~DirListGenerator() override = default;
   PathGenNext VGetNextName( Path::str_t &dest ) override;
   };

class CfxFilenameGenerator : public PathStrGenerator {
   NO_COPYCTOR(CfxFilenameGenerator);
   NO_ASGN_OPR(CfxFilenameGenerator);
   std::unique_ptr<WildcardFilenameGenerator> d_pWcGen;
   CfxQueryPlan                         d_plan;
   WildCardMatchMode                    d_matchMode;
public:
   CfxFilenameGenerator( std::string src, stref macroText, WildCardMatchMode matchMode );
   PathGenNext VGetNextName( Path::str_t &dest ) override;
   ~CfxFilenameGenerator() override;
   };

//-----------------------------------

class FilelistCfxFilenameGenerator : public PathStrGenerator {
   NO_COPYCTOR( FilelistCfxFilenameGenerator );
   NO_ASGN_OPR( FilelistCfxFilenameGenerator );
   PFBUF                  d_pFBuf;
   LINE                   d_curLine = 0;
   std::unique_ptr<CfxFilenameGenerator> d_pCfxGen;
   Path::str_t            d_sbuf;
public:
   FilelistCfxFilenameGenerator( std::string src, PFBUF pFBuf )
      : PathStrGenerator( std::move(src) )
      , d_pFBuf( pFBuf )
      {}
   PathGenNext VGetNextName( Path::str_t &dest ) override;
   ~FilelistCfxFilenameGenerator() override = default;
   };

//-----------------------------------
