#include "Executor.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <vector>

#include "PlacementUtil.h"

namespace scai
{
using namespace placement;

// Demand handlers are free functions (see note in Executor.h).
bool tryExecute(Runtime& rt, const Demand& d, int reserveM, int reserveG);
bool tryBuildStructure(Runtime& rt, const Demand& d);
bool tryTrain(Runtime& rt, const Demand& d, int reserveM, int reserveG);
bool tryAssignGas(Runtime& rt, const Demand& d);
bool tryResearch(Runtime& rt, const Demand& d);
bool shouldIssueCombatMove(BWAPI::Player self, BWAPI::Unit u, const BWAPI::Position& target, bool forceMove);
void issueBatchedCombatMove(Runtime& rt, const std::vector<BWAPI::Unit>& units, const BWAPI::Position& target, bool forceMove);
void issueArmyOrder(Runtime& rt, const Order& o);
void manageWorkers(Runtime& rt);

namespace
{
const int kActionGap = 2;   // frames between two execution attempts of the same demand
const int kFailGap = 24;    // frames before retrying a demand whose execution failed (1 second)
const int kOrderGap = 12;   // frames between two army order re-issues

bool canAfford(BWAPI::Player self, BWAPI::UnitType t)
{
  return self->minerals() >= t.mineralPrice() && self->gas() >= t.gasPrice();
}

// Nearest free geyser near any completed resource depot (main base preferred).
BWAPI::TilePosition findGeyserTileForBuild(const Runtime& rt, const BWAPI::TilePosition& base, const BWAPI::UnitType& refType)
{
  BWAPI::Player self = BWAPI::Broodwar->self();
  if (!self) return BWAPI::TilePositions::None;
  std::vector<BWAPI::TilePosition> depots;
  for (auto& u : self->getUnits())
  {
    if (u && u->exists() && u->getType().isResourceDepot() && u->isCompleted())
      depots.push_back(u->getTilePosition());
  }
  if (depots.empty() && base.isValid()) depots.push_back(base);
  if (depots.empty()) return BWAPI::TilePositions::None;

  struct Cand { BWAPI::TilePosition tp; double d; };
  std::vector<Cand> cands;
  const BWAPI::Unitset& geysers = BWAPI::Broodwar->getStaticGeysers();
  for (auto& g : geysers)
  {
    if (!g || !g->exists()) continue;
    const BWAPI::TilePosition gt = g->getTilePosition();
    if (!gt.isValid()) continue;
    double nearDepot = 1e9;
    for (size_t i = 0; i < depots.size(); ++i)
    {
      const double dd = tileDist(gt, depots[i]);
      if (dd < nearDepot) nearDepot = dd;
    }
    if (nearDepot > 16.0) continue;
    const double dMain = base.isValid() ? tileDist(gt, base) : nearDepot;
    cands.push_back(Cand{ gt, dMain });
  }
  std::sort(cands.begin(), cands.end(), [](const Cand& a, const Cand& b) { return a.d < b.d; });
  for (size_t i = 0; i < cands.size(); ++i)
    if (placementReady(rt, cands[i].tp, refType, true)) return cands[i].tp;
  return BWAPI::TilePositions::None;
}

bool isVisitedPos(const Runtime& rt, const BWAPI::Position& p)
{
  for (size_t i = 0; i < rt.attackVisited_.size(); ++i)
  {
    if (p.getDistance(rt.attackVisited_[i]) <= 5.0 * 32.0) return true;
  }
  return false;
}

}  // namespace

Executor::Executor()
  : nextOrderFrame_(0), lastOrderKey_("")
{
  for (int i = 0; i < ChCount; ++i)
  {
    hasDemand_[i] = false;
    nextActionFrame_[i] = 0;
  }
}

void Executor::reset()
{
  for (int i = 0; i < ChCount; ++i)
  {
    hasDemand_[i] = false;
    demand_[i] = Demand();
    nextActionFrame_[i] = 0;
  }
  nextOrderFrame_ = 0;
  lastOrderKey_.clear();
}

void Executor::setDemands(const DemandSet& ds)
{
  for (int i = 0; i < ChCount; ++i)
  {
    if (!ds.filled[i])
    {
      hasDemand_[i] = false;
      demand_[i] = Demand();
      continue;
    }
    const Demand& d = ds.slots[i];
    // A different demand may be attempted immediately; the same demand keeps its backoff timer.
    if (!hasDemand_[i] || d.kind != demand_[i].kind || d.label != demand_[i].label)
      nextActionFrame_[i] = 0;
    demand_[i] = d;
    hasDemand_[i] = true;
  }
}

void Executor::tick(Runtime& rt)
{
  if (!BWAPI::Broodwar->self()) return;
  const int frame = BWAPI::Broodwar->getFrameCount();
  PlayerState& b = rt.bb();

  // When supply headroom drops to <= 2 (real 1x supply) and no supply provider is currently
  // being built/trained, pause all other mineral-spending channels so supply is replenished first.
  BWAPI::Player self = BWAPI::Broodwar->self();
  const BWAPI::UnitType supplyProvider = self->getRace().getSupplyProvider();
  const bool needUrgentSupply = (b.supplyTotal < 200.0 && b.supplyLeft <= 2.0 &&
                                 supplyProvider.isValid() &&
                                 rt.countOwn(supplyProvider, true) <= rt.countOwn(supplyProvider, false));
  const bool defending = (b.mode == "defend");

  // Compute targeted mineral/gas reservations:
  //   - In defend mode: zero non-supply reservations so all resources immediately produce troops.
  //   - Outside defend mode: reserve for ensureSupply, ready-to-start research, and (once
  //     economy reaches 10+ workers) the active ChBuild structure when its gas requirement is
  //     within 30 of ready so Marines/Medics/Research do not starve tech buildings.
  int trainReserveM = 0;
  int trainReserveG = 0;
  int buildReserveM = 0;
  int buildReserveG = 0;

  if (hasDemand_[ChBuild] && demand_[ChBuild].label == "ensureSupply")
  {
    trainReserveM += demand_[ChBuild].unit.mineralPrice();
  }
  else if (!defending && !needUrgentSupply && b.workers >= 10 && hasDemand_[ChBuild])
  {
    const Demand& bd = demand_[ChBuild];
    if (bd.kind == DemandKind::BuildStructure && bd.unit.isValid() && rt.prereqsMet(bd.unit))
    {
      const int bm = bd.unit.mineralPrice();
      const int bg = bd.unit.gasPrice();
      const bool gasReadySoon = (bg == 0 || self->gas() + 30 >= bg);
      const bool alreadyCanAfford = (self->minerals() >= bm && self->gas() >= bg);
      if (gasReadySoon && !(alreadyCanAfford && frame < nextActionFrame_[ChBuild]))
      {
        buildReserveM = bm;
        buildReserveG = bg;
        trainReserveM += bm;
        trainReserveG += bg;
      }
    }
  }

  if (!defending && !needUrgentSupply && hasDemand_[ChResearch])
  {
    const Demand& rd = demand_[ChResearch];
    if (rd.tech != BWAPI::TechTypes::None && rd.tech != BWAPI::TechTypes::Unknown)
    {
      if (self->gas() + 30 >= rd.tech.gasPrice())
      {
        trainReserveM += rd.tech.mineralPrice();
        trainReserveG += rd.tech.gasPrice();
      }
    }
    else if (rd.upgrade != BWAPI::UpgradeTypes::None && rd.upgrade != BWAPI::UpgradeTypes::Unknown)
    {
      const int lvl = self->getUpgradeLevel(rd.upgrade) + 1;
      if (self->gas() + 30 >= rd.upgrade.gasPrice(lvl))
      {
        trainReserveM += rd.upgrade.mineralPrice(lvl);
        trainReserveG += rd.upgrade.gasPrice(lvl);
      }
    }
  }

  // Channel execution order:
  //   - Normal: worker -> build -> research -> expand -> train.
  //   - Defend: worker -> train -> build -> research (troops come out immediately; hold expand).
  static const int kNormalOrder[ChCount] = { ChWorker, ChBuild, ChResearch, ChExpand, ChTrain };
  static const int kDefendOrder[ChCount] = { ChWorker, ChTrain, ChBuild, ChResearch, ChExpand };
  const int* order = defending ? kDefendOrder : kNormalOrder;
  for (int ci = 0; ci < ChCount; ++ci)
  {
    const int ch = order[ci];
    if (!hasDemand_[ch] || frame < nextActionFrame_[ch]) continue;
    if (needUrgentSupply && ch != ChWorker)
    {
      const bool isSupplyAction = (demand_[ch].label == "ensureSupply") || (demand_[ch].unit == supplyProvider);
      if (!isSupplyAction) continue;
    }
    if (defending && ch == ChExpand) continue;
    if (!defending && ch == ChResearch && (buildReserveM > 0 || buildReserveG > 0))
    {
      int reqM = 0, reqG = 0;
      const Demand& rd = demand_[ChResearch];
      if (rd.tech != BWAPI::TechTypes::None && rd.tech != BWAPI::TechTypes::Unknown)
      {
        reqM = rd.tech.mineralPrice();
        reqG = rd.tech.gasPrice();
      }
      else if (rd.upgrade != BWAPI::UpgradeTypes::None && rd.upgrade != BWAPI::UpgradeTypes::Unknown)
      {
        const int lvl = self->getUpgradeLevel(rd.upgrade) + 1;
        reqM = rd.upgrade.mineralPrice(lvl);
        reqG = rd.upgrade.gasPrice(lvl);
      }
      if (self->minerals() - buildReserveM < reqM || self->gas() - buildReserveG < reqG) continue;
    }
    const int resM = (ch == ChTrain) ? trainReserveM : 0;
    const int resG = (ch == ChTrain) ? trainReserveG : 0;
    if (tryExecute(rt, demand_[ch], resM, resG))
    {
      hasDemand_[ch] = false;
      demand_[ch] = Demand();
      nextActionFrame_[ch] = frame + kActionGap;
    }
    else
    {
      const bool fastRetry = (ch == ChBuild) && rt.raceStrategy().shouldFastRetryBuild(rt, demand_[ch]);
      nextActionFrame_[ch] = frame + (fastRetry ? 6 : kFailGap);
    }
  }

  for (int ch = 0; ch < ChCount; ++ch)
  {
    rt.channelDebug[ch].active = hasDemand_[ch];
    rt.channelDebug[ch].label = hasDemand_[ch] ? demand_[ch].label : std::string();
    rt.channelDebug[ch].nextFrame = nextActionFrame_[ch];
  }

  const std::string key = b.order.kind + "|" + b.order.target + "|" +
                          std::to_string(static_cast<int>(b.order.minArmySupply + 0.5));
  if (key != lastOrderKey_)
  {
    lastOrderKey_ = key;
    nextOrderFrame_ = 0;
    rt.recordEvent("order: " + key);
  }
  if (!b.order.kind.empty() && b.order.kind != "none" && frame >= nextOrderFrame_)
  {
    if (b.armySupply + 1e-6 >= b.order.minArmySupply)
    {
      nextOrderFrame_ = frame + kOrderGap;
      issueArmyOrder(rt, b.order);
    }
  }

  // Race-specialized base maintenance (12f) and unit micro (4f for crisp Vulture kiting).
  if (frame % 12 == 0) rt.raceStrategy().maintainBase(rt);
  if (frame % 4 == 0) rt.raceStrategy().microSpecialUnits(rt);

  // Keep idle workers mining & evenly split across mineral patches (every 6 frames).
  if (frame % 6 == 0) manageWorkers(rt);
}

// Assigns every idle worker to mine (or return cargo first), balancing workers across mineral
// patches (least-occupied crystal first, updated in-loop so opening 4 workers split cleanly to
// 4 different crystals on frame 0 and later workers saturate evenly at 2 per patch).
void manageWorkers(Runtime& rt)
{
  BWAPI::Player self = BWAPI::Broodwar->self();
  if (!self) return;

  std::vector<BWAPI::Unit> depots;
  for (auto& u : self->getUnits())
  {
    if (u && u->exists() && u->getType().isResourceDepot() && u->isCompleted())
      depots.push_back(u);
  }

  std::map<int, int> assignedCount;
  for (auto& u : self->getUnits())
  {
    if (!u || !u->exists() || !u->getType().isWorker() || !u->isCompleted()) continue;
    if (u->isIdle() || u->isConstructing() || u->isRepairing()) continue;
    const BWAPI::Order ord = u->getOrder();
    if (u->isGatheringMinerals() || ord == BWAPI::Orders::MoveToMinerals ||
        ord == BWAPI::Orders::WaitForMinerals || ord == BWAPI::Orders::MiningMinerals)
    {
      BWAPI::Unit tgt = u->getOrderTarget();
      if (!tgt || !tgt->exists()) tgt = u->getTarget();
      if (tgt && tgt->exists() && tgt->getType().isMineralField())
        assignedCount[tgt->getID()] += 1;
    }
  }

  const BWAPI::Unitset& minerals = BWAPI::Broodwar->getMinerals();

  for (auto& u : self->getUnits())
  {
    if (!u || !u->exists()) continue;
    if (!u->getType().isWorker()) continue;
    if (!u->isCompleted() || u->isConstructing() || u->isRepairing()) continue;
    if (isWorkerReserved(rt, u->getID())) continue;
    if (!u->isIdle()) continue;

    if (u->isCarryingMinerals() || u->isCarryingGas())
    {
      if (!rt.allowAction(ApmPriority::Standard)) break;
      if (u->returnCargo()) rt.commitAction();
      continue;
    }

    BWAPI::Unit bestNearDepot = nullptr;
    int bestNearScore = 0x7fffffff;
    BWAPI::Unit bestAny = nullptr;
    int bestAnyScore = 0x7fffffff;

    for (auto& m : minerals)
    {
      if (!m || !m->exists() || m->getResources() <= 0) continue;
      if (!u->hasPath(m)) continue;
      const int cnt = assignedCount[m->getID()];
      const int dw = u->getDistance(m);
      const int anyScore = cnt * 2000 + dw;
      if (anyScore < bestAnyScore)
      {
        bestAnyScore = anyScore;
        bestAny = m;
      }
      for (size_t i = 0; i < depots.size(); ++i)
      {
        const int dd = depots[i]->getDistance(m);
        if (dd <= 384)
        {
          const int score = cnt * 2000 + u->getDistance(depots[i]) + dw;
          if (score < bestNearScore)
          {
            bestNearScore = score;
            bestNearDepot = m;
          }
        }
      }
    }

    BWAPI::Unit pick = bestNearDepot ? bestNearDepot : bestAny;
    if (pick)
    {
      if (!rt.allowAction(ApmPriority::Standard)) break;
      if (u->gather(pick))
      {
        rt.commitAction();
        assignedCount[pick->getID()] += 1;
      }
    }
    else if (rt.bb().selfBase.isValid())
    {
      if (!rt.allowAction(ApmPriority::Standard)) break;
      if (u->move(baseCenter(rt.bb().selfBase))) rt.commitAction();
    }
  }
}

bool tryExecute(Runtime& rt, const Demand& d, int reserveM, int reserveG)
{
  switch (d.kind)
  {
    case DemandKind::BuildStructure: return tryBuildStructure(rt, d);
    case DemandKind::TrainUnit:      return tryTrain(rt, d, reserveM, reserveG);
    case DemandKind::AssignGas:      return tryAssignGas(rt, d);
    case DemandKind::Research:       return tryResearch(rt, d);
    default:                         return true;
  }
}

bool tryTrain(Runtime& rt, const Demand& d, int reserveM, int reserveG)
{
  BWAPI::Player self = BWAPI::Broodwar->self();
  if (!self) return false;
  const BWAPI::UnitType type = d.unit;
  if (!type.isValid() || type == BWAPI::UnitTypes::Unknown || type == BWAPI::UnitTypes::None) return false;

  // Delegate race-specific unit production (Zerg Larva/morphs, Protoss Archon merges).
  if (rt.raceStrategy().isSpecialTrainType(type))
    return rt.raceStrategy().tryTrainSpecial(rt, d, reserveM, reserveG);

  // Never block early worker production when economy is still tiny (< 8 workers).
  // Escrow cost of in-flight walking builders so arriving SCVs/Probes/Drones still have funds.
  int pendM = 0, pendG = 0;
  if (!(type.isWorker() && rt.bb().workers < 6))
    rt.pendingBuildCost(pendM, pendG);
  const bool applyReserve = !(type.isWorker() && rt.bb().workers < 8);
  const int effMinerals = self->minerals() - pendM - (applyReserve ? reserveM : 0);
  const int effGas = self->gas() - pendG - (applyReserve ? reserveG : 0);
  if (effMinerals < type.mineralPrice() || effGas < type.gasPrice()) return false;
  if (type.isWorker() && BWAPI::Broodwar->getFrameCount() - rt.lastWorkerTrainFrame_ < 12) return false;
  if (type.supplyRequired() > 0 && self->supplyUsed() + type.supplyRequired() > self->supplyTotal()) return false;
  if (!rt.prereqsMet(type)) return false;

  const BWAPI::UnitType producer = type.whatBuilds().first;
  if (!producer.isValid() || producer == BWAPI::UnitTypes::Unknown || producer == BWAPI::UnitTypes::None) return false;

  BWAPI::UnitType requiredAddon = BWAPI::UnitTypes::None;
  const std::map<BWAPI::UnitType, int>& reqs = type.requiredUnits();
  for (std::map<BWAPI::UnitType, int>::const_iterator it = reqs.begin(); it != reqs.end(); ++it)
  {
    if (it->first.isValid() && it->first.isAddon())
    {
      requiredAddon = it->first;
      break;
    }
  }

  BWAPI::Unit picked = nullptr;
  for (auto& u : self->getUnits())
  {
    if (!u || !u->exists()) continue;
    if (u->getType() != producer || !u->isCompleted()) continue;
    if (u->isConstructing() || u->isTraining()) continue;
    BWAPI::Unit addon = u->getAddon();
    if (requiredAddon != BWAPI::UnitTypes::None)
    {
      if (!addon || !addon->exists() || !addon->isCompleted() || addon->getType() != requiredAddon)
        continue;
      picked = u;
      break;
    }
    // Prefer a bare producer first so addon-equipped Factories/Starports stay free for Tanks/Vessels.
    if (!addon && producer.canBuildAddon())
    {
      picked = u;
      break;
    }
    if (!picked) picked = u;
  }
  if (picked)
  {
    if (!rt.allowAction(ApmPriority::Critical)) return false;
    if (picked->train(type))
    {
      rt.commitAction();
      if (type.isWorker()) rt.lastWorkerTrainFrame_ = BWAPI::Broodwar->getFrameCount();
      rt.recordEvent("cmd: train " + type.getName());
      return true;
    }
  }
  return false;
}

bool tryBuildStructure(Runtime& rt, const Demand& d)
{
  BWAPI::Player self = BWAPI::Broodwar->self();
  if (!self) return false;
  const BWAPI::UnitType type = d.unit;
  if (!type.isValid() || type == BWAPI::UnitTypes::Unknown || type == BWAPI::UnitTypes::None) return false;
  if (!type.isBuilding()) return false;
  const std::string tname = type.getName();
  const std::string place = (d.placement == BuildPlacement::Geyser) ? "geyser"
                          : (d.placement == BuildPlacement::Expansion) ? "expand" : "near";
  int pendM = 0, pendG = 0;
  rt.pendingBuildCost(pendM, pendG);
  if (self->minerals() - pendM < type.mineralPrice() || self->gas() - pendG < type.gasPrice()) return false;
  if (!rt.prereqsMet(type))
  {
    rt.logOnce("build:" + tname + ":prereq", "exec: cannot start " + tname + " (prerequisites not met)");
    return false;
  }

  // Delegate race-specific non-worker buildings (Terran addons, Zerg building morphs).
  if (rt.raceStrategy().isSpecialBuildType(type))
    return rt.raceStrategy().tryBuildSpecial(rt, d);

  BWAPI::TilePosition target = BWAPI::TilePositions::None;

  // Resolve the main base tile (completed resource depot preferred).
  BWAPI::TilePosition mainBase = rt.bb().selfBase;
  for (auto& u : self->getUnits())
  {
    if (u && u->exists() && u->getType().isResourceDepot() && u->isCompleted())
    {
      mainBase = u->getTilePosition();
      break;
    }
  }

  if (d.placement == BuildPlacement::Geyser)
  {
    target = findGeyserTileForBuild(rt, mainBase, type);
  }
  else if (d.placement == BuildPlacement::Expansion)
  {
    const PlayerState& st = rt.bb();
    for (size_t i = 0; i < st.expansionSites.size(); ++i)
    {
      const BWAPI::TilePosition& cand = st.expansionSites[i].tile;
      if (!placementReady(rt, cand, type, false)) continue;
      target = cand;
      rt.logOnce("expand:site:" + std::to_string(target.x) + "," + std::to_string(target.y),
                 "exec: trying expansion site (" + std::to_string(target.x) + "," + std::to_string(target.y) + ")");
      break;
    }
  }
  else
  {
    if (!mainBase.isValid()) return false;
    target = rt.raceStrategy().findBuildTile(rt, mainBase, type);
  }
  if (!target.isValid())
  {
    rt.logOnce("build:" + tname + ":" + place + ":notile", "exec: no valid build tile for " + tname + " (placement=" + place + ")");
    rt.blockBuildAttempt(d.label, BWAPI::TilePositions::None, BWAPI::Broodwar->getFrameCount());
    return false;
  }

  // Pick a builder worker: strongly prefer empty-handed, non-gas workers so we neither stall
  // gas income nor throw away carried cargo.
  //   Tier 0 (0)      : idle & empty-handed
  //   Tier 1 (100000) : non-gas, empty-handed (+2000 if actively mining vs walking to patch)
  //   Tier 2 (300000) : non-gas, carrying minerals
  //   Tier 3 (500000) : gathering gas, empty-handed
  //   Tier 4 (700000) : carrying gas
  const BWAPI::Position targetPos(target);
  BWAPI::Unit worker = nullptr;
  int bestScore = 0x7fffffff;
  for (auto& u : self->getUnits())
  {
    if (!u || !u->exists()) continue;
    if (!u->getType().isWorker() || !u->isCompleted() || u->isConstructing() || u->isRepairing()) continue;
    if (isWorkerReserved(rt, u->getID())) continue;
    const bool carryingMin = u->isCarryingMinerals();
    const bool carryingGas = u->isCarryingGas();
    const bool gatheringGas = u->isGatheringGas();
    const bool available = u->isIdle() || u->isGatheringMinerals() || gatheringGas || carryingMin || carryingGas;
    if (!available) continue;

    int tierBase = 700000;
    if (carryingGas)
    {
      tierBase = 700000;
    }
    else if (gatheringGas)
    {
      tierBase = 500000;
    }
    else if (carryingMin)
    {
      tierBase = 300000;
    }
    else if (u->isIdle())
    {
      tierBase = 0;
    }
    else
    {
      tierBase = 100000 + (u->getOrder() == BWAPI::Orders::MiningMinerals ? 2000 : 0);
    }

    const int score = tierBase + u->getDistance(targetPos);
    if (score < bestScore)
    {
      bestScore = score;
      worker = u;
    }
  }
  if (!worker)
  {
    rt.logOnce("build:" + tname + ":noworker", "exec: no available worker to build " + tname);
    return false;
  }

  // Reveal the full expansion footprint before issuing build() to avoid Unbuildable_Location.
  // Stand ~4 tiles outside the footprint (toward main base) so the worker's 7-tile sight reveals
  // all 4x3 tiles without physically blocking the Command Center placement spot.
  if (d.placement == BuildPlacement::Expansion)
  {
    bool allExplored = true;
    for (int dy = 0; dy < type.tileHeight() && allExplored; ++dy)
    {
      for (int dx = 0; dx < type.tileWidth(); ++dx)
      {
        if (!BWAPI::Broodwar->isExplored(target.x + dx, target.y + dy))
        {
          allExplored = false;
          break;
        }
      }
    }
    if (!allExplored)
    {
      const int frame = BWAPI::Broodwar->getFrameCount();
      if (frame - rt.expandScoutFrame_ >= 360)
      {
        BWAPI::Position scoutPos = tileToCenter(target, type.tileWidth(), type.tileHeight());
        if (mainBase.isValid())
        {
          const BWAPI::Position center = scoutPos;
          const BWAPI::Position mainPos = baseCenter(mainBase);
          const double vx = static_cast<double>(mainPos.x - center.x);
          const double vy = static_cast<double>(mainPos.y - center.y);
          const double vl = std::sqrt(vx * vx + vy * vy);
          if (vl > 32.0)
          {
            const int mapPxW = BWAPI::Broodwar->mapWidth() * 32;
            const int mapPxH = BWAPI::Broodwar->mapHeight() * 32;
            const int sx = std::max(64, std::min(mapPxW - 64, center.x + static_cast<int>((vx / vl) * (4.0 * 32.0))));
            const int sy = std::max(64, std::min(mapPxH - 64, center.y + static_cast<int>((vy / vl) * (4.0 * 32.0))));
            const BWAPI::Position outside(sx, sy);
            if (outside.isValid()) scoutPos = outside;
          }
        }
        if (!rt.allowAction(ApmPriority::Standard)) return false;
        if (worker->move(scoutPos))
        {
          rt.commitAction();
          rt.expandScoutFrame_ = frame;
          rt.logOnce("expand:scout:" + std::to_string(target.x) + "," + std::to_string(target.y),
                     "exec: scouting unexplored expansion site (" + std::to_string(target.x) + "," + std::to_string(target.y) + ")");
          rt.recordEvent("cmd: scout expansion (" + std::to_string(target.x) + "," + std::to_string(target.y) +
                         ") by worker#" + std::to_string(worker->getID()));
        }
      }
      return true;
    }
  }

  if (!rt.allowAction(ApmPriority::Critical)) return false;
  if (worker->build(type, target))
  {
    rt.commitAction();
    Runtime::PendingBuild pb;
    pb.type = type;
    pb.tile = target;
    pb.workerId = worker->getID();
    pb.startFrame = BWAPI::Broodwar->getFrameCount();
    pb.label = d.label;
    rt.pendingBuilds_.push_back(pb);
    if (d.placement == BuildPlacement::Expansion) rt.invalidateExpansionSites(BWAPI::Broodwar->getFrameCount());
    rt.recordEvent("cmd: build " + tname + " by worker#" + std::to_string(worker->getID()) +
                   " at (" + std::to_string(target.x) + "," + std::to_string(target.y) + ")");
    return true;
  }
  rt.logOnce("build:" + tname + ":" + place + ":buildfail",
          "exec: build command failed for " + tname + " at (" + std::to_string(target.x) + "," + std::to_string(target.y) +
          ") err=" + BWAPI::Broodwar->getLastError().c_str());
  rt.recordEvent("fail: build " + tname + " at (" + std::to_string(target.x) + "," + std::to_string(target.y) +
                 ") err=" + BWAPI::Broodwar->getLastError().c_str());
  rt.blockBuildAttempt(d.label, target, BWAPI::Broodwar->getFrameCount());
  if (d.placement == BuildPlacement::Expansion)
    rt.invalidateExpansionSites(BWAPI::Broodwar->getFrameCount());
  return false;
}

bool tryAssignGas(Runtime& rt, const Demand& d)
{
  BWAPI::Player self = BWAPI::Broodwar->self();
  if (!self) return false;
  const double perGas = d.a;
  if (perGas <= 0.0) return true;

  std::vector<BWAPI::Unit> refineries;
  for (auto& u : self->getUnits())
  {
    if (u && u->exists() && u->getType().isRefinery() && u->isCompleted()) refineries.push_back(u);
  }
  if (refineries.empty()) return false;

  int assigned = 0;
  for (auto& u : self->getUnits())
  {
    if (!u || !u->exists() || !u->getType().isWorker()) continue;
    if (u->isGatheringGas() || u->isCarryingGas()) ++assigned;
  }
  const int needed = static_cast<int>(perGas * static_cast<double>(refineries.size()) + 0.5);
  if (assigned >= needed) return true;

  BWAPI::Unit worker = nullptr;
  int bestDist = 0x7fffffff;
  for (auto& u : self->getUnits())
  {
    if (!u || !u->exists()) continue;
    if (!u->getType().isWorker() || !u->isCompleted() || u->isConstructing()) continue;
    if (isWorkerReserved(rt, u->getID())) continue;
    if (u->isGatheringGas() || u->isCarryingGas()) continue;
    const bool available = u->isIdle() || u->isGatheringMinerals() || u->isCarryingMinerals();
    if (!available) continue;
    for (size_t i = 0; i < refineries.size(); ++i)
    {
      const int dist = u->getDistance(refineries[i]);
      if (dist < bestDist)
      {
        bestDist = dist;
        worker = u;
      }
    }
  }
  if (!worker) return false;

  BWAPI::Unit nearest = nullptr;
  int bd = 0x7fffffff;
  for (size_t i = 0; i < refineries.size(); ++i)
  {
    const int dist = worker->getDistance(refineries[i]);
    if (dist < bd)
    {
      bd = dist;
      nearest = refineries[i];
    }
  }
  if (!nearest) return false;
  if (!rt.allowAction(ApmPriority::Critical)) return false;
  if (worker->gather(nearest))
  {
    rt.commitAction();
    rt.recordEvent("cmd: assign gas worker#" + std::to_string(worker->getID()));
    return true;
  }
  return false;
}

bool tryResearch(Runtime& rt, const Demand& d)
{
  BWAPI::Player self = BWAPI::Broodwar->self();
  if (!self) return false;

  int pendM = 0, pendG = 0;
  rt.pendingBuildCost(pendM, pendG);

  if (d.tech != BWAPI::TechTypes::None && d.tech != BWAPI::TechTypes::Unknown)
  {
    if (self->hasResearched(d.tech) || self->isResearching(d.tech)) return true;
    if (self->minerals() - pendM < d.tech.mineralPrice() || self->gas() - pendG < d.tech.gasPrice()) return false;
    const BWAPI::UnitType producer = d.tech.whatResearches();
    if (!producer.isValid()) return false;
    for (auto& u : self->getUnits())
    {
      if (!u || !u->exists()) continue;
      if (u->getType() != producer || !u->isCompleted()) continue;
      if (!u->isIdle()) continue;
      if (!rt.allowAction(ApmPriority::Critical)) return false;
      if (u->research(d.tech)) { rt.commitAction(); rt.recordEvent("cmd: research " + d.label); return true; }
      rt.recordEvent("fail: research " + d.label + " err=" + BWAPI::Broodwar->getLastError().c_str());
    }
    return false;
  }

  if (d.upgrade != BWAPI::UpgradeTypes::None && d.upgrade != BWAPI::UpgradeTypes::Unknown)
  {
    if (self->getUpgradeLevel(d.upgrade) > 0 || self->isUpgrading(d.upgrade)) return true;
    const int lvl = self->getUpgradeLevel(d.upgrade) + 1;
    if (self->minerals() - pendM < d.upgrade.mineralPrice(lvl) || self->gas() - pendG < d.upgrade.gasPrice(lvl)) return false;
    const BWAPI::UnitType producer = d.upgrade.whatUpgrades();
    if (!producer.isValid()) return false;
    for (auto& u : self->getUnits())
    {
      if (!u || !u->exists()) continue;
      if (u->getType() != producer || !u->isCompleted()) continue;
      if (!u->isIdle()) continue;
      if (!rt.allowAction(ApmPriority::Critical)) return false;
      if (u->upgrade(d.upgrade)) { rt.commitAction(); rt.recordEvent("cmd: research " + d.label); return true; }
      rt.recordEvent("fail: research " + d.label + " err=" + BWAPI::Broodwar->getLastError().c_str());
    }
    return false;
  }
  return true;
}

// Checks whether a combat unit should receive a fresh move or attack-move order.
// Never cancels an active attack frame, interrupts a unit already engaging an enemy in range,
// interrupts a Medic actively healing, moves a sieged Tank / burrowed Lurker, or re-spams
// AttackMove toward the same target area.
bool shouldIssueCombatMove(BWAPI::Player self, BWAPI::Unit u, const BWAPI::Position& target, bool forceMove)
{
  if (!u || !u->exists() || !target.isValid()) return false;
  if (u->isSieged() || u->isBurrowed()) return false;
  const BWAPI::UnitType ut = u->getType();
  if (ut == BWAPI::UnitTypes::Terran_Science_Vessel || ut == BWAPI::UnitTypes::Protoss_Observer) return false;
  if (u->isAttackFrame() || u->isStartingAttack()) return false;

  const BWAPI::Order ord = u->getOrder();
  if (ord == BWAPI::Orders::MedicHeal) return false;

  // Let TerranStrategy own Vulture engagement kiting and mine deployment.
  if (ut == BWAPI::UnitTypes::Terran_Vulture)
  {
    if (ord == BWAPI::Orders::PlaceMine) return false;
    for (BWAPI::Player e : BWAPI::Broodwar->enemies())
    {
      if (!e || e->isDefeated()) continue;
      for (auto& eu : e->getUnits())
      {
        if (!eu || !eu->exists()) continue;
        const BWAPI::UnitType et = eu->getType();
        if (et.isFlyer() || et.isBeacon() || et.isSpecialBuilding()) continue;
        if (u->getDistance(eu) <= 8 * 32) return false;
      }
    }
  }

  if (forceMove)
  {
    if (u->getDistance(target) <= 3 * 32) return false;
    const BWAPI::Position otp = u->getOrderTargetPosition();
    if (ord == BWAPI::Orders::Move && otp.isValid() && otp.getDistance(target) <= 3 * 32) return false;
    return true;
  }

  if (u->isAttacking() || ord == BWAPI::Orders::AttackUnit)
  {
    BWAPI::Unit ot = u->getOrderTarget();
    if (ot && ot->exists() && ot->getPlayer() != self &&
        (u->isInWeaponRange(ot) || u->getDistance(ot) <= 10 * 32))
      return false;
  }

  if (ord == BWAPI::Orders::AttackMove || ord == BWAPI::Orders::HealMove)
  {
    const BWAPI::Position otp = u->getOrderTargetPosition();
    if (otp.isValid() && otp.getDistance(target) <= 5 * 32) return false;
  }

  if (u->isIdle() && u->getDistance(target) <= 2 * 32) return false;

  return true;
}

// Issues combat orders in human-like 12-unit BWAPI::Unitset control groups so a 36-unit army
// consumes 3 APM actions instead of 36.
void issueBatchedCombatMove(Runtime& rt, const std::vector<BWAPI::Unit>& units, const BWAPI::Position& target, bool forceMove)
{
  BWAPI::Player self = BWAPI::Broodwar->self();
  if (!self || !target.isValid() || units.empty()) return;

  std::vector<BWAPI::Unit> ready;
  ready.reserve(units.size());
  for (size_t i = 0; i < units.size(); ++i)
  {
    if (shouldIssueCombatMove(self, units[i], target, forceMove))
      ready.push_back(units[i]);
  }
  if (ready.empty()) return;

  const size_t kGroupSize = 12;
  for (size_t i = 0; i < ready.size(); i += kGroupSize)
  {
    if (!rt.allowAction(ApmPriority::Standard)) break;
    BWAPI::Unitset batch;
    const size_t end = std::min(ready.size(), i + kGroupSize);
    for (size_t j = i; j < end; ++j) batch.insert(ready[j]);
    if (batch.empty()) continue;
    const bool ok = forceMove ? batch.move(target) : batch.attack(target);
    if (ok) rt.commitAction();
  }
}

BWAPI::Position centerOfUnits(const std::vector<BWAPI::Unit>& units)
{
  if (units.empty()) return BWAPI::Positions::None;
  double sx = 0.0, sy = 0.0;
  for (size_t i = 0; i < units.size(); ++i)
  {
    const BWAPI::Position p = units[i]->getPosition();
    sx += static_cast<double>(p.x);
    sy += static_cast<double>(p.y);
  }
  return BWAPI::Position(static_cast<int>(sx / static_cast<double>(units.size())),
                         static_cast<int>(sy / static_cast<double>(units.size())));
}

double sumSupply(const std::vector<BWAPI::Unit>& units)
{
  double s = 0.0;
  for (size_t i = 0; i < units.size(); ++i)
    s += static_cast<double>(units[i]->getType().supplyRequired()) * 0.5;
  return s;
}

bool tileHasBuilding(const BWAPI::TilePosition& tp)
{
  const BWAPI::Unitset us = BWAPI::Broodwar->getUnitsOnTile(tp);
  for (auto& u : us)
  {
    if (u && u->exists() && u->getType().isBuilding()) return true;
  }
  return false;
}

// Picks the best reachable high-ground staging position near `center`, biased forward toward
// `towards` with an optional perpendicular flank offset (`flankSign * flankTiles`).
BWAPI::Position findBestHighGroundPos(const BWAPI::Position& center,
                                      const BWAPI::Position& towards,
                                      int minRadiusTiles,
                                      int maxRadiusTiles,
                                      int flankSign,
                                      int flankTiles)
{
  if (!center.isValid()) return BWAPI::Positions::None;
  const int mw = BWAPI::Broodwar->mapWidth();
  const int mh = BWAPI::Broodwar->mapHeight();
  const int cx = center.x / 32;
  const int cy = center.y / 32;

  BWAPI::Position desired = center;
  if (towards.isValid())
  {
    const double vx = static_cast<double>(towards.x - center.x);
    const double vy = static_cast<double>(towards.y - center.y);
    const double vl = std::sqrt(vx * vx + vy * vy);
    if (vl > 32.0)
    {
      const double ux = vx / vl;
      const double uy = vy / vl;
      const double px = -uy * static_cast<double>(flankSign * flankTiles * 32);
      const double py = ux * static_cast<double>(flankSign * flankTiles * 32);
      const double fwd = static_cast<double>(std::max(0, maxRadiusTiles / 2) * 32);
      const int dx = std::max(64, std::min(mw * 32 - 64, center.x + static_cast<int>(ux * fwd + px)));
      const int dy = std::max(64, std::min(mh * 32 - 64, center.y + static_cast<int>(uy * fwd + py)));
      desired = BWAPI::Position(dx, dy);
    }
  }

  BWAPI::Position bestPos = center;
  double bestScore = -1e18;
  const int minR2 = minRadiusTiles * minRadiusTiles;
  const int maxR2 = maxRadiusTiles * maxRadiusTiles;

  for (int oy = -maxRadiusTiles; oy <= maxRadiusTiles; oy += 2)
  {
    for (int ox = -maxRadiusTiles; ox <= maxRadiusTiles; ox += 2)
    {
      const int r2 = ox * ox + oy * oy;
      if (r2 < minR2 || r2 > maxR2) continue;
      const int tx = cx + ox;
      const int ty = cy + oy;
      if (tx < 2 || ty < 2 || tx >= mw - 2 || ty >= mh - 2) continue;
      if (!isTileFullyWalkable(tx, ty, mw, mh)) continue;
      const BWAPI::TilePosition tp(tx, ty);
      if (tileHasBuilding(tp)) continue;
      const BWAPI::Position pos(tx * 32 + 16, ty * 32 + 16);
      if (!pos.isValid() || !BWAPI::Broodwar->hasPath(center, pos)) continue;

      const int elev = BWAPI::Broodwar->getGroundHeight(tx, ty) / 2;
      double score = static_cast<double>(elev) * 35.0;
      score -= pos.getDistance(desired) * 0.12;
      if (score > bestScore)
      {
        bestScore = score;
        bestPos = pos;
      }
    }
  }
  return bestPos;
}

// Computes and caches the defensive guard anchor for idle / newly trained reserve units:
//   - With 2+ bases: forward high-ground edge outside the farthest expansion (natural).
//   - With 1 base: high-ground ramp/choke point 8..16 ground tiles from main toward enemy.
BWAPI::Position computeHomeGuardPos(Runtime& rt)
{
  const PlayerState& b = rt.bb();
  const int frame = BWAPI::Broodwar->getFrameCount();
  if (rt.homeGuardPos_.isValid() &&
      rt.homeGuardDepotCount_ == b.ownDepotPos.size() &&
      frame - rt.homeGuardCacheFrame_ < 240)
  {
    return rt.homeGuardPos_;
  }

  rt.homeGuardCacheFrame_ = frame;
  rt.homeGuardDepotCount_ = b.ownDepotPos.size();
  const BWAPI::Position mainPos = baseCenter(b.selfBase);
  const BWAPI::Position enemyPos = baseCenter(b.enemyBase);
  const int mw = BWAPI::Broodwar->mapWidth();
  const int mh = BWAPI::Broodwar->mapHeight();

  // Case A: Natural / expansion exists -> guard outside the natural expansion.
  if (b.ownDepotPos.size() >= 2 && b.selfBase.isValid())
  {
    BWAPI::Position expPos = BWAPI::Positions::None;
    double bestScore = -1e18;
    for (size_t i = 0; i < b.ownDepotPos.size(); ++i)
    {
      const BWAPI::Position& dp = b.ownDepotPos[i];
      const double dMain = dp.getDistance(mainPos);
      if (dMain < 8.0 * 32.0) continue;
      double score = dMain;
      if (enemyPos.isValid()) score -= dp.getDistance(enemyPos) * 0.6;
      if (score > bestScore)
      {
        bestScore = score;
        expPos = dp;
      }
    }
    if (expPos.isValid())
    {
      BWAPI::Position anchor = expPos;
      if (enemyPos.isValid())
      {
        const double vx = static_cast<double>(enemyPos.x - expPos.x);
        const double vy = static_cast<double>(enemyPos.y - expPos.y);
        const double vl = std::sqrt(vx * vx + vy * vy);
        if (vl > 32.0)
        {
          const int ax = std::max(64, std::min(mw * 32 - 64, expPos.x + static_cast<int>((vx / vl) * (6.0 * 32.0))));
          const int ay = std::max(64, std::min(mh * 32 - 64, expPos.y + static_cast<int>((vy / vl) * (6.0 * 32.0))));
          const BWAPI::Position cand(ax, ay);
          if (cand.isValid()) anchor = cand;
        }
      }
      const BWAPI::Position hg = findBestHighGroundPos(anchor, enemyPos, 0, 5, 0, 0);
      if (hg.isValid())
      {
        rt.homeGuardPos_ = hg;
        return rt.homeGuardPos_;
      }
    }
  }

  // Case B: Single base -> find high-ground choke top 8..16 ground tiles from main.
  if (b.selfBase.isValid())
  {
    const BWAPI::Position biasPos = enemyPos.isValid()
                                        ? enemyPos
                                        : (!b.expansionSites.empty() ? b.expansionSites[0].pos : BWAPI::Positions::None);
    double bestScore = -1e18;
    BWAPI::Position bestPos = BWAPI::Positions::None;
    const int bx = b.selfBase.x + 2;
    const int by = b.selfBase.y + 1;
    const int R = 18;
    for (int oy = -R; oy <= R; oy += 2)
    {
      for (int ox = -R; ox <= R; ox += 2)
      {
        const int tx = bx + ox;
        const int ty = by + oy;
        if (tx < 2 || ty < 2 || tx >= mw - 2 || ty >= mh - 2) continue;
        const BWAPI::TilePosition tp(tx, ty);
        const int gd = rt.groundDistTiles(tp);
        if (gd < 8 || gd > 16) continue;
        if (!isTileFullyWalkable(tx, ty, mw, mh)) continue;
        if (tileHasBuilding(tp)) continue;

        bool nearMineral = false;
        for (size_t i = 0; i < b.mineralSpots.size(); ++i)
        {
          if (tileDist(b.mineralSpots[i].tile, tp) <= 6.0) { nearMineral = true; break; }
        }
        if (nearMineral) continue;

        const BWAPI::Position pos(tx * 32 + 16, ty * 32 + 16);
        if (!pos.isValid() || !BWAPI::Broodwar->hasPath(mainPos, pos)) continue;

        int blockedNeighbors = 0;
        for (int ny = -3; ny <= 3; ++ny)
        {
          for (int nx = -3; nx <= 3; ++nx)
          {
            if (nx == 0 && ny == 0) continue;
            const int kx = tx + nx;
            const int ky = ty + ny;
            if (kx < 0 || ky < 0 || kx >= mw || ky >= mh || !isTileFullyWalkable(kx, ky, mw, mh))
              ++blockedNeighbors;
          }
        }
        const int elev = BWAPI::Broodwar->getGroundHeight(tx, ty) / 2;
        double score = static_cast<double>(elev) * 28.0 + static_cast<double>(blockedNeighbors) * 1.4;
        if (biasPos.isValid()) score -= pos.getDistance(biasPos) * 0.04;
        if (score > bestScore)
        {
          bestScore = score;
          bestPos = pos;
        }
      }
    }
    if (bestPos.isValid())
    {
      rt.homeGuardPos_ = bestPos;
      return rt.homeGuardPos_;
    }

    // Fallback: 7 tiles away from main mineral cluster.
    double mx = 0.0, my = 0.0;
    int mc = 0;
    for (size_t i = 0; i < b.mineralSpots.size(); ++i)
    {
      if (tileDist(b.mineralSpots[i].tile, b.selfBase) <= 12.0)
      {
        mx += b.mineralSpots[i].pos.x;
        my += b.mineralSpots[i].pos.y;
        ++mc;
      }
    }
    if (mc > 0)
    {
      mx /= mc;
      my /= mc;
      const double vx = mainPos.x - mx;
      const double vy = mainPos.y - my;
      const double vl = std::sqrt(vx * vx + vy * vy);
      if (vl > 16.0)
      {
        const int sx = std::max(64, std::min(mw * 32 - 64, static_cast<int>(mainPos.x + (vx / vl) * (7.0 * 32.0))));
        const int sy = std::max(64, std::min(mh * 32 - 64, static_cast<int>(mainPos.y + (vy / vl) * (7.0 * 32.0))));
        const BWAPI::Position stage(sx, sy);
        if (stage.isValid() && BWAPI::Broodwar->hasPath(mainPos, stage))
        {
          rt.homeGuardPos_ = stage;
          return rt.homeGuardPos_;
        }
      }
    }
  }

  rt.homeGuardPos_ = mainPos;
  return rt.homeGuardPos_;
}

void issueArmyOrder(Runtime& rt, const Order& o)
{
  BWAPI::Player self = BWAPI::Broodwar->self();
  if (!self) return;
  PlayerState& b = rt.bb();
  const std::string& kind = o.kind;
  if (kind.empty() || kind == "none") return;

  const int frame = BWAPI::Broodwar->getFrameCount();
  const std::vector<BWAPI::Unit>& army = b.combatUnits;

  BWAPI::Position target = BWAPI::Positions::None;
  if (o.target == "selfBase") target = baseCenter(b.selfBase);
  else if (o.target == "allyBase") target = baseCenter(b.allyBase);
  else if (o.target == "enemyBase" || o.target == "nearestEnemyBase") target = baseCenter(b.enemyBase);
  else if (o.target == "player") target = b.allyPosValid ? b.allyPos : baseCenter(b.allyBase);

  if (!target.isValid())
  {
    if (kind == "defend" || kind == "retreat") target = baseCenter(b.selfBase);
    else if (kind == "assist" || kind == "follow") target = b.allyPosValid ? b.allyPos : baseCenter(b.allyBase);
    else target = baseCenter(b.enemyBase);
  }
  if (!target.isValid()) return;

  if (kind == "scout")
  {
    for (auto& u : self->getUnits())
    {
      if (!u || !u->exists()) continue;
      if (u->getType().isWorker() && u->isCompleted() && !u->isConstructing() && u->isIdle())
      {
        if (!rt.allowAction(ApmPriority::Standard)) break;
        if (u->move(target)) rt.commitAction();
        break;
      }
    }
    return;
  }

  if (army.empty() || !b.armyCenterValid)
  {
    rt.strikeSquadIds_.clear();
    rt.strikePhase_ = StrikePhase::Idle;
    rt.lastStrikeSupply_ = 0.0;
    rt.lastReserveSupply_ = 0.0;
    return;
  }

  // Partition living completed combat units into forward strike squad vs home/expansion reserve.
  std::set<int> aliveIds;
  std::vector<BWAPI::Unit> strikeUnits;
  std::vector<BWAPI::Unit> reserveUnits;
  strikeUnits.reserve(army.size());
  reserveUnits.reserve(army.size());
  for (size_t i = 0; i < army.size(); ++i)
  {
    const int id = army[i]->getID();
    aliveIds.insert(id);
    if (rt.strikeSquadIds_.find(id) != rt.strikeSquadIds_.end())
      strikeUnits.push_back(army[i]);
    else
      reserveUnits.push_back(army[i]);
  }
  for (std::set<int>::iterator it = rt.strikeSquadIds_.begin(); it != rt.strikeSquadIds_.end(); )
  {
    if (aliveIds.find(*it) == aliveIds.end()) it = rt.strikeSquadIds_.erase(it);
    else ++it;
  }

  const BWAPI::Position guardPos = computeHomeGuardPos(rt);

  if (kind == "attack")
  {
    double strikeSupply = sumSupply(strikeUnits);
    double reserveSupply = sumSupply(reserveUnits);
    BWAPI::Position strikeCenter = centerOfUnits(strikeUnits);

    // 1) Initial wave launch once a cohesive force is ready.
    const double launchThreshold = std::max(o.minArmySupply, 14.0);
    if (strikeUnits.empty() && reserveSupply + 1e-6 >= launchThreshold)
    {
      for (size_t i = 0; i < reserveUnits.size(); ++i)
      {
        rt.strikeSquadIds_.insert(reserveUnits[i]->getID());
        strikeUnits.push_back(reserveUnits[i]);
      }
      reserveUnits.clear();
      strikeSupply = reserveSupply;
      reserveSupply = 0.0;
      strikeCenter = centerOfUnits(strikeUnits);
      rt.strikeFlankSign_ = -rt.strikeFlankSign_;
      rt.strikePhase_ = StrikePhase::Advance;
      rt.strikeRegroupUntilFrame_ = 0;
      rt.strikeNextRegroupFrame_ = frame + 120;
      rt.recordEvent("squad: launch wave (" + std::to_string(static_cast<int>(strikeSupply + 0.5)) + " supply)");
    }

    // 2) Anti-trickle wave reinforcement: hold new units at natural/choke until a full wave forms
    //    (unless the strike group is still right beside the guard point).
    if (!strikeUnits.empty() && !reserveUnits.empty())
    {
      const double strikeDistFromGuard = strikeCenter.getDistance(guardPos);
      const double waveThreshold = (b.supplyUsed >= 175.0) ? 8.0 : 12.0;
      if (strikeDistFromGuard <= 16.0 * 32.0 || reserveSupply + 1e-6 >= waveThreshold)
      {
        const double added = reserveSupply;
        for (size_t i = 0; i < reserveUnits.size(); ++i)
        {
          rt.strikeSquadIds_.insert(reserveUnits[i]->getID());
          strikeUnits.push_back(reserveUnits[i]);
        }
        reserveUnits.clear();
        strikeSupply += added;
        reserveSupply = 0.0;
        strikeCenter = centerOfUnits(strikeUnits);
        if (strikeDistFromGuard > 16.0 * 32.0)
        {
          rt.recordEvent("squad: reinforce wave (+" + std::to_string(static_cast<int>(added + 0.5)) +
                         " supply -> total " + std::to_string(static_cast<int>(strikeSupply + 0.5)) + ")");
        }
      }
    }

    // 3) Pull thinned-out strike survivors back to the guard point instead of feeding them piecemeal.
    if (!strikeUnits.empty() && strikeSupply < 5.0 && strikeCenter.getDistance(guardPos) > 22.0 * 32.0)
    {
      rt.strikeSquadIds_.clear();
      rt.strikePhase_ = StrikePhase::Idle;
      for (size_t i = 0; i < strikeUnits.size(); ++i) reserveUnits.push_back(strikeUnits[i]);
      strikeUnits.clear();
      reserveSupply += strikeSupply;
      strikeSupply = 0.0;
      rt.recordEvent("squad: strike force depleted (<5 supply), regrouping at guard point");
    }

    // 4) Order reserveUnits to guard the expansion / choke point (or intercept nearby threats).
    if (!reserveUnits.empty())
    {
      BWAPI::Position homeThreat = BWAPI::Positions::None;
      double bestTd = 1e18;
      for (size_t i = 0; i < b.visibleEnemyPos.size(); ++i)
      {
        const BWAPI::Position& ep = b.visibleEnemyPos[i];
        bool nearHome = (ep.getDistance(guardPos) <= 22.0 * 32.0);
        if (!nearHome)
        {
          for (size_t k = 0; k < b.ownDepotPos.size(); ++k)
          {
            if (ep.getDistance(b.ownDepotPos[k]) <= 22.0 * 32.0) { nearHome = true; break; }
          }
        }
        if (!nearHome) continue;
        const double d = ep.getDistance(guardPos);
        if (d < bestTd) { bestTd = d; homeThreat = ep; }
      }
      if (homeThreat.isValid())
      {
        issueBatchedCombatMove(rt, reserveUnits, homeThreat, false);
      }
      else if (guardPos.isValid())
      {
        std::vector<BWAPI::Unit> staging;
        staging.reserve(reserveUnits.size());
        for (size_t i = 0; i < reserveUnits.size(); ++i)
        {
          if (reserveUnits[i]->getDistance(guardPos) > 5.0 * 32.0)
            staging.push_back(reserveUnits[i]);
        }
        issueBatchedCombatMove(rt, staging, guardPos, false);
      }
    }

    // 5) Order forward strikeUnits with high-ground cohesion staging & flank waypoints.
    if (!strikeUnits.empty() && strikeCenter.isValid())
    {
      BWAPI::Position attackTarget = target;
      const BWAPI::Position nearEnemy = nearestVisibleEnemyPos(b, strikeCenter);
      if (nearEnemy.isValid() && nearEnemy.getDistance(strikeCenter) <= 18.0 * 32.0)
      {
        attackTarget = nearEnemy;
        rt.attackSweepValid_ = false;
        rt.attackSearching_ = false;
      }
      else
      {
        const BWAPI::Position baseT = target;
        if (!rt.attackSearching_ && strikeCenter.getDistance(baseT) <= 8.0 * 32.0)
          rt.attackSearching_ = true;

        if (rt.attackSearching_)
        {
          if (rt.attackSweepValid_ && rt.attackSweep_.isValid() &&
              strikeCenter.getDistance(rt.attackSweep_) <= 4.0 * 32.0)
          {
            rt.attackVisited_.push_back(rt.attackSweep_);
            rt.attackSweepValid_ = false;
          }
          if (!rt.attackSweepValid_ || !rt.attackSweep_.isValid())
          {
            BWAPI::Position sweep = BWAPI::Positions::None;
            double bestD = 1e18;
            for (size_t i = 0; i < b.allStartLocations.size(); ++i)
            {
              const BWAPI::TilePosition& tp = b.allStartLocations[i];
              if (!tp.isValid()) continue;
              if (tileDist(tp, b.selfBase) < 12.0) continue;
              if (b.allyExists && b.allyBase.isValid() && tileDist(tp, b.allyBase) < 12.0) continue;
              const BWAPI::Position c = baseCenter(tp);
              if (c.getDistance(baseT) < 10.0 * 32.0) continue;
              if (isVisitedPos(rt, c)) continue;
              const double d = strikeCenter.getDistance(c);
              if (d < bestD) { bestD = d; sweep = c; }
            }
            if (!sweep.isValid())
            {
              for (size_t i = 0; i < b.mineralSpots.size(); ++i)
              {
                const PlayerState::MineralSpot& ms = b.mineralSpots[i];
                if (!ms.tile.isValid()) continue;
                if (tileDist(ms.tile, b.selfBase) < 14.0) continue;
                if (b.allyExists && b.allyBase.isValid() && tileDist(ms.tile, b.allyBase) < 14.0) continue;
                const BWAPI::Position& mp = ms.pos;
                if (mp.getDistance(baseT) < 12.0 * 32.0) continue;
                if (isVisitedPos(rt, mp)) continue;
                const double d = strikeCenter.getDistance(mp);
                if (d < bestD) { bestD = d; sweep = mp; }
              }
            }
            if (sweep.isValid())
            {
              rt.attackSweep_ = sweep;
              rt.attackSweepValid_ = true;
              const std::string key = "attack:sweep:" + std::to_string(sweep.x) + "," + std::to_string(sweep.y);
              rt.logOnce(key, "exec: nothing at attack target, sweeping to (" + std::to_string(sweep.x) + "," +
                                  std::to_string(sweep.y) + ")");
            }
            else
            {
              rt.attackVisited_.clear();
            }
          }
          if (rt.attackSweepValid_ && rt.attackSweep_.isValid()) attackTarget = rt.attackSweep_;
        }
      }

      // Compute strike cohesion metrics.
      int inCluster = 0;
      double maxDist = 0.0;
      for (size_t i = 0; i < strikeUnits.size(); ++i)
      {
        const double d = strikeUnits[i]->getDistance(strikeCenter);
        if (d <= 10.0 * 32.0) ++inCluster;
        if (d > maxDist) maxDist = d;
      }
      const double inClusterRatio = static_cast<double>(inCluster) / static_cast<double>(strikeUnits.size());
      const double distToTarget = strikeCenter.getDistance(attackTarget);
      const bool enemyClose = nearEnemy.isValid() && nearEnemy.getDistance(strikeCenter) <= 13.0 * 32.0;

      if (enemyClose)
      {
        rt.strikePhase_ = StrikePhase::Assault;
      }
      else if (rt.strikePhase_ == StrikePhase::Rally)
      {
        if (inClusterRatio >= 0.75 || frame >= rt.strikeRegroupUntilFrame_)
          rt.strikePhase_ = (distToTarget <= 22.0 * 32.0) ? StrikePhase::Assault : StrikePhase::Advance;
      }
      else if (rt.strikePhase_ == StrikePhase::Advance)
      {
        if (distToTarget <= 22.0 * 32.0 && distToTarget >= 12.0 * 32.0 &&
            inClusterRatio < 0.78 && frame >= rt.strikeNextRegroupFrame_)
        {
          rt.strikeRallyPos_ = findBestHighGroundPos(strikeCenter, attackTarget, 0, 7, rt.strikeFlankSign_, 5);
          rt.strikePhase_ = StrikePhase::Rally;
          rt.strikeRegroupUntilFrame_ = frame + 120;
          rt.strikeNextRegroupFrame_ = frame + 300;
          rt.recordEvent("squad: staging on high ground before assault");
        }
        else if (distToTarget > 22.0 * 32.0 && inClusterRatio < 0.65 &&
                 maxDist > 13.0 * 32.0 && frame >= rt.strikeNextRegroupFrame_)
        {
          rt.strikeRallyPos_ = findBestHighGroundPos(strikeCenter, attackTarget, 0, 6, rt.strikeFlankSign_, 4);
          rt.strikePhase_ = StrikePhase::Rally;
          rt.strikeRegroupUntilFrame_ = frame + 144;
          rt.strikeNextRegroupFrame_ = frame + 360;
          rt.recordEvent("squad: regrouping stretched army on high ground");
        }
        else if (distToTarget < 13.0 * 32.0)
        {
          rt.strikePhase_ = StrikePhase::Assault;
        }
      }
      else if (rt.strikePhase_ == StrikePhase::Assault)
      {
        if (distToTarget > 26.0 * 32.0 && !enemyClose)
          rt.strikePhase_ = StrikePhase::Advance;
      }

      if (rt.strikePhase_ == StrikePhase::Rally && rt.strikeRallyPos_.isValid())
      {
        std::vector<BWAPI::Unit> toRally;
        toRally.reserve(strikeUnits.size());
        for (size_t i = 0; i < strikeUnits.size(); ++i)
        {
          if (strikeUnits[i]->getDistance(rt.strikeRallyPos_) > 4.5 * 32.0)
            toRally.push_back(strikeUnits[i]);
        }
        issueBatchedCombatMove(rt, toRally, rt.strikeRallyPos_, false);
      }
      else if (rt.strikePhase_ == StrikePhase::Advance && distToTarget > 20.0 * 32.0)
      {
        const double vx = static_cast<double>(attackTarget.x - strikeCenter.x);
        const double vy = static_cast<double>(attackTarget.y - strikeCenter.y);
        const double vl = std::sqrt(vx * vx + vy * vy);
        BWAPI::Position waypoint = attackTarget;
        if (vl > 32.0)
        {
          const int mw = BWAPI::Broodwar->mapWidth() * 32;
          const int mh = BWAPI::Broodwar->mapHeight() * 32;
          const int wx = std::max(64, std::min(mw - 64, strikeCenter.x + static_cast<int>((vx / vl) * (14.0 * 32.0))));
          const int wy = std::max(64, std::min(mh - 64, strikeCenter.y + static_cast<int>((vy / vl) * (14.0 * 32.0))));
          const BWAPI::Position stepCenter(wx, wy);
          const BWAPI::Position hg = findBestHighGroundPos(stepCenter, attackTarget, 0, 5, rt.strikeFlankSign_, 4);
          if (hg.isValid()) waypoint = hg;
        }
        issueBatchedCombatMove(rt, strikeUnits, waypoint, false);
      }
      else
      {
        issueBatchedCombatMove(rt, strikeUnits, attackTarget, false);
      }
    }

    rt.lastStrikeSupply_ = strikeSupply;
    rt.lastReserveSupply_ = reserveSupply;
    return;
  }

  const BWAPI::Position armyCenter = b.armyCenter;
  if (kind == "assist")
  {
    const BWAPI::Position enemyPos = nearestVisibleEnemyPos(b, target);
    if (enemyPos.isValid() && enemyPos.getDistance(target) <= 16.0 * 32.0) target = enemyPos;
    rt.lastStrikeSupply_ = b.armySupply;
    rt.lastReserveSupply_ = 0.0;
    issueBatchedCombatMove(rt, army, target, false);
    return;
  }

  if (kind == "defend")
  {
    BWAPI::Position threatPos = BWAPI::Positions::None;
    int bestThreatDist = 0x7fffffff;

    for (size_t i = 0; i < b.visibleEnemyPos.size(); ++i)
    {
      const BWAPI::Position& ep = b.visibleEnemyPos[i];
      bool nearProtected = false;
      if (o.target == "selfBase")
      {
        if (!b.ownDepotPos.empty())
        {
          for (size_t k = 0; k < b.ownDepotPos.size(); ++k)
          {
            if (ep.getDistance(b.ownDepotPos[k]) <= 32.0 * 32.0) { nearProtected = true; break; }
          }
        }
        else if (ep.getDistance(target) <= 32.0 * 32.0)
        {
          nearProtected = true;
        }
        if (!nearProtected && b.lastDamagedSelfPosValid && (b.seconds - b.lastDamagedSelf) <= 8.0 &&
            ep.getDistance(b.lastDamagedSelfPos) <= 20.0 * 32.0)
        {
          nearProtected = true;
        }
      }
      else if (ep.getDistance(target) <= 32.0 * 32.0)
      {
        nearProtected = true;
      }
      if (!nearProtected) continue;
      const int d = static_cast<int>(ep.getDistance(armyCenter));
      if (d < bestThreatDist)
      {
        bestThreatDist = d;
        threatPos = ep;
      }
    }

    if (threatPos.isValid())
    {
      rt.defendAnchor_ = threatPos;
      rt.defendAnchorUntilFrame_ = frame + 120;
      target = threatPos;
    }
    else if (o.target == "selfBase" && b.lastDamagedSelfPosValid && (b.seconds - b.lastDamagedSelf) <= 6.0)
    {
      rt.defendAnchor_ = b.lastDamagedSelfPos;
      rt.defendAnchorUntilFrame_ = frame + 120;
      target = b.lastDamagedSelfPos;
    }
    else if (rt.defendAnchor_.isValid() && frame < rt.defendAnchorUntilFrame_)
    {
      if (armyCenter.getDistance(rt.defendAnchor_) <= 4.0 * 32.0)
        rt.defendAnchorUntilFrame_ = 0;
      else
        target = rt.defendAnchor_;
    }

    const bool activeDefense = threatPos.isValid() ||
                               (rt.defendAnchor_.isValid() && frame < rt.defendAnchorUntilFrame_);
    if (!activeDefense && o.target == "selfBase" && b.selfBase.isValid())
    {
      rt.strikeSquadIds_.clear();
      rt.strikePhase_ = StrikePhase::Idle;
      rt.lastStrikeSupply_ = 0.0;
      rt.lastReserveSupply_ = b.armySupply;
      const BWAPI::Position stagePos = guardPos.isValid() ? guardPos : target;
      std::vector<BWAPI::Unit> staging;
      staging.reserve(army.size());
      for (size_t i = 0; i < army.size(); ++i)
      {
        if (army[i]->getDistance(stagePos) > 5.0 * 32.0)
          staging.push_back(army[i]);
      }
      issueBatchedCombatMove(rt, staging, stagePos, false);
      return;
    }

    // If home/expansion is raided while a strong reserve force is already present, let reserve
    // clear the raid locally instead of dragging a far-forward strike force all the way back.
    if (activeDefense && o.target == "selfBase" && !strikeUnits.empty() && !reserveUnits.empty())
    {
      const double strikeSupply = sumSupply(strikeUnits);
      const double reserveSupply = sumSupply(reserveUnits);
      const BWAPI::Position strikeCenter = centerOfUnits(strikeUnits);
      if (reserveSupply >= std::max(10.0, b.enemyArmySupplyVisible * 1.3) &&
          strikeSupply >= 8.0 &&
          strikeCenter.isValid() &&
          strikeCenter.getDistance(baseCenter(b.selfBase)) > 26.0 * 32.0)
      {
        rt.lastStrikeSupply_ = strikeSupply;
        rt.lastReserveSupply_ = reserveSupply;
        issueBatchedCombatMove(rt, reserveUnits, target, false);
        return;
      }
    }

    rt.strikeSquadIds_.clear();
    rt.strikePhase_ = StrikePhase::Idle;
    rt.lastStrikeSupply_ = 0.0;
    rt.lastReserveSupply_ = b.armySupply;
    issueBatchedCombatMove(rt, army, target, false);
    return;
  }

  if (!target.isValid()) return;
  const bool forceMove = (kind == "follow");
  rt.lastStrikeSupply_ = b.armySupply;
  rt.lastReserveSupply_ = 0.0;
  issueBatchedCombatMove(rt, army, target, forceMove);
}

}  // namespace scai
