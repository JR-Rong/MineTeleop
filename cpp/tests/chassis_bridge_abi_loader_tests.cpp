#include "mine_teleop/core.hpp"
#include "mine_teleop_chassis_bridge.h"

#include <cstdint>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>

namespace {
void expect(bool condition, std::string_view message) {
  if (!condition) throw std::runtime_error(std::string(message));
}
void expect_rejected_contains(const std::filesystem::path& path, std::string_view needle) {
  expect(std::filesystem::is_regular_file(path), "ABI fixture shared library is missing");
  try {
    mine_teleop::validate_chassis_bridge_abi(path);
  } catch (const std::runtime_error& error) {
    expect(std::string_view(error.what()).find(needle) != std::string_view::npos,
        "ABI fixture rejected with unexpected message: " + std::string(error.what()));
    return;
  }
  throw std::runtime_error("incompatible chassis bridge ABI was accepted");
}
} // namespace

int main(int argc, char** argv) {
  try {
    expect(argc == 6, "expected 5 single-ABI fixture paths");
    expect_rejected_contains(argv[1], "got version 5");
    mine_teleop::validate_chassis_bridge_abi(argv[2]);
    expect_rejected_contains(argv[3], "open_v4 size");
    expect_rejected_contains(argv[4], "runtime_v3 size");
    expect_rejected_contains(argv[5], "dynamic library is missing required symbol mine_teleop_chassis_apply_state_v3");
    std::cout << "[PASS] chassis bridge single-ABI loader validation\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << error.what() << "\n";
    return 1;
  }
}
