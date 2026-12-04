#include <dsl.hpp>
#include <llcpp.hpp>

#include <cassert>
#include <map>
#include <stdexcept>
#include <string>
#include <filesystem>
#include <fstream>
#include <memory>
#include <atomic>
#include <chrono>
#include <thread>
#include <vector>

namespace {

class MemoryStorage final : public llcpp::Storage {
 public:
  bool put(const std::string& key, const std::string& value) override {
    values[key] = value;
    return true;
  }
  std::optional<std::string> get(const std::string& key) override {
    const auto found = values.find(key);
    if (found == values.end()) return std::nullopt;
    return found->second;
  }
  bool erase(const std::string& key) override { return values.erase(key) != 0; }
  bool close() override { ++close_count; return close_result; }

  std::map<std::string, std::string> values;
  unsigned close_count = 0;
  bool close_result = true;
};

void expects_invalid(const std::string& source, const std::string& fragment) {
  try {
    (void)llcpp::compile_dsl(source);
    assert(false && "expected DSL compilation to fail");
  } catch (const std::invalid_argument& error) {
    assert(std::string(error.what()).find(fragment) != std::string::npos);
  }
}

void test_dsl_compilation() {
  const auto generated = llcpp::compile_dsl(
      "// native extension is intentional\n"
      "/start \"Welcome\\nback\"\n"
      "text \"Echo: {text}\"\n"
      "callback_query \"Received\" alert\n"
      "/location 16.8409 96.1735\n");
  assert(generated.find("bot.route(\"/start\"") != std::string::npos);
  assert(generated.find("context.action(\"text\"") != std::string::npos);
  assert(generated.find("context.action(\"callback_query\"") != std::string::npos);
  assert(generated.find("16.8409") != std::string::npos);
  assert(llcpp::looks_like_dsl("/start \"Welcome\"\n"));
  assert(!llcpp::looks_like_dsl("#include <llcpp.hpp>\n"));

  expects_invalid("@lua bot { print(\"no\") }\n", "@language");
  expects_invalid("go:handler \"no\"\n", "foreign-language");
  expects_invalid("event:message \"no\"\n", "event:");
  expects_invalid("/start \"one\"\n/start \"two\"\n", "duplicate route");
  expects_invalid("/send \"Choose\" [broken]\n", "keyboard");
  expects_invalid("/set-chat-permissions {broken}\n", "invalid JSON object");
  expects_invalid("/set-chat-permissions {\"permissions\":}\n", "invalid JSON object");
}

void test_webhook_update_id_admission() {
  assert(llcpp::valid_webhook_update(R"({"update_id":0,"message":{}})"));
  assert(llcpp::valid_webhook_update(R"({"update_id":7,"message":{}})"));
  assert(!llcpp::valid_webhook_update(R"({"update_id":-1,"message":{}})"));
}

void test_api_transport_and_validation() {
  llcpp::Config config;
  std::string method;
  std::string form;
  llcpp::Api api(config, [&](const std::string& received_method, const std::string& received_form) {
    method = received_method;
    form = received_form;
    return R"({"ok":true,"result":{"message_id":7}})";
  });

  assert(llcpp::Api::canonical_method("send_message") == "sendMessage");
  assert(llcpp::Api::canonical_method("get-chat") == "getChat");
  assert(api.send_text("123", "hello") .find("ok") != std::string::npos);
  assert(method == "sendMessage");
  assert(form.find("chat_id=123") != std::string::npos);
  assert(form.find("text=hello") != std::string::npos);

  std::string compatibility_form;
  llcpp::Api compatibility(config, [&](const std::string& received_method, const std::string& received_form) {
    assert(received_method == "sendMessage");
    compatibility_form = received_form;
    return R"({"ok":true,"result":true})";
  });
  compatibility.call("sendMessage", std::string("chat_id=123&text=hello&reply_markup=") +
      "{\"keyboard\":[[{\"request_user\":{\"request_id\":7}}]],\"resize_keyboard\":true}");
  assert(compatibility_form.find("request_users") != std::string::npos);
  assert(compatibility_form.find("request_user%22") == std::string::npos);
  compatibility.call("sendMessage", std::string("chat_id=123&text=hello&reply_markup=") +
      "{\"keyboard\":[[{\"type\":\"KeyboardButtonRequestUser\"}]]}");
  assert(compatibility_form.find("KeyboardButtonRequestUsers") != std::string::npos);
  try {
    (void)compatibility.call("sendMessage", std::string("chat_id=123&text=hello&reply_markup=") +
        "{\"request_user\":{},\"request_users\":{}}");
    assert(false && "ambiguous Telegram keyboard aliases must fail");
  } catch (const std::invalid_argument& error) {
    assert(std::string(error.what()).find("both request_user and request_users") != std::string::npos);
  }

  try {
    (void)api.call("sendMessage", "chat_id=123");
    assert(false && "missing Telegram text should fail validation");
  } catch (const std::invalid_argument& error) {
    assert(std::string(error.what()).find("text") != std::string::npos);
  }

  llcpp::Api failing(config, [](const std::string&, const std::string&) {
    return R"({"ok":false,"error_code":429,"description":"Too Many Requests","parameters":{"retry_after":17,"migrate_to_chat_id":-100123}})";
  });
  try {
    (void)failing.send_text("123", "hello");
    assert(false && "Telegram ok=false response should fail");
  } catch (const llcpp::Api::Error& error) {
    assert(error.method() == "sendMessage");
    assert(error.error_code() == 429);
    assert(error.retry_after() == 17);
    assert(error.migrate_to_chat_id() == -100123);
    assert(std::string(error.what()).find("Too Many Requests") != std::string::npos);
  }

  llcpp::Config retry_config;
  retry_config.api_rate_limit_per_second = 0;
  retry_config.api_retry_attempts = 1;
  retry_config.api_retry_max_delay_seconds = 2;
  unsigned safe_attempts = 0;
  llcpp::Api safe_retry(retry_config);
  safe_retry.set_response_transport([&](const std::string&, const std::string&) {
    ++safe_attempts;
    if (safe_attempts == 1) return llcpp::ApiResponse{
      R"({"ok":false,"error_code":429,"description":"Too Many Requests"})", 429,
      {{"retry-after", "1"}}, {}};
    return llcpp::ApiResponse{R"({"ok":true,"result":true})", 200, {}, {}};
  });
  assert(safe_retry.call("getMe").find("\"ok\":true") != std::string::npos);
  assert(safe_attempts == 2);

  unsigned side_effect_attempts = 0;
  llcpp::Api no_side_effect_retry(retry_config);
  no_side_effect_retry.set_response_transport([&](const std::string&, const std::string&) {
    ++side_effect_attempts;
    return llcpp::ApiResponse{
      R"({"ok":false,"error_code":429,"description":"Too Many Requests","parameters":{"retry_after":17}})",
      429, {{"retry-after", "17"}, {"x-telegram-test", "kept"}}, {}};
  });
  try {
    (void)no_side_effect_retry.call("sendMessage", "chat_id=123&text=once");
    assert(false && "non-idempotent side effects must not be retried automatically");
  } catch (const llcpp::Api::Error& error) {
    assert(error.error_code() == 429);
    assert(error.retry_after() == 17);
    assert(error.http_status() == 429);
    assert(error.header("Retry-After") == "17");
    assert(error.header("X-Telegram-Test") == "kept");
  }
  assert(side_effect_attempts == 1);

  unsigned over_bound_attempts = 0;
  llcpp::Api over_bound_retry(retry_config);
  over_bound_retry.set_response_transport([&](const std::string&, const std::string&) {
    ++over_bound_attempts;
    return llcpp::ApiResponse{
      R"({"ok":false,"error_code":429,"description":"Too Many Requests","parameters":{"retry_after":99}})",
      429, {}, {}};
  });
  try {
    (void)over_bound_retry.call("getMe");
    assert(false && "server retry delays above the configured bound must not be retried early");
  } catch (const llcpp::Api::Error& error) {
    assert(error.retry_after() == 99);
    assert(error.http_status() == 429);
  }
  assert(over_bound_attempts == 1);
  try {
    auto invalid_retry_config = retry_config;
    invalid_retry_config.api_retry_attempts = 4;
    llcpp::Api invalid_api(invalid_retry_config);
    (void)invalid_api;
    assert(false && "unbounded retry attempts must be rejected");
  } catch (const std::invalid_argument&) {}
}

void test_polling_offset_validation_and_config() {
  const auto root = std::filesystem::temp_directory_path() / "llcpp-polling-offset";
  std::filesystem::remove_all(root);
  std::filesystem::create_directories(root);
  const auto config_path = root / "config.toml";
  const auto offset_path = root / "offset.bin";
  {
    std::ofstream config_file(config_path);
    config_file << "mode = \"polling\"\n"
                   "polling_limit = 17\n"
                   "spool_path = \"" << (root / "updates.spool").string() << "\"\n"
                   "polling_timeout_seconds = 25\n"
                   "retry_base_seconds = 2\n"
                   "api_rate_limit_per_second = 0\n"
                   "api_retry_attempts = 2\n"
                   "api_retry_max_delay_seconds = 12\n"
                   "polling_clear_webhook = true\n"
                << "polling_offset_path = \"" << offset_path.string() << "\"\n";
  }
  auto config = llcpp::load_config(config_path.string());
  assert(config.mode == "polling");
  assert(config.polling_limit == 17);
  assert(config.polling_offset_path == offset_path.string());
  assert(config.polling_timeout_seconds == 25);
  assert(config.retry_base_seconds == 2);
  assert(config.api_rate_limit_per_second == 0);
  assert(config.api_retry_attempts == 2);
  assert(config.api_retry_max_delay_seconds == 12);
  assert(config.polling_clear_webhook);
  const auto invalid_retry_config_path = root / "invalid-retry.toml";
  { std::ofstream invalid(invalid_retry_config_path); invalid << "api_retry_attempts = 4\n"; }
  try {
    (void)llcpp::load_config(invalid_retry_config_path.string());
    assert(false && "retry settings above their bound must be rejected");
  } catch (const std::runtime_error& error) {
    assert(std::string(error.what()).find("API retry attempts") != std::string::npos);
  }
  { std::ofstream bad(offset_path, std::ios::binary); bad << "not-an-offset"; }
  llcpp::Runtime runtime(config);
  std::string error;
  assert(!runtime.start([](const llcpp::Update&) { return true; }, &error));
  assert(error == "invalid polling offset file");
  {
    std::string corrupt(20, '\0');
    corrupt.replace(0, 4, "LGO1");
    std::ofstream bad(offset_path, std::ios::binary | std::ios::trunc);
    bad.write(corrupt.data(), static_cast<std::streamsize>(corrupt.size()));
  }
  llcpp::Runtime checksum_runtime(config);
  error.clear();
  assert(!checksum_runtime.start([](const llcpp::Update&) { return true; }, &error));
  assert(error == "polling offset checksum mismatch");
  const auto outside = root / "outside.bin";
  { std::ofstream target(outside); target << "not trusted"; }
  std::filesystem::remove(offset_path);
  std::filesystem::create_symlink(outside, offset_path);
  llcpp::Runtime symlink_runtime(config);
  error.clear();
  assert(!symlink_runtime.start([](const llcpp::Update&) { return true; }, &error));
  assert(error == "cannot read polling offset file");
  std::filesystem::remove_all(root);
}

void test_api_update_mode_guard() {
  llcpp::Config config;
  config.api_rate_limit_per_second = 0;
  unsigned calls = 0;
  llcpp::Api api(config, [&](const std::string&, const std::string&) {
    ++calls;
    return R"({"ok":true,"result":true})";
  });
  api.call("getUpdates");
  try {
    api.call("setWebhook", "url=https%3A%2F%2Fexample.test%2Fhook");
    assert(false && "polling and webhook modes must not overlap");
  } catch (const std::logic_error& error) {
    assert(std::string(error.what()).find("after polling") != std::string::npos);
  }
  api.call("deleteWebhook");
  api.call("setWebhook", "url=https%3A%2F%2Fexample.test%2Fhook");
  try {
    api.call("getUpdates");
    assert(false && "getUpdates must be blocked while webhook is active");
  } catch (const std::logic_error& error) {
    assert(std::string(error.what()).find("webhook is active") != std::string::npos);
  }
  api.reset_update_mode();
  api.call("getUpdates");
  assert(calls == 4);

  llcpp::Config paced_config;
  paced_config.api_rate_limit_per_second = 40;
  llcpp::Api paced(paced_config, [](const std::string&, const std::string&) {
    return R"({"ok":true,"result":true})";
  });
  const auto before = std::chrono::steady_clock::now();
  paced.call("getMe");
  paced.call("getMe");
  const auto elapsed = std::chrono::steady_clock::now() - before;
  assert(elapsed >= std::chrono::milliseconds(20));
}

void test_dispatch_and_one_pass_expansion() {
  llcpp::Config config;
  llcpp::Bot bot(config);
  std::string observed_method;
  std::string observed_form;
  bot.api().set_transport([&](const std::string& method, const std::string& form) {
    observed_method = method;
    observed_form = form;
    return R"({"ok":true,"result":{"message_id":8}})";
  });

  bool called = false;
  bot.on("text", [&](llcpp::Context& context) {
    called = true;
    assert(context.text() == "hello {text}");
    assert(context.expand("{text}") == "hello {text}");
    context.reply("value={text}");
    return true;
  });

  llcpp::Update update{42, R"({"update_id":42,"message":{"chat":{"id":123},"text":"hello {text}"}})"};
  assert(bot.dispatch(update));
  assert(called);
  assert(observed_method == "sendMessage");
  assert(observed_form.find("value%3Dhello%20%7Btext%7D") != std::string::npos);
}

void test_case_insensitive_shortest_modifiers() {
  const auto generated = llcpp::compile_dsl("text \"Hello\" html quiet PIN\n");
  assert(generated.find("\"html\"") != std::string::npos);
  assert(generated.find("\"PIN\"") != std::string::npos);

  llcpp::Config config;
  std::vector<std::pair<std::string, std::string>> calls;
  llcpp::Api api(config, [&](const std::string& method, const std::string& form) {
    calls.emplace_back(method, form);
    return R"({"ok":true,"result":{"message_id":73}})";
  });
  const llcpp::Update update{73, R"({"update_id":73,"message":{"chat":{"id":123},"message_id":9,"text":"trigger"}})"};
  llcpp::Context context(update, api);

  context.action("text", {"Hello", "html", "quiet", "PIN"});
  assert(calls.size() == 2);
  assert(calls[0].first == "sendMessage");
  assert(calls[0].second.find("parse_mode=HTML") != std::string::npos);
  assert(calls[0].second.find("disable_notification=true") != std::string::npos);
  assert(calls[1].first == "pinChatMessage");
  assert(calls[1].second.find("message_id=73") != std::string::npos);

  context.action("text", {"Styled", "mArKdOwNv2", "NoTiFy"});
  assert(calls.size() == 3);
  assert(calls[2].first == "sendMessage");
  assert(calls[2].second.find("parse_mode=MarkdownV2") != std::string::npos);
  assert(calls[2].second.find("disable_notification=false") != std::string::npos);

  const auto poll_dsl = llcpp::compile_dsl("/poll \"Question?\" [Yes, No] hTmL QuIeT\n");
  assert(poll_dsl.find("hTmL") != std::string::npos);
  context.action("poll", {"Question?", "[Yes, No]", "hTmL", "QuIeT"});
  assert(calls.size() == 4);
  assert(calls[3].first == "sendPoll");
  assert(calls[3].second.find("question_parse_mode=HTML") != std::string::npos);
  assert(calls[3].second.find("disable_notification=true") != std::string::npos);

  const auto keyboard_dsl = llcpp::compile_dsl(
      R"(/send "Choose" ["Button one":"callback one, and more", Next:go])" "\n");
  assert(keyboard_dsl.find("callback one, and more") != std::string::npos);
  context.action("send", {"Choose", R"(["Button one":"callback one, and more", Next:go])"});
  assert(calls.size() == 5);
  assert(calls[4].first == "sendMessage");
  assert(calls[4].second.find("Button%20one") != std::string::npos);
  assert(calls[4].second.find("callback%20one%2C%20and%20more") != std::string::npos);

  assert(llcpp::compile_dsl("callback_query \"Received\" ALERT\n").find("ALERT") != std::string::npos);
  const llcpp::Update callback_update{74, R"({"update_id":74,"callback_query":{"id":"cb-1","data":"go"}})"};
  llcpp::Context callback_context(callback_update, api);
  callback_context.action("callback_query", {"Received", "ALERT"});
  assert(calls.size() == 6);
  assert(calls[5].first == "answerCallbackQuery");
  assert(calls[5].second.find("show_alert=true") != std::string::npos);
}


void test_schema_and_durable_queue() {
  llcpp::Schema schema;
  std::string error;
  assert(schema.fetch("https://raw.githubusercontent.com/ll-tg/api/main/api.min.json", &error));
  assert(schema.loaded());
  assert(schema.method_count() >= 190);
  assert(schema.has_method("sendMessage"));
  assert(schema.method("sendMessage") != nullptr);
  const auto shortened_route = llcpp::compile_dsl("/available-gifts\n", schema);
  assert(shortened_route.find("context.action(\"/available-gifts\"") != std::string::npos);

  llcpp::Config title_config;
  std::string title_method, title_form;
  llcpp::Api title_api(title_config, [&](const std::string& method, const std::string& form) {
    title_method = method;
    title_form = form;
    return R"({"ok":true,"result":true})";
  });
  const llcpp::Update title_update{101, R"({"update_id":101,"message":{"chat":{"id":123},"text":"trigger"}})"};
  llcpp::Context title_context(title_update, title_api, {}, &schema);
  title_context.action("chat-title", {"HTML"});
  assert(title_method == "setChatTitle");
  assert(title_form.find("title=HTML") != std::string::npos);
  assert(title_form.find("parse_mode") == std::string::npos);
  title_context.action("available-gifts", {});
  assert(title_method == "getAvailableGifts");
  title_context.action("get-chat", {});
  assert(title_method == "getChat");
  assert(title_form.find("chat_id=123") != std::string::npos);
  title_context.action("location", {"16.8409", "96.1735", "mute"});
  assert(title_method == "sendLocation");
  assert(title_form.find("disable_notification=true") != std::string::npos);
  title_context.action("album", {"[photo:https://example.test/a.jpg,video:BAACAg]", "mute"});
  assert(title_method == "sendMediaGroup");
  assert(title_form.find("disable_notification=true") != std::string::npos);

  const auto root = std::filesystem::temp_directory_path() / "llcpp-parity-queue";
  std::filesystem::remove_all(root);
  std::filesystem::create_directories(root);
  const auto spool = (root / "updates.spool").string();
  const auto dead = (root / "dead-letter.bin").string();
  {
    llcpp::DurableQueue queue(2, spool, dead);
    llcpp::Update update{99, R"({"update_id":99})"};
    assert(queue.push(update));
    llcpp::Update popped;
    assert(queue.pop(&popped));
    assert(popped.id == 99);
    assert(queue.ack(popped));
    assert(queue.size() == 0);
  }
  {
    llcpp::DurableQueue queue(2, spool, dead);
    assert(queue.size() == 0);
    llcpp::Update update{100, R"({"update_id":100})"};
    assert(queue.push(update));
    llcpp::Update popped;
    assert(queue.pop(&popped));
    queue.fail(popped, 0);
    assert(queue.size() == 0);
    assert(std::filesystem::exists(dead));
  }
  {
    llcpp::DurableQueue queue(2, spool, dead);
    assert(queue.replay_dead_letters() == 1);
    llcpp::Update replayed;
    assert(queue.pop(&replayed));
    assert(replayed.id == 100);
    assert(queue.ack(replayed));
  }
  {
    llcpp::DurableQueue queue(2, "", "");
    llcpp::Update before_stop{101, "before-stop"};
    assert(queue.push(before_stop));
    llcpp::Update popped;
    assert(queue.pop(&popped));
    assert(queue.ack(popped));
    queue.stop();
    assert(!queue.push({102, "while-stopped"}));
    queue.resume();
    assert(queue.push({103, "after-resume"}));
    assert(queue.pop(&popped));
    assert(popped.id == 103);
    assert(queue.ack(popped));
  }
  std::filesystem::remove_all(root);
}

void test_file_lease_ownership_expiry_and_recovery() {
  using Clock = std::chrono::system_clock;
  const auto now = Clock::time_point(std::chrono::seconds(1'700'000'000));
  const auto root = std::filesystem::temp_directory_path() / "llcpp-parity-leases";
  std::filesystem::remove_all(root);
  std::filesystem::create_directories(root);

  constexpr int contender_count = 8;
  std::vector<std::shared_ptr<llcpp::LeaseCoordinator>> nodes;
  for (int i = 0; i < contender_count; ++i) {
    nodes.push_back(std::make_shared<llcpp::LeaseCoordinator>(
        std::make_shared<llcpp::FileLeaseBackend>((root / "race").string()),
        "poller", "node-" + std::to_string(i), std::chrono::seconds(10)));
  }
  std::atomic<int> ready{0};
  std::atomic<bool> go{false};
  std::atomic<int> winner{-1};
  std::atomic<int> acquired{0};
  std::vector<std::thread> contenders;
  for (int i = 0; i < contender_count; ++i) {
    contenders.emplace_back([&, i] {
      ready.fetch_add(1);
      while (!go.load()) std::this_thread::yield();
      if (nodes[i]->acquire(now)) {
        acquired.fetch_add(1);
        winner.store(i);
      }
    });
  }
  while (ready.load() != contender_count) std::this_thread::yield();
  go.store(true);
  for (auto& thread : contenders) thread.join();
  assert(acquired.load() == 1);
  const int owner_index = winner.load();
  assert(owner_index >= 0 && nodes[owner_index]->held());
  const auto original_epoch = nodes[owner_index]->epoch();
  const int rival_index = (owner_index + 1) % contender_count;
  assert(!nodes[rival_index]->acquire(now + std::chrono::seconds(1)));
  assert(nodes[owner_index]->renew(now + std::chrono::seconds(5)));
  assert(nodes[owner_index]->epoch() == original_epoch);
  assert(nodes[owner_index]->valid(now + std::chrono::seconds(14)));
  assert(!nodes[owner_index]->valid(now + std::chrono::seconds(15)));
  assert(!nodes[rival_index]->acquire(now + std::chrono::seconds(14)));
  assert(nodes[rival_index]->acquire(now + std::chrono::seconds(16)));
  assert(nodes[rival_index]->epoch() == original_epoch + 1);
  assert(!nodes[owner_index]->renew(now + std::chrono::seconds(16)));
  assert(!std::make_shared<llcpp::FileLeaseBackend>((root / "race").string())->release(
      "poller", "node-" + std::to_string(owner_index), original_epoch));
  assert(nodes[rival_index]->release());

  const auto recovery_path = root / "recovery";
  std::filesystem::create_directories(recovery_path);
  auto recovery_backend = std::make_shared<llcpp::FileLeaseBackend>(recovery_path.string());
  llcpp::LeaseCoordinator recovering(recovery_backend, "worker", "node-recover", std::chrono::seconds(10));
  llcpp::LeaseCoordinator takeover(recovery_backend, "worker", "node-takeover", std::chrono::seconds(10));
  assert(recovering.acquire(now));
  const auto recovery_epoch = recovering.epoch();
  const auto displaced = root / "recovery-displaced";
  std::filesystem::rename(recovery_path, displaced);
  { std::ofstream obstruction(recovery_path); obstruction << "not a directory"; }
  assert(!recovering.renew(now + std::chrono::seconds(1)));
  std::filesystem::remove(recovery_path);
  std::filesystem::rename(displaced, recovery_path);
  assert(recovering.acquire(now + std::chrono::seconds(2)));
  assert(recovering.epoch() == recovery_epoch);
  assert(takeover.acquire(now + std::chrono::seconds(13)));
  assert(takeover.epoch() == recovery_epoch + 1);
  assert(!recovering.renew(now + std::chrono::seconds(13)));
  assert(takeover.release());

  llcpp::Config polling;
  polling.mode = "polling";
  polling.spool_path.clear();
  polling.dead_letter_path.clear();
  llcpp::Runtime too_short(polling);
  assert(too_short.set_poller_lease(std::make_shared<llcpp::LeaseCoordinator>(
      recovery_backend, "short-poller", "node-short", std::chrono::seconds(45))));
  std::string error;
  assert(!too_short.start([](const llcpp::Update&) { return true; }, &error));
  assert(error == "poller lease TTL must exceed 45 seconds");

  llcpp::LeaseCoordinator poller_blocker(recovery_backend, "runtime-poller", "node-active", std::chrono::seconds(60));
  assert(poller_blocker.acquire(Clock::now()));
  llcpp::Runtime runtime(polling);
  assert(runtime.set_poller_lease(std::make_shared<llcpp::LeaseCoordinator>(
      recovery_backend, "runtime-poller", "node-waiting", std::chrono::seconds(60))));
  assert(!runtime.start([](const llcpp::Update&) { return true; }, &error));
  assert(error == "poller lease unavailable");
  assert(!runtime.poller_lease_held());
  assert(poller_blocker.release());
  std::filesystem::remove_all(root);
}

void test_runtime_hooks_and_lifecycle() {
  llcpp::Config config;
  config.mode = "invalid";
  config.spool_path = (std::filesystem::temp_directory_path() / "llcpp-hooks.spool").string();
  config.dead_letter_path = (std::filesystem::temp_directory_path() / "llcpp-hooks.dlq").string();
  llcpp::Runtime runtime(config);
  std::string error;
  assert(!runtime.start([](const llcpp::Update&) { return true; }, &error));
  assert(error.find("mode") != std::string::npos);

  llcpp::Config valid;
  valid.spool_path.clear();
  valid.dead_letter_path.clear();
  llcpp::Runtime hooked(valid);
  hooked.set_middleware([](llcpp::Update& update) { update.payload += "-transformed"; return true; });
  bool reloaded = false;
  assert(hooked.reload([&](const llcpp::Update& update) { reloaded = update.payload == "payload-transformed"; return true; }));
  assert(hooked.health() == "stopped");
  assert(hooked.enqueue({1, "payload"}));
  assert(hooked.metrics().find("llcpp_queue_depth 1") != std::string::npos);
  assert(!reloaded);
}

void test_policy_decisions_and_rate_limit() {
  auto now = std::chrono::steady_clock::time_point{};
  llcpp::PolicyRateLimiter limiter([&now] { return now; });
  limiter.set_bucket("chat", 3, 2.0);
  assert(limiter.allow({true, "chat", 3}));
  assert(!limiter.allow({true, "chat", 1}));
  now += std::chrono::milliseconds(499);
  assert(!limiter.allow({true, "chat", 1}));
  now += std::chrono::milliseconds(1);
  assert(limiter.allow({true, "chat", 1}));
  assert(limiter.allow({true, "", 100}));
  assert(limiter.allow({true, "chat", 0}));
  assert(!limiter.allow({false, "", 0}));
  assert(!limiter.allow({true, "unconfigured", 1}));
  assert(!limiter.allow({true, "chat", -1}));

  now -= std::chrono::milliseconds(250);
  assert(!limiter.allow({true, "chat", 1}));
  now += std::chrono::milliseconds(750);
  assert(limiter.allow({true, "chat", 1}));

  try {
    limiter.set_bucket("invalid", 0, 1.0);
    assert(false && "zero-capacity policy bucket must fail");
  } catch (const std::invalid_argument&) {
  }
  try {
    limiter.set_bucket("invalid", 1, 0.0);
    assert(false && "zero-refill policy bucket must fail");
  } catch (const std::invalid_argument&) {
  }
}

void test_runtime_policy_admission() {
  llcpp::Config config;
  config.spool_path.clear();
  config.dead_letter_path.clear();
  llcpp::Runtime runtime(config);
  auto now = std::chrono::steady_clock::time_point{};
  runtime.set_policy_clock([&now] { return now; });
  runtime.set_policy_bucket("incoming", 1, 1.0);
  unsigned rejected_audits = 0;
  runtime.set_audit_hook([&](const llcpp::Update&, const std::string& event) {
    if (event == "rejected") ++rejected_audits;
  });
  runtime.set_policy_hook([](const llcpp::Update& update) {
    if (update.id == 2) return llcpp::PolicyDecision{false, "incoming", 1};
    if (update.id == 5) throw std::runtime_error("policy failure");
    return llcpp::PolicyDecision{true, "incoming", 1};
  });

  assert(runtime.enqueue({1, "accepted"}));
  assert(!runtime.enqueue({2, "policy denied"}));
  assert(!runtime.enqueue({3, "rate limited"}));
  now += std::chrono::seconds(1);
  assert(runtime.enqueue({4, "refilled"}));
  assert(!runtime.enqueue({5, "hook failure"}));
  assert(rejected_audits == 3);
  assert(runtime.metrics_state().enqueued.load() == 2);
  assert(runtime.metrics_state().rejected.load() == 3);
  assert(runtime.metrics().find("llcpp_queue_depth 2") != std::string::npos);
}

void test_injected_storage_contract_and_lifecycle() {
  llcpp::Config config;
  config.spool_path.clear();
  config.dead_letter_path.clear();
  auto storage = std::make_shared<MemoryStorage>();
  {
    llcpp::Runtime runtime(config, storage);
    assert(runtime.storage() == storage.get());
    assert(!runtime.storage()->get("missing"));
    assert(runtime.storage()->put("session", "active"));
    assert(runtime.storage()->get("session") == std::optional<std::string>("active"));
    assert(!runtime.storage()->erase("missing"));
    assert(runtime.storage()->erase("session"));
    assert(!runtime.storage()->get("session"));

    assert(runtime.stop());
    assert(storage->close_count == 1);
    assert(runtime.stop());
    assert(storage->close_count == 1);
    std::string error;
    assert(!runtime.start([](const llcpp::Update&) { return true; }, &error));
    assert(error.find("storage is already closed") != std::string::npos);
  }
  assert(storage->close_count == 1);

  auto failing_storage = std::make_shared<MemoryStorage>();
  failing_storage->close_result = false;
  {
    llcpp::Runtime runtime(config, failing_storage);
    assert(!runtime.stop());
    assert(!runtime.stop());
  }
  assert(failing_storage->close_count == 1);

  auto destructor_storage = std::make_shared<MemoryStorage>();
  {
    llcpp::Runtime runtime(config, destructor_storage);
    assert(runtime.storage() == destructor_storage.get());
  }
  assert(destructor_storage->close_count == 1);
}

void test_interval_scheduler_lifecycle() {
  llcpp::IntervalScheduler scheduler;
  std::atomic<int> calls{0};
  std::atomic<bool> entered{false};
  std::atomic<bool> release{false};
  std::atomic<bool> stopped{false};
  scheduler.add(std::chrono::milliseconds(0), [&] { assert(false); });
  scheduler.add(std::chrono::milliseconds(5), [&] {
    ++calls;
    entered = true;
    while (!release) std::this_thread::sleep_for(std::chrono::milliseconds(1));
  });
  assert(scheduler.start());
  assert(!scheduler.start());
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(1);
  while (!entered && std::chrono::steady_clock::now() < deadline)
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  assert(entered);
  std::thread stopper([&] { scheduler.stop(); stopped = true; });
  std::this_thread::sleep_for(std::chrono::milliseconds(10));
  assert(!stopped);
  release = true;
  stopper.join();
  assert(stopped);
  assert(!scheduler.running());
  assert(calls == 1);
}

void test_bot_interval_scheduler_lifecycle() {
  llcpp::Config invalid_config;
  invalid_config.mode = "invalid";
  llcpp::Bot failed(invalid_config);
  assert(failed.every(std::chrono::milliseconds(5), [] {}));
  std::string error;
  assert(!failed.start(&error));
  assert(error.find("mode") != std::string::npos);
  assert(failed.every(std::chrono::milliseconds(5), [] {}));

  const auto schema_path =
      std::filesystem::temp_directory_path() / "llcpp-scheduler-schema.json";
  {
    std::ofstream schema(schema_path);
    schema << R"({"version":"test","methods":{"sendMessage":{}}})";
    assert(schema.good());
  }
  llcpp::Config config;
  config.schema_url = "file://" + schema_path.string();
  config.spool_path.clear();
  config.dead_letter_path.clear();
  llcpp::Bot bot(config);
  std::atomic<int> calls{0};
  std::atomic<bool> entered{false};
  std::atomic<bool> release{false};
  std::atomic<bool> stopped{false};
  assert(bot.every(std::chrono::milliseconds(5), [&] {
    ++calls;
    entered = true;
    while (!release) std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }));
  assert(bot.start(&error));
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(1);
  while (!entered && std::chrono::steady_clock::now() < deadline)
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  assert(entered);
  assert(!bot.every(std::chrono::milliseconds(5), [] {}));
  std::thread stopper([&] { bot.stop(); stopped = true; });
  std::this_thread::sleep_for(std::chrono::milliseconds(10));
  assert(!stopped);
  release = true;
  stopper.join();
  assert(stopped);
  assert(calls == 1);
  std::filesystem::remove(schema_path);
}

}  // namespace

int main() {
  test_webhook_update_id_admission();
  test_dsl_compilation();
  test_api_transport_and_validation();
  test_polling_offset_validation_and_config();
  test_api_update_mode_guard();
  test_dispatch_and_one_pass_expansion();
  test_case_insensitive_shortest_modifiers();
  test_schema_and_durable_queue();
  test_file_lease_ownership_expiry_and_recovery();
  test_runtime_hooks_and_lifecycle();
  test_policy_decisions_and_rate_limit();
  test_runtime_policy_admission();
  test_injected_storage_contract_and_lifecycle();
  test_interval_scheduler_lifecycle();
  test_bot_interval_scheduler_lifecycle();
  return 0;
}
