// Linux link-time fault injection for the editor integration tests only.
#include <cerrno>
#include <cstdarg>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

static bool fail( const char *operation ) {
   const auto requested = std::getenv("K_TEST_FAIL");
   return requested && std::strcmp(requested, operation) == 0;
   }

extern "C" {
int __real_open( const char *, int, ... );
ssize_t __real_read( int, void *, size_t );
ssize_t __real_write( int, const void *, size_t );
int __real_fsync( int );
int __real_close( int );
int __real_rename( const char *, const char * );
int __real_fstat( int, struct stat * );

int __wrap_fstat( int fd, struct stat *st ) {
   const int result = __real_fstat(fd, st);
   if( result == 0 && fail("remount") && access("remounted", F_OK) == 0 ) {
      ++st->st_dev;
      }
   return result;
   }

// Change the pathname after verification reads the old bytes, leaving
// the descriptor and its metadata intact.
static ssize_t afterRead( int fd, ssize_t result ) {
   if( result > 0 && (fail("verify-rename") || fail("verify-error")) ) {
      struct stat opened, target;
      if( access("remounted", F_OK) == 0 && __real_fstat(fd, &opened) == 0
       && stat("doc.txt", &target) == 0 && opened.st_ino == target.st_ino ) {
         if( fail("verify-error") ) { errno = EIO; return -1; }
         __real_rename("replacement", "doc.txt");
         }
      }
   return result;
   }

// Fail once per file. A second automatic attempt would incorrectly
// select the skipped file, while an explicit retry should succeed.
static thread_local int failReadFd = -1;
int __wrap_open( const char *path, int flags, ... ) {
   mode_t mode = 0;
   if( (flags & O_CREAT) || (flags & O_TMPFILE) == O_TMPFILE ) {
      va_list args;
      va_start(args, flags);
      mode = va_arg(args, mode_t);
      va_end(args);
      }
   if( fail("offline") && (flags & O_ACCMODE) == O_RDONLY ) {
      static thread_local bool down = false, missing = false, interrupted = false;
      const char *base = std::strrchr(path, '/');
      if( base && !down && !std::strcmp(base, "/down.txt") ) {
         down = true;
         errno = EHOSTDOWN;
         return -1;
         }
      if( base && !missing && !std::strcmp(base, "/missing.txt") ) {
         missing = true;
         errno = ENOENT;
         return -1;
         }
      if( base && !interrupted && !std::strcmp(base, "/interrupted.txt") ) {
         interrupted = true;
         failReadFd = __real_open(path, flags, mode);
         return failReadFd;
         }
      }
   return __real_open(path, flags, mode);
   }

ssize_t __wrap_read( int fd, void *data, size_t count ) {
   if( fd == failReadFd && fd >= 0 ) {
      errno = EHOSTUNREACH;
      return -1;
      }
   return afterRead(fd, __real_read(fd, data, count));
   }

#ifdef __GLIBC__
// Fortified optimized builds can call __read_chk instead of read.
ssize_t __real___read_chk( int, void *, size_t, size_t );
ssize_t __wrap___read_chk( int fd, void *data, size_t count, size_t size ) {
   if( fd == failReadFd && fd >= 0 ) {
      errno = EHOSTUNREACH;
      return -1;
      }
   return afterRead(fd, __real___read_chk(fd, data, count, size));
   }
#endif

ssize_t __wrap_write( int fd, const void *data, size_t count ) {
   if( fd > STDERR_FILENO && fail("write") ) {
      errno = ENOSPC;
      return -1;
      }
   return __real_write(fd, data, count);
   }

static thread_local int syncedFd = -1;

int __wrap_fsync( int fd ) {
   if( fail("fsync") ) {
      errno = EIO;
      return -1;
      }
   if( fail("close") ) { syncedFd = fd; }
   if( fail("same-mtime") ) {
      // Set the staged timestamp before K records the version it will publish.
      struct stat orig;
      if( stat("doc.txt", &orig) != 0 ) { return -1; }
      const timespec times[] = { orig.st_atim, orig.st_mtim };
      if( futimens(fd, times) != 0 ) { return -1; }
      }
   if( fail("concurrent-write") ) {
      const int other = open("doc.txt", O_WRONLY | O_TRUNC);
      if( other < 0 ) { return -1; }
      const auto n = __real_write(other, "external edit\n", 14);
      if( __real_close(other) != 0 || n != 14 ) { return -1; }
      }
   return __real_fsync(fd);
   }

int __wrap_close( int fd ) {
   if( fd == failReadFd ) { failReadFd = -1; }
   const auto result = __real_close(fd);
   if( fd == syncedFd && fd >= 0 ) {
      syncedFd = -1;
      errno = EIO;
      return -1;
      }
   return result;
   }

int __wrap_rename( const char *from, const char *to ) {
   if( fail("rename") && std::strstr(to, "/doc.txt") && !std::strstr(to, "/.kbackup/") ) {
      errno = EACCES;
      return -1;
      }
   return __real_rename(from, to);
   }
}
