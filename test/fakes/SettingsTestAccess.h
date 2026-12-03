#pragma once

#include "core/Settings.h"

#include <string>
#include <utility>
#include <vector>

namespace espmgr
{

// Lets the tests reach the Settings members the web pages use, which sketches can't.
struct SettingsTestAccess
{
    using Fields = std::vector<std::pair<std::string, std::string>>;

    static std::vector<Settings::FieldProblem> apply(Settings& settings, const Fields& fields)
    {
        return settings.apply(fields);
    }

    static std::vector<Settings::FieldProblem> check(Settings& settings, const Fields& fields)
    {
        return settings.check(fields);
    }
};

}  // namespace espmgr
