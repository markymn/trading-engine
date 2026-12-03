#pragma once

#include "engine/matching_engine.hpp"
#include "workload.hpp"

#include <cstdint>
#include <vector>

namespace bench {

// Turns workload operations into engine commands. `next_client_id` continues across
// calls, because submits are numbered in order through setup and ops.
inline std::vector<engine::Command> to_commands(const std::vector<Op>& ops,
                                                std::uint32_t& next_client_id) {
  std::vector<engine::Command> commands;
  commands.reserve(ops.size());
  for (const Op& op : ops) {
    engine::Command command{.order = op.order, .client_id = op.target};
    switch (op.kind) {
      case OpKind::Submit:
        command.kind = engine::CommandKind::Submit;
        command.client_id = next_client_id++;
        break;
      case OpKind::Cancel:
        command.kind = engine::CommandKind::Cancel;
        break;
      case OpKind::Modify:
        command.kind = engine::CommandKind::Modify;
        break;
    }
    commands.push_back(command);
  }
  return commands;
}

}  // namespace bench
