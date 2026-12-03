#include <llcpp.hpp>
#include <iostream>

int main() {
  llcpp::Config config;
  config.mode = "webhook";
  config.webhook_secret = "change-me";
  llcpp::Runtime runtime(config);
  if (!runtime.start([](const llcpp::Update& update) {
        std::cout << "received update " << update.id << " (" << update.payload.size() << " bytes)\n";
        return true;
      })) return 1;
  std::cout << runtime.health() << "\n";
  runtime.enqueue({1, R"({"message":{"text":"/start"}})"});
  runtime.stop();
}
