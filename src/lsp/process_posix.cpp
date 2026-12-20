#include "transport.h"

#include <cerrno>
#include <chrono>
#include <fcntl.h>
#include <mutex>
#include <signal.h>
#include <spawn.h>
#include <stdexcept>
#include <sys/socket.h>
#include <sys/wait.h>
#include <system_error>
#include <thread>
#include <unistd.h>

extern char** environ;

namespace huxerui::codeeditor::detail {
namespace {

void Check(int error) {
  if (error) throw std::system_error(error, std::generic_category(), "LSP stdio");
}

struct PosixProcess final : ServerProcess {
  int fd = -1;
  pid_t pid = -1;
  std::mutex mutex;

  ~PosixProcess() override {
    Abort();
    if (fd >= 0) close(fd);
    if (pid > 0) {
      while (waitpid(pid, nullptr, 0) < 0 && errno == EINTR) {}
    }
  }

  std::size_t Read(char* buffer, std::size_t capacity) override {
    ssize_t n;
    do {
      n = read(fd, buffer, capacity);
    } while (n < 0 && errno == EINTR);
    if (n < 0) Check(errno);
    return static_cast<std::size_t>(n);
  }

  void Write(std::string_view bytes) override {
    while (!bytes.empty()) {
      const auto n = send(fd, bytes.data(), bytes.size(), MSG_NOSIGNAL);
      if (n < 0 && errno == EINTR) continue;
      if (n <= 0) Check(n == 0 ? EPIPE : errno);
      bytes.remove_prefix(static_cast<std::size_t>(n));
    }
  }

  void Abort() noexcept override {
    std::lock_guard lock(mutex);
    if (fd >= 0) shutdown(fd, SHUT_RDWR);
    if (pid > 0) kill(pid, SIGKILL);
  }

  void WaitForExit() override {
    using namespace std::chrono_literals;
    const auto deadline = std::chrono::steady_clock::now() + 2s;
    while (std::chrono::steady_clock::now() < deadline) {
      {
        std::lock_guard lock(mutex);
        const auto result = waitpid(pid, nullptr, WNOHANG);
        if (result == pid || (result < 0 && errno == ECHILD)) {
          pid = -1;
          return;
        }
        if (result < 0 && errno != EINTR) Check(errno);
      }
      std::this_thread::sleep_for(5ms);
    }
    Abort();
    throw std::runtime_error("Language server did not exit");
  }
};

}  // namespace

std::shared_ptr<ServerProcess> ServerProcess::Launch(const std::string& program, const std::vector<std::string>& args) {
  std::vector<char*> argv;
  auto append = [&](const std::string& arg) {
    if (arg.find('\0') != std::string::npos) throw std::invalid_argument("NUL in server argument");
    argv.push_back(const_cast<char*>(arg.c_str()));
  };
  append(program);
  for (const auto& arg : args) append(arg);
  argv.push_back(nullptr);

  // A socket pair allows full-duplex stdio without changing SIGPIPE handling for the host application.
  auto server = std::make_shared<PosixProcess>();
  int endpoints[2];
  if (socketpair(AF_UNIX, SOCK_STREAM, 0, endpoints) < 0) Check(errno);
  server->fd = endpoints[0];
  struct ChildEnd {
    int fd;
    ~ChildEnd() { close(fd); }
  } child{endpoints[1]};
  for (int fd : endpoints) {
    if (fcntl(fd, F_SETFD, FD_CLOEXEC) < 0) Check(errno);
  }
  posix_spawn_file_actions_t actions;
  Check(posix_spawn_file_actions_init(&actions));
  auto destroy = [](auto* value) { posix_spawn_file_actions_destroy(value); };
  std::unique_ptr<posix_spawn_file_actions_t, decltype(destroy)> cleanup(&actions, destroy);
  Check(posix_spawn_file_actions_adddup2(&actions, child.fd, STDIN_FILENO));
  Check(posix_spawn_file_actions_adddup2(&actions, child.fd, STDOUT_FILENO));
  Check(posix_spawn_file_actions_addopen(&actions, STDERR_FILENO, "/dev/null", O_WRONLY, 0));
  pid_t pid;
  Check(posix_spawnp(&pid, program.c_str(), &actions, nullptr, argv.data(), environ));
  server->pid = pid;
  return server;
}

}  // namespace huxerui::codeeditor::detail
