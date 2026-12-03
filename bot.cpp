bot.on("/start", [](Context& context) {
  context.reply("ready");
  return true;
});
bot.on("text", [](Context& context) {
  context.reply("You wrote: " + context.text());
  return true;
});
bot.on("poll_answer", [](Context& context) {
  context.reply("Poll answer received");
  return true;
});
