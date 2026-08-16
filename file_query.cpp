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

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <system_error>
#include <utility>

namespace {

std::vector<std::string> split_string( std::string_view source, char delimiter, bool discardEmpty ) {
   std::vector<std::string> result;
   size_t start( 0 );
   while( start <= source.length() ) {
      const auto end( source.find( delimiter, start ) );
      const auto length( (end == std::string_view::npos ? source.length() : end) - start );
      if( !discardEmpty || length != 0 ) {
         result.emplace_back( source.substr( start, length ) );
         }
      if( end == std::string_view::npos ) {
         break;
         }
      start = end + 1;
      }
   return result;
   }

CfxQueryPlan::EnvValue getenv_value( std::string_view name ) {
   const std::string ascizName( name );
   const auto value( std::getenv( ascizName.c_str() ) );
   return value ? CfxQueryPlan::EnvValue{ true, value } : CfxQueryPlan::EnvValue{};
   }

std::string preferred_path_string( const std::filesystem::path &path ) {
   auto preferred( path );
   preferred.make_preferred();
   return preferred.string();
   }

bool is_dot_directory_name( const std::filesystem::path &path ) {
   const auto name( path.filename().string() );
   return !name.empty() && name.front() == '.';
   }

bool is_disappearance_error( const std::error_code &error ) {
   return error == std::errc::no_such_file_or_directory
       || error == std::errc::not_a_directory;
   }

void normalize_directory_key( std::string &key ) {
#if defined(_WIN32)
   std::ranges::transform( key, key.begin(), []( unsigned char ch ) {
      return static_cast<char>( std::tolower(ch) );
      } );
#else
   (void)key;
#endif
   }

} // unnamed namespace

bool WindowsFindFirstFailureIsNoMatch( unsigned long errorCode ) {
   constexpr unsigned long windowsErrorFileNotFound( 2 );
   constexpr unsigned long windowsErrorPathNotFound( 3 );
   return errorCode == windowsErrorFileNotFound || errorCode == windowsErrorPathNotFound;
   }

CfxQueryPlan::CfxQueryPlan( std::string_view source, EnvLookup envLookup ) {
   if( !envLookup ) {
      envLookup = getenv_value;
      }

   for( auto &entrySource : split_string( source, ';', true ) ) {
      Entry entry;
      entry.source = std::move( entrySource );

      size_t cursor( 0 );
      while( cursor < entry.source.length() ) {
         const auto refStart( entry.source.find_first_of( "$%", cursor ) );
         if( refStart == std::string::npos ) {
            break;
            }

         auto nameStart( refStart + 1 );
         char terminator;
         if( entry.source[refStart] == '%' ) {
            terminator = '%';
            }
         else if( nameStart < entry.source.length() && entry.source[nameStart] == '(' ) {
            ++nameStart;
            terminator = ')';
            }
         else if( nameStart < entry.source.length() && entry.source[nameStart] == '{' ) {
            ++nameStart;
            terminator = '}';
            }
         else {
            terminator = ':';
            }

         const auto nameEnd( entry.source.find( terminator, nameStart ) );
         if( nameEnd == std::string::npos ) {
            d_error = "unterminated environment reference at offset " + std::to_string(refStart)
                    + " in '" + entry.source + "'";
            d_entries.clear();
            return;
            }
         cursor = nameEnd + 1;
         if( nameEnd == nameStart ) {
            continue; // Preserve an empty reference literally, matching the old grammar.
            }

         const std::string_view name( entry.source.data() + nameStart, nameEnd - nameStart );
         auto envValue( envLookup( name ) );
         std::vector<std::string> values;
         if( !envValue.defined && name.find('|') != std::string_view::npos ) {
            values = split_string( name, '|', false );
            }
         else if( (!envValue.defined || envValue.value.empty()) && refStart == 0 ) {
            values.emplace_back( "." );
            }
         else if( envValue.defined && !envValue.value.empty() ) {
            values = split_string( envValue.value, ';', false );
            }

         if( !values.empty() ) {
            entry.replacements.push_back( Replacement{
               refStart,
               nameEnd - refStart + 1,
               std::move(values)
               } );
            }
         }
      d_entries.push_back( std::move(entry) );
      }

   if( !d_entries.empty() ) {
      d_valueIndexes.assign( d_entries.front().replacements.size(), 0 );
      }
   }

void CfxQueryPlan::AdvanceCombination() {
   auto &entry( d_entries[d_entryIndex] );
   for( auto index( d_valueIndexes.size() ); index > 0 ; --index ) {
      const auto replacementIndex( index - 1 );
      auto &valueIndex( d_valueIndexes[replacementIndex] );
      if( ++valueIndex < entry.replacements[replacementIndex].values.size() ) {
         return;
         }
      valueIndex = 0;
      }

   ++d_entryIndex;
   d_valueIndexes.clear();
   if( d_entryIndex < d_entries.size() ) {
      d_valueIndexes.assign( d_entries[d_entryIndex].replacements.size(), 0 );
      }
   }

FileQueryNext CfxQueryPlan::Next( std::string &dest ) {
   dest.clear();
   if( !Valid() ) {
      return FileQueryNext::error;
      }
   if( d_entryIndex >= d_entries.size() ) {
      return FileQueryNext::end;
      }

   const auto &entry( d_entries[d_entryIndex] );
   size_t literalStart( 0 );
   for( size_t replacementIndex=0 ; replacementIndex < entry.replacements.size() ; ++replacementIndex ) {
      const auto &replacement( entry.replacements[replacementIndex] );
      dest.append( entry.source, literalStart, replacement.start - literalStart );
      dest.append( replacement.values[d_valueIndexes[replacementIndex]] );
      literalStart = replacement.start + replacement.length;
      }
   dest.append( entry.source, literalStart, std::string::npos );
   AdvanceCombination();
   return FileQueryNext::item;
   }

class DirectoryTreeQuery::IteratorState {
public:
   std::filesystem::directory_iterator current;
   std::filesystem::directory_iterator end;
   };

DirectoryTreeQuery::DirectoryTreeQuery( std::string root, bool includeDotDirectories, bool followSymlinks )
   : d_root( std::move(root) )
   , d_includeDotDirectories( includeDotDirectories )
   , d_followSymlinks( followSymlinks )
   , d_iterator( std::make_unique<IteratorState>() )
   {}

DirectoryTreeQuery::~DirectoryTreeQuery() = default;

bool DirectoryTreeQuery::RememberDirectory( std::string_view directory, bool ignoreDisappearance ) {
   std::error_code ec;
   const auto canonical( std::filesystem::canonical(std::filesystem::path(std::string(directory)), ec) );
   if( ec ) {
      if( ignoreDisappearance && is_disappearance_error(ec) ) {
         return false;
         }
      d_error = "cannot canonicalize directory '" + std::string(directory) + "': " + ec.message();
      return false;
      }
   auto key( canonical.generic_string() );
   normalize_directory_key( key );
   return d_seen.insert( std::move(key) ).second;
   }

FileQueryNext DirectoryTreeQuery::Next( std::string &dest ) {
   dest.clear();
   if( !d_error.empty() ) {
      return FileQueryNext::error;
      }

   if( d_emitRoot ) {
      d_emitRoot = false;
      std::error_code ec;
      const auto rootPath{ std::filesystem::path(d_root) };
      if( !std::filesystem::is_directory(rootPath, ec) || ec ) {
         d_error = "directory root '" + d_root + "' is not accessible";
         if( ec ) {
            d_error.append( ": " ).append( ec.message() );
            }
         return FileQueryNext::error;
         }
      if( !RememberDirectory(d_root, false) ) {
         return FileQueryNext::error;
         }
      d_pending.push_back( d_root );
      dest = d_root;
      return FileQueryNext::item;
      }

   while( true ) {
      if( !d_iteratorActive ) {
         if( d_pending.empty() ) {
            return FileQueryNext::end;
            }
         const auto directory( std::move(d_pending.front()) );
         d_pending.pop_front();
         std::error_code ec;
         d_iterator->current = std::filesystem::directory_iterator( std::filesystem::path(directory), ec );
         if( ec ) {
            if( is_disappearance_error(ec) ) {
               continue;
               }
            d_error = "cannot enumerate directory '" + directory + "': " + ec.message();
            return FileQueryNext::error;
            }
         d_iteratorActive = true;
         }

      if( d_iterator->current == d_iterator->end ) {
         d_iteratorActive = false;
         continue;
         }

      const auto entry( *d_iterator->current );
      std::error_code incrementError;
      d_iterator->current.increment( incrementError );
      if( incrementError ) {
         if( is_disappearance_error(incrementError) ) {
            d_iteratorActive = false;
            continue;
            }
         d_error = "directory enumeration failed: " + incrementError.message();
         return FileQueryNext::error;
         }

      std::error_code typeError;
      const auto symlink( entry.is_symlink(typeError) );
      if( typeError ) {
         if( is_disappearance_error(typeError) ) {
            continue;
            }
         d_error = "cannot inspect directory entry '" + preferred_path_string(entry.path())
                 + "': " + typeError.message();
         return FileQueryNext::error;
         }
      if( symlink && !d_followSymlinks ) {
         continue;
         }
      if( !entry.is_directory(typeError) || typeError ) {
         if( typeError ) {
            if( is_disappearance_error(typeError) ) {
               continue;
               }
            d_error = "cannot inspect directory entry '" + preferred_path_string(entry.path())
                    + "': " + typeError.message();
            return FileQueryNext::error;
            }
         continue;
         }
      if( !d_includeDotDirectories && is_dot_directory_name(entry.path()) ) {
         continue;
         }

      auto child( preferred_path_string(entry.path()) );
      if( !RememberDirectory(child, true) ) {
         if( !d_error.empty() ) {
            return FileQueryNext::error;
            }
         continue; // Already visited through a symlink, junction, or alias.
         }
      d_pending.push_back( child );
      dest = std::move( child );
      const auto separator( std::filesystem::path::preferred_separator );
      if( dest.empty() || dest.back() != separator ) {
         dest.push_back( separator );
         }
      return FileQueryNext::item;
      }
   }
