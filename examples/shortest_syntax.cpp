#include <llcpp.hpp>

// This normal library example is compile-checked; launcher entrypoint
// fragments (main.cpp or bot.cpp) omit includes and are auto-started by ll-cpp.
int main() {
  llcpp::Config config;
  llcpp::Bot bot(config);
  bot.on("/start", [](llcpp::Context& ctx) {
       ctx.reply("Welcome");
       return true;
     })
     .on("text", [](llcpp::Context& ctx) {
       ctx.reply("You wrote: " + ctx.expand("{text}"));
       return true;
     })
     .on("callback_query:approve", [](llcpp::Context& ctx) {
       ctx.action("callback_query", {"Approved", "alert"});
       return true;
     })
     .on("shipping_query", [](llcpp::Context& ctx) {
       ctx.reply("Shipping query received");
       return true;
     })
     .on("/choose", [](llcpp::Context& ctx) {
       ctx.action("/send", {"Choose", "[Yes:yes]", "HTML", "mute", "pin"});
       return true;
     })
     .on("/where", [](llcpp::Context& ctx) {
       ctx.location(16.8409, 96.1735); // latitude, longitude
       return true;
     });
  return 0; // Ordinary library lifecycle remains the application's choice.
}
