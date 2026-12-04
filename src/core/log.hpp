#pragma once
#include <functional>
#include <string>
#include <string_view>
namespace fpga {
using Log = std::function<void(const std::string&)>;
inline constexpr std::string_view flashStagePrefix = "\x1e" "FlashStage:";
}
