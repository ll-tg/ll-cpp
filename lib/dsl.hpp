#pragma once

#include <string>
#include <llcpp.hpp>

namespace llcpp {

// True when a source file begins with a canonical lazygram DSL statement rather
// than a native C++ fragment. The filename extension is deliberately ignored.
bool looks_like_dsl(const std::string& source);

// Offline/static compatibility overload. It only recognizes the bundled route
// vocabulary and must not be used by the live CLI; syntax errors throw
// std::invalid_argument with a line.
std::string compile_dsl(const std::string& source);

// Compile against the live API catalog. This overload accepts canonical
// aliases derived from schema method names and validates positional fields.
std::string compile_dsl(const std::string& source, const Schema& schema);

}  // namespace llcpp
