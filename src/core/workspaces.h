#pragma once

#include <string>
#include <string_view>
#include <vector>

namespace workspaces {

  struct Workspace {
    std::string id;
    std::string name;
    std::string output;
    int index = 0;
    bool active = false;
    bool focused = false;
    bool occupied = false;
    bool named = false;
    bool layoutOverride = false;
    std::string layout;
    int windowCount = 0;
  };

  struct State {
    std::vector<Workspace> workspaces;
    std::string error;

    [[nodiscard]] bool ok() const noexcept { return error.empty(); }
  };

  [[nodiscard]] State parse(std::string_view json);
  [[nodiscard]] State query();

} // namespace workspaces
