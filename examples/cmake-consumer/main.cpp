#include <llcpp.hpp>
#include <openssl/crypto.h>

#include <iostream>

int main() {
  llcpp::Config config;
  llcpp::Bot bot(config);
  (void)bot;

  // Demonstrate direct use of a native C++ ecosystem dependency alongside llcpp.
  std::cout << "OpenSSL " << OpenSSL_version(OPENSSL_VERSION) << '\n';
  return 0;
}
