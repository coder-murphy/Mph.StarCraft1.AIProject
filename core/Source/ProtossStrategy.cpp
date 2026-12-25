#include "ProtossStrategy.h"

#include <algorithm>
#include <cmath>
#include <vector>

#include "PlacementUtil.h"
#include "Runtime.h"

namespace scai
{
using namespace placement;

ProtossStrategy::ProtossStrategy()
  : lastStormFrame_(-100000),
    lastObserverOrderFrame_(-100000)
{
}

void ProtossStrategy::reset()
{
  lastStormFrame_ = -100000;
  lastObserverOrderFrame_ = -100000;
}

int ProtossStrategy::maxConcurrentSupplyProviders(const Runtime& rt) const
{
  return (rt.bb().supplyTotal >= 60.0) ? 2 : 1;
}

bool ProtossStrategy::isSpecialTrainType(BWAPI::UnitType type) const
{
  return type == BWAPI::UnitTypes::Protoss_Archon ||
         type == BWAPI::UnitTypes::Protoss_Dark_Archon;
}

bool ProtossStrategy::hasIdleSpecialProducer(const Runtime& rt, BWAPI::UnitType type) const
{
  (void)rt;
  if (!isSpecialTrainType(type)) return false;
  BWAPI::Player self = BWAPI::Broodwar->self();
  if (!self) return false;
  const BWAPI::UnitType producer = type.whatBuilds().first;
  int ready = 0;
  for (auto& u : self->getUnits())
  {
    if (!u || !u->exists() || u->getType() != producer || !u->isCompleted()) continue;
    const BWAPI::Order ord = u->getOrder();
    if (ord == BWAPI::Orders::ArchonWarp || ord == BWAPI::Orders::DarkArchonMeld) continue;
    if (++ready >= 2) return true;
  }
  return false;
}

bool ProtossStrategy::tryTrainSpecial(Runtime& rt, const Demand& d, int reserveM, int reserveG)
{
  (void)reserveM;
  (void)reserveG;
  BWAPI::Player self = BWAPI::Broodwar->self();
  if (!self) return false;
  const BWAPI::UnitType type = d.unit;
  if (!isSpecialTrainType(type)) return false;
  if (!rt.prereqsMet(type)) return false;

  const BWAPI::UnitType producer = type.whatBuilds().first;
  BWAPI::Unit first = nullptr;
  for (auto& u : self->getUnits())
  {
    if (!u || !u->exists() || u->getType() != producer || !u->isCompleted()) continue;
    const BWAPI::Order ord = u->getOrder();
    if (ord == BWAPI::Orders::ArchonWarp || ord == BWAPI::Orders::DarkArchonMeld) continue;
    if (!first) { first = u; continue; }
    const BWAPI::TechType mergeTech = (type == BWAPI::UnitTypes::Protoss_Archon)
                                        ? BWAPI::TechTypes::Archon_Warp
                                        : BWAPI::TechTypes::Dark_Archon_Meld;
    if (!rt.allowAction(ApmPriority::Critical)) return false;
    if (first->useTech(mergeTech, u))
    {
      rt.commitAction();
      rt.recordEvent("cmd: merge " + type.getName());
      return true;
    }
    return false;
  }
  return false;
}

// Pylon-power-aware Protoss building placement:
//   - Pylons prefer open buildable ground spaced ~5-7 tiles from existing Pylons so each
//     Pylon powers a spacious grid for Gateways and tech buildings.
//   - Powered buildings (requiresPsi) search around all completed Pylons and pre-filter with
//     BWAPI::Broodwar->hasPower(), keeping walkways so Dragoons/Reavers do not jam.
BWAPI::TilePosition ProtossStrategy::findBuildTile(const Runtime& rt, const BWAPI::TilePosition& base, BWAPI::UnitType type)
{
  if (!base.isValid()) return BWAPI::TilePositions::None;
  BWAPI::Player self = BWAPI::Broodwar->self();
  if (!self) return BWAPI::TilePositions::None;

  const int w = type.tileWidth();
  const int h = type.tileHeight();
  const int mw = BWAPI::Broodwar->mapWidth();
  const int mh = BWAPI::Broodwar->mapHeight();
  const int baseLevel = BWAPI::Broodwar->getGroundHeight(base) / 2;
  const BWAPI::Position basePos = baseCenter(base);
  const double bcx = base.x + 2.0;
  const double bcy = base.y + 1.5;

  const bool isPylon = (type == BWAPI::UnitTypes::Protoss_Pylon);
  const bool needsPsi = type.requiresPsi();

  // Collect local resources for mineral-lane protection.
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

  double ux = 0.0, uy = 0.0;
  bool hasAwayDir = false;
  if (mCount > 0)
  {
    const double vx = bcx - msx / mCount;
    const double vy = bcy - msy / mCount;
    const double vl = std::sqrt(vx * vx + vy * vy);
    if (vl > 1.0) { ux = vx / vl; uy = vy / vl; hasAwayDir = true; }
  }

  // Collect existing buildings and Pylon positions.
  struct BldgBox { int x0, y0, x1, y1; };
  std::vector<BldgBox> localBuildings;
  std::vector<BWAPI::TilePosition> pylons;
  for (auto& u : BWAPI::Broodwar->getAllUnits())
  {
    if (!u || !u->exists()) continue;
    const BWAPI::UnitType ut = u->getType();
    if (!ut.isBuilding() || ut.isResourceContainer()) continue;
    const BWAPI::TilePosition tp = u->getTilePosition();
    if (!tp.isValid()) continue;
    localBuildings.push_back(BldgBox{ tp.x, tp.y, tp.x + ut.tileWidth(), tp.y + ut.tileHeight() });
    if (ut == BWAPI::UnitTypes::Protoss_Pylon && u->getPlayer() == self && u->isCompleted())
      pylons.push_back(tp);
  }
  for (size_t i = 0; i < rt.pendingBuilds_.size(); ++i)
  {
    const Runtime::PendingBuild& pb = rt.pendingBuilds_[i];
    if (!pb.tile.isValid()) continue;
    localBuildings.push_back(BldgBox{ pb.tile.x, pb.tile.y, pb.tile.x + pb.type.tileWidth(), pb.tile.y + pb.type.tileHeight() });
    if (isPylon && pb.type == BWAPI::UnitTypes::Protoss_Pylon) pylons.push_back(pb.tile);
  }

  // Build search centers: for powered buildings, search around all completed Pylons;
  // for Pylons / Nexus, search around the main base.
  std::vector<BWAPI::TilePosition> centers;
  if (needsPsi && !pylons.empty())
  {
    centers = pylons;
    std::sort(centers.begin(), centers.end(), [&](const BWAPI::TilePosition& a, const BWAPI::TilePosition& b)
    {
      return tileDist(a, base) < tileDist(b, base);
    });
  }
  else
  {
    centers.push_back(base);
  }

  struct Cand { BWAPI::TilePosition tp; double score; };
  std::vector<Cand> cands;
  cands.reserve(512);

  const int R = needsPsi ? 8 : 18;
  for (size_t ci = 0; ci < centers.size(); ++ci)
  {
    const BWAPI::TilePosition& cen = centers[ci];
    for (int dy = -R; dy <= R; ++dy)
    {
      for (int dx = -R; dx <= R; ++dx)
      {
        const int tx = cen.x + dx;
        const int ty = cen.y + dy;
        if (tx < 2 || ty < 2 || tx + w + 1 >= mw || ty + h + 1 >= mh) continue;
        if (!BWAPI::Broodwar->isBuildable(tx, ty, true)) continue;
        if (needsPsi && !BWAPI::Broodwar->hasPower(tx, ty, type)) continue;

        const double cx = tx + w * 0.5;
        const double cy = ty + h * 0.5;
        const double db = std::sqrt((cx - bcx) * (cx - bcx) + (cy - bcy) * (cy - bcy));
        if (db < 3.5) continue;

        double score = db;
        if (hasAwayDir)
        {
          const double proj = (cx - bcx) * ux + (cy - bcy) * uy;
          if (proj >= 0.0) score -= std::min(proj, 10.0) * 0.30;
          else score += (-proj) * 1.4;
        }

        if (isPylon)
        {
          // Space Pylons ~5-7 tiles apart to cover maximum buildable area cleanly.
          double minPylonD = 1e9;
          for (size_t pi = 0; pi < pylons.size(); ++pi)
          {
            const double dp = tileDist(BWAPI::TilePosition(tx, ty), pylons[pi]);
            if (dp < minPylonD) minPylonD = dp;
          }
          if (minPylonD < 4.5) score += (4.5 - minPylonD) * 4.0;
          else if (minPylonD >= 5.0 && minPylonD <= 8.0) score -= 3.5;

          // Reward open buildable tiles around the Pylon so powered buildings can fit.
          int openTiles = 0;
          for (int oy = -4; oy <= 4; oy += 2)
            for (int ox = -4; ox <= 4; ox += 2)
              if (tx + ox >= 2 && ty + oy >= 2 && tx + ox < mw - 2 && ty + oy < mh - 2 &&
                  BWAPI::Broodwar->isBuildable(tx + ox, ty + oy, true))
                ++openTiles;
          score -= openTiles * 0.25;
        }

        cands.push_back(Cand{ BWAPI::TilePosition(tx, ty), score });
      }
    }
  }
  std::sort(cands.begin(), cands.end(), [](const Cand& a, const Cand& b) { return a.score < b.score; });

  struct Tier { int bldgPad; int ccPad; int cliffPad; int resPad; bool sameHeight; };
  static const Tier kTiers[3] = {
    { 2, 2, 1, 2, true  },
    { 1, 1, 1, 1, true  },
    { 1, 1, 0, 1, false }
  };

  for (int ti = 0; ti < 3; ++ti)
  {
    const Tier& tr = kTiers[ti];
    for (size_t i = 0; i < cands.size(); ++i)
    {
      const BWAPI::TilePosition& t = cands[i].tp;
      const int x0 = t.x, y0 = t.y, x1 = x0 + w, y1 = y0 + h;

      const int fpLevel = BWAPI::Broodwar->getGroundHeight(x0, y0) / 2;
      if (tr.sameHeight && fpLevel != baseLevel) continue;

      if (rectsOverlap(base.x - tr.ccPad, base.y - tr.ccPad, base.x + 4 + tr.ccPad, base.y + 3 + tr.ccPad, x0, y0, x1, y1))
        continue;

      bool bad = false;
      for (size_t k = 0; k < localBuildings.size(); ++k)
      {
        const BldgBox& rc = localBuildings[k];
        if (rectsOverlap(rc.x0 - tr.bldgPad, rc.y0 - tr.bldgPad, rc.x1 + tr.bldgPad, rc.y1 + tr.bldgPad, x0, y0, x1, y1))
        {
          bad = true;
          break;
        }
      }
      if (bad) continue;

      const double cx = x0 + w * 0.5;
      const double cy = y0 + h * 0.5;
      for (size_t k = 0; k < localRes.size(); ++k)
      {
        const ResBox& rb = localRes[k];
        if (rectsOverlap(rb.x0 - tr.resPad, rb.y0 - tr.resPad, rb.x1 + tr.resPad, rb.y1 + tr.resPad, x0, y0, x1, y1))
        {
          bad = true;
          break;
        }
        if (pointNearSegment(cx, cy, bcx, bcy, rb.cx, rb.cy, 2.2))
        {
          bad = true;
          break;
        }
      }
      if (bad) continue;

      if (tr.cliffPad > 0)
      {
        for (int py = y0 - tr.cliffPad; py < y1 + tr.cliffPad && !bad; ++py)
        {
          for (int px = x0 - tr.cliffPad; px < x1 + tr.cliffPad; ++px)
          {
            if (!isTileFullyWalkable(px, py, mw, mh)) { bad = true; break; }
          }
        }
        if (bad) continue;
      }

      if (!placementReady(rt, t, type, false)) continue;
      if (!BWAPI::Broodwar->hasPath(basePos, tileToCenter(t, w, h))) continue;
      return t;
    }
  }
  return BWAPI::TilePositions::None;
}

void ProtossStrategy::microSpecialUnits(Runtime& rt)
{
  BWAPI::Player self = BWAPI::Broodwar->self();
  if (!self) return;
  const PlayerState& b = rt.bb();
  const int frame = BWAPI::Broodwar->getFrameCount();
  const int maxInterceptors = self->getUpgradeLevel(BWAPI::UpgradeTypes::Carrier_Capacity) > 0 ? 8 : 4;
  const int maxScarabs = self->getUpgradeLevel(BWAPI::UpgradeTypes::Reaver_Capacity) > 0 ? 10 : 5;
  const bool hasStorm = self->hasResearched(BWAPI::TechTypes::Psionic_Storm);

  // 1) Carrier Interceptors, Reaver Scarabs, and High Templar Psionic Storm.
  for (auto& u : self->getUnits())
  {
    if (!u || !u->exists() || !u->isCompleted()) continue;
    const BWAPI::UnitType t = u->getType();

    if (t == BWAPI::UnitTypes::Protoss_Carrier)
    {
      const int total = u->getInterceptorCount() + static_cast<int>(u->getTrainingQueue().size());
      if (total < maxInterceptors && self->minerals() >= BWAPI::UnitTypes::Protoss_Interceptor.mineralPrice() &&
          rt.allowAction(ApmPriority::Critical) && u->train(BWAPI::UnitTypes::Protoss_Interceptor))
        rt.commitAction();
      continue;
    }
    if (t == BWAPI::UnitTypes::Protoss_Reaver)
    {
      const int total = u->getScarabCount() + static_cast<int>(u->getTrainingQueue().size());
      if (total < maxScarabs && self->minerals() >= BWAPI::UnitTypes::Protoss_Scarab.mineralPrice() &&
          rt.allowAction(ApmPriority::Critical) && u->train(BWAPI::UnitTypes::Protoss_Scarab))
        rt.commitAction();
      continue;
    }
    if (hasStorm && t == BWAPI::UnitTypes::Protoss_High_Templar &&
        u->getEnergy() >= 75 && frame - lastStormFrame_ >= 48)
    {
      // Find an enemy cluster of >= 3 non-building units within cast range (9 tiles).
      BWAPI::Position bestPos = BWAPI::Positions::None;
      int bestHits = 2;
      for (BWAPI::Player e : BWAPI::Broodwar->enemies())
      {
        if (!e || e->isDefeated()) continue;
        for (auto& eu : e->getUnits())
        {
          if (!eu || !eu->exists() || eu->getType().isBuilding()) continue;
          const BWAPI::Position ep = eu->getPosition();
          if (!ep.isValid() || ep.getDistance(u->getPosition()) > 9.0 * 32.0) continue;
          int hits = 0;
          for (size_t k = 0; k < b.visibleEnemyPos.size(); ++k)
            if (b.visibleEnemyPos[k].getDistance(ep) <= 3.0 * 32.0) ++hits;
          if (hits > bestHits) { bestHits = hits; bestPos = ep; }
        }
      }
      if (bestPos.isValid() && rt.allowAction(ApmPriority::Critical) &&
          u->useTech(BWAPI::TechTypes::Psionic_Storm, bestPos))
      {
        rt.commitAction();
        lastStormFrame_ = frame;
        rt.recordEvent("cmd: Psionic_Storm at (" + std::to_string(bestPos.x / 32) + "," +
                       std::to_string(bestPos.y / 32) + ") hits=" + std::to_string(bestHits));
      }
    }
  }

  // 2) Observer mobile detection: move to undetected cloaked/burrowed threats near army/base,
  //    or otherwise escort the main army smoothly.
  if (frame - lastObserverOrderFrame_ >= 24)
  {
    lastObserverOrderFrame_ = frame;
    BWAPI::Position cloakTarget = BWAPI::Positions::None;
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

    const BWAPI::Position desired = cloakTarget.isValid() ? cloakTarget
                                  : (b.armyCenterValid ? b.armyCenter : BWAPI::Positions::None);
    if (desired.isValid())
    {
      for (auto& u : self->getUnits())
      {
        if (!u || !u->exists() || !u->isCompleted() || u->getType() != BWAPI::UnitTypes::Protoss_Observer) continue;
        if (u->getDistance(desired) > 3 * 32 &&
            rt.allowAction(ApmPriority::Standard) && u->move(desired))
          rt.commitAction();
      }
    }
  }
}
}  // namespace scai
