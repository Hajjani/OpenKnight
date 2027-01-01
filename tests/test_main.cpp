#include <string>

#include "test_util.hpp"

int main(int argc, char** argv) {
  std::string filter;
  for (int i = 1; i < argc; ++i) {
    if (std::string(argv[i]) == "--filter" && i + 1 < argc) filter = argv[++i];
    else filter = argv[i];
  }
  return testutil::runAll(filter);
}
