#include "Executor.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <vector>

#include "PlacementUtil.h"

namespace murphy
{
using namespace placement;

// Demand handlers are free functions (see note in Executor.h).
bool tryExecute(Runtime& rt, const Demand& d, int reserveM, int reserveG);
bool tryBuildStructure(Runtime& rt, const Demand& d);
bool tryTrain(Runtime& rt, const Demand& d, int reserveM, int reserveG);
bool tryAssignGas(Runtime& rt, const Demand& d);
bool tryResearch(Runtime& rt, const Demand& d);
void issueCombatMove(BWAPI::Player self, BWAPI::Unit u, const BWAPI::Position& target, bool forceMove);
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

  // Race-specialized base maintenance & unit micro (every 12 frames).
  if (frame % 12 == 0)
  {
    rt.raceStrategy().maintainBase(rt);
    rt.raceStrategy().microSpecialUnits(rt);
  }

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
      u->returnCargo();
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
      u->gather(pick);
      assignedCount[pick->getID()] += 1;
    }
    else if (rt.bb().selfBase.isValid())
    {
      u->move(baseCenter(rt.bb().selfBase));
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
  const bool applyReserve = !(type.isWorker() && rt.bb().workers < 8);
  const int effMinerals = self->minerals() - (applyReserve ? reserveM : 0);
  const int effGas = self->gas() - (applyReserve ? reserveG : 0);
  if (effMinerals < type.mineralPrice() || effGas < type.gasPrice()) return false;
  if (type.isWorker() && BWAPI::Broodwar->getFrameCount() - rt.lastWorkerTrainFrame_ < 12) return false;
  if (type.supplyRequired() > 0 && self->supplyUsed() + type.supplyRequired() > self->supplyTotal()) return false;
  if (!rt.prereqsMet(type)) return false;

  const BWAPI::UnitType producer = type.whatBuilds().first;
  if (!producer.isValid() || producer == BWAPI::UnitTypes::Unknown || producer == BWAPI::UnitTypes::None) return false;

  for (auto& u : self->getUnits())
  {
    if (!u || !u->exists()) continue;
    if (u->getType() != producer || !u->isCompleted()) continue;
    if (u->isConstructing() || u->isTraining()) continue;
    if (u->train(type))
    {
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
  if (!canAfford(self, type)) return false;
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

  // Pick a builder worker: prefer an idle worker, otherwise one gathering minerals/gas.
  const BWAPI::Position targetPos(target);
  BWAPI::Unit worker = nullptr;
  int bestScore = 0x7fffffff;
  for (auto& u : self->getUnits())
  {
    if (!u || !u->exists()) continue;
    if (!u->getType().isWorker() || !u->isCompleted() || u->isConstructing()) continue;
    if (isWorkerReserved(rt, u->getID())) continue;
    const bool available = u->isIdle() || u->isGatheringMinerals() || u->isGatheringGas() ||
                           u->isCarryingMinerals() || u->isCarryingGas();
    if (!available) continue;
    int score = u->getDistance(targetPos);
    if (u->isIdle()) score -= 100000;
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

  // Reveal unexplored expansion sites before issuing build() to avoid Unbuildable_Location.
  if (d.placement == BuildPlacement::Expansion && !BWAPI::Broodwar->isExplored(target))
  {
    const int frame = BWAPI::Broodwar->getFrameCount();
    if (frame - rt.expandScoutFrame_ >= 360)
    {
      rt.expandScoutFrame_ = frame;
      worker->move(tileToCenter(target, type.tileWidth(), type.tileHeight()));
      rt.logOnce("expand:scout:" + std::to_string(target.x) + "," + std::to_string(target.y),
                 "exec: scouting unexplored expansion site (" + std::to_string(target.x) + "," + std::to_string(target.y) + ")");
      rt.recordEvent("cmd: scout expansion (" + std::to_string(target.x) + "," + std::to_string(target.y) +
                     ") by worker#" + std::to_string(worker->getID()));
    }
    return true;
  }

  if (worker->build(type, target))
  {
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
  if (worker->gather(nearest))
  {
    rt.recordEvent("cmd: assign gas worker#" + std::to_string(worker->getID()));
    return true;
  }
  return false;
}

bool tryResearch(Runtime& rt, const Demand& d)
{
  BWAPI::Player self = BWAPI::Broodwar->self();
  if (!self) return false;

  if (d.tech != BWAPI::TechTypes::None && d.tech != BWAPI::TechTypes::Unknown)
  {
    if (self->hasResearched(d.tech) || self->isResearching(d.tech)) return true;
    if (self->minerals() < d.tech.mineralPrice() || self->gas() < d.tech.gasPrice()) return false;
    const BWAPI::UnitType producer = d.tech.whatResearches();
    if (!producer.isValid()) return false;
    for (auto& u : self->getUnits())
    {
      if (!u || !u->exists()) continue;
      if (u->getType() != producer || !u->isCompleted()) continue;
      if (!u->isIdle()) continue;
      if (u->research(d.tech)) { rt.recordEvent("cmd: research " + d.label); return true; }
      rt.recordEvent("fail: research " + d.label + " err=" + BWAPI::Broodwar->getLastError().c_str());
    }
    return false;
  }

  if (d.upgrade != BWAPI::UpgradeTypes::None && d.upgrade != BWAPI::UpgradeTypes::Unknown)
  {
    if (self->getUpgradeLevel(d.upgrade) > 0 || self->isUpgrading(d.upgrade)) return true;
    const int lvl = self->getUpgradeLevel(d.upgrade) + 1;
    if (self->minerals() < d.upgrade.mineralPrice(lvl) || self->gas() < d.upgrade.gasPrice(lvl)) return false;
    const BWAPI::UnitType producer = d.upgrade.whatUpgrades();
    if (!producer.isValid()) return false;
    for (auto& u : self->getUnits())
    {
      if (!u || !u->exists()) continue;
      if (u->getType() != producer || !u->isCompleted()) continue;
      if (!u->isIdle()) continue;
      if (u->upgrade(d.upgrade)) { rt.recordEvent("cmd: research " + d.label); return true; }
      rt.recordEvent("fail: research " + d.label + " err=" + BWAPI::Broodwar->getLastError().c_str());
    }
    return false;
  }
  return true;
}

// Issues a decisive, non-jittery move or attack-move to a single combat unit.
// Never cancels an active attack frame, interrupts a unit already engaging an enemy in range,
// interrupts a Medic actively healing, moves a sieged Tank / burrowed Lurker, or re-spams
// AttackMove toward the same target area.
void issueCombatMove(BWAPI::Player self, BWAPI::Unit u, const BWAPI::Position& target, bool forceMove)
{
  if (!u || !u->exists() || !target.isValid()) return;
  if (u->isSieged() || u->isBurrowed()) return;
  if (u->isAttackFrame() || u->isStartingAttack()) return;

  const BWAPI::Order ord = u->getOrder();
  if (ord == BWAPI::Orders::MedicHeal) return;

  if (forceMove)
  {
    if (u->getDistance(target) <= 3 * 32) return;
    const BWAPI::Position otp = u->getOrderTargetPosition();
    if (ord == BWAPI::Orders::Move && otp.isValid() && otp.getDistance(target) <= 3 * 32) return;
    u->move(target);
    return;
  }

  if (u->isAttacking() || ord == BWAPI::Orders::AttackUnit)
  {
    BWAPI::Unit ot = u->getOrderTarget();
    if (ot && ot->exists() && ot->getPlayer() != self &&
        (u->isInWeaponRange(ot) || u->getDistance(ot) <= 10 * 32))
      return;
  }

  if (ord == BWAPI::Orders::AttackMove || ord == BWAPI::Orders::HealMove)
  {
    const BWAPI::Position otp = u->getOrderTargetPosition();
    if (otp.isValid() && otp.getDistance(target) <= 5 * 32) return;
  }

  if (u->isIdle() && u->getDistance(target) <= 2 * 32) return;

  u->attack(target);
}

void issueArmyOrder(Runtime& rt, const Order& o)
{
  BWAPI::Player self = BWAPI::Broodwar->self();
  if (!self) return;
  PlayerState& b = rt.bb();
  const std::string& kind = o.kind;
  if (kind.empty() || kind == "none") return;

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
        u->move(target);
        break;
      }
    }
    return;
  }

  if (army.empty() || !b.armyCenterValid) return;
  const BWAPI::Position armyCenter = b.armyCenter;

  if (kind == "attack")
  {
    const BWAPI::Position enemyPos = nearestVisibleEnemyPos(b, armyCenter);
    if (enemyPos.isValid())
    {
      target = enemyPos;
      rt.attackSweepValid_ = false;
      rt.attackSearching_ = false;
    }
    else
    {
      const BWAPI::Position baseT = target;
      if (!rt.attackSearching_ && armyCenter.getDistance(baseT) <= 8.0 * 32.0)
        rt.attackSearching_ = true;

      if (rt.attackSearching_)
      {
        if (rt.attackSweepValid_ && rt.attackSweep_.isValid() &&
            armyCenter.getDistance(rt.attackSweep_) <= 4.0 * 32.0)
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
            const double d = armyCenter.getDistance(c);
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
              const double d = armyCenter.getDistance(mp);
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
        if (rt.attackSweepValid_ && rt.attackSweep_.isValid()) target = rt.attackSweep_;
      }
    }
  }
  else if (kind == "assist")
  {
    const BWAPI::Position enemyPos = nearestVisibleEnemyPos(b, target);
    if (enemyPos.isValid() && enemyPos.getDistance(target) <= 16.0 * 32.0) target = enemyPos;
  }
  else if (kind == "defend")
  {
    const int frame = BWAPI::Broodwar->getFrameCount();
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
        const double vx = target.x - mx;
        const double vy = target.y - my;
        const double vl = std::sqrt(vx * vx + vy * vy);
        if (vl > 16.0)
        {
          const int sx = std::max(64, std::min(BWAPI::Broodwar->mapWidth() * 32 - 64,
                                               static_cast<int>(target.x + (vx / vl) * (7.0 * 32.0))));
          const int sy = std::max(64, std::min(BWAPI::Broodwar->mapHeight() * 32 - 64,
                                               static_cast<int>(target.y + (vy / vl) * (7.0 * 32.0))));
          const BWAPI::Position stage(sx, sy);
          if (stage.isValid() && BWAPI::Broodwar->hasPath(target, stage)) target = stage;
        }
      }
      for (size_t i = 0; i < army.size(); ++i)
      {
        if (army[i]->getDistance(target) > 5.0 * 32.0)
          issueCombatMove(self, army[i], target, false);
      }
      return;
    }
  }

  if (!target.isValid()) return;
  const bool forceMove = (kind == "follow");
  for (size_t i = 0; i < army.size(); ++i)
    issueCombatMove(self, army[i], target, forceMove);
}

}  // namespace murphy
