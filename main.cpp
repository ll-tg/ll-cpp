bot.on("/start", [](Context& context) {
  context.reply("ready");
  return true;
});
bot.on("text", [](Context& context) {
  context.reply("You wrote: " + context.text());
  return true;
});
bot.on("callback_query:approve", [](Context& context) {
  context.action("callback_query", {"Approved"});
  return true;
});
