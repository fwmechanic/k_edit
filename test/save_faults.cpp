// Linux link-time fault injection for the editor integration tests only.
#include <cerrno>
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
ssize_t __real_write( int, const void *, size_t );
int __real_fsync( int );
int __real_close( int );
int __real_rename( const char *, const char * );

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
