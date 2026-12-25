#include "RaceStrategyFactory.h"

#include "ProtossStrategy.h"
#include "TerranStrategy.h"
#include "ZergStrategy.h"

namespace murphy
{
namespace
{
std::string toLower(const std::string& s)
{
  std::string out = s;
  for (size_t i = 0; i < out.size(); ++i)
  {
    if (out[i] >= 'A' && out[i] <= 'Z') out[i] = static_cast<char>(out[i] - 'A' + 'a');
  }
  return out;
}
}  // namespace

std::unique_ptr<IRaceStrategy> RaceStrategyFactory::createStrategyFromRace(const std::string& raceName)
{
  const std::string key = toLower(raceName);
  if (key == "zerg" || key == "z")
    return std::unique_ptr<IRaceStrategy>(new ZergStrategy());
  if (key == "protoss" || key == "p")
    return std::unique_ptr<IRaceStrategy>(new ProtossStrategy());
  return std::unique_ptr<IRaceStrategy>(new TerranStrategy());
}

std::unique_ptr<IRaceStrategy> RaceStrategyFactory::createStrategyFromRace(BWAPI::Race race)
{
  if (race == BWAPI::Races::Zerg)
    return createStrategyFromRace("zerg");
  if (race == BWAPI::Races::Protoss)
    return createStrategyFromRace("protoss");
  return createStrategyFromRace("terran");
}
}  // namespace murphy
