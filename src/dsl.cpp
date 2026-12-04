#include <dsl.hpp>

#include <algorithm>
#include <cctype>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <vector>

namespace llcpp {
namespace {
struct Statement { std::string text; std::size_t line = 0; };

std::string trim(std::string value) {
  const auto first = value.find_first_not_of(" \t\r\n");
  if (first == std::string::npos) return {};
  return value.substr(first, value.find_last_not_of(" \t\r\n") - first + 1);
}
[[noreturn]] void fail(std::size_t line, const std::string& message) {
  throw std::invalid_argument("line " + std::to_string(line) + ": " + message);
}
bool starts_with(std::string_view value, std::string_view prefix) {
  return value.size() >= prefix.size() && value.substr(0, prefix.size()) == prefix;
}
bool has_unquoted(const std::string& value, char wanted) {
  bool quoted = false, escaped = false;
  for (char c : value) {
    if (quoted) {
      if (escaped) escaped = false;
      else if (c == '\\') escaped = true;
      else if (c == '"') quoted = false;
    } else if (c == '"') quoted = true;
    else if (c == wanted) return true;
  }
  return false;
}
const std::set<std::string>& events() {
  static const std::set<std::string> value = {
    "message","edited_message","channel_post","edited_channel_post","business_message",
    "edited_business_message","callback_query","inline_query","chosen_inline_result",
    "shipping_query","pre_checkout_query","my_chat_member","chat_member","chat_join_request",
    "poll","poll_answer","message_reaction","message_reaction_count","chat_boost",
    "removed_chat_boost","business_connection","purchased_paid_media","deleted_business_messages",
    "guest_message","widget_query","shared_widget_query","managed_bot","subscription",
    "stopped_message_generation"
  };
  return value;
}
const std::set<std::string>& foreign_languages() {
  static const std::set<std::string> value = {
    "lua", "go", "rs", "rust", "rb", "ruby", "py", "python", "cpp", "cxx",
    "js", "javascript", "ts", "typescript"
  };
  return value;
}
bool has_foreign_language_reference(const std::string& value) {
  bool quoted = false, escaped = false;
  for (std::size_t i = 0; i < value.size();) {
    if (quoted) {
      if (escaped) escaped = false;
      else if (value[i] == '\\') escaped = true;
      else if (value[i] == '"') quoted = false;
      ++i;
      continue;
    }
    if (value[i] == '"') { quoted = true; ++i; continue; }
    if (!(std::isalpha(static_cast<unsigned char>(value[i])) || value[i] == '_')) { ++i; continue; }
    const auto start = i++;
    while (i < value.size() && (std::isalnum(static_cast<unsigned char>(value[i])) || value[i] == '_')) ++i;
    if (i >= value.size() || value[i] != ':') continue;
    const auto language = value.substr(start, i - start);
    if (foreign_languages().count(language) != 0) return true;
  }
  return false;
}
// Canonical generated route spellings from Shortest_Syntax.md. Keeping these
// names embedded makes DSL validation independent of a sibling repo or binary.
const std::set<std::string>& routes() {
  static const std::set<std::string> value = [] {
    const char* names = R"(album all-chat-messages all-forum-topic-messages all-general-forum-topic-messages all-message-reactions animation approve-chat-join-request approve-suggested-post audio available-gifts ban ban-chat-sender-chat business-account-bio business-account-gift business-account-gift-settings business-account-gifts business-account-name business-account-star-balance business-account-stars business-account-username business-connection business-message business-messages chat-action chat-administrator-custom-title chat-administrators chat-description chat-gifts chat-join-request-query chat-join-request-web-app chat-member-tag chat-permissions chat-share-theme-backdrops chat-title chat-verification checklist close close-forum-topic close-general-forum-topic contact copy copy-messages count create-chat-invite-link create-chat-subscription-invite-link create-forum-topic custom-emoji-sticker-set-thumbnail custom-emoji-stickers decline-chat-join-request decline-suggested-post delete-chat-photo delete-chat-sticker-set delete-forum-topic delete-message-reaction delete-messages delete-my-commands delete-sticker-set delete-story dice document edit edit-chat-invite-link edit-chat-subscription-invite-link edit-forum-topic edit-general-forum-topic edit-message-live-location edit-story ephemeral-message ephemeral-message-caption ephemeral-message-media ephemeral-message-reply-markup ephemeral-message-text export-chat-invite-link file forum-topic-icon-stickers forward forward-messages game game-high-scores game-score get-chat get-chat-member get-chat-menu-button get-managed-bot-access-settings get-managed-bot-token get-my-commands get-my-default-administrator-rights get-my-description get-my-name get-my-short-description get-sticker-set gift-to-stars guest-query hide-general-forum-topic invoice invoice-link leave-chat live-photo location me message message-caption message-checklist message-draft message-media message-reply-markup message-widget-data my-settings my-star-balance new-sticker-set off out paid-media passport-data-errors photo pin-chat-message poll post-story pre-checkout-query premium-subscription prepared-inline-message prepared-keyboard-button promote-chat-member remove-business-account-profile-photo remove-my-profile-photo reopen-forum-topic reopen-general-forum-topic replace-managed-bot-token repost-story restrict-chat-member revoke-chat-invite-link rich-message rich-message-draft send send-gift set-business-account-profile-photo set-chat-menu-button set-chat-photo set-chat-sticker-set set-managed-bot-access-settings set-message-reaction set-my-commands set-my-default-administrator-rights set-my-description set-my-name set-my-profile-photo set-my-short-description shared-widget shared-widget-data shipping-query star-payment star-transactions sticker sticker-emoji-list sticker-file sticker-from-set sticker-in-set sticker-keywords sticker-mask-position sticker-position-in-set sticker-set-thumbnail sticker-set-title sticker-to-set stop-message-live-location stop-poll transfer-gift unban-chat-member unban-chat-sender-chat unhide-general-forum-topic unique-gift unpin-chat-message updates upgrade-gift user user-chat-boosts user-emoji-status user-gifts user-personal-chat-messages user-profile-audios user-profile-photos user-star-subscription user-verification venue verify-chat video video-note voice webhook webhook-info web-app-query widget widget-query)";
    std::istringstream input(names);
    std::set<std::string> result;
    for (std::string name; input >> name;) result.insert(std::move(name));
    std::istringstream generated_input(
#include "api_positional_route_names.inc"
    );
    for (std::string name; generated_input >> name;) result.insert(std::move(name));
    return result;
  }();
  return value;
}
std::vector<Statement> statements(const std::string& source) {
  std::vector<Statement> result;
  std::string current;
  std::size_t line = 1, start_line = 1, quote_line = 1;
  bool quoted = false, escaped = false, comment = false;
  std::vector<char> stack;
  auto flush = [&] {
    auto value = trim(current);
    if (!value.empty()) result.push_back({std::move(value), start_line});
    current.clear();
  };
  for (std::size_t i = 0; i < source.size(); ++i) {
    const char c = source[i];
    if (comment) {
      if (c == '\n') { comment = false; if (!quoted && stack.empty()) flush(); else current += c; ++line; start_line = line; }
      continue;
    }
    if (quoted) {
      current += c;
      if (escaped) escaped = false;
      else if (c == '\\') escaped = true;
      else if (c == '"') quoted = false;
      if (c == '\n') ++line;
      continue;
    }
    if (c == '/' && i + 1 < source.size() && source[i + 1] == '/' && stack.empty() &&
        (current.empty() || std::isspace(static_cast<unsigned char>(current.back())))) {
      comment = true; ++i; continue;
    }
    if (c == '"') { quoted = true; quote_line = line; current += c; continue; }
    if (c == '(' || c == '[' || c == '{') stack.push_back(c);
    else if (c == ')' || c == ']' || c == '}') {
      if (stack.empty() || (c == ')' && stack.back() != '(') || (c == ']' && stack.back() != '[') || (c == '}' && stack.back() != '{'))
        fail(line, "unbalanced delimiter");
      stack.pop_back();
    }
    if (c == '\n') {
      if (stack.empty()) flush(); else current += c;
      ++line; start_line = line;
    } else current += c;
  }
  if (quoted) fail(quote_line, "unterminated quoted string");
  if (!stack.empty()) fail(line, "unbalanced delimiter");
  flush();
  return result;
}
std::string decode_quoted(const std::string& raw, std::size_t line, std::size_t* end = nullptr) {
  if (raw.empty() || raw[0] != '"') fail(line, "expected quoted string");
  std::string decoded;
  for (std::size_t i = 1; i < raw.size(); ++i) {
    char c = raw[i];
    if (c == '"') { if (end) *end = i + 1; else if (!trim(raw.substr(i + 1)).empty()) fail(line, "unexpected text after quoted string"); return decoded; }
    if (c != '\\') { decoded += c; continue; }
    if (++i >= raw.size()) fail(line, "unterminated escape sequence");
    switch (raw[i]) {
      case 'n': decoded += '\n'; break; case 'r': decoded += '\r'; break;
      case 't': decoded += '\t'; break; case 'b': decoded += '\b'; break;
      case 'f': decoded += '\f'; break; case '\\': decoded += '\\'; break;
      case '"': decoded += '"'; break; case '/': decoded += '/'; break;
      default: fail(line, "unsupported quoted-string escape");
    }
  }
  fail(line, "unterminated quoted string");
}
std::string cpp_string(const std::string& value) {
  std::string out = "\"";
  for (unsigned char c : value) {
    switch (c) {
      case '\\': out += "\\\\"; break; case '"': out += "\\\""; break;
      case '\n': out += "\\n"; break; case '\r': out += "\\r"; break;
      case '\t': out += "\\t"; break; case '\b': out += "\\b"; break;
      case '\f': out += "\\f"; break;
      default: if (c < 0x20) { const char* hex = "0123456789abcdef"; out += "\\x"; out += hex[c >> 4]; out += hex[c & 15]; } else out += static_cast<char>(c);
    }
  }
  return out + "\"";
}
std::vector<std::string> values(const std::string& raw, std::size_t line) {
  std::vector<std::string> result;
  std::size_t p = 0;
  while (p < raw.size()) {
    while (p < raw.size() && (std::isspace(static_cast<unsigned char>(raw[p])) || raw[p] == ',')) ++p;
    if (p == raw.size()) break;
    std::size_t start = p;
    if (raw[p] == '"') { std::size_t end; result.push_back(decode_quoted(raw.substr(p), line, &end)); p += end; }
    else if (raw[p] == '[' || raw[p] == '{') {
      const char opening = raw[p], closing = opening == '[' ? ']' : '}';
      int depth = 0; bool in_string = false, esc = false;
      do { char c = raw[p++]; if (in_string) { if (esc) esc = false; else if (c == '\\') esc = true; else if (c == '"') in_string = false; }
        else if (c == '"') in_string = true; else if (c == opening) ++depth; else if (c == closing) --depth;
      } while (p < raw.size() && depth > 0);
      if (depth) fail(line, "unbalanced JSON/array value");
      result.push_back(trim(raw.substr(start, p - start)));
    } else {
      while (p < raw.size() && !std::isspace(static_cast<unsigned char>(raw[p])) && raw[p] != ',') ++p;
      result.push_back(raw.substr(start, p - start));
    }
  }
  return result;
}
bool valid_json_object(const std::string& raw) {
  struct Parser {
    const std::string& value;
    std::size_t pos = 0;
    void whitespace() { while (pos < value.size() && std::isspace(static_cast<unsigned char>(value[pos]))) ++pos; }
    bool string() {
      if (pos >= value.size() || value[pos++] != '"') return false;
      while (pos < value.size()) {
        const unsigned char c = static_cast<unsigned char>(value[pos++]);
        if (c == '"') return true;
        if (c < 0x20) return false;
        if (c == '\\') {
          if (pos >= value.size()) return false;
          const char escaped = value[pos++];
          if (std::string("\\\"/bfnrt").find(escaped) != std::string::npos) continue;
          if (escaped != 'u' || pos + 4 > value.size()) return false;
          for (int i = 0; i < 4; ++i)
            if (!std::isxdigit(static_cast<unsigned char>(value[pos++]))) return false;
        }
      }
      return false;
    }
    bool number() {
      const auto start = pos;
      if (pos < value.size() && value[pos] == '-') ++pos;
      if (pos >= value.size()) return false;
      if (value[pos] == '0') { ++pos; if (pos < value.size() && std::isdigit(static_cast<unsigned char>(value[pos]))) return false; }
      else if (value[pos] >= '1' && value[pos] <= '9') while (pos < value.size() && std::isdigit(static_cast<unsigned char>(value[pos]))) ++pos;
      else return false;
      if (pos < value.size() && value[pos] == '.') { ++pos; const auto digits = pos; while (pos < value.size() && std::isdigit(static_cast<unsigned char>(value[pos]))) ++pos; if (digits == pos) return false; }
      if (pos < value.size() && (value[pos] == 'e' || value[pos] == 'E')) { ++pos; if (pos < value.size() && (value[pos] == '+' || value[pos] == '-')) ++pos; const auto digits = pos; while (pos < value.size() && std::isdigit(static_cast<unsigned char>(value[pos]))) ++pos; if (digits == pos) return false; }
      return pos > start;
    }
    bool item() {
      whitespace();
      if (pos >= value.size()) return false;
      if (value[pos] == '"') return string();
      if (value[pos] == '{') return object();
      if (value.compare(pos, 4, "true") == 0) { pos += 4; return true; }
      if (value.compare(pos, 5, "false") == 0) { pos += 5; return true; }
      if (value.compare(pos, 4, "null") == 0) { pos += 4; return true; }
      if (value[pos] == '[') {
        ++pos; whitespace(); if (pos < value.size() && value[pos] == ']') { ++pos; return true; }
        while (true) { if (!item()) return false; whitespace(); if (pos >= value.size()) return false; if (value[pos++] == ']') return true; if (value[pos - 1] != ',') return false; }
      }
      return number();
    }
    bool object() {
      if (pos >= value.size() || value[pos++] != '{') return false;
      whitespace(); if (pos < value.size() && value[pos] == '}') { ++pos; return true; }
      while (true) {
        whitespace(); if (!string()) return false; whitespace();
        if (pos >= value.size() || value[pos++] != ':') return false;
        if (!item()) return false;
        whitespace();
        if (pos >= value.size()) return false;
        const char separator = value[pos++]; if (separator == '}') return true; if (separator != ',') return false;
      }
    }
  } parser{raw};
  parser.whitespace();
  if (parser.pos >= raw.size() || raw[parser.pos] != '{' || !parser.object()) return false;
  parser.whitespace();
  return parser.pos == raw.size();
}
std::vector<std::string> sequence_parts(const std::string& raw, std::size_t line) {
  std::vector<std::string> result;
  std::vector<char> stack;
  bool quoted = false, escaped = false;
  std::size_t start = 0;
  for (std::size_t i = 0; i < raw.size(); ++i) {
    const char c = raw[i];
    if (quoted) {
      if (escaped) escaped = false;
      else if (c == '\\') escaped = true;
      else if (c == '"') quoted = false;
      continue;
    }
    if (c == '"') { quoted = true; continue; }
    if (c == '(' || c == '[' || c == '{') { stack.push_back(c); continue; }
    if (c == ')' || c == ']' || c == '}') {
      if (stack.empty() || (c == ')' && stack.back() != '(') ||
          (c == ']' && stack.back() != '[') || (c == '}' && stack.back() != '{'))
        fail(line, "unbalanced delimiter in action sequence");
      stack.pop_back();
      continue;
    }
    if (c == '|' && stack.empty()) {
      auto part = trim(raw.substr(start, i - start));
      if (part.empty()) fail(line, "empty action in typed sequence");
      result.push_back(std::move(part));
      start = i + 1;
    }
  }
  if (quoted) fail(line, "unterminated quoted string in action sequence");
  if (!stack.empty()) fail(line, "unbalanced delimiter in action sequence");
  auto tail = trim(raw.substr(start));
  if (tail.empty()) {
    if (!result.empty()) fail(line, "empty action in typed sequence");
    return {trim(raw)};
  }
  result.push_back(std::move(tail));
  return result;
}
std::vector<std::string> keyboard_items(const std::string& raw, std::size_t line) {
  std::vector<std::string> result;
  std::size_t start = 0;
  bool quoted = false, escaped = false;
  for (std::size_t i = 0; i < raw.size(); ++i) {
    const char c = raw[i];
    if (quoted) {
      if (escaped) escaped = false;
      else if (c == '\\') escaped = true;
      else if (c == '"') quoted = false;
    } else if (c == '"') quoted = true;
    else if (c == ',') {
      const auto item = trim(raw.substr(start, i - start));
      if (item.empty()) fail(line, "keyboard shorthand contains an empty button");
      result.push_back(item);
      start = i + 1;
    }
  }
  if (quoted) fail(line, "unterminated quoted keyboard value");
  const auto item = trim(raw.substr(start));
  if (item.empty()) fail(line, "keyboard shorthand contains an empty button");
  result.push_back(item);
  return result;
}
std::string keyboard_atom(const std::string& raw, std::size_t line) {
  const auto value = trim(raw);
  if (value.empty()) return {};
  if (value.front() != '"') return value;
  std::size_t end = 0;
  const auto decoded = decode_quoted(value, line, &end);
  if (!trim(value.substr(end)).empty()) fail(line, "unexpected text after quoted keyboard value");
  return decoded;
}
void validate_keyboard(const std::string& raw, std::size_t line) {
  const auto value = trim(raw);
  if (value.size() < 2 || value.front() != '[' || value.back() != ']')
    fail(line, "keyboard shorthand must be a bracketed list of Label:callback pairs");
  const auto inner = trim(value.substr(1, value.size() - 2));
  if (inner.empty()) fail(line, "keyboard shorthand must contain at least one button");
  for (const auto& item : keyboard_items(inner, line)) {
    bool quoted = false, escaped = false;
    std::size_t colon = std::string::npos;
    for (std::size_t i = 0; i < item.size(); ++i) {
      const char c = item[i];
      if (quoted) {
        if (escaped) escaped = false;
        else if (c == '\\') escaped = true;
        else if (c == '"') quoted = false;
      } else if (c == '"') quoted = true;
      else if (c == ':') { colon = i; break; }
    }
    if (colon == std::string::npos || keyboard_atom(item.substr(0, colon), line).empty() ||
        keyboard_atom(item.substr(colon + 1), line).empty())
      fail(line, "keyboard shorthand must contain Label:callback pairs");
  }
}
std::string action_call(const std::string& matcher, const std::string& action,
                        const std::vector<std::string>& args) {
  std::string code = "bot.route(" + cpp_string(matcher) + ", [](llcpp::Context& context) { context.action(" + cpp_string(action) + ", {";
  for (std::size_t i = 0; i < args.size(); ++i) { if (i) code += ", "; code += cpp_string(args[i]); }
  return code + "}); return true; });\n";
}
}  // namespace

bool looks_like_dsl(const std::string& source) {
  std::istringstream input(source);
  std::string line;
  while (std::getline(input, line)) {
    const auto value = trim(line);
    if (value.empty() || starts_with(value, "//")) continue;
    if (has_foreign_language_reference(value)) return true;
    if (value[0] == '/' || value[0] == '@' || value == "text" || starts_with(value, "text ")) return true;
    const auto blank = value.find_first_of(" \t");
    const auto head = value.substr(0, blank);
    return events().count(head) != 0 || (head.find(':') != std::string::npos && events().count(head.substr(0, head.find(':'))) != 0);
  }
  return false;
}

namespace {
std::string method_slug(const std::string& name) {
  std::string slug;
  bool previous_lower_or_digit = false;
  for (char c : name) {
    if (std::isupper(static_cast<unsigned char>(c))) {
      if (previous_lower_or_digit) slug += '-';
      slug += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
      previous_lower_or_digit = false;
    } else {
      slug += c;
      previous_lower_or_digit = std::islower(static_cast<unsigned char>(c)) || std::isdigit(static_cast<unsigned char>(c));
    }
  }
  return slug;
}
std::string shortest_method_route(const std::string& method, const std::string& full) {
  static const std::set<std::string> prefixes = {
    "add","answer","approve","ban","close","convert","copy","create","decline",
    "delete","edit","export","forward","get","gift","hide","leave","log","open",
    "pin","post","promote","read","refund","remove","reopen","replace","repost",
    "restrict","revoke","save","send","set","stop","transfer","unban","unhide",
    "unpin","upgrade","upload","verify"
  };
  const auto separator = full.find('-');
  if (separator == std::string::npos || separator + 1 == full.size() ||
      prefixes.count(full.substr(0, separator)) == 0) return full;
  std::size_t prefix_length = 0;
  while (prefix_length < method.size() && method[prefix_length] >= 'a' && method[prefix_length] <= 'z') ++prefix_length;
  return prefix_length == 0 ? full : full.substr(separator + 1);
}
const Schema::Method* canonical_schema_method(const Schema& schema, const std::string& route) {
  static const std::map<std::string, std::string> preferred = {
    {"sendMessage","send"},{"sendPhoto","photo"},{"sendDocument","document"},
    {"sendLocation","location"},{"sendPoll","poll"},{"editMessageText","edit"},
    {"sendMediaGroup","album"},{"forwardMessage","forward"},{"copyMessage","copy"},
    {"getUpdates","updates"},{"setWebhook","webhook"},{"deleteWebhook","off"},
    {"banChatMember","ban"},{"getChatMemberCount","count"}
  };
  std::map<std::string, std::size_t> candidate_counts;
  std::map<std::string, std::string> candidates;
  for (const auto& item : schema.methods()) {
    if (item.first == "answerCallbackQuery" || item.first == "answerInlineQuery") continue;
    const auto alias = preferred.find(item.first);
    const std::string candidate = alias == preferred.end()
      ? shortest_method_route(item.first, method_slug(item.first)) : alias->second;
    candidates[item.first] = candidate;
    ++candidate_counts[candidate];
  }
  for (const auto& item : candidates) {
    const auto preferred_alias = preferred.find(item.first);
    const std::string canonical = preferred_alias != preferred.end() || candidate_counts[item.second] == 1
      ? item.second : method_slug(item.first);
    if (canonical == route) return schema.method(item.first);
  }
  return nullptr;
}
std::string compile_dsl_impl(const std::string& source, const Schema* schema) {
  std::string output;
  std::set<std::string> seen;
  for (const auto& statement : statements(source)) {
    const auto& raw = statement.text;
    if (raw[0] == '@') fail(statement.line, "native @language blocks are not supported by the C++ runner");
    if (has_foreign_language_reference(raw))
      fail(statement.line, "foreign-language references are not supported by the C++ runner");
    if (has_unquoted(raw, '>')) fail(statement.line, "legacy > and => route separators are not canonical; use a shortest route form");
    const auto split = raw.find_first_of(" \t\r\n");
    const std::string pattern = split == std::string::npos ? raw : raw.substr(0, split);
    const std::string suffix = split == std::string::npos ? std::string{} : trim(raw.substr(split));
    if (pattern.empty() || pattern == "event" || starts_with(pattern, "event:")) fail(statement.line, "event: prefixes are not source syntax; write the direct event name");
    const bool text_route = pattern == "text";
    const std::string route_name = !pattern.empty() && pattern[0] == '/' ? pattern.substr(1) : std::string{};
    const Schema::Method* schema_method = nullptr;
    if (schema && !route_name.empty()) schema_method = canonical_schema_method(*schema, route_name);
    bool valid = text_route || (!pattern.empty() && pattern[0] == '/' &&
                                (routes().count(route_name) != 0 || schema_method || pattern == "/pin" || pattern == "/help" || (!suffix.empty() && suffix[0] == '"')));
    if (!valid) {
      const auto colon = pattern.find(':');
      const auto event = pattern.substr(0, colon);
      const auto filter = colon == std::string::npos ? std::string{} : pattern.substr(colon + 1);
      const bool regex_filter = filter.size() >= 2 && filter.front() == '/' && filter.back() == '/';
      valid = events().count(event) != 0 && (colon == std::string::npos || (colon + 1 < pattern.size() && pattern.find(':', colon + 1) == std::string::npos && !regex_filter));
    }
    if (!valid) fail(statement.line, "unknown or malformed canonical route: " + pattern);
    if (!seen.insert(pattern).second) fail(statement.line, "duplicate route: " + pattern);
    const bool no_argument_action = pattern == "/forward" || pattern == "/copy" || pattern == "/updates" || pattern == "/off";
    if (suffix.empty()) {
      const bool schema_args_optional = schema_method && std::none_of(schema_method->fields.begin(), schema_method->fields.end(), [](const Schema::Field& field) { return field.required && field.name != "chat_id"; });
      if (!no_argument_action && !schema_args_optional) fail(statement.line, "route requires a quoted reply, API values, or a language target");
      output += action_call(pattern, pattern, {});
      continue;
    }
    const auto sequence = sequence_parts(suffix, statement.line);
    if (sequence.size() > 1) {
      if (sequence.front().empty() || sequence.front().front() != '"')
        fail(statement.line, "typed sequence must begin with a quoted reply");
      const bool action_route = pattern == "/send" || pattern == "/pin" || pattern == "/help" || pattern == "/photo" || pattern == "/document" || pattern == "/video" || pattern == "/audio" || pattern == "/voice" || pattern == "/location" || pattern == "/edit" || pattern == "/poll" || pattern == "/reply" || pattern == "/forward" || pattern == "/copy" || pattern == "/album" || pattern == "callback_query" || pattern == "inline_query";
      const bool generic_event_reply = pattern[0] != '/' && pattern != "callback_query" && pattern != "inline_query";
      const bool slash_text_reply = !pattern.empty() && pattern[0] == '/' && !action_route;
      const bool send_shortcut = pattern == "/send" || pattern == "/pin" || pattern == "/help" || pattern == "/reply";
      if (!(text_route || generic_event_reply || slash_text_reply || send_shortcut || pattern == "callback_query" || pattern == "inline_query"))
        fail(statement.line, "typed sequence must start with a quoted text-reply route");

      std::size_t first_end = 0;
      const auto first_reply = decode_quoted(sequence.front(), statement.line, &first_end);
      auto extra = trim(sequence.front().substr(first_end));
      if (!extra.empty() && extra.front() == ',') extra = trim(extra.substr(1));
      std::vector<std::string> first_args{first_reply};
      auto tail = extra.empty() ? std::vector<std::string>{} : values(extra, statement.line);
      if (pattern == "/send" && !tail.empty() && !tail.front().empty() && tail.front().front() == '[') {
        first_args.push_back(tail.front());
        tail.erase(tail.begin());
      }
      std::set<std::string> modifier_seen;
      for (const auto& modifier : tail) {
        std::string key = modifier;
        std::transform(key.begin(), key.end(), key.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (!std::set<std::string>{"html","markdown","markdownv2","mute","silent","quiet","unmute","notify","pin","alert"}.count(key))
          fail(statement.line, "unknown shorthand modifier: " + modifier);
        if (!modifier_seen.insert(key == "silent" || key == "quiet" ? "mute" : key == "unmute" ? "notify" : key).second)
          fail(statement.line, "duplicate shorthand modifier: " + modifier);
        first_args.push_back(modifier);
      }

      const std::string first_action = (text_route || generic_event_reply || slash_text_reply) ? "text" : pattern;
      std::string code = "bot.route(" + cpp_string(pattern) + ", [](llcpp::Context& context) {\n";
      auto emit = [&code](const std::string& action, const std::vector<std::string>& args) {
        code += "  context.action(" + cpp_string(action) + ", {";
        for (std::size_t i = 0; i < args.size(); ++i) { if (i) code += ", "; code += cpp_string(args[i]); }
        code += "});\n";
      };
      emit(first_action, first_args);
      for (std::size_t i = 1; i < sequence.size(); ++i) {
        const auto& part = sequence[i];
        const auto colon = part.find(':');
        if (colon == std::string::npos) fail(statement.line, "typed media action requires type:media");
        const auto media_type = trim(part.substr(0, colon));
        if (media_type != "photo" && media_type != "video" && media_type != "audio" && media_type != "document")
          fail(statement.line, "typed media action must be photo, video, audio, or document");
        const auto media_source = trim(part.substr(colon + 1));
        if (media_source.empty()) fail(statement.line, "typed media action requires a media value");
        std::string media, caption, caption_source;
        if (media_source.front() == '"') {
          std::size_t media_end = 0;
          media = decode_quoted(media_source, statement.line, &media_end);
          caption_source = trim(media_source.substr(media_end));
        } else {
          const auto value_end = media_source.find_first_of(" \t\r\n");
          media = media_source.substr(0, value_end);
          caption_source = value_end == std::string::npos ? std::string{} : trim(media_source.substr(value_end));
        }
        if (media.empty()) fail(statement.line, "typed media action requires a media value");
        if (!caption_source.empty()) caption = decode_quoted(caption_source, statement.line);
        std::vector<std::string> media_args;
        if (!caption.empty()) media_args.push_back(caption);
        media_args.push_back(media);
        emit(media_type, media_args);
      }
      code += "  return true; });\n";
      output += code;
      continue;
    }
    if (suffix[0] == '"') {
      std::size_t end = 0;
      auto reply = decode_quoted(suffix, statement.line, &end);
      auto extra = trim(suffix.substr(end));
      std::vector<std::string> args{reply};
      if (!extra.empty()) {
        if (extra[0] == ',') extra = trim(extra.substr(1));
        auto tail = values(extra, statement.line);
        const bool has_positional_tail = (pattern == "/photo" || pattern == "/document" || pattern == "/video" || pattern == "/audio" || pattern == "/voice" || pattern == "/location" || pattern == "/edit" || pattern == "/poll" || pattern == "/album") ||
                                         (pattern == "/send" && !tail.empty() && !tail.front().empty() && tail.front().front() == '[');
        if (has_positional_tail) {
          if (pattern == "/send" && !tail.empty() && !tail.front().empty() && tail.front().front() == '[')
            validate_keyboard(tail.front(), statement.line);
          args.insert(args.end(), tail.begin(), tail.end());
        } else {
          std::set<std::string> modifier_seen;
          for (const auto& modifier : tail) {
            std::string key = modifier;
            std::transform(key.begin(), key.end(), key.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            if (!std::set<std::string>{"html","markdown","markdownv2","mute","silent","quiet","unmute","notify","pin","alert"}.count(key))
              fail(statement.line, "unknown shorthand modifier: " + modifier);
            if (!modifier_seen.insert(key == "silent" || key == "quiet" ? "mute" : key == "unmute" ? "notify" : key).second)
              fail(statement.line, "duplicate shorthand modifier: " + modifier);
            args.push_back(modifier);
          }
        }
      }
      const bool action_route = pattern == "/send" || pattern == "/pin" || pattern == "/help" || pattern == "/photo" || pattern == "/document" || pattern == "/video" || pattern == "/audio" || pattern == "/voice" || pattern == "/location" || pattern == "/edit" || pattern == "/poll" || pattern == "/reply" || pattern == "/forward" || pattern == "/copy" || pattern == "/album" || pattern == "callback_query" || pattern == "inline_query";
      const bool generic_event_reply = pattern[0] != '/' && pattern != "callback_query" && pattern != "inline_query";
      if (text_route || generic_event_reply || (!pattern.empty() && pattern[0] == '/' && !action_route)) output += action_call(pattern, "text", args);
      else output += action_call(pattern, pattern, args);
      continue;
    }
    auto args = values(suffix, statement.line);
    if (args.empty()) fail(statement.line, "API route requires positional values");
    if (schema_method) {
      std::size_t supplied = 0;
      auto matches_type = [](const std::string& value, const std::string& type) {
        if (type == "String") return !(value == "true" || value == "false" || value == "null" || (!value.empty() && (value.front() == '[' || value.front() == '{')));
        if (type == "Boolean") return value == "true" || value == "false";
        if (type == "Integer") {
          if (value.empty()) return false;
          std::size_t begin = value.front() == '-' ? 1 : 0;
          return begin < value.size() && std::all_of(value.begin() + static_cast<std::ptrdiff_t>(begin), value.end(), [](unsigned char c) { return std::isdigit(c); });
        }
        if (type == "Float" || type == "Number") {
          try { std::size_t used = 0; (void)std::stod(value, &used); return used == value.size(); } catch (...) { return false; }
        }
        if (type.find("Array") != std::string::npos) return !value.empty() && value.front() == '[';
        if (type.find("Object") != std::string::npos) return !value.empty() && value.front() == '{';
        return true; // Composite named schema types are checked by the API validator.
      };
      for (std::size_t field_index = 0; field_index < schema_method->fields.size(); ++field_index) {
        const auto& field = schema_method->fields[field_index];
        if (field.name == "chat_id" && supplied == 0) continue; // runtime context supplies chat_id
        std::size_t required_after = 0;
        for (std::size_t next = field_index + 1; next < schema_method->fields.size(); ++next)
          if (schema_method->fields[next].required && schema_method->fields[next].name != "chat_id") ++required_after;
        if (supplied < args.size() && (field.required || args.size() - supplied > required_after)) {
          const auto& value = args[supplied++];
          if (!field.types.empty() && std::none_of(field.types.begin(), field.types.end(), [&](const std::string& type) { return matches_type(value, type); }))
            fail(statement.line, "parameter " + field.name + " has a value incompatible with schema types");
        } else if (field.required && field.name != "chat_id") fail(statement.line, "missing required parameter: " + field.name);
      }
      if (supplied < args.size()) fail(statement.line, "unknown or excess positional parameter for " + schema_method->name);
    }
    for (const auto& argument : args) {
      if (!argument.empty() && argument.front() == '{' && !valid_json_object(argument))
        fail(statement.line, "invalid JSON object value");
      if (argument.find('(') != std::string::npos && !starts_with(argument, "file("))
        fail(statement.line, "API method-call wrappers are not canonical; use a method-free route");
      const auto equal = argument.find('=');
      if (equal != std::string::npos && equal > 0 && argument.front() != '[' && argument.front() != '{' &&
          !starts_with(argument, "http://") && !starts_with(argument, "https://") &&
          std::all_of(argument.begin(), argument.begin() + static_cast<std::ptrdiff_t>(equal), [](unsigned char c) { return std::isalnum(c) || c == '_'; }))
        fail(statement.line, "named API parameters are not canonical; supply positional values");
    }
    // Placeholders are expanded by the runtime just before the API action.
    output += action_call(pattern, pattern, args);
  }
  if (output.empty()) fail(1, "source contains no routes");
  return output;
}
}  // namespace

std::string compile_dsl(const std::string& source) { return compile_dsl_impl(source, nullptr); }
std::string compile_dsl(const std::string& source, const Schema& schema) {
  if (!schema.loaded()) throw std::invalid_argument("schema-aware DSL compilation requires a loaded schema");
  return compile_dsl_impl(source, &schema);
}
}  // namespace llcpp
