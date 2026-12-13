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

#ifdef UNITTEST_LINUX_PROCESS
#include <atomic>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <span>
#include <string>
#include <thread>
#include <unistd.h>
#include <pthread.h>
#include <sys/wait.h>
using PCChar = const char *;
using stbuf = std::span<char>;
#define STATIC_FXN static
#define STATIC_CONST static const
#define DBG(...) 0
#else
#include "ed_main.h"
#include "my_fio.h"

// #include <functional>
#include <thread>
#include <mutex>
#include <atomic>
#include <chrono>

#include <signal.h>
#include <pthread.h>
#include <fcntl.h>
#include <sys/wait.h>
#endif

enum { INVALID_ProcessId = 0, INVALID_fd = -1, PIPE_RD=0, PIPE_WR=1 };

#ifdef UNITTEST_LINUX_PROCESS
STATIC_CONST auto ChildExitGracePeriod = std::chrono::milliseconds(100);
STATIC_CONST auto ChildHangupGracePeriod = std::chrono::milliseconds(100);
STATIC_CONST auto ChildTerminateGracePeriod = std::chrono::milliseconds(100);
STATIC_CONST auto ChildKillGracePeriod = std::chrono::milliseconds(500);
#else
STATIC_CONST auto ChildExitGracePeriod = std::chrono::seconds(1);
STATIC_CONST auto ChildHangupGracePeriod = std::chrono::seconds(1);
STATIC_CONST auto ChildTerminateGracePeriod = std::chrono::seconds(2);
STATIC_CONST auto ChildKillGracePeriod = std::chrono::seconds(1);
#endif

enum class ChildWaitResult {
   Reaped,
   TimedOut,
   Failed,
   };

STATIC_FXN ChildWaitResult WaitForChildUntil( int pid, int *status, std::chrono::steady_clock::time_point deadline ) {
   while( true ) {
      const auto rv( waitpid( pid, status, WNOHANG ) );
      if( rv == pid ) {
         return ChildWaitResult::Reaped;
         }
      if( rv < 0 ) {
         if( errno == EINTR ) {
            continue;
            }
         DBG( "%s: waitpid(%d) failed: %s", __func__, pid, strerror(errno) );
         return ChildWaitResult::Failed;
         }
      if( std::chrono::steady_clock::now() >= deadline ) {
         return ChildWaitResult::TimedOut;
         }
      std::this_thread::sleep_for( std::chrono::milliseconds(10) );
      }
   }

STATIC_FXN bool SignalProcessGroup( int pid, int signalNumber ) {
   if( kill( -pid, signalNumber ) == 0 || errno == ESRCH ) {
      return true;
      }
   DBG( "%s: kill(%d, %d) failed: %s", __func__, -pid, signalNumber, strerror(errno) );
   return false;
   }

// SIGWINCH (terminal-resize) must be handled by the MAIN thread: that is the
// thread blocked in ncurses getch()/read(), and ncurses only synthesizes
// KEY_RESIZE when SIGWINCH interrupts that read() (its have_sigwinch test lives
// solely in getch()'s post-read ERR path).  A process-directed signal can be
// delivered to ANY thread that does not block it, so we block SIGWINCH in every
// thread we spawn, leaving the main thread as the sole eligible recipient.  See
// the KEY_RESIZE handling in kkp_conin.cpp / ncurses_conin.cpp.
STATIC_FXN void SetSigwinchBlockedInThisThread( bool blocked ) {
   sigset_t set;
   sigemptyset( &set );
   sigaddset( &set, SIGWINCH );
   pthread_sigmask( blocked ? SIG_BLOCK : SIG_UNBLOCK, &set, nullptr );
   }

class piped_forker {
   int     d_fd  =  INVALID_fd;
   std::atomic<int> d_pid{ INVALID_ProcessId };
   int     d_exit_status = -1;
#ifdef UNITTEST_LINUX_PROCESS
   bool    d_ignoreGracefulSignals = false;
#endif
   int     ReapChild();
public:
   piped_forker() = default;
   piped_forker( const piped_forker & ) = delete;
   piped_forker &operator=( const piped_forker & ) = delete;
   bool    ForkChildOk( const char *command );
   int     ProcessId() const { return d_pid.load( std::memory_order_acquire ); }
   bool    TerminateProcessGroup();
   int     Status() const {  1 && DBG( "%s d_exit_status=%d", __func__, d_exit_status );
      return d_exit_status;
      }
   ssize_t Read( stbuf dest );
#ifdef UNITTEST_LINUX_PROCESS
   int ReapForTest() { return ReapChild(); }
   void IgnoreGracefulSignalsForTest() { d_ignoreGracefulSignals = true; }
#endif
   };

int piped_forker::ReapChild() {
   if( d_fd != INVALID_fd ) {
      close( d_fd );
      d_fd = INVALID_fd;
      }
   const auto pid( d_pid.exchange( INVALID_ProcessId, std::memory_order_acq_rel ) );
   if( pid != INVALID_ProcessId ) {
      int status = 0;
      auto waitResult( WaitForChildUntil( pid, &status, std::chrono::steady_clock::now() + ChildExitGracePeriod ) );
      if( waitResult == ChildWaitResult::TimedOut ) {
         SignalProcessGroup( pid, SIGHUP );
         waitResult = WaitForChildUntil( pid, &status, std::chrono::steady_clock::now() + ChildHangupGracePeriod );
         }
      if( waitResult == ChildWaitResult::TimedOut ) {
         SignalProcessGroup( pid, SIGTERM );
         waitResult = WaitForChildUntil( pid, &status, std::chrono::steady_clock::now() + ChildTerminateGracePeriod );
         }
      if( waitResult == ChildWaitResult::TimedOut ) {
         SignalProcessGroup( pid, SIGKILL );
         waitResult = WaitForChildUntil( pid, &status, std::chrono::steady_clock::now() + ChildKillGracePeriod );
         }
      if( waitResult == ChildWaitResult::Reaped ) {
         1 && DBG( "%s waitpid status=%d", __func__, status );
         if( WIFEXITED(status) ) {
            d_exit_status = WEXITSTATUS( status );
            }
         else if( WIFSIGNALED(status) ) {
            d_exit_status = 128 + WTERMSIG( status );
            }
         }
      1 && DBG( "%s d_exit_status=%d", __func__, d_exit_status );
      }
   return d_exit_status;
   }

bool piped_forker::TerminateProcessGroup() {
   const auto pid( ProcessId() );
   if( pid == INVALID_ProcessId ) {
      return false;
      }
   if( !SignalProcessGroup( pid, SIGTERM ) ) {
      return false;
      }
   std::this_thread::sleep_for( ChildTerminateGracePeriod );
   return pid != ProcessId() || SignalProcessGroup( pid, SIGKILL );
   }

ssize_t piped_forker::Read( stbuf dest ) {
   if( d_fd == INVALID_fd ) {
      return 0;
      }
   ssize_t rv;
   do {
      rv = read( d_fd, dest.data(), dest.size() );
      } while( rv < 0 && errno == EINTR );
   0 && DBG( "%s-[%d] %ld", __func__, d_fd, rv );
   if( rv <= 0 ) { ReapChild(); }
   return rv;
   }

bool piped_forker::ForkChildOk( const char *command ) {  DBG( "%s+(from %d) '%s'", __func__, getpid(), command );
   d_pid.store( INVALID_ProcessId, std::memory_order_release );
   int pipefds[2];
   if( pipe( pipefds ) == -1 ) {
      perror( "pipe" );
      return false;
      }

   const auto pid( fork() );
   switch( pid ) {
      case -1: d_pid.store( INVALID_ProcessId, std::memory_order_release );
               close( pipefds[PIPE_RD] );
               close( pipefds[PIPE_WR] );
               perror( "fork" );  /* fail */
               return false;

      case 0: {signal( SIGPIPE, SIG_DFL );  /* child */  // FIXME: close other opened descriptor
#ifdef UNITTEST_LINUX_PROCESS
               if( d_ignoreGracefulSignals ) {
                  signal( SIGHUP, SIG_IGN );
                  signal( SIGTERM, SIG_IGN );
                  }
#endif
               SetSigwinchBlockedInThisThread( false );  // don't impose our worker-thread SIGWINCH block on the spawned program
               close( pipefds[PIPE_RD] );
               close( 0 );
               const int nevdullfh( open("/dev/null", O_RDONLY) );
               if( nevdullfh != 0
                || dup2( pipefds[PIPE_WR], STDOUT_FILENO ) == -1
                || dup2( pipefds[PIPE_WR], STDERR_FILENO ) == -1
                || setpgid( 0, 0 ) == -1 ) {
                  _exit( 127 );
                  }
               close( pipefds[PIPE_WR] );
               const auto systemStatus( system(command) );
               const auto exitStatus( systemStatus == -1 ? 127
                                    : WIFEXITED(systemStatus) ? WEXITSTATUS(systemStatus)
                                    : WIFSIGNALED(systemStatus) ? 128 + WTERMSIG(systemStatus)
                                    : 127 );
               _exit( exitStatus );
              }return false; // keep compiler happy

      default: close(  pipefds[PIPE_WR] );  /* parent */
               // Establish the group before publishing the PID so an immediate
               // termination request cannot race the child's matching call.
               if( setpgid( pid, pid ) == -1 && errno != EACCES && errno != ESRCH ) {
                  DBG( "%s: setpgid(%d) failed: %s", __func__, pid, strerror(errno) );
                  }
               // fcntl(  pipefds[PIPE_RD], F_SETFL, O_NONBLOCK );
               d_fd = pipefds[PIPE_RD];
               d_pid.store( pid, std::memory_order_release );
               DBG( "%s-(from %d) fork parent; child=%d, d_fd=%d; '%s'", __func__, getpid(), pid, d_fd, command );
               return true;
      }
   }

int qx( std::string &dest, PCChar system_param ) {
   dest.clear();
   piped_forker piper;
   if( !piper.ForkChildOk( system_param ) ) {
      return -1;
      }

   while( true ) {
      char buffer[1024];
      const auto bc( piper.Read( std::span{buffer} ) );
      if( bc <= 0 ) {
         return piper.Status();
         }
      dest.append( buffer, static_cast<size_t>(bc) );
      }
   }

#ifndef UNITTEST_LINUX_PROCESS
STATIC_FXN void prep_cmdline( PCChar pc, int cmdFlags, PCChar func__ ) {
   0 && DBG( "%s: %s%s%s: %s"
      , func__
      , (cmdFlags & NO_ECHO_CMDLN) ? "@" : ""
      , (cmdFlags & IGNORE_ERROR ) ? "-" : ""
      , (cmdFlags & NOSHELL      ) ? "^" : ""
      , pc
      );
   }

STATIC_FXN PChar showTermReason( stbuf dest, const int hProcessExitCode, const int unstartedJobCnt, const int failedJobsIgnored, double et ) {
   enum { USER_BREAK = 99999999 }; // bugbug this MADE UP
   if( 0 == hProcessExitCode ) {
      FmtStr<30> ets( "in %.3f S", et );
      if( failedJobsIgnored ) { snprintf( dest.data(), dest.size(), "--- processing successful, %d job-failure%s ignored %s ---", failedJobsIgnored, Add_s( failedJobsIgnored ), ets.c_str() ); }
      else                    { snprintf( dest.data(), dest.size(), "--- processing successful %s ---", ets.c_str() ); }
      }
   else if( USER_BREAK == hProcessExitCode ) {
      snprintf( dest.data(), dest.size(), "--- process TERMINATED with prejudice" );
      }
   else {
      STATIC_CONST char hdr[] = "--- process FAILED, last exit code=0x";
      if( unstartedJobCnt ) { snprintf( dest.data(), dest.size(), "%s%X, %d job%s unstarted ---", hdr, hProcessExitCode , unstartedJobCnt, Add_s( unstartedJobCnt ) ); }
      else                  { snprintf( dest.data(), dest.size(), "%s%X ---"                    , hdr, hProcessExitCode );                                             }
      }
   return dest.data();
   }

STATIC_FXN void PutLastLogLine( PFBUF d_pfLogBuf, stref s0 ) {
   WhileHoldingGlobalVariableLock gvlock; // wait until we own the output resource
   CapturePrevLineCountAllWindows( d_pfLogBuf, true );
   d_pfLogBuf->PutLastLineRaw( s0 );
   MoveCursorToEofAllWindows( d_pfLogBuf, true );
   }

class TPipeReader {
   piped_forker &d_piper;
   ssize_t       d_bytesInRawBuffer;
   PChar         d_pRawBuffer;
   char          d_rawBuffer[1024];
   int           RdChar();
   enum { EMPTY = -1 };
public:
   TPipeReader( piped_forker &piper ) : d_piper( piper ), d_bytesInRawBuffer( 0 ), d_pRawBuffer( d_rawBuffer ) {}
   ~TPipeReader() { }
   bool GetlineEof( std::string &dest ); // printf "hi"
   };

int TPipeReader::RdChar() {
   if( d_bytesInRawBuffer == 0 ) {
      d_bytesInRawBuffer = d_piper.Read( span{d_rawBuffer} );
      if( 0 == d_bytesInRawBuffer ) {
         return EMPTY;
         }
      d_pRawBuffer = d_rawBuffer;
      }
   --d_bytesInRawBuffer;
   const char rv( *d_pRawBuffer++ );
   return rv;
   }

bool TPipeReader::GetlineEof( std::string &dest ) { enum { SD=0 };
   dest.clear();
   while( 1 ) {
      const auto lastCh( RdChar() );               SD && DBG("   %d", lastCh );
      const auto atEof( lastCh == EMPTY );
      if( !atEof ) {
         dest.push_back( lastCh );
         }
      if( atEof || lastCh == 0x0A ) {
         return atEof;
         }
      }
   }

enum CP_PIPED_RC {
   CP_PIPED_RC_OK = 0,
   CP_PIPED_RC_EPIPE,
   CP_PIPED_RC_ECREATEPROCESS,
   CP_PIPED_RC_EGETEXITCODE,
   };

STATIC_FXN CP_PIPED_RC CreateProcess_piped
   ( piped_forker &piper
   , int          *pd_hProcessExitCode
   , PFBUF         pfLogBuf
   , PChar         pS
   , int           cmdFlags
   , std::string  &sb
   ) {
   if( !(cmdFlags & NO_ECHO_CMDLN) ) {
      PutLastLogLine( pfLogBuf, pS );
      }
   //  -ls -l && echo sleep 2 && sleep 2 && echo hello world
   //  -ls -l
   //  -ls -l && echo sleep 10 && sleep 10
   if( !piper.ForkChildOk( pS ) ) {
      char erbuf[265]; OsErrStr( span{erbuf} );
      ErrorDialogBeepf( "%s: piper.ForkChildOk '%s' FAILED: %s!!!", __func__, pS, erbuf );
      return CP_PIPED_RC_ECREATEPROCESS;
      }
   TPipeReader pipeReader( piper );
   while( 1 ) {
      const auto atEof( pipeReader.GetlineEof( sb ) );
      if( chomp( sb ) ) {
         PutLastLogLine( pfLogBuf, sb );
         }
      if( atEof ) {  // process has been reaped
         const auto status( piper.Status() );
         if( status && (cmdFlags & IGNORE_ERROR) ) {
            PutLastLogLine( pfLogBuf, FmtStr<64>( "-   process exit code=%d ignored", status ).c_str() );
            }
         return CP_PIPED_RC_OK;
         }
      }
   }

#include <sys/wait.h>

STATIC_FXN bool popen_rd_ok( std::string &dest, PCChar szcmdline ) {
   dest.clear();
   pipe_file_ptr fp( popen( szcmdline, "r" ) );
   if( fp ) {
      char buf[8192];
      while( fgets( buf, sizeof buf, fp.get() ) != NULL ) {
         dest.append( buf );
         }
      const auto status( pclose(fp.release()) );
      if( status == -1 ) { /* Error reported by pclose() */
         }
      else {
         /* http://pubs.opengroup.org/onlinepubs/009695399/functions/wait.html
            Use macros described under wait() to inspect `status' in order
            to determine success/failure of command executed by popen()
          */
         if( WIFEXITED(status) && 0 == WEXITSTATUS(status) ) {
            return true;
            }
         }
      }
   return false;
   }

STATIC_FXN bool cmd_available( PCChar cmdnm ) {
   FmtStr<11+256+1> cmdline( "command -v '%s'" , cmdnm );
   std::string dest;
   const auto rv( popen_rd_ok( dest, cmdline.c_str() ) );      DBG( "%s: '%s' -> '%s'", __func__, cmdline.c_str(), dest.c_str() );
   return rv;
   }

// Linux clipboard backend selection.  Wayland (wl-clipboard: wl-copy/wl-paste)
// is preferred when the session is actually Wayland-native; X11 (xclip) is the
// fallback.
//
// Detection is ENV-first, binary-presence-second: having wl-clipboard installed
// does NOT imply a running compositor (an Xorg login session, ssh, or a bare tty
// all leave wl-copy/wl-paste present but unable to connect).  WAYLAND_DISPLAY
// being set is the signal that there is a compositor to talk to.  On Wayland,
// XWayland usually leaves DISPLAY set too, so xclip remains a working fallback.
//
enum class ClipBe { none, wayland, x11 };

STATIC_FXN ClipBe clip_backend() {
   STATIC_VAR ClipBe be( ClipBe::none );
   STATIC_VAR bool   probed( false );
   if( !probed ) {
      probed = true;
      const auto wld( getenv( "WAYLAND_DISPLAY" ) );
      const auto xd ( getenv( "DISPLAY" ) );
      if(      wld && *wld && cmd_available( "wl-paste" ) && cmd_available( "wl-copy" ) ) { be = ClipBe::wayland; }
      else if( xd  && *xd  && cmd_available( "xclip" ) )                                  { be = ClipBe::x11;     }
      }
   return be;
   }

STATIC_FXN PCChar clip_be_name() {
   switch( clip_backend() ) {
      case ClipBe::wayland: return "Wayland";
      case ClipBe::x11:     return "X11";
      case ClipBe::none:    break;
      }
   return "no";
   }

STATIC_FXN bool clip_read( std::string &dest ) {
   STATIC_VAR std::string cli;
   if( cli.empty() ) {
      switch( clip_backend() ) {
         case ClipBe::wayland: cli = "wl-paste -n 2>/dev/null";           break; // -n: suppress wl-paste's appended newline (match xclip)
         case ClipBe::x11:     cli = "xclip -selection c -o 2>/dev/null";  break;
         case ClipBe::none:
            dest = "no clipboard reader: install wl-clipboard (Wayland) or xclip (X11)";
            return false;  // fatal error
         }
      if( cmd_available( "iconv" ) ) { // I believe iconv is a CORE package, so this is not expected.  But check anyway.
         cli.append( " | iconv -f UTF8 -t US-ASCII//TRANSLIT" );
         }
      }
   if( popen_rd_ok( dest, cli.c_str() ) ) {
      return true;
      }
   dest = "clipboard read failed";
   return false;
   }

bool ARG::fromwinclip() {
   std::string dest;
   if( clip_read( dest ) ) {
      Clipboard_PutText_Multiline( dest );
      Msg( "%s clipboard -> <clipboard> ok", clip_be_name() );
      return true;
      }
   Msg( "%s", dest.c_str() );
   return false;
   }

void WinClipGetFirstLine( std::string &dest ) {
   if( clip_read( dest ) ) {
      const auto eol( StrToNextOrEos( dest.c_str(), "\n" ) );
      dest.resize( eol - dest.c_str() );
      }
   }

STATIC_FXN bool popen_wr_ok( PCChar szcmdline, stref sr ) {
   pipe_file_ptr fp( popen( szcmdline, "w" ) );
   if( fp ) {
      if( !sr.empty() ) {
         fwrite( sr.data(), 1, sr.length(), fp.get() ); // ignore error here as it will show up when we pclose()
         }
      const auto status( pclose(fp.release()) );
      if( status == -1 ) { /* Error reported by pclose() */
         }
      else {
         /* http://pubs.opengroup.org/onlinepubs/009695399/functions/wait.html
            Use macros described under wait() to inspect `status' in order
            to determine success/failure of command executed by popen()
          */
         if( WIFEXITED(status) && 0 == WEXITSTATUS(status) ) {
            return true;
            }
         }
      }
   return false;
   }

#ifdef fn_toxclip

// NB!  following are referenced by impl_towinclip.h
//
typedef  PChar  hglbCopy_t;

STATIC_FXN bool ToWinClipMetaSingleLineXlat( std::string &textbuf ) {
   return true;
   }

STATIC_FXN PChar PrepClip( long size, hglbCopy_t &hglbCopy ) {
   hglbCopy = static_cast<PChar>( malloc( size ) );
   return hglbCopy;
   }

STATIC_FXN PCChar WrToClipEMsg( hglbCopy_t hglbCopy ) {
   PCChar cli( nullptr );
   switch( clip_backend() ) {
      case ClipBe::wayland: cli = "wl-copy";            break; // default selection is CLIPBOARD; no -n, preserve bytes like xclip
      case ClipBe::x11:     cli = "xclip -selection c"; break;
      case ClipBe::none:    break;
      }
   const auto wrOk( cli && popen_wr_ok( cli, hglbCopy ) );
   free( hglbCopy );
   return wrOk ? nullptr : "clipboard write failed (install wl-clipboard or xclip)";
   }

STATIC_FXN size_t sizeof_eol() { return 1; }
STATIC_FXN void cat_eol( PChar &bufptr ) {
   *bufptr++ = '\n';
   }

STATIC_FXN PCChar DestNm() { return clip_be_name(); }

#include "impl_towinclip.h"

#endif

STATIC_FXN int system_detached( PCChar pFullCmdLn ) {
   std::string cli( "</dev/null >/dev/null 2>/dev/null " );
               cli.append( pFullCmdLn );
               cli.append( " &" );
   return system( cli.c_str() );
   }

void StartShellExecuteProcess( PCChar pFullCmdLn, PCChar pExeFile ) {
   std::string cli( "xdg-open '" );
               cli.append( pFullCmdLn );
               cli.append( "'" );
   // int lunacy __attribute__((unused));
   // lunacy = system( cli.c_str() );
   system_detached( cli.c_str() );
   }

void MaximizeTerminal() {
   const auto wc( cmd_available( "wmctrl" ) );
   if( !wc ) {
      Msg( "wmctrl is not installed: `apt install wmctrl`" );
      return;
      }
   // unfortunately, the `sleep` command is MANDATORY to avoid a race condition
   system_detached( "sleep 0.1 ; wmctrl -r :ACTIVE: -b add,maximized_vert,maximized_horz" );
   }

//#################################################################################################################################
//#################################################################################################################################
//#################################################################################################################################

class InternalShellJobExecutor {
   InternalShellJobExecutor( const InternalShellJobExecutor & ) = delete;
   InternalShellJobExecutor &operator=( const InternalShellJobExecutor & ) = delete;
   STATIC_FXN void ChildProcessCtrlThread( InternalShellJobExecutor *pIsjx );
   PFBUF                       d_pfLogBuf;
   std::unique_ptr<StringList> d_pSL;
   size_t                      d_numJobsRequested = 0;
   int                         d_ChildProcessExitCode = 0;
   mutable std::mutex          d_jobQueueMtx;
   piped_forker                d_piper;
   std::atomic<bool>           d_active{ false };
   std::thread                 d_workerThread;  // should be LAST
public:
   InternalShellJobExecutor( PFBUF pfb, std::unique_ptr<StringList> sl );
   ~InternalShellJobExecutor();
   bool IsActive() const { return d_active.load( std::memory_order_acquire ); }
   bool Restart( std::unique_ptr<StringList> sl );
   void RequestStop() { KillAllJobsInBkgndProcessQueue(); }
   bool Joinable() const { return d_workerThread.joinable(); }
   void Join() {
      if( d_workerThread.joinable() ) {
         d_workerThread.join();
         }
      }
   void GetJobStatus( size_t *pNumRequested, size_t *pNumNotStarted ) const {
      std::scoped_lock lock( d_jobQueueMtx );
      *pNumRequested  = d_numJobsRequested;
      *pNumNotStarted = d_pSL->length();
      }
private:
   void ThreadFxnRunAllJobs();
   int  KillAllJobsInBkgndProcessQueue();
   int  DeleteAllEnqueuedJobs_locks();
   };

InternalShellJobExecutor::InternalShellJobExecutor( PFBUF pfb, std::unique_ptr<StringList> sl )
   : d_pfLogBuf( pfb )
   {
   Restart( std::move(sl) );
   }

InternalShellJobExecutor::~InternalShellJobExecutor() {
   KillAllJobsInBkgndProcessQueue();
   Join();
   }

bool InternalShellJobExecutor::Restart( std::unique_ptr<StringList> sl ) {
   if( IsActive() ) {
      return false;
      }
   Join();
   if( g_fMsgflush ) {
      d_pfLogBuf->MakeEmpty();
      }
   {
      std::scoped_lock lock( d_jobQueueMtx );
      d_pSL = std::move(sl);
      d_numJobsRequested = d_pSL->length();
      d_ChildProcessExitCode = 0;
   }
   d_active.store( true, std::memory_order_release );
   try {
      d_workerThread = std::thread( InternalShellJobExecutor::ChildProcessCtrlThread, this );
      }
   catch( ... ) {
      d_active.store( false, std::memory_order_release );
      throw;
      }
   return true;
   }

void InternalShellJobExecutor::ThreadFxnRunAllJobs() { // RUNS ON ONE OR MORE TRANSIENT THREADS!!!
   auto failedJobsIgnored(0);
   auto unstartedJobCnt(0);
   PerfCounter pc;
   std::string x2;
   // Win32::AutoSignalEvent amce( d_AllJobsDone );
   while( true ) { //**************** outerthreadloop ****************
      StringListEl *pEl;
      {
      std::scoped_lock lock( d_jobQueueMtx );
      DispNeedsRedrawStatLn(); // ???
      pEl = d_pSL->remove_first();
      }
      if( !pEl ) { // ONLY EXIT FROM THREAD IS HERE!!!
         linebuf buf;
         PutLastLogLine( d_pfLogBuf, showTermReason( span{buf}, d_ChildProcessExitCode, unstartedJobCnt, failedJobsIgnored, pc.Capture() ) );
         d_ChildProcessExitCode = 0;
         return;
         }
      auto cmdFlags(0);
      auto pS( pEl->string + xlat_cmdline_flag_chars( pEl->string, &cmdFlags ) );
      if( *pS ) {
         prep_cmdline( pS, cmdFlags, __func__ );
         const auto cp_rc( CreateProcess_piped( d_piper, &d_ChildProcessExitCode, d_pfLogBuf, pS, cmdFlags, x2 ) );
         if( CP_PIPED_RC_OK == cp_rc ) {
            if( d_ChildProcessExitCode ) {
               if( cmdFlags & IGNORE_ERROR ) {  ++failedJobsIgnored;  }
               else                          {  unstartedJobCnt = DeleteAllEnqueuedJobs_locks();  }
               }
            }
         }
      FreeStringListEl( pEl );
      } //**************** outerthreadloop ****************
   }

STATIC_CONST auto cpct_start_fmts = "%s::CPCT vvvvvvvvvvvvvvvvvv THREAD STARTS vvvvvvvvvvvvvvvvvv";
STATIC_CONST auto cpct_exit_fmts  = "%s::CPCT ^^^^^^^^^^^^^^^^^^ THREAD EXITS  ^^^^^^^^^^^^^^^^^^";

void InternalShellJobExecutor::ChildProcessCtrlThread( InternalShellJobExecutor *pIsjx ) {
   SetSigwinchBlockedInThisThread( true );  // route SIGWINCH to the main (getch) thread
   0 && DBG( cpct_start_fmts, "ISJE" );
                                        pIsjx->ThreadFxnRunAllJobs();
   0 && DBG( cpct_exit_fmts , "ISJE" );
   pIsjx->d_active.store( false, std::memory_order_release );
   }

bool StartInternalShellJob( std::unique_ptr<StringList> sl, bool fAppend, PFBUF pFB ) {
   if( !pFB ) {
      return false;
      }
   auto &executor( pFB->d_pInternalShellJobExecutor );
   if( executor ) {
      return executor->Restart( std::move(sl) );
      }
   executor.reset( new InternalShellJobExecutor( pFB, std::move(sl) ) );
   return true;
   }

PFBUF StartInternalShellJob( std::unique_ptr<StringList> sl, bool fAppend ) {
   STATIC_VAR size_t s_nxt_shelljob_output_FBUF_num;
   if( !fAppend ) {
NEXT_OUTBUF:
      ++s_nxt_shelljob_output_FBUF_num;
      }
   char fnm[30];
   auto pFB( FBOP::FindOrAddFBuf( safeSprintf( span{fnm}, "<shell_output-%03" PR_SIZET ">", s_nxt_shelljob_output_FBUF_num ) ) );
   if( pFB ) {
      auto &executor( pFB->d_pInternalShellJobExecutor );
      if( executor && executor->IsActive() ) { goto NEXT_OUTBUF; }
      pFB->PutFocusOn();
      if( executor ) {
         executor->Restart( std::move(sl) );
         }
      else {
         executor.reset( new InternalShellJobExecutor( pFB, std::move(sl) ) );
         }
      }
   return pFB;
   }

int InternalShellJobExecutor::DeleteAllEnqueuedJobs_locks() {
   std::scoped_lock lock( d_jobQueueMtx );
   auto &d_jobQHead = d_pSL->d_head;
   const auto rmCnt( d_jobQHead.length() );
   while( auto pEl = d_jobQHead.front() ) {
      DLINK_REMOVE_FIRST( d_jobQHead, pEl, dlink );
      Delete0( pEl );
      }
   return rmCnt;
   }

int InternalShellJobExecutor::KillAllJobsInBkgndProcessQueue() {
   DeleteAllEnqueuedJobs_locks();
   const auto pid( d_piper.ProcessId() );
   if(   INVALID_ProcessId != pid
      && ConIO::Confirm( Sprintf2xBuf( "Kill background %s process (PID=%d)?", d_pfLogBuf->Name(), pid ) )
      && pid == d_piper.ProcessId()
      ) {
      d_piper.TerminateProcessGroup();
      Msg( "killed pid=%d", pid );
      return 1;
      }
   return 1; // !IsThreadActive();
   }

void InternalShellJobExecutorDeleter::operator()( InternalShellJobExecutor *executor ) const noexcept {
   delete executor;
   }

void StopInternalShellJobExecutor( PFBUF pFBuf ) {
   auto &executor( pFBuf->d_pInternalShellJobExecutor );
   if( !executor ) {
      return;
      }
   executor->RequestStop();
   if( executor->Joinable() ) {
      // FBUF destruction runs on the main thread while it owns the editor
      // state lock. Let the worker finish its final buffered writes.
      MainThreadGiveUpGlobalVariableLock();
      executor->Join();
      MainThreadWaitForGlobalVariableLock();
      }
   executor.reset();
   }

bool ARG::compile() {
   switch( d_argType ) {
      default:      return BadArg();
      case NOARG:  {const auto fCompiling( IsCompileJobQueueThreadActive() );
                    Msg( "%scompile in progress", fCompiling ? "" : "no " );
                    return fCompiling;
                    }
      case NULLARG: CompilePty_KillAllJobs();
                    return false;
      case TEXTARG:{if( !g_CurFBuf()->SyncWriteIfDirty() ) { return false; }
                    DispDoPendingRefreshesIfNotInMacro();
                    const auto cmdCnt( CompilePty_CmdsAsyncExec( StringList( d_textarg.pText ), true ) );
                    Msg( "Queued %d commands", cmdCnt );
                    return cmdCnt > 0;
                    }
      }
   }

STATIC_VAR bool g_fSystemShutdownOrLogoffRequested = false;

STATIC_FXN void IdleThread() {
   SetSigwinchBlockedInThisThread( true );  // route SIGWINCH to the main (getch) thread
   1 && DBG( "*** %s STARTING***", __func__ );
   while( true ) {
      std::this_thread::sleep_for( std::chrono::milliseconds(100) ); // was 50 @ 20130101
      WhileHoldingGlobalVariableLock gvlock;
      if( g_fSystemShutdownOrLogoffRequested && EditorFilesystemNoneDirty() ) { // silently exit if no harm would be done
         EditorExit( 0, true );
         }
      // DispDoPendingRefreshes() is here PRIMARILY for aux-thread related screen
      // updates (when the screen changes NOT as a result of user edit activity,
      // but from piped in output from a child process): when this is commented
      // out, NORMAL edit-driven screen-redraw seems unaffected.
      //
      // UPDT: re-confirmed by accident!  I accidentally turned off the main
      //       thread's call (CmdFromKbdForExec()'s) to
      //       GiveUpGlobalVariableLock(), and the only way I
      //       noticed is because child compile processes which wrote to
      //       <compile> ("alt+m,u,t" is simplest example) had no screen
      //       updates.  Otherwise, there was ZERO noticable difference.
      //
      DispDoPendingRefreshes();
      LuaIdleGC();
      }
   }

void DetachIdleThread() {
   // IdleThread is quasi-related to JobQueues: it updates <compile> window when
   // writer is a spawned process...
   //
   std::thread idle( IdleThread ); idle.detach();
   }

const auto mainThreadId( std::this_thread::get_id() );

STIL void ASSERT_MAIN_THREAD()     { Assert(mainThreadId == std::this_thread::get_id()); }
STIL void ASSERT_NOT_MAIN_THREAD() { Assert(mainThreadId != std::this_thread::get_id()); }

STATIC_VAR std::mutex s_GlobalVariableLock;
STIL void GiveUpGlobalVariableLock()  { /* DBG( "rls baton" ); */ s_GlobalVariableLock.unlock(); }
STIL void WaitForGlobalVariableLock() {                           s_GlobalVariableLock.lock(); /*  DBG( "got baton" ); */ }

WhileHoldingGlobalVariableLock::WhileHoldingGlobalVariableLock()  { WaitForGlobalVariableLock(); }
WhileHoldingGlobalVariableLock::~WhileHoldingGlobalVariableLock() { GiveUpGlobalVariableLock();  }

void MainThreadGiveUpGlobalVariableLock()  { ASSERT_MAIN_THREAD();  /* MainThreadPerfCounter::PauseAll() ; */  GiveUpGlobalVariableLock() ; }
void MainThreadWaitForGlobalVariableLock() { ASSERT_MAIN_THREAD();  WaitForGlobalVariableLock()       ;  /* MainThreadPerfCounter::ResumeAll()   ; */ }
#endif
