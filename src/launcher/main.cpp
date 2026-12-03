#include <cerrno>
#include <cstring>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>
#include <dsl.hpp>

#ifndef LLCPP_INCLUDE_DIR
#define LLCPP_INCLUDE_DIR "."
#endif
#ifndef LLCPP_LIBRARY_DIR
#define LLCPP_LIBRARY_DIR "."
#endif

namespace {

std::string quote_shell(const std::string& value) {
  std::string quoted = "'";
  for (const char character : value) {
    if (character == '\'') {
      quoted += "'\\''";
    } else {
      quoted += character;
    }
  }
  return quoted + "'";
}

std::string quote_cpp(const std::string& value) {
  std::string quoted = "\"";
  for (const char character : value) {
    if (character == '\\') quoted += "\\\\";
    else if (character == '"') quoted += "\\\"";
    else if (character == '\n') quoted += "\\n";
    else quoted += character;
  }
  return quoted + "\"";
}

void print_help() {
  std::cout << "ll-cpp <main.cpp|bot.cpp> [--config path] [--mode webhook|polling] "
               "[--token token] [--validate]\n"
               "\n"
               "Complete native entrypoints compile directly; route fragments are wrapped automatically.\n"
               "--validate compiles and reaches runtime startup, then exits without serving.\n";
}

bool write_wrapper(const std::filesystem::path& wrapper,
                   const std::filesystem::path& user_source) {
  std::ofstream output(wrapper);
  if (!output) return false;
  output << "#include <llcpp.hpp>\n"
            "#include <chrono>\n"
            "#include <csignal>\n"
            "#include <iostream>\n"
            "#include <string>\n"
            "#include <thread>\n"
            "using namespace llcpp;\n\n"
            "namespace { Runtime* active_runtime = nullptr;\n"
            "void stop_runtime(int) { if (active_runtime) active_runtime->stop(); }\n"
            "void install_user_routes(Bot& bot) {\n"
         << "#include " << quote_cpp(user_source.string()) << "\n"
            "}\n}\n\n"
            "int main(int argc, char** argv) {\n"
            "  Config config; bool mode_set = false; bool token_set = false;\n"
            "  bool validate = false; std::string config_path, mode, token;\n"
            "  for (int i = 1; i < argc; ++i) {\n"
            "    const std::string argument = argv[i];\n"
            "    if (argument == \"--config\" && i + 1 < argc) config_path = argv[++i];\n"
            "    else if (argument == \"--mode\" && i + 1 < argc) { mode_set = true; mode = argv[++i]; }\n"
            "    else if (argument == \"--token\" && i + 1 < argc) { token_set = true; token = argv[++i]; }\n"
            "    else if (argument == \"--validate\") validate = true;\n"
            "    else if (argument == \"--help\") { std::cout << \"lazygram entrypoint options: --config path --mode webhook|polling --token token --validate\\n\"; return 0; }\n"
            "    else { std::cerr << \"unknown or incomplete argument: \" << argument << \"\\n\"; return 2; }\n"
            "  }\n"
            "  config = load_config(config_path);\n"
            "  if (mode_set) config.mode = mode;\n"
            "  if (token_set) config.token = token;\n"
            "  Bot bot(config); install_user_routes(bot);\n"
            "  active_runtime = &bot.runtime(); std::signal(SIGINT, stop_runtime); std::signal(SIGTERM, stop_runtime);\n"
            "  std::string error;\n"
            "  if (!bot.start(&error)) { std::cerr << \"startup failed: \" << error << \"\\n\"; return 1; }\n"
            "  std::cout << \"lazygram ready; health=\" << bot.runtime().health()\n"
            "            << \" schema_methods=\" << bot.runtime().schema().method_count() << \"\\n\";\n"
            "  if (validate) { bot.stop(); return 0; }\n"
            "  if (config.mode == \"webhook\") return run_http(bot.runtime(), config);\n"
            "  while (bot.runtime().readiness() == \"ready\") std::this_thread::sleep_for(std::chrono::seconds(1));\n"
            "  return 0;\n"
            "}\n";
  return output.good();
}

int run_command(const std::string& command) {
  const int status = std::system(command.c_str());
  if (status == -1) return 1;
  if (WIFEXITED(status)) return WEXITSTATUS(status);
  return 1;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 2 || std::string(argv[1]) == "--help") {
    print_help();
    return argc < 2 ? 2 : 0;
  }

  const std::filesystem::path user_source = std::filesystem::absolute(argv[1]);
  if (!std::filesystem::is_regular_file(user_source)) {
    std::cerr << "entrypoint not found: " << user_source << "\n";
    return 2;
  }

  std::filesystem::path registration_source = user_source;
  const auto temporary_root = std::filesystem::temp_directory_path();
  const std::string suffix = std::to_string(static_cast<long long>(getpid()));
  const auto generated = temporary_root / ("llcpp-dsl-" + suffix + ".inc");
  std::ifstream source_input(user_source);
  std::ostringstream source_buffer;
  source_buffer << source_input.rdbuf();
  if (!source_input.good() && !source_input.eof()) {
    std::cerr << "cannot read source: " << user_source << "\n";
    return 2;
  }
  const std::string source_text = source_buffer.str();
  const bool complete_native_entrypoint =
      source_text.find("main(") != std::string::npos ||
      source_text.find("main (") != std::string::npos;
  if (llcpp::looks_like_dsl(source_text)) {
    llcpp::Config runtime_config = llcpp::load_config("");
    for (int i = 2; i + 1 < argc; ++i) if (std::string(argv[i]) == "--config") runtime_config = llcpp::load_config(argv[i + 1]);
    for (int i = 2; i + 1 < argc; ++i) if (std::string(argv[i]) == "--token") runtime_config.token = argv[i + 1];
    llcpp::Schema dsl_schema; std::string schema_error;
    if (!dsl_schema.fetch(runtime_config.schema_url, &schema_error)) { std::cerr << "DSL schema fetch failed: " << schema_error << "\n"; return 2; }
    try {
      std::ofstream parsed(generated);
      parsed << llcpp::compile_dsl(source_text, dsl_schema);
      if (!parsed.good()) throw std::runtime_error("cannot write generated route fragment");
      registration_source = generated;
    } catch (const std::exception& error) {
      std::cerr << "lazygram DSL error: " << error.what() << "\n";
      return 2;
    }
  }

  const auto wrapper = temporary_root / ("llcpp-entrypoint-" + suffix + ".cpp");
  const auto executable = temporary_root / ("llcpp-entrypoint-" + suffix);
  if (!complete_native_entrypoint && !write_wrapper(wrapper, registration_source)) {
    std::cerr << "cannot create temporary build unit: " << std::strerror(errno) << "\n";
    return 1;
  }

  const char* compiler = std::getenv("CXX");
  const std::string cxx = compiler == nullptr ? "c++" : compiler;
  const auto compile_source = complete_native_entrypoint ? user_source : wrapper;
  const std::string compile = quote_shell(cxx) + " -std=c++17 -I" + quote_shell(LLCPP_INCLUDE_DIR) +
      " " + quote_shell(compile_source.string()) + " -L" + quote_shell(LLCPP_LIBRARY_DIR) +
      " -lllcpp -lssl -lcrypto -pthread -o " + quote_shell(executable.string());
  const int compile_status = run_command(compile);
  if (compile_status != 0) {
    std::cerr << "entrypoint compilation failed\n";
    if (!complete_native_entrypoint) std::filesystem::remove(wrapper);
    if (registration_source == generated) std::filesystem::remove(generated);
    return compile_status;
  }

  std::ostringstream invocation;
  invocation << quote_shell(executable.string());
  for (int i = 2; i < argc; ++i) invocation << " " << quote_shell(argv[i]);
  const int run_status = run_command(invocation.str());
  if (!complete_native_entrypoint) std::filesystem::remove(wrapper);
  std::filesystem::remove(executable);
  if (registration_source == generated) std::filesystem::remove(generated);
  return run_status;
}
