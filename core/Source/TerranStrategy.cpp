#include "TerranStrategy.h"

#include <algorithm>
#include <cmath>
#include <vector>

#include "PlacementUtil.h"
#include "Runtime.h"

namespace scai
{
using namespace placement;

TerranStrategy::TerranStrategy()
  : lastScanFrame_(-100000),
    lastVesselOrderFrame_(-100000),
    lastVesselSpellFrame_(-100000),
    lastMineFrame_(-100000)
{
}

void TerranStrategy::reset()
{
  resumeTriedFrame_.clear();
  repairTriedFrame_.clear();
  lastScanFrame_ = -100000;
  lastVesselOrderFrame_ = -100000;
  lastVesselSpellFrame_ = -100000;
  lastMineFrame_ = -100000;
}

int TerranStrategy::countEquivalentUnits(const PlayerState& st, BWAPI::UnitType type, bool includePending) const
{
  if (type == BWAPI::UnitTypes::Terran_Siege_Tank_Tank_Mode)
  {
    return includePending ? st.countAll(BWAPI::UnitTypes::Terran_Siege_Tank_Siege_Mode)
                          : st.countDone(BWAPI::UnitTypes::Terran_Siege_Tank_Siege_Mode);
  }
  return 0;
}

int TerranStrategy::maxConcurrentSupplyProviders(const Runtime& rt) const
{
  return (rt.bb().supplyTotal >= 60.0) ? 2 : 1;
}

bool TerranStrategy::isSpecialBuildType(BWAPI::UnitType type) const
{
  return type.isValid() && type.isAddon();
}

bool TerranStrategy::canBuildSpecial(const Runtime& rt, BWAPI::UnitType type) const
{
  if (!type.isValid() || !type.isAddon()) return false;
  BWAPI::Player self = BWAPI::Broodwar->self();
  if (!self) return false;
  const BWAPI::UnitType parent = type.whatBuilds().first;
  if (!parent.isValid() || rt.bb().countDone(parent) <= 0) return false;
  for (auto& u : self->getUnits())
  {
    if (u && u->exists() && u->getType() == parent && u->isCompleted() && !u->getAddon())
      return true;
  }
  return false;
}

bool TerranStrategy::tryBuildSpecial(Runtime& rt, const Demand& d)
{
  BWAPI::Player self = BWAPI::Broodwar->self();
  if (!self) return false;
  const BWAPI::UnitType type = d.unit;
  if (!type.isValid() || !type.isAddon()) return false;
  const BWAPI::UnitType parent = type.whatBuilds().first;
  if (!parent.isValid()) return false;

  const std::string tname = type.getName();
  bool attempted = false;
  for (auto& u : self->getUnits())
  {
    if (!u || !u->exists()) continue;
    if (u->getType() != parent || !u->isCompleted()) continue;
    if (u->getAddon() != nullptr || !u->isIdle()) continue;
    attempted = true;
    if (!rt.allowAction(ApmPriority::Critical)) return false;
    if (u->buildAddon(type))
    {
      rt.commitAction();
      rt.recordEvent("cmd: buildAddon " + tname + " on " + parent.getName() + "#" + std::to_string(u->getID()));
      return true;
    }
    rt.recordEvent("fail: buildAddon " + tname + " err=" + BWAPI::Broodwar->getLastError().c_str());
  }
  if (attempted) rt.blockBuildAttempt(d.label, BWAPI::TilePositions::None, BWAPI::Broodwar->getFrameCount());
  return false;
}

bool TerranStrategy::shouldFastRetryBuild(const Runtime& rt, const Demand& d) const
{
  return d.unit.isValid() && d.unit.isAddon() && !rt.isBuildLabelCoolingDown(d.label);
}

// Terran SimCity building placement:
//   - Supply Depots snap flush in bounded 2x2 grid blocks with 2-tile avenues around blocks.
//   - Barracks snap flush in clean rows/columns (up to 3 per cluster).
//   - Addon-capable Production (Factory / Starport) aligns in vertical columns with 1-tile gap
//     and reserved 2-tile right addon slot so Tanks never jam.
//   - Command Center, mineral lanes, cliffs, and different building types keep clean clearance.
BWAPI::TilePosition TerranStrategy::findBuildTile(const Runtime& rt, const BWAPI::TilePosition& base, BWAPI::UnitType type)
{
  if (!base.isValid()) return BWAPI::TilePositions::None;
  const int w = type.tileWidth();
  const int h = type.tileHeight();
  const int mw = BWAPI::Broodwar->mapWidth();
  const int mh = BWAPI::Broodwar->mapHeight();
  const int baseLevel = BWAPI::Broodwar->getGroundHeight(base) / 2;
  const BWAPI::Position basePos = baseCenter(base);
  const double bcx = static_cast<double>(base.x) + 2.0;
  const double bcy = static_cast<double>(base.y) + 1.5;

  const int R = 18;

  const bool isSupplyType = (type.supplyProvided() > 0 && !type.isResourceDepot());
  const bool isProdType = (!type.isResourceDepot() &&
                           (type == BWAPI::UnitTypes::Terran_Barracks ||
                            type == BWAPI::UnitTypes::Terran_Factory ||
                            type == BWAPI::UnitTypes::Terran_Starport));
  const bool allowFlushCluster = isSupplyType || (isProdType && !type.canBuildAddon());
  const bool allowVerticalColumn = isProdType && type.canBuildAddon();
  const int maxClusterCount = isSupplyType ? 4 : (isProdType ? 3 : 1);
  const int maxClusterW = w * 3;
  const int maxClusterH = isSupplyType ? (h * 2) : (h * 3);

  struct BldgBox
  {
    int x0, y0, x1, y1;
    int x1Addon;
    BWAPI::UnitType type;
  };
  struct ResBox { int x0, y0, x1, y1; double cx, cy; };

  std::vector<ResBox> localRes;
  double msx = 0.0, msy = 0.0;
  int mCount = 0;
  const PlayerState& st = rt.bb();
  for (size_t i = 0; i < st.mineralSpots.size(); ++i)
  {
    const BWAPI::TilePosition& mt = st.mineralSpots[i].tile;
    if (!mt.isValid() || tileDist(mt, base) > 14.0) continue;
    ResBox rb;
    rb.x0 = mt.x; rb.y0 = mt.y; rb.x1 = mt.x + 2; rb.y1 = mt.y + 1;
    rb.cx = mt.x + 1.0; rb.cy = mt.y + 0.5;
    localRes.push_back(rb);
    msx += rb.cx;
    msy += rb.cy;
    ++mCount;
  }
  const BWAPI::Unitset& geysers = BWAPI::Broodwar->getStaticGeysers();
  for (auto& g : geysers)
  {
    if (!g || !g->exists()) continue;
    const BWAPI::TilePosition gt = g->getTilePosition();
    if (!gt.isValid() || tileDist(gt, base) > 16.0) continue;
    ResBox rb;
    rb.x0 = gt.x; rb.y0 = gt.y; rb.x1 = gt.x + 4; rb.y1 = gt.y + 2;
    rb.cx = gt.x + 2.0; rb.cy = gt.y + 1.0;
    localRes.push_back(rb);
  }

  double ux = 0.0, uy = 0.0;
  bool hasAwayDir = false;
  if (mCount > 0)
  {
    const double mx = msx / mCount;
    const double my = msy / mCount;
    const double vx = bcx - mx;
    const double vy = bcy - my;
    const double vl = std::sqrt(vx * vx + vy * vy);
    if (vl > 1.0)
    {
      ux = vx / vl;
      uy = vy / vl;
      hasAwayDir = true;
    }
  }

  std::vector<BldgBox> localBuildings;
  std::vector<size_t> sameTypeIndices;
  for (auto& u : BWAPI::Broodwar->getAllUnits())
  {
    if (!u || !u->exists()) continue;
    const BWAPI::UnitType ut = u->getType();
    if (!ut.isBuilding() || ut.isResourceContainer()) continue;
    const BWAPI::TilePosition tp = u->getTilePosition();
    if (!tp.isValid() || tileDist(tp, base) > static_cast<double>(R + 8)) continue;
    BldgBox rc;
    rc.x0 = tp.x;
    rc.y0 = tp.y;
    rc.x1 = tp.x + ut.tileWidth();
    rc.y1 = tp.y + ut.tileHeight();
    rc.x1Addon = rc.x1 + (ut.canBuildAddon() ? 2 : 0);
    rc.type = ut;
    if (ut == type && u->getPlayer() == BWAPI::Broodwar->self())
      sameTypeIndices.push_back(localBuildings.size());
    localBuildings.push_back(rc);
  }
  for (size_t i = 0; i < rt.pendingBuilds_.size(); ++i)
  {
    const Runtime::PendingBuild& pb = rt.pendingBuilds_[i];
    if (!pb.tile.isValid()) continue;
    BldgBox rc;
    rc.x0 = pb.tile.x;
    rc.y0 = pb.tile.y;
    rc.x1 = pb.tile.x + pb.type.tileWidth();
    rc.y1 = pb.tile.y + pb.type.tileHeight();
    rc.x1Addon = rc.x1 + (pb.type.canBuildAddon() ? 2 : 0);
    rc.type = pb.type;
    if (pb.type == type) sameTypeIndices.push_back(localBuildings.size());
    localBuildings.push_back(rc);
  }

  auto isOrthFlushAligned = [](int ax0, int ay0, int ax1, int ay1, const BldgBox& b) -> bool
  {
    const bool hFlush = (ax0 == b.x1 || ax1 == b.x0) && (ay0 == b.y0);
    const bool vFlush = (ay0 == b.y1 || ay1 == b.y0) && (ax0 == b.x0);
    return hFlush || vFlush;
  };

  auto flushClusterAllowed = [&](int x0, int y0, int x1, int y1) -> bool
  {
    if (!allowFlushCluster || sameTypeIndices.empty()) return false;
    bool hasOrthAnchor = false;
    std::vector<size_t> queue;
    std::vector<bool> visited(localBuildings.size(), false);
    for (size_t si = 0; si < sameTypeIndices.size(); ++si)
    {
      const size_t idx = sameTypeIndices[si];
      const BldgBox& rc = localBuildings[idx];
      if (!rectsOverlap(rc.x0 - 1, rc.y0 - 1, rc.x1 + 1, rc.y1 + 1, x0, y0, x1, y1)) continue;
      if (((x0 - rc.x0) % w) != 0 || ((y0 - rc.y0) % h) != 0) return false;
      if (isOrthFlushAligned(x0, y0, x1, y1, rc)) hasOrthAnchor = true;
      visited[idx] = true;
      queue.push_back(idx);
    }
    if (!hasOrthAnchor) return false;

    int count = 1;
    int minX = x0, minY = y0, maxX = x1, maxY = y1;
    for (size_t qi = 0; qi < queue.size(); ++qi)
    {
      const BldgBox& cur = localBuildings[queue[qi]];
      ++count;
      if (cur.x0 < minX) minX = cur.x0;
      if (cur.y0 < minY) minY = cur.y0;
      if (cur.x1 > maxX) maxX = cur.x1;
      if (cur.y1 > maxY) maxY = cur.y1;
      if (count > maxClusterCount) return false;
      if ((maxX - minX) > maxClusterW || (maxY - minY) > maxClusterH) return false;
      for (size_t si = 0; si < sameTypeIndices.size(); ++si)
      {
        const size_t nidx = sameTypeIndices[si];
        if (visited[nidx]) continue;
        const BldgBox& nb = localBuildings[nidx];
        if (rectsOverlap(cur.x0 - 1, cur.y0 - 1, cur.x1 + 1, cur.y1 + 1, nb.x0, nb.y0, nb.x1, nb.y1))
        {
          visited[nidx] = true;
          queue.push_back(nidx);
        }
      }
    }
    return count <= maxClusterCount && (maxX - minX) <= maxClusterW && (maxY - minY) <= maxClusterH;
  };

  const int selfAddonRight = type.canBuildAddon() ? 2 : 0;

  struct Cand { BWAPI::TilePosition tp; double score; };
  std::vector<Cand> cands;
  cands.reserve(512);
  for (int dy = -R; dy <= R; ++dy)
  {
    for (int dx = -R; dx <= R; ++dx)
    {
      const int tx = base.x + dx;
      const int ty = base.y + dy;
      if (tx < 2 || ty < 2 || tx + w + 2 >= mw || ty + h + 2 >= mh) continue;
      if (!BWAPI::Broodwar->isBuildable(tx, ty, true)) continue;
      const double cx = tx + w * 0.5;
      const double cy = ty + h * 0.5;
      const double db = std::sqrt((cx - bcx) * (cx - bcx) + (cy - bcy) * (cy - bcy));
      if (db < 3.5 || db > static_cast<double>(R)) continue;

      double score = db;
      if (hasAwayDir)
      {
        const double proj = (cx - bcx) * ux + (cy - bcy) * uy;
        if (proj >= 0.0)
          score -= std::min(proj, 10.0) * 0.35;
        else
          score += (-proj) * 1.4;
      }

      if ((isSupplyType || isProdType) && !sameTypeIndices.empty())
      {
        bool orthSnap = false;
        bool colSnap = false;
        double minSameDist = 1e9;
        for (size_t si = 0; si < sameTypeIndices.size(); ++si)
        {
          const BldgBox& rc = localBuildings[sameTypeIndices[si]];
          const double rcx = (rc.x0 + rc.x1) * 0.5;
          const double rcy = (rc.y0 + rc.y1) * 0.5;
          const double d = std::sqrt((cx - rcx) * (cx - rcx) + (cy - rcy) * (cy - rcy));
          if (d < minSameDist) minSameDist = d;
          if (allowFlushCluster && isOrthFlushAligned(tx, ty, tx + w, ty + h, rc))
            orthSnap = true;
          if (allowVerticalColumn && tx == rc.x0 && (ty == rc.y1 + 1 || ty + h + 1 == rc.y0))
            colSnap = true;
        }
        if (orthSnap || colSnap)
          score -= 6.5;
        else if (minSameDist < 18.0)
          score += minSameDist * 0.25;
      }

      cands.push_back(Cand{ BWAPI::TilePosition(tx, ty), score });
    }
  }
  std::sort(cands.begin(), cands.end(), [](const Cand& a, const Cand& b) { return a.score < b.score; });

  struct Tier { int bldgPad; int ccPad; int cliffPad; int resPad; bool sameHeight; };
  static const Tier kTiers[3] = {
    { 2, 2, 2, 2, true  },
    { 1, 1, 1, 2, true  },
    { 1, 1, 1, 2, false }
  };

  for (int ti = 0; ti < 3; ++ti)
  {
    const Tier& tr = kTiers[ti];
    for (size_t i = 0; i < cands.size(); ++i)
    {
      const BWAPI::TilePosition& t = cands[i].tp;
      const int x0 = t.x;
      const int y0 = t.y;
      const int x1 = x0 + w;
      const int y1 = y0 + h;
      const int x1Addon = x1 + selfAddonRight;

      const int fpLevel = BWAPI::Broodwar->getGroundHeight(x0, y0) / 2;
      if (tr.sameHeight && fpLevel != baseLevel) continue;

      if (rectsOverlap(base.x - tr.ccPad, base.y - tr.ccPad,
                       base.x + 4 + 2 + tr.ccPad, base.y + 3 + tr.ccPad,
                       x0, y0, x1Addon, y1))
        continue;

      bool bad = false;
      bool touchesSameType = false;
      for (size_t k = 0; k < localBuildings.size(); ++k)
      {
        const BldgBox& rc = localBuildings[k];
        if (rectsOverlap(rc.x0, rc.y0, rc.x1Addon, rc.y1, x0, y0, x1Addon, y1))
        {
          bad = true;
          break;
        }
        const bool withinPad = rectsOverlap(rc.x0 - tr.bldgPad, rc.y0 - tr.bldgPad,
                                            rc.x1Addon + tr.bldgPad, rc.y1 + tr.bldgPad,
                                            x0, y0, x1Addon, y1);
        if (!withinPad) continue;

        if (rc.type == type && allowFlushCluster)
        {
          if (rectsOverlap(rc.x0 - 1, rc.y0 - 1, rc.x1 + 1, rc.y1 + 1, x0, y0, x1, y1))
          {
            touchesSameType = true;
            continue;
          }
        }
        if (rc.type == type && allowVerticalColumn)
        {
          if (x0 == rc.x0 && (y0 == rc.y1 + 1 || y1 + 1 == rc.y0))
            continue;
        }
        bad = true;
        break;
      }
      if (bad) continue;
      if (touchesSameType && !flushClusterAllowed(x0, y0, x1, y1)) continue;

      const double cx = x0 + w * 0.5;
      const double cy = y0 + h * 0.5;
      for (size_t k = 0; k < localRes.size(); ++k)
      {
        const ResBox& rb = localRes[k];
        if (rectsOverlap(rb.x0 - tr.resPad, rb.y0 - tr.resPad,
                         rb.x1 + tr.resPad, rb.y1 + tr.resPad,
                         x0, y0, x1Addon, y1))
        {
          bad = true;
          break;
        }
        if (pointNearSegment(cx, cy, bcx, bcy, rb.cx, rb.cy, 2.4) ||
            pointNearSegment(x0, y0, bcx, bcy, rb.cx, rb.cy, 2.0) ||
            pointNearSegment(x1, y0, bcx, bcy, rb.cx, rb.cy, 2.0) ||
            pointNearSegment(x0, y1, bcx, bcy, rb.cx, rb.cy, 2.0) ||
            pointNearSegment(x1, y1, bcx, bcy, rb.cx, rb.cy, 2.0))
        {
          bad = true;
          break;
        }
      }
      if (bad) continue;

      for (int py = y0 - tr.cliffPad; py < y1 + tr.cliffPad && !bad; ++py)
      {
        for (int px = x0 - tr.cliffPad; px < x1Addon + tr.cliffPad; ++px)
        {
          if (!isTileFullyWalkable(px, py, mw, mh)) { bad = true; break; }
          if ((BWAPI::Broodwar->getGroundHeight(px, py) / 2) != fpLevel) { bad = true; break; }
        }
      }
      if (bad) continue;

      if (!placementReady(rt, t, type, false)) continue;
      if (!BWAPI::Broodwar->hasPath(basePos, tileToCenter(t, w, h))) continue;

      return t;
    }
  }
  return BWAPI::TilePositions::None;
}

void TerranStrategy::maintainBase(Runtime& rt)
{
  resumeAbandonedBuildings(rt);
  repairDamagedBuildings(rt);
}

void TerranStrategy::resumeAbandonedBuildings(Runtime& rt)
{
  BWAPI::Player self = BWAPI::Broodwar->self();
  if (!self) return;
  const int frame = BWAPI::Broodwar->getFrameCount();
  const std::vector<BWAPI::Unit>& list = rt.bb().unfinishedBuildings;
  for (size_t i = 0; i < list.size(); ++i)
  {
    BWAPI::Unit b = list[i];
    if (!b || !b->exists() || b->isCompleted()) continue;
    BWAPI::Unit bu = b->getBuildUnit();
    if (bu && bu->exists() && bu->isConstructing()) continue;
    const int id = b->getID();
    const std::map<int, int>::iterator it = resumeTriedFrame_.find(id);
    if (it != resumeTriedFrame_.end() && frame - it->second < 120) continue;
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
    if (!rt.allowAction(ApmPriority::Standard)) break;
    resumeTriedFrame_[id] = frame;
    bool ok = worker->rightClick(b);
    if (!ok) ok = worker->repair(b);
    if (ok)
    {
      rt.commitAction();
      rt.logOnce("resume:" + std::to_string(id),
                 "exec: resuming construction of " + b->getType().getName() + " at (" +
                 std::to_string(b->getTilePosition().x) + "," + std::to_string(b->getTilePosition().y) + ")");
      rt.recordEvent("cmd: worker#" + std::to_string(worker->getID()) + " resume " + b->getType().getName() +
                     " at (" + std::to_string(b->getTilePosition().x) + "," + std::to_string(b->getTilePosition().y) + ")");
    }
  }
}

void TerranStrategy::repairDamagedBuildings(Runtime& rt)
{
  BWAPI::Player self = BWAPI::Broodwar->self();
  if (!self || self->minerals() < 5) return;

  const int frame = BWAPI::Broodwar->getFrameCount();
  int totalWorkers = 0;
  int activeRepairers = 0;
  std::map<int, int> repairersOn;
  for (auto& u : self->getUnits())
  {
    if (!u || !u->exists() || !u->getType().isWorker() || !u->isCompleted()) continue;
    ++totalWorkers;
    if (u->isRepairing() || u->getOrder() == BWAPI::Orders::Repair)
    {
      ++activeRepairers;
      BWAPI::Unit tgt = u->getOrderTarget();
      if (tgt && tgt->exists()) repairersOn[tgt->getID()] += 1;
    }
  }
  const int maxTotalRepairers = std::min(4, std::max(1, totalWorkers / 3));
  if (activeRepairers >= maxTotalRepairers) return;

  struct DamagedBldg { BWAPI::Unit u; int prio; };
  std::vector<DamagedBldg> damaged;
  for (auto& u : self->getUnits())
  {
    if (!u || !u->exists() || !u->isCompleted()) continue;
    const BWAPI::UnitType t = u->getType();
    if (!t.isBuilding()) continue;
    const int maxHp = t.maxHitPoints();
    if (maxHp <= 0 || u->getHitPoints() >= maxHp) continue;
    const int hpPct = u->getHitPoints() * 100 / maxHp;
    int prio = hpPct;
    if (t == BWAPI::UnitTypes::Terran_Bunker || t == BWAPI::UnitTypes::Terran_Command_Center ||
        t == BWAPI::UnitTypes::Terran_Missile_Turret)
      prio -= 50;
    damaged.push_back(DamagedBldg{ u, prio });
  }
  if (damaged.empty()) return;
  std::sort(damaged.begin(), damaged.end(),
            [](const DamagedBldg& a, const DamagedBldg& b) { return a.prio < b.prio; });

  for (size_t i = 0; i < damaged.size() && activeRepairers < maxTotalRepairers; ++i)
  {
    BWAPI::Unit b = damaged[i].u;
    const BWAPI::UnitType t = b->getType();
    const int maxHp = t.maxHitPoints();
    const bool critical = (t == BWAPI::UnitTypes::Terran_Bunker ||
                           t == BWAPI::UnitTypes::Terran_Command_Center ||
                           t == BWAPI::UnitTypes::Terran_Missile_Turret ||
                           b->getHitPoints() * 100 < maxHp * 50);
    const int desired = critical ? 2 : 1;
    if (repairersOn[b->getID()] >= desired) continue;

    const int id = b->getID();
    const std::map<int, int>::iterator it = repairTriedFrame_.find(id);
    if (it != repairTriedFrame_.end() && frame - it->second < 48) continue;

    BWAPI::Unit worker = nullptr;
    int best = 0x7fffffff;
    for (auto& u : self->getUnits())
    {
      if (!u || !u->exists()) continue;
      if (!u->getType().isWorker() || !u->isCompleted()) continue;
      if (u->isConstructing() || u->isRepairing() || u->getOrder() == BWAPI::Orders::Repair) continue;
      if (isWorkerReserved(rt, u->getID())) continue;
      if (u->isGatheringGas() || u->isCarryingGas()) continue;
      const bool avail = u->isIdle() || u->isGatheringMinerals() || u->isCarryingMinerals();
      if (!avail) continue;
      if (!u->hasPath(b)) continue;
      int d = u->getDistance(b);
      if (u->isIdle()) d -= 100000;
      if (d < best) { best = d; worker = u; }
    }
    if (!worker) break;
    if (!rt.allowAction(ApmPriority::Standard)) break;
    repairTriedFrame_[id] = frame;
    if (worker->repair(b))
    {
      rt.commitAction();
      ++activeRepairers;
      repairersOn[id] += 1;
      rt.recordEvent("cmd: worker#" + std::to_string(worker->getID()) + " repair " + t.getName() +
                     " (" + std::to_string(b->getHitPoints()) + "/" + std::to_string(maxHp) + ")");
    }
  }
}

void TerranStrategy::microSpecialUnits(Runtime& rt)
{
  BWAPI::Player self = BWAPI::Broodwar->self();
  if (!self) return;
  const PlayerState& b = rt.bb();
  const bool hasStim = self->hasResearched(BWAPI::TechTypes::Stim_Packs);
  const bool hasSiege = self->hasResearched(BWAPI::TechTypes::Tank_Siege_Mode);
  const bool armyMovingOrder = (b.order.kind == "attack" || b.order.kind == "assist" || b.order.kind == "follow");

  // 1) Auto Comsat Station Scanner Sweep against undetected cloaked / burrowed threats.
  const int frame = BWAPI::Broodwar->getFrameCount();
  if (frame - lastScanFrame_ >= 96)
  {
    BWAPI::Unit readyComsat = nullptr;
    for (auto& u : self->getUnits())
    {
      if (u && u->exists() && u->isCompleted() &&
          u->getType() == BWAPI::UnitTypes::Terran_Comsat_Station && u->getEnergy() >= 50)
      {
        readyComsat = u;
        break;
      }
    }
    if (readyComsat)
    {
      BWAPI::Position scanPos = BWAPI::Positions::None;
      for (BWAPI::Player e : BWAPI::Broodwar->enemies())
      {
        if (!e || e->isDefeated()) continue;
        for (auto& eu : e->getUnits())
        {
          if (!eu || !eu->exists()) continue;
          if (!(eu->isCloaked() || eu->isBurrowed()) || eu->isDetected()) continue;
          const BWAPI::Position ep = eu->getPosition();
          if (!ep.isValid()) continue;
          bool nearFriendly = false;
          for (size_t i = 0; i < b.combatUnits.size(); ++i)
          {
            if (b.combatUnits[i]->getPosition().getDistance(ep) <= 14.0 * 32.0) { nearFriendly = true; break; }
          }
          if (!nearFriendly)
          {
            for (size_t i = 0; i < b.ownDepotPos.size(); ++i)
            {
              if (b.ownDepotPos[i].getDistance(ep) <= 16.0 * 32.0) { nearFriendly = true; break; }
            }
          }
          if (nearFriendly) { scanPos = ep; break; }
        }
        if (scanPos.isValid()) break;
      }
      if (scanPos.isValid() && rt.allowAction(ApmPriority::Critical) &&
          readyComsat->useTech(BWAPI::TechTypes::Scanner_Sweep, scanPos))
      {
        rt.commitAction();
        lastScanFrame_ = frame;
        rt.recordEvent("cmd: Scanner_Sweep at (" + std::to_string(scanPos.x / 32) + "," +
                       std::to_string(scanPos.y / 32) + ")");
      }
    }
  }

  // 2) Marine/Firebat Stim Packs, Siege Tank auto siege/unsiege, and Vulture hit-and-run + mines.
  const bool hasMines = self->hasResearched(BWAPI::TechTypes::Spider_Mines);
  const BWAPI::Position homeCenter = b.selfBase.isValid() ? baseCenter(b.selfBase) : BWAPI::Positions::None;
  const int mapPxW = BWAPI::Broodwar->mapWidth() * 32;
  const int mapPxH = BWAPI::Broodwar->mapHeight() * 32;

  for (auto& u : self->getUnits())
  {
    if (!u || !u->exists() || !u->isCompleted()) continue;
    const BWAPI::UnitType t = u->getType();

    if (t == BWAPI::UnitTypes::Terran_Vulture)
    {
      if (u->isAttackFrame() || u->isStartingAttack()) continue;
      if (u->getOrder() == BWAPI::Orders::PlaceMine) continue;

      BWAPI::Unit nearest = nullptr;
      int bestScore = 0x7fffffff;
      for (BWAPI::Player e : BWAPI::Broodwar->enemies())
      {
        if (!e || e->isDefeated()) continue;
        for (auto& eu : e->getUnits())
        {
          if (!eu || !eu->exists()) continue;
          const BWAPI::UnitType et = eu->getType();
          if (et.isFlyer() || et.isBeacon() || et.isSpecialBuilding()) continue;
          const int dist = u->getDistance(eu);
          if (dist > 8 * 32) continue;
          // Prefer mobile combat/worker targets over static buildings.
          const int score = dist + (et.isBuilding() ? 160 : 0);
          if (score < bestScore)
          {
            bestScore = score;
            nearest = eu;
          }
        }
      }
      if (!nearest) continue;

      // Forward Spider Mine deployment (safe spacing away from friendly non-Vulture units/buildings).
      if (hasMines && u->getSpiderMineCount() > 0 && frame - lastMineFrame_ >= 24)
      {
        const int dist = u->getDistance(nearest);
        if (dist >= static_cast<int>(2.5 * 32) && dist <= static_cast<int>(6.5 * 32))
        {
          const BWAPI::Position minePos = u->getPosition();
          bool safe = true;
          for (auto& f : self->getUnits())
          {
            if (!f || !f->exists() || f->getID() == u->getID()) continue;
            const BWAPI::UnitType ft = f->getType();
            if (ft == BWAPI::UnitTypes::Terran_Vulture_Spider_Mine)
            {
              if (f->getDistance(minePos) < 3 * 32) { safe = false; break; }
              continue;
            }
            if (ft == BWAPI::UnitTypes::Terran_Vulture || ft.isFlyer()) continue;
            if (f->getDistance(minePos) < static_cast<int>(3.5 * 32)) { safe = false; break; }
          }
          if (safe && rt.allowAction(ApmPriority::Critical) &&
              u->useTech(BWAPI::TechTypes::Spider_Mines, minePos))
          {
            rt.commitAction();
            lastMineFrame_ = frame;
            rt.recordEvent("cmd: Spider_Mine at (" + std::to_string(minePos.x / 32) + "," +
                           std::to_string(minePos.y / 32) + ")");
            continue;
          }
        }
      }

      // Hit-and-run kiting: snap-fire when ready, kite away (blended toward home/Tanks) on cooldown.
      const int cd = u->getGroundWeaponCooldown();
      if (cd == 0)
      {
        if (u->getOrderTarget() != nearest || u->getOrder() != BWAPI::Orders::AttackUnit)
        {
          if (rt.allowAction(ApmPriority::Micro) && u->attack(nearest))
            rt.commitAction();
        }
      }
      else if (cd > 4 && u->getDistance(nearest) <= static_cast<int>(5.5 * 32))
      {
        const BWAPI::Position up = u->getPosition();
        const BWAPI::Position ep = nearest->getPosition();
        double ax = static_cast<double>(up.x - ep.x);
        double ay = static_cast<double>(up.y - ep.y);
        const double al = std::sqrt(ax * ax + ay * ay);
        if (al > 1.0) { ax /= al; ay /= al; }
        else { ax = 1.0; ay = 0.0; }

        double vx = ax;
        double vy = ay;
        if (homeCenter.isValid())
        {
          double hx = static_cast<double>(homeCenter.x - up.x);
          double hy = static_cast<double>(homeCenter.y - up.y);
          const double hl = std::sqrt(hx * hx + hy * hy);
          if (hl > 1.0)
          {
            hx /= hl;
            hy /= hl;
            vx = ax * 0.75 + hx * 0.25;
            vy = ay * 0.75 + hy * 0.25;
            const double vl = std::sqrt(vx * vx + vy * vy);
            if (vl > 1.0) { vx /= vl; vy /= vl; }
          }
        }
        const int kx = std::max(64, std::min(mapPxW - 64, up.x + static_cast<int>(vx * (3.5 * 32.0))));
        const int ky = std::max(64, std::min(mapPxH - 64, up.y + static_cast<int>(vy * (3.5 * 32.0))));
        const BWAPI::Position kitePos(kx, ky);
        if (kitePos.isValid() && rt.allowAction(ApmPriority::Micro) && u->move(kitePos))
          rt.commitAction();
      }
      continue;
    }

    if (hasStim && (t == BWAPI::UnitTypes::Terran_Marine || t == BWAPI::UnitTypes::Terran_Firebat))
    {
      if (!u->isStimmed() && u->getHitPoints() >= 25 && (u->isAttacking() || u->isStartingAttack()))
      {
        const BWAPI::Position ep = nearestVisibleEnemyPos(b, u->getPosition());
        if (ep.isValid() && ep.getDistance(u->getPosition()) <= 8.0 * 32.0 &&
            rt.allowAction(ApmPriority::Critical) && u->useTech(BWAPI::TechTypes::Stim_Packs))
          rt.commitAction();
      }
      continue;
    }

    if (hasSiege && t == BWAPI::UnitTypes::Terran_Siege_Tank_Tank_Mode)
    {
      const BWAPI::Position ep = nearestVisibleEnemyPos(b, u->getPosition());
      if (ep.isValid())
      {
        const double d = ep.getDistance(u->getPosition());
        if (d >= 4.0 * 32.0 && d <= 11.5 * 32.0 &&
            rt.allowAction(ApmPriority::Standard) && u->siege())
          rt.commitAction();
      }
      continue;
    }
    if (hasSiege && t == BWAPI::UnitTypes::Terran_Siege_Tank_Siege_Mode)
    {
      const BWAPI::Position ep = nearestVisibleEnemyPos(b, u->getPosition());
      const bool enemyInRange = ep.isValid() && ep.getDistance(u->getPosition()) <= 13.0 * 32.0;
      if (!enemyInRange && armyMovingOrder &&
          rt.allowAction(ApmPriority::Standard) && u->unsiege())
        rt.commitAction();
      continue;
    }
  }

  // 3) Science Vessel escort, detection, EMP Shockwave, Irradiate, and Defensive Matrix micro.
  const bool hasEmp = self->hasResearched(BWAPI::TechTypes::EMP_Shockwave);
  const bool hasIrradiate = self->hasResearched(BWAPI::TechTypes::Irradiate);
  const bool doVesselMove = (frame - lastVesselOrderFrame_ >= 24);
  const bool doVesselSpell = (frame - lastVesselSpellFrame_ >= 36);
  if (doVesselMove || doVesselSpell)
  {
    BWAPI::Position cloakTarget = BWAPI::Positions::None;
    if (doVesselMove)
    {
      for (BWAPI::Player e : BWAPI::Broodwar->enemies())
      {
        if (!e || e->isDefeated()) continue;
        for (auto& eu : e->getUnits())
        {
          if (!eu || !eu->exists()) continue;
          if (!(eu->isCloaked() || eu->isBurrowed()) || eu->isDetected()) continue;
          const BWAPI::Position ep = eu->getPosition();
          if (!ep.isValid()) continue;
          if ((b.armyCenterValid && ep.getDistance(b.armyCenter) <= 18.0 * 32.0) ||
              (b.selfBase.isValid() && ep.getDistance(baseCenter(b.selfBase)) <= 20.0 * 32.0))
          {
            cloakTarget = ep;
            break;
          }
        }
        if (cloakTarget.isValid()) break;
      }
      lastVesselOrderFrame_ = frame;
    }

    const BWAPI::Position desiredPos = cloakTarget.isValid() ? cloakTarget
                                     : (b.armyCenterValid ? b.armyCenter : BWAPI::Positions::None);
    bool spellCast = false;

    for (auto& u : self->getUnits())
    {
      if (!u || !u->exists() || !u->isCompleted() ||
          u->getType() != BWAPI::UnitTypes::Terran_Science_Vessel)
        continue;

      if (doVesselSpell && !spellCast)
      {
        if (hasEmp && u->getEnergy() >= 100)
        {
          std::vector<BWAPI::Unit> enemyUnits;
          for (BWAPI::Player e : BWAPI::Broodwar->enemies())
          {
            if (!e || e->isDefeated()) continue;
            for (auto& eu : e->getUnits())
            {
              if (!eu || !eu->exists() || eu->getType().isBuilding()) continue;
              if (u->getDistance(eu) <= 11 * 32) enemyUnits.push_back(eu);
            }
          }
          BWAPI::Position bestEmpPos = BWAPI::Positions::None;
          int bestEmpScore = 0;
          for (size_t ei = 0; ei < enemyUnits.size(); ++ei)
          {
            BWAPI::Unit eu = enemyUnits[ei];
            if (u->getDistance(eu) > 8 * 32) continue;
            const BWAPI::Position ep = eu->getPosition();
            if (!ep.isValid()) continue;
            int score = 0;
            for (size_t ej = 0; ej < enemyUnits.size(); ++ej)
            {
              BWAPI::Unit eu2 = enemyUnits[ej];
              if (eu2->getDistance(ep) > 3 * 32) continue;
              if (eu2->getType().isSpellcaster() && eu2->getEnergy() >= 40)
                score += eu2->getEnergy() * 2;
              score += eu2->getShields();
            }
            if (score > bestEmpScore)
            {
              bestEmpScore = score;
              bestEmpPos = ep;
            }
          }
          if (bestEmpPos.isValid() && bestEmpScore >= 160 &&
              rt.allowAction(ApmPriority::Critical) &&
              u->useTech(BWAPI::TechTypes::EMP_Shockwave, bestEmpPos))
          {
            rt.commitAction();
            spellCast = true;
            lastVesselSpellFrame_ = frame;
            rt.recordEvent("cmd: EMP_Shockwave at (" + std::to_string(bestEmpPos.x / 32) + "," +
                           std::to_string(bestEmpPos.y / 32) + ") score=" + std::to_string(bestEmpScore));
            continue;
          }
        }

        if (hasIrradiate && u->getEnergy() >= 75)
        {
          BWAPI::Unit bestTarget = nullptr;
          int bestScore = 0x7fffffff;
          for (BWAPI::Player e : BWAPI::Broodwar->enemies())
          {
            if (!e || e->isDefeated()) continue;
            for (auto& eu : e->getUnits())
            {
              if (!eu || !eu->exists() || eu->isIrradiated()) continue;
              const BWAPI::UnitType et = eu->getType();
              if (!et.isOrganic() || et.isBuilding()) continue;
              const int dist = u->getDistance(eu);
              if (dist > 9 * 32) continue;
              int score = dist;
              if (et == BWAPI::UnitTypes::Zerg_Mutalisk ||
                  et == BWAPI::UnitTypes::Zerg_Lurker ||
                  et == BWAPI::UnitTypes::Zerg_Guardian ||
                  et == BWAPI::UnitTypes::Zerg_Ultralisk ||
                  et == BWAPI::UnitTypes::Zerg_Defiler ||
                  et == BWAPI::UnitTypes::Protoss_High_Templar)
              {
                score -= 200;
              }
              if (score < bestScore)
              {
                bestScore = score;
                bestTarget = eu;
              }
            }
          }
          if (bestTarget && rt.allowAction(ApmPriority::Critical) &&
              u->useTech(BWAPI::TechTypes::Irradiate, bestTarget))
          {
            rt.commitAction();
            spellCast = true;
            lastVesselSpellFrame_ = frame;
            rt.recordEvent("cmd: Irradiate " + bestTarget->getType().getName());
            continue;
          }
        }

        if (!spellCast && u->getEnergy() >= 100)
        {
          BWAPI::Unit protect = nullptr;
          int bestDist = 0x7fffffff;
          for (auto& f : self->getUnits())
          {
            if (!f || !f->exists() || !f->isCompleted()) continue;
            if (!f->isUnderAttack() || f->isDefenseMatrixed()) continue;
            const BWAPI::UnitType ft = f->getType();
            if (ft != BWAPI::UnitTypes::Terran_Siege_Tank_Tank_Mode &&
                ft != BWAPI::UnitTypes::Terran_Siege_Tank_Siege_Mode &&
                ft != BWAPI::UnitTypes::Terran_Medic &&
                ft != BWAPI::UnitTypes::Terran_Science_Vessel &&
                ft != BWAPI::UnitTypes::Terran_Goliath)
              continue;
            const int dist = u->getDistance(f);
            if (dist > 10 * 32) continue;
            if (dist < bestDist)
            {
              bestDist = dist;
              protect = f;
            }
          }
          if (protect && rt.allowAction(ApmPriority::Critical) &&
              u->useTech(BWAPI::TechTypes::Defensive_Matrix, protect))
          {
            rt.commitAction();
            spellCast = true;
            lastVesselSpellFrame_ = frame;
            rt.recordEvent("cmd: Defensive_Matrix on " + protect->getType().getName());
            continue;
          }
        }
      }

      if (doVesselMove && desiredPos.isValid() && u->getDistance(desiredPos) > 3 * 32 &&
          rt.allowAction(ApmPriority::Standard) && u->move(desiredPos))
        rt.commitAction();
    }
  }
}
}  // namespace scai
