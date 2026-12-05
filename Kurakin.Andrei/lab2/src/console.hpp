#pragma once

#include "chat.hpp"

#include <functional>
#include <string>

namespace chat {

void PrintEvent(const Event& event, pid_t own_pid);
void RunConsoleLoop(const std::function<void(const std::string&)>& action,
                    const std::function<bool()>& finished);

}
