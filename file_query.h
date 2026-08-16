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

#pragma once

#include <deque>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

// The query layer deliberately knows nothing about FBUFs, editor cancellation,
// or a particular filesystem-enumeration backend.  It turns K's compact CFX
// syntax into concrete filespecs and provides the native directory walker used
// by the current backend.

enum class FileQueryNext { item, end, error };

// Win32 FindFirstFile reports a wildcard with no matches differently depending
// on whether the leaf or an earlier path component is absent.  Both mean that
// a query entry produced no matches, not that the whole query failed.
bool WindowsFindFirstFailureIsNoMatch( unsigned long errorCode );

class CfxQueryPlan {
public:
   struct EnvValue {
      bool        defined = false;
      std::string value;
      };
   using EnvLookup = std::function<EnvValue(std::string_view)>;

   explicit CfxQueryPlan( std::string_view source, EnvLookup envLookup = {} );

   bool Valid() const { return d_error.empty(); }
   const std::string &Error() const { return d_error; }
   FileQueryNext Next( std::string &dest );

private:
   struct Replacement {
      size_t                   start = 0;
      size_t                   length = 0;
      std::vector<std::string> values;
      };
   struct Entry {
      std::string              source;
      std::vector<Replacement> replacements;
      };

   std::vector<Entry>  d_entries;
   std::vector<size_t> d_valueIndexes;
   size_t              d_entryIndex = 0;
   std::string         d_error;

   void AdvanceCombination();
   };

class DirectoryTreeQuery {
public:
   DirectoryTreeQuery( std::string root, bool includeDotDirectories, bool followSymlinks = true );
   ~DirectoryTreeQuery();

   DirectoryTreeQuery( const DirectoryTreeQuery & ) = delete;
   DirectoryTreeQuery &operator=( const DirectoryTreeQuery & ) = delete;

   const std::string &Error() const { return d_error; }
   FileQueryNext Next( std::string &dest );

private:
   std::string                     d_root;
   const bool                      d_includeDotDirectories;
   const bool                      d_followSymlinks;
   bool                            d_emitRoot = true;
   bool                            d_iteratorActive = false;
   std::deque<std::string>         d_pending;
   std::unordered_set<std::string> d_seen;
   std::string                     d_error;

   // std::filesystem::directory_iterator is kept out of this public header's
   // data layout so platform filesystem headers remain localized.
   class IteratorState;
   std::unique_ptr<IteratorState> d_iterator;

   bool RememberDirectory( std::string_view directory, bool ignoreDisappearance );
   };
