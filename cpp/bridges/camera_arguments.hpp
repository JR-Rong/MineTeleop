#pragma once

#include <cstdlib>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>

namespace mine_teleop::camera_bridge {

struct Arguments {
  bool list{false};
  bool json{false};
  int device_index{0};
  std::string serial;
  std::string model;
  int width{1280};
  int height{720};
  int fps{30};
  int frames{0};
  int timeout_ms{2000};
  int jpeg_quality{80};
};

inline Arguments parse_arguments(
    int argc, char** argv, std::string_view camera, std::string_view usage) {
  Arguments arguments;
  for (int index = 1; index < argc; ++index) {
    const std::string option(argv[index]);
    const auto value = [&]() -> std::string {
      if (index + 1 >= argc) throw std::invalid_argument(option + " requires a value");
      return argv[++index];
    };
    const auto number = [&] {
      const auto text = value();
      std::size_t consumed = 0;
      int result = 0;
      try {
        result = std::stoi(text, &consumed);
      } catch (const std::exception&) {
        throw std::invalid_argument(option + " must be an integer");
      }
      if (consumed != text.size()) throw std::invalid_argument(option + " must be an integer");
      return result;
    };
    if (option == "--list") arguments.list = true;
    else if (option == "--json") arguments.json = true;
    else if (option == "--device-index") arguments.device_index = number();
    else if (option == "--serial") arguments.serial = value();
    else if (option == "--model") arguments.model = value();
    else if (option == "--width") arguments.width = number();
    else if (option == "--height") arguments.height = number();
    else if (option == "--fps") arguments.fps = number();
    else if (option == "--frames") arguments.frames = number();
    else if (option == "--timeout-ms") arguments.timeout_ms = number();
    else if (option == "--jpeg-quality") arguments.jpeg_quality = number();
    else if (option == "--help" || option == "-h") {
      std::cout << usage;
      std::exit(0);
    } else {
      throw std::invalid_argument("unknown option: " + option);
    }
  }
  if (arguments.device_index < 0 || arguments.width <= 0 || arguments.height <= 0 || arguments.fps <= 0 ||
      arguments.frames < 0 || arguments.timeout_ms <= 0 || arguments.jpeg_quality < 1 || arguments.jpeg_quality > 99) {
    throw std::invalid_argument(std::string(camera) + " camera numeric option is out of range");
  }
  return arguments;
}

}  // namespace mine_teleop::camera_bridge
