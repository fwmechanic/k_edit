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

#include "file_query.h"

#include <cassert>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace {

using EnvMap = std::map<std::string, std::string, std::less<>>;

CfxQueryPlan::EnvLookup lookup_from( const EnvMap &environment ) {
   return [&environment]( std::string_view name ) {
      const auto found( environment.find(name) );
      return found == environment.end()
         ? CfxQueryPlan::EnvValue{}
         : CfxQueryPlan::EnvValue{ true, found->second };
      };
   }

std::vector<std::string> collect( CfxQueryPlan &query ) {
   std::vector<std::string> result;
   std::string value( "must be cleared" );
   while( query.Next(value) == FileQueryNext::item ) {
      result.push_back( value );
      value = "must be cleared";
      }
   assert( value.empty() );
   return result;
   }

void test_cfx_query_plan() {
   const EnvMap environment{
      { "A", "x;y" },
      { "B", "1;2" },
      { "EMPTY", "" }
      };

   {
   CfxQueryPlan query( "one;;two;", lookup_from(environment) );
   assert( query.Valid() );
   assert( (collect(query) == std::vector<std::string>{ "one", "two" }) );
   }

   {
   CfxQueryPlan query( "$(A)/%B%", lookup_from(environment) );
   assert( (collect(query) == std::vector<std::string>{ "x/1", "x/2", "y/1", "y/2" }) );
   }
   {
   CfxQueryPlan query( "$A:/${B}", lookup_from(environment) );
   assert( (collect(query) == std::vector<std::string>{ "x/1", "x/2", "y/1", "y/2" }) );
   }
   {
   CfxQueryPlan query( "*.$(h|hpp)", lookup_from(environment) );
   assert( (collect(query) == std::vector<std::string>{ "*.h", "*.hpp" }) );
   }
   {
   CfxQueryPlan query( "*.$(h|hpp)|", lookup_from(environment) );
   assert( (collect(query) == std::vector<std::string>{ "*.h|", "*.hpp|" }) );
   }
   {
   CfxQueryPlan query( "$(MISSING)/x", lookup_from(environment) );
   assert( (collect(query) == std::vector<std::string>{ "./x" }) );
   }
   {
   CfxQueryPlan query( "$(EMPTY)/x", lookup_from(environment) );
   assert( (collect(query) == std::vector<std::string>{ "./x" }) );
   }
   {
   CfxQueryPlan query( "pre/$(MISSING)/x", lookup_from(environment) );
   assert( (collect(query) == std::vector<std::string>{ "pre/$(MISSING)/x" }) );
   }
   {
   CfxQueryPlan query( "pre/$()/x", lookup_from(environment) );
   assert( (collect(query) == std::vector<std::string>{ "pre/$()/x" }) );
   }
   {
   CfxQueryPlan query( "$(A)/ok;$(BROKEN", lookup_from(environment) );
   assert( !query.Valid() );
   std::string value( "must be cleared" );
   assert( query.Next(value) == FileQueryNext::error );
   assert( value.empty() );
   assert( !query.Error().empty() );
   }
   }

void test_windows_find_first_error_classification() {
   assert( WindowsFindFirstFailureIsNoMatch(2) ); // ERROR_FILE_NOT_FOUND
   assert( WindowsFindFirstFailureIsNoMatch(3) ); // ERROR_PATH_NOT_FOUND
   assert( !WindowsFindFirstFailureIsNoMatch(5) ); // ERROR_ACCESS_DENIED
   }

class TempTree {
public:
   TempTree() {
      const auto nonce( std::chrono::steady_clock::now().time_since_epoch().count() );
      d_root = std::filesystem::temp_directory_path()
             / ("k-file-query-" + std::to_string(nonce));
      std::filesystem::create_directories( d_root / "a" / "aa" );
      std::filesystem::create_directories( d_root / "b" );
      std::filesystem::create_directories( d_root / ".hidden" / "inside" );
      std::ofstream( d_root / "not-a-directory" ) << "content";

      std::error_code ec;
      std::filesystem::create_directory_symlink( d_root, d_root / "a" / "aa" / "back", ec );
      d_cycleCreated = !ec;
      d_cycleError = ec.message();
      }

   ~TempTree() {
      std::error_code ec;
      std::filesystem::remove_all( d_root, ec );
      }

   const std::filesystem::path &Root() const { return d_root; }
   bool CycleCreated() const { return d_cycleCreated; }
   const std::string &CycleError() const { return d_cycleError; }

private:
   std::filesystem::path d_root;
   bool                  d_cycleCreated = false;
   std::string           d_cycleError;
   };

std::set<std::string> collect_relative_directories( DirectoryTreeQuery &query,
                                                     const std::filesystem::path &root ) {
   std::set<std::string> result;
   std::string value;
   for( size_t guard=0 ; guard != 20 ; ++guard ) {
      const auto next( query.Next(value) );
      if( next == FileQueryNext::end ) {
         return result;
         }
      assert( next == FileQueryNext::item );
      auto relative( std::filesystem::weakly_canonical(std::filesystem::path(value))
                     .lexically_relative(std::filesystem::weakly_canonical(root)) );
      result.insert( relative.empty() ? "." : relative.generic_string() );
      }
   assert( false && "directory traversal did not terminate (possible cycle)" );
   return result;
   }

void test_directory_tree_query() {
   TempTree tree;
   if( tree.CycleCreated() ) {
      std::error_code ec;
      assert( std::filesystem::is_symlink(tree.Root() / "a" / "aa" / "back", ec) );
      assert( !ec );
      }
   else {
      std::fprintf( stderr, "SKIP symlink-cycle assertion: %s\n", tree.CycleError().c_str() );
      }
   {
   DirectoryTreeQuery query( tree.Root().string(), false );
   assert( (collect_relative_directories(query, tree.Root())
            == std::set<std::string>{ ".", "a", "a/aa", "b" }) );
   }
   {
   DirectoryTreeQuery query( tree.Root().string(), true );
   assert( (collect_relative_directories(query, tree.Root())
            == std::set<std::string>{ ".", ".hidden", ".hidden/inside", "a", "a/aa", "b" }) );
   }
   {
   DirectoryTreeQuery query( (tree.Root() / "missing").string(), false );
   std::string value;
   assert( query.Next(value) == FileQueryNext::error );
   assert( !query.Error().empty() );
   assert( query.Next(value) == FileQueryNext::error );
   }
   {
   TempTree changingTree;
   DirectoryTreeQuery query( changingTree.Root().string(), false );
   std::string value;
   bool removedQueuedDirectory( false );
   bool reachedEnd( false );
   for( size_t guard=0 ; guard != 20 ; ++guard ) {
      const auto next( query.Next(value) );
      if( next == FileQueryNext::end ) {
         reachedEnd = true;
         break;
         }
      assert( next == FileQueryNext::item );
      auto path{ std::filesystem::path(value) };
      if( path.filename().empty() ) { path = path.parent_path(); }
      if( !removedQueuedDirectory && path.filename() == "a" ) {
         std::error_code ec;
         std::filesystem::remove_all( changingTree.Root() / "a", ec );
         assert( !ec );
         removedQueuedDirectory = true;
         }
      }
   assert( removedQueuedDirectory );
   assert( reachedEnd );
   }
   }

} // unnamed namespace

int main() {
   test_cfx_query_plan();
   test_windows_find_first_error_classification();
   test_directory_tree_query();
   return 0;
   }
