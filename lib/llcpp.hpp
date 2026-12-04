#pragma once

#include <atomic>
#include <condition_variable>
#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>
#include <deque>
#include <set>
#include <map>
#include <utility>
#include <regex>
#include <memory>
#include <stdexcept>

namespace llcpp {

struct Config {
  std::string token;
  std::string mode = "webhook";
  std::string listen = "127.0.0.1:8080";
  std::string webhook_path = "/telegram/webhook";
  std::string webhook_secret;
  std::string metrics_path = "/metrics";
  std::string spool_path = "updates.spool";
  std::string dead_letter_path = "dead-letter.bin";
  std::string schema_url = "https://raw.githubusercontent.com/ll-tg/api/main/api.min.json";
  std::size_t queue_capacity = 1024;
  std::size_t workers = 9;
  unsigned max_retries = 8;
  unsigned retry_base_seconds = 1;
  unsigned polling_timeout_seconds = 25;
  unsigned polling_limit = 100;
  std::string polling_offset_path;
  bool polling_clear_webhook = false;
  unsigned api_rate_limit_per_second = 30;
  unsigned api_retry_attempts = 1;
  unsigned api_retry_max_delay_seconds = 30;
  bool tls = false;
  bool mtls = false;
  std::string cert;
  std::string key;
  std::string ca;
  bool verify_client = false;
  // Local multipart uploads are restricted to this configured directory.
  std::string upload_root;
};

struct Metrics {
  std::atomic<std::uint64_t> enqueued{0}, processed{0}, failed{0}, rejected{0}, retried{0}, dead_letters{0};
  std::atomic<std::uint64_t> webhook_accepted{0}, webhook_rejected{0}, policy_rejected{0};
  std::atomic<std::uint64_t> webhook_requests{0}, polling_requests{0}, polling_errors{0};
};

struct Update { std::int64_t id = 0; std::string payload; unsigned attempts = 0; };

// Validate a complete Telegram webhook update before durable enqueue.
bool valid_webhook_update(const std::string& payload);

class Storage {
 public:
  virtual ~Storage() = default;
  virtual bool put(const std::string& key, const std::string& value) = 0;
  virtual std::optional<std::string> get(const std::string& key) = 0;
  // erase is the C++ spelling of the Storage contract's delete operation.
  virtual bool erase(const std::string& key) = 0;
  virtual bool close() = 0;
};

class Schema {
 public:
  struct Field {
    std::string name;
    std::vector<std::string> types;
    bool required = false;
  };
  struct Method {
    std::string name;
    std::vector<Field> fields;
  };
  bool fetch(const std::string& url, std::string* error = nullptr);
  bool loaded() const { return loaded_; }
  bool has_method(const std::string& method) const;
  std::size_t method_count() const { return methods_.size(); }
  const Method* method(const std::string& name) const;
  const std::map<std::string, Method>& methods() const { return methods_; }
 private:
  bool loaded_ = false;
  std::map<std::string, Method> methods_;
};

class DurableQueue {
 public:
  DurableQueue(std::size_t capacity, std::string spool, std::string dlq);
  ~DurableQueue();
  bool push(Update update);
  bool pop(Update* update);
  bool ack(const Update& update);
  void fail(Update update, unsigned max_retries);
  std::size_t replay_dead_letters();
  void stop();
  // Reopen a gracefully stopped queue so a new Runtime worker set can resume.
  void resume();
  std::size_t size() const;
 private:
  bool append(char tag, const Update& update, const std::string& path);
  void replay();
  static bool same_update(const Update& a, const Update& b);
  const std::size_t capacity_;
  const std::string spool_, dlq_;
  mutable std::mutex mutex_;
  std::condition_variable cv_;
  std::deque<Update> items_;
  std::deque<Update> in_flight_;
  std::set<std::int64_t> completed_ids_;
  std::deque<std::int64_t> completed_order_;
  bool stopped_ = false;
};

struct LeaseRecord {
  std::string owner;
  std::uint64_t epoch = 0;
  std::chrono::system_clock::time_point expires_at{};
};

// Implementations must make each operation atomic across all participants.
// Distributed databases may implement this contract with a transactional CAS.
class LeaseBackend {
 public:
  virtual ~LeaseBackend() = default;
  // owner must be a stable, unique identity for one runtime incarnation.
  virtual bool acquire(const std::string& key, const std::string& owner,
                       std::chrono::system_clock::time_point now,
                       std::chrono::milliseconds ttl, LeaseRecord* record) = 0;
  virtual bool renew(const std::string& key, const std::string& owner,
                     std::uint64_t epoch, std::chrono::system_clock::time_point now,
                     std::chrono::milliseconds ttl, LeaseRecord* record) = 0;
  virtual bool release(const std::string& key, const std::string& owner,
                       std::uint64_t epoch) = 0;
};

// Uses advisory file locking and atomic rename. Cross-node use requires a shared
// filesystem whose flock and rename semantics are coherent across every node.
class FileLeaseBackend final : public LeaseBackend {
 public:
  explicit FileLeaseBackend(std::string path);
  bool acquire(const std::string& key, const std::string& owner,
               std::chrono::system_clock::time_point now,
               std::chrono::milliseconds ttl, LeaseRecord* record) override;
  bool renew(const std::string& key, const std::string& owner,
             std::uint64_t epoch, std::chrono::system_clock::time_point now,
             std::chrono::milliseconds ttl, LeaseRecord* record) override;
  bool release(const std::string& key, const std::string& owner,
               std::uint64_t epoch) override;
 private:
  std::string path_;
  std::mutex mutex_;
};

class LeaseCoordinator {
 public:
  LeaseCoordinator(std::shared_ptr<LeaseBackend> backend, std::string key,
                   std::string owner, std::chrono::milliseconds ttl = std::chrono::seconds(60));
  bool acquire(std::chrono::system_clock::time_point now = std::chrono::system_clock::now());
  bool renew(std::chrono::system_clock::time_point now = std::chrono::system_clock::now());
  bool release();
  bool held() const;
  bool valid(std::chrono::system_clock::time_point now = std::chrono::system_clock::now()) const;
  std::uint64_t epoch() const;
  std::chrono::milliseconds ttl() const { return ttl_; }
 private:
  std::shared_ptr<LeaseBackend> backend_;
  std::string key_, owner_;
  std::chrono::milliseconds ttl_;
  mutable std::mutex mutex_;
  std::uint64_t epoch_ = 0;
  std::chrono::system_clock::time_point expires_at_{};
  bool held_ = false;
};

using Handler = std::function<bool(const Update&)>;
using ApiTransport = std::function<std::string(const std::string&, const std::string&)>;
struct ApiResponse {
  std::string body;
  int http_status = 0;
  std::map<std::string, std::string> headers;
  std::string transport_error;
};
using ApiResponseTransport = std::function<ApiResponse(const std::string&, const std::string&)>;
using Middleware = std::function<bool(Update&)>;
using AuditHook = std::function<void(const Update&, const std::string&)>;

struct PolicyDecision {
  bool allow = true;
  std::string bucket;
  std::int64_t cost = 1;
};

using PolicyHook = std::function<PolicyDecision(const Update&)>;

class PolicyRateLimiter {
 public:
  using Clock = std::function<std::chrono::steady_clock::time_point()>;
  explicit PolicyRateLimiter(Clock clock = {});
  void set_clock(Clock clock);
  void set_bucket(const std::string& name, std::uint64_t capacity, double refill_per_second);
  bool allow(const PolicyDecision& decision);
 private:
  struct Bucket {
    long double tokens = 0;
    std::uint64_t capacity = 0;
    long double refill_per_second = 0;
    std::chrono::steady_clock::time_point updated_at{};
  };
  Clock clock_;
  std::map<std::string, Bucket> buckets_;
  std::mutex mutex_;
};

class IntervalScheduler {
 public:
  using Callback = std::function<void()>;
  IntervalScheduler() = default;
  ~IntervalScheduler();
  bool add(std::chrono::milliseconds every, Callback callback);
  bool start();
  void stop();
  bool running() const;
 private:
  struct Task { std::chrono::milliseconds every; Callback callback; };
  void run_task(Task task);
  mutable std::mutex mutex_;
  std::mutex lifecycle_mutex_;
  std::condition_variable cv_;
  std::vector<Task> tasks_;
  std::vector<std::thread> threads_;
  bool running_ = false;
};

struct MessageOptions {
  std::string parse_mode; // HTML, Markdown, or MarkdownV2
  std::optional<bool> disable_notification; // unset preserves Telegram default; false explicitly unmutes
  bool pin = false;
  MessageOptions& html() { parse_mode = "HTML"; return *this; }
  MessageOptions& markdown() { parse_mode = "Markdown"; return *this; }
  MessageOptions& markdown_v2() { parse_mode = "MarkdownV2"; return *this; }
  MessageOptions& mute() { disable_notification = true; return *this; }
  MessageOptions& quiet() { return mute(); }
  MessageOptions& silent() { return mute(); }
  MessageOptions& notify() { disable_notification = false; return *this; }
  MessageOptions& unmute() { return notify(); }
  MessageOptions& pin_message() { pin = true; return *this; }
};
struct InlineButton { std::string text, callback_data; };
struct MediaItem { std::string type, media, caption; };

class Api {
 public:
  class Error : public std::runtime_error {
   public:
    Error(std::string method, int code, std::int64_t retry_after,
          std::int64_t migrate_to_chat_id, std::string description,
          int http_status = 0, std::map<std::string, std::string> headers = {},
          std::string transport_error = {});
    const std::string& method() const noexcept { return method_; }
    int error_code() const noexcept { return error_code_; }
    std::int64_t retry_after() const noexcept { return retry_after_; }
    std::int64_t migrate_to_chat_id() const noexcept { return migrate_to_chat_id_; }
    int http_status() const noexcept { return http_status_; }
    const std::map<std::string, std::string>& response_headers() const noexcept { return headers_; }
    std::string header(const std::string& name) const;
    const std::string& transport_error() const noexcept { return transport_error_; }
   private:
    std::string method_;
    int error_code_;
    std::int64_t retry_after_;
    std::int64_t migrate_to_chat_id_;
    int http_status_;
    std::map<std::string, std::string> headers_;
    std::string transport_error_;
  };
  explicit Api(const Config& config, ApiTransport transport = {});
  void set_response_transport(ApiResponseTransport transport);
  std::string call(const std::string& method, const std::string& form = {}) const;
  static void validate_method_params(const std::string& method, const std::map<std::string, std::string>& params);
  std::string sendMessage(const std::string& chat_id, const std::string& text) const;
  std::string send_message(const std::string& chat_id, const std::string& text) const;
  std::string send(const std::string& chat_id, const std::string& text) const;
  std::string send_text(const std::string& chat_id, const std::string& text, const MessageOptions& options = {}) const;
  std::string send_photo(const std::string& chat_id, const std::string& photo, const std::string& caption = {}, const MessageOptions& options = {}) const;
  std::string send_document(const std::string& chat_id, const std::string& document, const std::string& caption = {}, const MessageOptions& options = {}) const;
  std::string send_video(const std::string& chat_id, const std::string& video, const std::string& caption = {}, const MessageOptions& options = {}) const;
  std::string send_audio(const std::string& chat_id, const std::string& audio, const std::string& caption = {}, const MessageOptions& options = {}) const;
  std::string send_voice(const std::string& chat_id, const std::string& voice, const std::string& caption = {}, const MessageOptions& options = {}) const;
  std::string send_location(const std::string& chat_id, double latitude, double longitude,
                            const MessageOptions& options = {}) const;
  std::string send_poll(const std::string& chat_id, const std::string& question,
                        const std::vector<std::string>& options, const MessageOptions& message_options = {}) const;
  std::string send_keyboard(const std::string& chat_id, const std::string& text, const std::vector<InlineButton>& buttons, const MessageOptions& options = {}) const;
  std::string send_album(const std::string& chat_id, const std::vector<MediaItem>& items,
                         const MessageOptions& options = {}) const;
  std::string edit_text(const std::string& text, const std::string& chat_id, std::int64_t message_id, const MessageOptions& options = {}) const;
  std::string edit_text(const std::string& text, std::int64_t message_id, const std::string& chat_id, const MessageOptions& options = {}) const;
  static std::string canonical_method(const std::string& method);
  void set_transport(ApiTransport transport);
  // Clears only this client's observed getUpdates/setWebhook mode; it does not
  // change Telegram's remote webhook or polling configuration.
  void reset_update_mode();
 private:
  const Config* config_;
  ApiTransport transport_;
  ApiResponseTransport response_transport_;
  mutable std::mutex state_mutex_;
  mutable std::chrono::steady_clock::time_point last_call_{};
  mutable unsigned update_mode_ = 0; // 0 unset, 1 polling, 2 webhook
};

class Context {
 public:
  Context(const Update& update, Api& api, std::string chat_id = {}, const Schema* schema = nullptr);
  const Update& update() const { return update_; }
  const std::string& text() const { return text_; }
  const std::string& chat_id() const { return chat_id_; }
  Api& api() const { return api_; }
  std::string reply(const std::string& text) const;
  std::string send(const std::string& text) const;
  std::string send(const std::string& text, const MessageOptions& options) const;
  std::string send_keyboard(const std::string& text, const std::vector<InlineButton>& buttons,
                            const MessageOptions& options = {}) const;
  std::string reply(const std::string& text, const MessageOptions& options) const;
  std::string forward() const;
  std::string copy() const;
  // Compact native spellings mirror the shortest route vocabulary. Media
  // helpers take caption before media, and location takes latitude first.
  std::string photo(const std::string& caption, const std::string& media,
                    const MessageOptions& options = {}) const;
  std::string document(const std::string& caption, const std::string& media,
                       const MessageOptions& options = {}) const;
  std::string location(double latitude, double longitude, const MessageOptions& options = {}) const;
  std::string poll(const std::string& question, const std::vector<std::string>& options) const;
  std::string album(const std::vector<MediaItem>& items, const MessageOptions& options = {}) const;
  std::string edit(const std::string& text, const std::string& chat_or_message_id,
                   const std::string& message_or_chat_id = {},
                   const MessageOptions& options = {}) const;
  std::string action(const std::string& route, const std::vector<std::string>& values = {}) const;
  std::string placeholder(const std::string& name) const;
  std::string expand(const std::string& templ) const;
  std::string call(const std::string& method, const std::string& form = {}) const;
 private:
  const Update& update_;
  Api& api_;
  std::string text_;
  std::string chat_id_;
  const Schema* schema_ = nullptr;
};

using ContextHandler = std::function<bool(Context&)>;

class Runtime {
 public:
  explicit Runtime(Config config, std::shared_ptr<Storage> storage = {});
  ~Runtime();
  bool start(Handler handler, std::string* error = nullptr);
  bool stop();
  bool enqueue(Update update);
  // Opt in to single-owner polling. Install before start(); ordinary webhook
  // runtimes and runtimes without a coordinator retain their existing behavior.
  bool set_poller_lease(std::shared_ptr<LeaseCoordinator> lease);
  bool poller_lease_held() const { return poller_lease_held_.load(); }
  // Returns the injected application store, or nullptr when no store was supplied.
  Storage* storage() const { return storage_.get(); }
  void set_middleware(Middleware middleware);
  void set_audit_hook(AuditHook hook);
  void set_policy_hook(PolicyHook hook);
  void set_policy_bucket(const std::string& name, std::uint64_t capacity, double refill_per_second);
  void set_policy_clock(PolicyRateLimiter::Clock clock);
  std::string health() const;
  std::string readiness() const;
  std::string metrics() const;
  bool reload(Handler handler);
  const Schema& schema() const { return schema_; }
  Metrics& metrics_state() { return metrics_; }
 private:
  void worker();
  void polling_loop();
  void lease_loop();
  bool load_polling_offset(std::int64_t* offset, std::string* error) const;
  bool save_polling_offset(std::int64_t offset) const;
  Config config_;
  Schema schema_;
  DurableQueue queue_;
  std::shared_ptr<Storage> storage_;
  std::atomic<bool> storage_closed_{false};
  std::atomic<bool> storage_close_ok_{true};
  Handler handler_;
  Middleware middleware_;
  AuditHook audit_hook_;
  std::vector<std::thread> workers_;
  std::thread polling_thread_;
  std::thread lease_thread_;
  std::shared_ptr<LeaseCoordinator> poller_lease_;
  std::atomic<bool> poller_lease_held_{false};
  std::mutex lease_wait_mutex_;
  std::condition_variable lease_wait_cv_;
  std::int64_t polling_offset_ = 0;
  PolicyHook policy_hook_;
  PolicyRateLimiter policy_rate_limiter_;
  std::atomic<bool> running_{false};
  std::atomic<bool> ready_{false};
  std::chrono::steady_clock::time_point started_at_{};
  Metrics metrics_;
  mutable std::mutex handler_mutex_;
};

class Bot {
 public:
  explicit Bot(Config config);
  ~Bot();
  Bot& route(const std::string& pattern, ContextHandler handler);
  Bot& on(const std::string& pattern, ContextHandler handler) { return route(pattern, std::move(handler)); }
  Bot& command(const std::string& name, ContextHandler handler);
  Bot& on_command(const std::string& name, ContextHandler handler);
  Bot& text(ContextHandler handler);
  Bot& on_text(ContextHandler handler);
  Bot& event(const std::string& update_type, ContextHandler handler);
  Bot& on_event(const std::string& update_type, ContextHandler handler);
  bool dispatch(const Update& update);
  bool every(std::chrono::milliseconds interval, IntervalScheduler::Callback callback);
  bool start(std::string* error = nullptr);
  void stop();
  bool reload();
  Runtime& runtime() { return runtime_; }
  Api& api() { return api_; }
 private:
  struct Route { std::string kind, key; ContextHandler handler; };
  void add_route(Route route);
  Config config_;
  Runtime runtime_;
  Api api_;
  IntervalScheduler scheduler_;
  std::vector<Route> routes_;
};

Config load_config(const std::string& path);
bool valid_webhook_update(const std::string& payload);
int run_http(Runtime& runtime, const Config& config);
std::string telegram_request(const Config& config, const std::string& method, const std::string& form);

} // namespace llcpp
