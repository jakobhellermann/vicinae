#include <charconv>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <glaze/core/reflect.hpp>
#include <string_view>
#include <thread>
#include <unistd.h>
#include <glaze/glaze.hpp>
#include "server.hpp"
#include "ipc-client.hpp"
#include "common/common.hpp"
#include "common/CLI11.hpp"

namespace {

// True when our parent (systemd) handed us a listening socket via the
// sd_listen_fds protocol. In that case the existing-instance ping is
// meaningless: nothing else is bound to the path, and the connect would
// just hit our own future listen-fd.
bool isSocketActivated() {
  const char *pidEnv = std::getenv("LISTEN_PID");
  const char *fdsEnv = std::getenv("LISTEN_FDS");
  if (!pidEnv || !fdsEnv) return false;

  long pid = 0;
  long fds = 0;
  std::string_view pidView{pidEnv};
  std::string_view fdsView{fdsEnv};
  auto pidRes = std::from_chars(pidView.data(), pidView.data() + pidView.size(), pid);
  auto fdsRes = std::from_chars(fdsView.data(), fdsView.data() + fdsView.size(), fds);
  if (pidRes.ec != std::errc{} || fdsRes.ec != std::errc{}) return false;
  return pid == ::getpid() && fds >= 1;
}

} // namespace

struct ServerLaunchOptions {
  bool open = false;
  bool noExtensionRuntime = false;
  std::string config;
};

void CliServerCommand::setup(CLI::App *app) {
  app->add_flag("--open", m_open, "Open the main window once the server is started");
  app->add_flag("--replace", m_replace, "Replace the currently running instance if there is one");
  app->add_option("--config", m_config, "Path to the main config file");
  app->add_flag("--no-extension-runtime", m_noExtensionRuntime,
                "Do not start the extension runtime node process. Typescript extensions will not run.");
}

bool CliServerCommand::run(CLI::App *) {
  // Under systemd socket activation our parent handed us the listening
  // socket; there is no other instance to detect or replace. Skip the ping.
  if (!isSocketActivated()) {
    auto pingRes = cli::IpcClient::connect().and_then([](cli::IpcClient c) { return c.ping(); });

    if (pingRes) {
      if (!m_replace) {
        std::println(std::cerr, "A server is already running (pid {}). Pass --replace to replace it.",
                     pingRes->pid);
        return false;
      }

      std::println(std::cerr, "Killing existing vicinae server (pid {})...", pingRes->pid);

      if (kill(pingRes->pid, SIGKILL) != 0) {
        std::println(std::cerr, "Failed to kill process: {}", strerror(errno));
        return false;
      }

      std::this_thread::sleep_for(std::chrono::milliseconds(200));
    }
  }

  const auto path = vicinae::findHelperProgram("vicinae-server");

  if (!path) {
    std::println(std::cerr, "Could not find vicinae-server binary.");
    return false;
  }

  std::string opts;
  ServerLaunchOptions sopts{.open = m_open, .noExtensionRuntime = m_noExtensionRuntime, .config = m_config};

  if (auto const error = glz::write_json(sopts, opts)) {
    std::println(std::cerr, "Failed to serialize server arguments: {}", glz::format_error(error));
    return false;
  }

  char *argv[] = {strdup("vicinae-server"), strdup(opts.c_str()), nullptr};

  if (execv(path->c_str(), argv) != 0) {
    std::println(std::cerr, "Failed to exec vicinae-server: {}", strerror(errno));
    return false;
  }

  return true;
}
