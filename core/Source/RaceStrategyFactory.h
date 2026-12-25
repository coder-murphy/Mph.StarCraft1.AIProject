#pragma once

#include <BWAPI.h>

#include <memory>
#include <string>

#include "IRaceStrategy.h"

namespace murphy
{
// Factory creating the concrete race-specialized runtime strategy.
class RaceStrategyFactory
{
public:
  static std::unique_ptr<IRaceStrategy> createStrategyFromRace(const std::string& raceName);
  static std::unique_ptr<IRaceStrategy> createStrategyFromRace(BWAPI::Race race);
};
}  // namespace murphy
