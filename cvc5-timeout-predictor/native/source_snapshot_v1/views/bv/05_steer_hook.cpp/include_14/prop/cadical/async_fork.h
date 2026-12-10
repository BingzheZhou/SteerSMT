// Bounded process-isolated request transport. The task may perform HTTP only
// in the helper; the solver process creates no network/background thread.
#ifndef STEERSMT_ASYNC_FORK_H
#define STEERSMT_ASYNC_FORK_H
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <functional>
#include <poll.h>
#include <string>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <unistd.h>

namespace steersmt {
class AsyncForkRequest {
 public:
  enum class Status { Idle, Pending, Ready, Failed, Timeout, WrongOwner };
  struct Result { Status status; std::string payload; std::string reason; };
  using Task=std::function<std::string()>;
  explicit AsyncForkRequest(size_t limit=65536):d_owner(getpid()),d_limit(limit){}
  AsyncForkRequest(const AsyncForkRequest&)=delete;
  AsyncForkRequest& operator=(const AsyncForkRequest&)=delete;
  ~AsyncForkRequest(){cancel();}

  bool start(Task task,uint64_t timeout_ms) {
    if(getpid()!=d_owner||d_status!=Status::Idle||!timeout_ms||timeout_ms>600000
       ||!d_limit||d_limit>65536)return false;
    struct sigaction childAction{};
    if(sigaction(SIGCHLD,nullptr,&childAction)!=0
       ||childAction.sa_handler==SIG_IGN||(childAction.sa_flags&SA_NOCLDWAIT)) {
      d_status=Status::Failed;d_reason="automatic_child_reaping_not_supported";return false;
    }
    if(!singleThreaded()) {
      d_status=Status::Failed;d_reason="solver_process_has_multiple_threads";return false;
    }
    int fds[2];
    if(pipe2(fds,O_CLOEXEC|O_NONBLOCK)<0) {
      d_status=Status::Failed;d_reason="pipe_failed";return false;
    }
    d_deadline=nowNs()+timeout_ms*1000000ULL;
    pid_t pid=fork();
    if(pid==0) {
      close(fds[0]);
      prctl(PR_SET_PDEATHSIG,SIGKILL);
      if(getppid()!=d_owner)_exit(90);
      // Never execute inherited solver signal handlers in the HTTP helper.
      signal(SIGTERM,SIG_DFL);signal(SIGINT,SIG_DFL);
      signal(SIGALRM,SIG_DFL);signal(SIGPIPE,SIG_IGN);
      alarm(unsigned((timeout_ms+999)/1000));
      std::string payload;
      try {payload=task();}catch(...) {_exit(91);}
      if(payload.size()>d_limit)_exit(92);
      if(nowNs()>=d_deadline)_exit(93);
      uint64_t n=payload.size();
      std::string frame(reinterpret_cast<const char*>(&n),sizeof(n));
      frame+=payload;
      size_t off=0;
      while(off<frame.size()) {
        if(nowNs()>=d_deadline)_exit(93);
        const ssize_t written=write(fds[1],frame.data()+off,frame.size()-off);
        if(written>0){off+=size_t(written);continue;}
        if(written<0&&errno==EINTR)continue;
        if(written<0&&(errno==EAGAIN||errno==EWOULDBLOCK)) {
          pollfd pfd{fds[1],POLLOUT,0};poll(&pfd,1,10);continue;
        }
        _exit(94);
      }
      close(fds[1]);_exit(0);
    }
    close(fds[1]);
    if(pid<0) {
      close(fds[0]);d_status=Status::Failed;d_reason="fork_failed";return false;
    }
    d_pid=pid;d_fd=fds[0];d_status=Status::Pending;
    return true;
  }

  Result pollResult() {
    if(getpid()!=d_owner)return {Status::WrongOwner,{},"wrong_owner"};
    if(d_status!=Status::Pending)return result();
    char buf[4096];
    while(!d_eof) {
      const ssize_t n=read(d_fd,buf,sizeof(buf));
      if(n>0) {
        if(d_buffer.size()+size_t(n)>d_limit+sizeof(uint64_t)) {
          fail("oversize_frame");return result();
        }
        d_buffer.append(buf,size_t(n));continue;
      }
      if(n==0){d_eof=true;break;}
      if(errno==EINTR)continue;
      if(errno==EAGAIN||errno==EWOULDBLOCK)break;
      fail("pipe_read_failed");return result();
    }
    if(!d_reaped) {
      int status=0;pid_t waited=waitpid(d_pid,&status,WNOHANG);
      if(waited==d_pid) {
        d_pid=-1;d_reaped=true;
        if(!WIFEXITED(status)||WEXITSTATUS(status)!=0) {
          fail(WIFSIGNALED(status)?"helper_signal":"helper_nonzero_exit");return result();
        }
      } else if(waited<0&&errno!=EINTR) {
        // No trustworthy exit status: do not accept a plausible payload alone.
        if(errno==ECHILD){d_pid=-1;d_reaped=true;}
        fail("helper_wait_failed");return result();
      }
    }
    if(d_eof&&d_reaped) {
      if(d_buffer.size()<sizeof(uint64_t)) {fail("partial_header");return result();}
      uint64_t n=0;std::memcpy(&n,d_buffer.data(),sizeof(n));
      if(n>d_limit||d_buffer.size()!=sizeof(n)+n) {fail("partial_or_invalid_frame");return result();}
      d_payload=d_buffer.substr(sizeof(n));d_buffer.clear();closeFd();
      d_status=Status::Ready;d_reason="complete_payload_and_exit_zero";return result();
    }
    if(nowNs()>=d_deadline) {
      cancel();d_status=Status::Timeout;d_reason="request_deadline";
    }
    return result();
  }

  void cancel() {
    // The same memory is inherited by guided solver forks. A child must never
    // signal or reap the original owner's helper.
    if(getpid()!=d_owner){closeFd();return;}
    if(d_pid>0) {
      // A SIGCHLD handler may have reaped the helper already. Block that
      // handler while proving wait ownership and signalling the still-owned
      // child; never signal a PID after ECHILD or a successful reap.
      sigset_t blocked,oldmask;sigemptyset(&blocked);sigaddset(&blocked,SIGCHLD);
      const bool masked=sigprocmask(SIG_BLOCK,&blocked,&oldmask)==0;
      int status=0;pid_t waited;
      do {waited=waitpid(d_pid,&status,WNOHANG);}while(waited<0&&errno==EINTR);
      if(waited==0&&masked) {
        kill(d_pid,SIGKILL);
        while(waitpid(d_pid,&status,0)<0&&errno==EINTR){}
      }
      d_pid=-1;d_reaped=true;
      if(masked)sigprocmask(SIG_SETMASK,&oldmask,nullptr);
    }
    closeFd();
    if(d_status==Status::Pending){d_status=Status::Failed;d_reason="cancelled";}
  }
  pid_t helperPid() const{return d_pid;}
  static uint64_t nowNs() {
    timespec ts{};clock_gettime(CLOCK_MONOTONIC,&ts);
    return uint64_t(ts.tv_sec)*1000000000ULL+ts.tv_nsec;
  }
 private:
  static bool singleThreaded() {
    DIR* dir=opendir("/proc/self/task");if(!dir)return false;
    unsigned n=0;while(dirent* entry=readdir(dir))if(entry->d_name[0]!='.')++n;
    closedir(dir);return n==1;
  }
  void closeFd(){if(d_fd>=0){close(d_fd);d_fd=-1;}}
  void fail(const char* why){cancel();d_status=Status::Failed;d_reason=why;}
  Result result() const{return {d_status,d_payload,d_reason};}
  pid_t d_owner,d_pid=-1;
  size_t d_limit;
  int d_fd=-1;
  uint64_t d_deadline=0;
  Status d_status=Status::Idle;
  bool d_eof=false,d_reaped=false;
  std::string d_buffer,d_payload,d_reason;
};
}
#endif
