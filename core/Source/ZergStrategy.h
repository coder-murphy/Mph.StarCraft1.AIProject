#pragma once

#include <map>

#include "IRaceStrategy.h"

namespace scai
{
// Zerg race-specialized strategy:
//   - Creep-aware compact placement around all own Hatcheries/Lairs/Hives.
//   - Larva-sharing anti-starvation gate so Drones do not block army morphs.
//   - Concurrent Overlord scaling (up to 2 in progress at 36+ supply).
//   - Zerg building morphs (Lair/Hive/Sunken/Spore/Greater Spire) and unit morphs
//     (Larva morphs + Lurker/Guardian/Devourer).
//   - Unit micro: Lurker auto burrow/unburrow, Overlord mobile detection & retreat,
//     Defiler Dark Swarm / Plague / Consume, Mutalisk stacking + hit-and-run kiting.
class ZergStrategy : public IRaceStrategy
{
public:
  ZergStrategy();

  const char* raceName() const override { return "zerg"; }
  const char* aiName() const override { return "Claude Antares v1.0"; }
  void reset() override;

  int countEquivalentUnits(const PlayerState& st, BWAPI::UnitType type, bool includePending) const override;
  int maxConcurrentSupplyProviders(const Runtime& rt) const override;
  bool allowWorkerTrain(const Runtime& rt) const override;

  bool isSpecialBuildType(BWAPI::UnitType type) const override;
  bool canBuildSpecial(const Runtime& rt, BWAPI::UnitType type) const override;
  bool tryBuildSpecial(Runtime& rt, const Demand& d) override;

  bool isSpecialTrainType(BWAPI::UnitType type) const override;
  bool hasIdleSpecialProducer(const Runtime& rt, BWAPI::UnitType type) const override;
  bool tryTrainSpecial(Runtime& rt, const Demand& d, int reserveM, int reserveG) override;

  BWAPI::TilePosition findBuildTile(const Runtime& rt, const BWAPI::TilePosition& base, BWAPI::UnitType type) override;
  void maintainBase(Runtime& rt) override { (void)rt; }
  void microSpecialUnits(Runtime& rt) override;

private:
  void microDefilers(Runtime& rt);
  void microMutalisks(Runtime& rt);

  int lastOverlordOrderFrame_;
  int lastMutaStackFrame_;
  std::map<int, int> lastDefilerCastFrame_;  // unit id -> last cast frame
};
}  // namespace scai
