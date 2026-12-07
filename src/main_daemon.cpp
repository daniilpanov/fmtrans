#include "fmtrans/args.hpp"
#include "fmtrans/daemon.hpp"

#include <filesystem>
#include <iostream>

using namespace fmtrans;

int main(int argc, char** argv) {
  const Args args = Args::parse(argc, argv);
  LocalConfig config = loadLocalConfig();
  if (args.has("host")) config.host = args.get("host");
  if (args.has("port")) config.port = static_cast<uint16_t>(std::stoul(args.get("port")));
  if (args.has("name")) config.name = args.get("name");
  if (args.has("root")) config.root = args.get("root");
  config.root = std::filesystem::absolute(config.root).string();

  try {
    Daemon daemon(config);
    if (daemon.run()) return 0;
    // stdout, not stderr: spawnDaemon pipes only stdout back to the
    // starting CLI, so this line is what it surfaces as SpawnResult.output.
    std::cout << "fmtransd: cannot bind " << config.host << ":"
              << config.port << std::endl;
    return 1;
  } catch (const std::exception& exception) {
    std::cout << "fmtransd: " << exception.what() << std::endl;
    return 1;
  }
}
