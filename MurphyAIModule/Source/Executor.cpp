#include "Executor.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <vector>

namespace murphy
{
// Demand handlers are free functions (see note in Executor.h).
bool tryExecute(Runtime& rt, const Demand& d);
bool tryBuildStructure(Runtime& rt, const Demand& d);
bool tryTrain(Runtime& rt, const Demand& d);
bool tryAssignGas(Runtime& rt, const Demand& d);
bool tryResearch(Runtime& rt, const Demand& d);
void issueArmyOrder(Runtime& rt, const Order& o);
void manageWorkers(Runtime& rt);
bool isWorkerReserved(const Runtime& rt, int workerId);

namespace
{
const int kActionGap = 2;   // frames between two execution attempts of the same demand
const int kFailGap = 24;    // frames before retrying a demand whose execution failed (1 second)
const int kOrderGap = 12;   // frames between two army order re-issues

bool isCombat(const BWAPI::UnitType& t)
{
  if (!t.isValid()) return false;
  if (t == BWAPI::UnitTypes::Unknown || t == BWAPI::UnitTypes::None) return false;
  if (t.isWorker() || t.isBuilding() || t.isAddon() || t.isBeacon() || t.isSpecialBuilding()) return false;
  if (t.supplyRequired() <= 0) return false;
  return true;
}

double tileDist(const BWAPI::TilePosition& a, const BWAPI::TilePosition& b)
{
  const double dx = static_cast<double>(a.x - b.x);
  const double dy = static_cast<double>(a.y - b.y);
  return std::sqrt(dx * dx + dy * dy);
}

BWAPI::Position tileToCenter(const BWAPI::TilePosition& tp, int wTiles, int hTiles)
{
  BWAPI::Position p(tp);
  p.x += (wTiles * 32) / 2;
  p.y += (hTiles * 32) / 2;
  return p;
}

BWAPI::Position baseCenter(const BWAPI::TilePosition& tp)
{
  return tileToCenter(tp, 4, 3);
}

bool canAfford(BWAPI::Player self, BWAPI::UnitType t)
{
  return self->minerals() >= t.mineralPrice() && self->gas() >= t.gasPrice();
}

bool supplyOk(BWAPI::Player self, BWAPI::UnitType t)
{
  const int req = t.supplyRequired();
  if (req <= 0) return true;
  return self->supplyUsed() + req <= self->supplyTotal();
}

// Rectangle overlap test on tile grids ([x0,x1) x [y0,y1)).
bool rectsOverlap(int ax0, int ay0, int ax1, int ay1, int bx0, int by0, int bx1, int by1)
{
  return ax0 < bx1 && bx0 < ax1 && ay0 < by1 && by0 < ay1;
}

// True if the candidate footprint touches (within 1 tile) any pending construction reservation,
// so two workers never head to overlapping sites (whatever the building types are).
bool overlapsPending(const Runtime& rt, const BWAPI::TilePosition& tile, const BWAPI::UnitType& type)
{
  const int w = type.tileWidth();
  const int h = type.tileHeight();
  for (size_t i = 0; i < rt.pendingBuilds_.size(); ++i)
  {
    const Runtime::PendingBuild& pb = rt.pendingBuilds_[i];
    if (!pb.tile.isValid()) continue;
    const int pw = pb.type.tileWidth();
    const int ph = pb.type.tileHeight();
    if (rectsOverlap(pb.tile.x - 1, pb.tile.y - 1, pb.tile.x + pw + 1, pb.tile.y + ph + 1,
                     tile.x, tile.y, tile.x + w, tile.y + h)) return true;
  }
  return false;
}

// The single gate every build site must pass before a worker is dispatched:
//   - not recently blacklisted,
//   - footprint terrain/buildable/units free (Runtime::isFootprintFree),
//   - no overlap with an already reserved construction site.
bool placementReady(const Runtime& rt, const BWAPI::TilePosition& tile, const BWAPI::UnitType& type, bool isRefinery)
{
  if (!tile.isValid()) return false;
  if (rt.isTileBlocked(tile)) return false;
  if (!rt.isFootprintFree(tile, type, isRefinery)) return false;
  return !overlapsPending(rt, tile, type);
}

// Picks a build tile close to the main base AND close to the mineral line ("矿周边"), skipping
// tiles occupied by any unit / terrain blocked / reserved. Candidates are sorted by score and
// the first fully valid one wins; the corridor between the base and the minerals stays clear.
BWAPI::TilePosition findNearBaseTile(const Runtime& rt, const BWAPI::TilePosition& base, const BWAPI::UnitType& type)
{
  if (!base.isValid()) return BWAPI::TilePositions::None;
  const PlayerState& st = rt.bb();
  double mx = static_cast<double>(base.x), my = static_cast<double>(base.y);
  int n = 0;
  double sx = 0.0, sy = 0.0;
  for (size_t i = 0; i < st.mineralSpots.size(); ++i)
  {
    if (tileDist(st.mineralSpots[i].tile, base) <= 12.0)
    {
      sx += st.mineralSpots[i].tile.x;
      sy += st.mineralSpots[i].tile.y;
      ++n;
    }
  }
  if (n > 0) { mx = sx / n; my = sy / n; }
  const double segX = mx - base.x, segY = my - base.y;
  const double segLen2 = segX * segX + segY * segY;

  struct Cand { BWAPI::TilePosition tp; double score; };
  std::vector<Cand> cands;
  const int R = 11;
  for (int dy = -R; dy <= R; ++dy)
  {
    for (int dx = -R; dx <= R; ++dx)
    {
      const BWAPI::TilePosition t(base.x + dx, base.y + dy);
      const double db = tileDist(t, base);
      if (db < 2.5 || db > static_cast<double>(R)) continue;
      // keep the base -> minerals corridor clear so mineral workers are not walled in
      if (n > 0 && segLen2 > 9.0)
      {
        const double px = t.x - base.x, py = t.y - base.y;
        const double tt = (px * segX + py * segY) / segLen2;
        if (tt > 0.05 && tt < 0.95)
        {
          const double qx = px - tt * segX, qy = py - tt * segY;
          if (std::sqrt(qx * qx + qy * qy) < 2.0) continue;
        }
      }
      const double dm = std::sqrt((t.x - mx) * (t.x - mx) + (t.y - my) * (t.y - my));
      // closest to the base first; near the mineral line wins ties ("build around the minerals")
      cands.push_back(Cand{ t, db + dm * 0.45 });
    }
  }
  std::sort(cands.begin(), cands.end(), [](const Cand& a, const Cand& b) { return a.score < b.score; });
  for (size_t i = 0; i < cands.size(); ++i)
    if (placementReady(rt, cands[i].tp, type, false)) return cands[i].tp;
  return BWAPI::TilePositions::None;
}

// Nearest geyser near our main base whose footprint is free (geyser itself allowed).
BWAPI::TilePosition findGeyserTileForBuild(const Runtime& rt, const BWAPI::TilePosition& base, const BWAPI::UnitType& refType)
{
  if (!base.isValid()) return BWAPI::TilePositions::None;
  struct Cand { BWAPI::TilePosition tp; double d; };
  std::vector<Cand> cands;
  const BWAPI::Unitset& geysers = BWAPI::Broodwar->getStaticGeysers();
  for (auto& g : geysers)
  {
    if (!g || !g->exists()) continue;
    const BWAPI::TilePosition gt = g->getTilePosition();
    if (!gt.isValid()) continue;
    const double d = tileDist(gt, base);
    if (d > 20.0) continue;
    cands.push_back(Cand{ gt, d });
  }
  std::sort(cands.begin(), cands.end(), [](const Cand& a, const Cand& b) { return a.d < b.d; });
  for (size_t i = 0; i < cands.size(); ++i)
    if (placementReady(rt, cands[i].tp, refType, true)) return cands[i].tp;
  return BWAPI::TilePositions::None;
}

// Resumes own construction sites that were left incomplete without a builder (Terran SCV was
// pulled away / order cancelled). Without this a half-built Supply Depot or Engineering Bay
// keeps countOwn(includePending=true) > countDone forever, so the demand is considered
// "already satisfied" and supply / tech progression stalls silently.
void resumeAbandonedBuildings(Runtime& rt, std::map<int, int>& tried)
{
  BWAPI::Player self = BWAPI::Broodwar->self();
  if (!self) return;
  if (!(self->getRace() == BWAPI::Races::Terran)) return;  // only Terran needs a builder to resume
  const int frame = BWAPI::Broodwar->getFrameCount();
  const std::vector<BWAPI::Unit>& list = rt.bb().unfinishedBuildings;
  for (size_t i = 0; i < list.size(); ++i)
  {
    BWAPI::Unit b = list[i];
    if (!b || !b->exists() || b->isCompleted()) continue;
    BWAPI::Unit bu = b->getBuildUnit();
    if (bu && bu->exists() && bu->isConstructing()) continue;  // already being built
    const int id = b->getID();
    const std::map<int, int>::iterator it = tried.find(id);
    if (it != tried.end() && frame - it->second < 120) continue;  // retry at most every 5s
    BWAPI::Unit worker = nullptr;
    int best = 0x7fffffff;
    for (auto& u : self->getUnits())
    {
      if (!u || !u->exists()) continue;
      if (!u->getType().isWorker() || !u->isCompleted() || u->isConstructing()) continue;
      if (isWorkerReserved(rt, u->getID())) continue;
      if (u->isGatheringGas() || u->isCarryingGas()) continue;
      const bool avail = u->isIdle() || u->isGatheringMinerals() || u->isCarryingMinerals();
      if (!avail) continue;
      int d = u->getDistance(b);
      if (u->isIdle()) d -= 100000;
      if (d < best) { best = d; worker = u; }
    }
    if (!worker) continue;
    tried[id] = frame;
    bool ok = worker->rightClick(b);
    if (!ok) ok = worker->repair(b);
    if (ok)
    {
      rt.logOnce("resume:" + std::to_string(id),
                 "exec: resuming construction of " + b->getType().getName() + " at (" +
                 std::to_string(b->getTilePosition().x) + "," + std::to_string(b->getTilePosition().y) + ")");
      rt.recordEvent("cmd: worker#" + std::to_string(worker->getID()) + " resume " + b->getType().getName() +
                     " at (" + std::to_string(b->getTilePosition().x) + "," + std::to_string(b->getTilePosition().y) + ")");
    }
  }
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
  resumeTriedFrame_.clear();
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

  // Run every demand channel independently (train / build / expand / research / worker).
  for (int ch = 0; ch < ChCount; ++ch)
  {
    if (!hasDemand_[ch] || frame < nextActionFrame_[ch]) continue;
    if (tryExecute(rt, demand_[ch]))
    {
      hasDemand_[ch] = false;
      demand_[ch] = Demand();
      nextActionFrame_[ch] = frame + kActionGap;
    }
    else
    {
      // Failed attempt: back off instead of hammering the game every 2 frames
      // (expensive operations like expansion site search would otherwise stutter).
      nextActionFrame_[ch] = frame + kFailGap;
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

  // Resume own half-built structures that lost their builder (e.g. canceled SCV order), so they
  // complete instead of permanently inflating countOwn(type, includePending=true) and stalling
  // supply / tech demands.
  if (frame % 12 == 0) resumeAbandonedBuildings(rt, resumeTriedFrame_);

  // Keep idle workers mining (every 6 frames).
  if (frame % 6 == 0) manageWorkers(rt);
}

// Assigns every idle worker to the closest mineral field (or returns cargo first).
void manageWorkers(Runtime& rt)
{
  BWAPI::Player self = BWAPI::Broodwar->self();
  if (!self) return;

  for (auto& u : self->getUnits())
  {
    if (!u || !u->exists()) continue;
    if (!u->getType().isWorker()) continue;
    if (!u->isCompleted() || u->isConstructing()) continue;
    if (isWorkerReserved(rt, u->getID())) continue;  // heading to a construction site
    // Leave gas workers alone.
    if (u->isGatheringGas() || u->isCarryingGas()) continue;
    if (!u->isIdle()) continue;

    if (u->isCarryingMinerals())
    {
      u->returnCargo();
      continue;
    }
    const BWAPI::Unit mineral = u->getClosestUnit(BWAPI::Filter::IsMineralField, 384);
    if (mineral) u->gather(mineral);
  }
}

bool tryExecute(Runtime& rt, const Demand& d)
{
  switch (d.kind)
  {
    case DemandKind::BuildStructure: return tryBuildStructure(rt, d);
    case DemandKind::TrainUnit:      return tryTrain(rt, d);
    case DemandKind::AssignGas:      return tryAssignGas(rt, d);
    case DemandKind::Research:       return tryResearch(rt, d);
    default:                         return true;
  }
}

bool tryTrain(Runtime& rt, const Demand& d)
{
  BWAPI::Player self = BWAPI::Broodwar->self();
  if (!self) return false;
  const BWAPI::UnitType type = d.unit;
  if (!type.isValid() || type == BWAPI::UnitTypes::Unknown || type == BWAPI::UnitTypes::None) return false;
  if (!canAfford(self, type)) return false;
  if (!supplyOk(self, type)) return false;
  if (!rt.prereqsMet(type)) return false;

  const BWAPI::UnitType producer = type.whatBuilds().first;
  if (!producer.isValid() || producer == BWAPI::UnitTypes::Unknown || producer == BWAPI::UnitTypes::None) return false;

  for (auto& u : self->getUnits())
  {
    if (!u || !u->exists()) continue;
    if (u->getType() != producer) continue;
    if (!u->isCompleted()) continue;
    if (producer == BWAPI::UnitTypes::Zerg_Larva)
    {
      if (u->train(type)) { rt.recordEvent("cmd: train " + type.getName()); return true; }
      continue;
    }
    if (u->isConstructing()) continue;
    if (u->isTraining()) continue;
    if (u->train(type)) { rt.recordEvent("cmd: train " + type.getName()); return true; }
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

  const bool isRefinery = (d.placement == BuildPlacement::Geyser);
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
    // Candidate sites are computed by the Sampler into the read-only PlayerState
    // (expansionSites, cached ~7s). Every candidate is re-validated right before use:
    // not blacklisted, footprint free of units/terrain, no pending reservation overlapping.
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
    // Near the main base: pick the valid tile closest to the base AND the mineral line.
    if (!mainBase.isValid()) return false;
    target = findNearBaseTile(rt, mainBase, type);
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
    if (isWorkerReserved(rt, u->getID())) continue;  // already heading to another site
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

  if (worker->build(type, target))
  {
    // Reserve the worker + site until the structure actually appears (see sample()).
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
  // Remember the failure: blacklist this tile for 10s and cool this demand for 2.5s so other
  // build items in the same channel can still proceed.
  rt.blockBuildAttempt(d.label, target, BWAPI::Broodwar->getFrameCount());
  if (d.placement == BuildPlacement::Expansion)
    rt.invalidateExpansionSites(BWAPI::Broodwar->getFrameCount());  // site did not work: re-search later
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

  // Pick an available worker (idle or mining) closest to any refinery.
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
  (void)rt;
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
    }
    return false;
  }

  if (d.upgrade != BWAPI::UpgradeTypes::None && d.upgrade != BWAPI::UpgradeTypes::Unknown)
  {
    if (self->getUpgradeLevel(d.upgrade) > 0 || self->isUpgrading(d.upgrade)) return true;
    const int lvl = 1;
    if (self->minerals() < d.upgrade.mineralPrice(lvl) || self->gas() < d.upgrade.gasPrice(lvl)) return false;
    const BWAPI::UnitType producer = d.upgrade.whatUpgrades();
    if (!producer.isValid()) return false;
    for (auto& u : self->getUnits())
    {
      if (!u || !u->exists()) continue;
      if (u->getType() != producer || !u->isCompleted()) continue;
      if (!u->isIdle()) continue;
      if (u->upgrade(d.upgrade)) { rt.recordEvent("cmd: research " + d.label); return true; }
    }
    return false;
  }
  return true;
}

// Returns the visible enemy position closest to `from` (read from the PlayerState snapshot).
BWAPI::Position nearestVisibleEnemyPos(const PlayerState& st, const BWAPI::Position& from)
{
  int bestD = 0x7fffffff;
  BWAPI::Position best = BWAPI::Positions::None;
  for (size_t i = 0; i < st.visibleEnemyPos.size(); ++i)
  {
    const int d = static_cast<int>(st.visibleEnemyPos[i].getDistance(from));
    if (d < bestD)
    {
      bestD = d;
      best = st.visibleEnemyPos[i];
    }
  }
  return best;
}

bool isVisitedPos(const Runtime& rt, const BWAPI::Position& p)
{
  for (size_t i = 0; i < rt.attackVisited_.size(); ++i)
  {
    if (p.getDistance(rt.attackVisited_[i]) <= 5.0 * 32.0) return true;
  }
  return false;
}

// True if this worker is already walking to / reserved for a construction site.
bool isWorkerReserved(const Runtime& rt, int workerId)
{
  for (size_t i = 0; i < rt.pendingBuilds_.size(); ++i)
  {
    if (rt.pendingBuilds_[i].workerId == workerId) return true;
  }
  return false;
}

void issueArmyOrder(Runtime& rt, const Order& o)
{
  BWAPI::Player self = BWAPI::Broodwar->self();
  if (!self) return;
  PlayerState& b = rt.bb();
  const std::string& kind = o.kind;
  if (kind.empty() || kind == "none") return;

  // Own completed combat units + army center come from the read-only PlayerState snapshot.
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

  // Dynamic targeting: chase visible enemies; if the attack target has nothing nearby,
  // sweep to other start locations / mineral clusters. The sweep destination is persisted in
  // Runtime so the army keeps walking to it instead of oscillating around the base target.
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
      const BWAPI::Position baseT = target;  // resolved attack target (e.g. enemy base center)
      if (!rt.attackSearching_ && armyCenter.getDistance(baseT) <= 8.0 * 32.0)
        rt.attackSearching_ = true;  // reached the attack target and nothing is visible here

      if (rt.attackSearching_)
      {
        if (rt.attackSweepValid_ && rt.attackSweep_.isValid() &&
            armyCenter.getDistance(rt.attackSweep_) <= 4.0 * 32.0)
        {
          // Arrived at the sweep destination and still nothing visible: mark it as visited
          // (with a 5-tile radius so a whole mineral cluster counts as one stop).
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
            if (c.getDistance(baseT) < 10.0 * 32.0) continue;  // the attack target itself
            if (isVisitedPos(rt, c)) continue;
            const double d = armyCenter.getDistance(c);
            if (d < bestD) { bestD = d; sweep = c; }
          }
          if (!sweep.isValid())
          {
            // Fallback: another mineral cluster away from our bases and from the base target.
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
            // Everything has been visited: restart the patrol cycle.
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
    const BWAPI::Position enemyPos = nearestVisibleEnemyPos(b, target);
    if (enemyPos.isValid() && enemyPos.getDistance(target) <= 24.0 * 32.0) target = enemyPos;
  }

  if (!target.isValid()) return;
  for (size_t i = 0; i < army.size(); ++i)
  {
    if (kind == "follow")
      army[i]->move(target);
    else
      army[i]->attack(target);  // attack-move towards the target position
  }
}

}  // namespace murphy
