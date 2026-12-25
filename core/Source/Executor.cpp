#include "Executor.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <vector>

namespace murphy
{
// Demand handlers are free functions (see note in Executor.h).
bool tryExecute(Runtime& rt, const Demand& d, int reserveM, int reserveG);
bool tryBuildStructure(Runtime& rt, const Demand& d);
bool tryTrain(Runtime& rt, const Demand& d, int reserveM, int reserveG);
bool tryAssignGas(Runtime& rt, const Demand& d);
bool tryResearch(Runtime& rt, const Demand& d);
void issueCombatMove(BWAPI::Player self, BWAPI::Unit u, const BWAPI::Position& target, bool forceMove);
void issueArmyOrder(Runtime& rt, const Order& o);
void manageWorkers(Runtime& rt);
void manageSpecialUnits(Runtime& rt);
bool isWorkerReserved(const Runtime& rt, int workerId);
BWAPI::Position nearestVisibleEnemyPos(const PlayerState& st, const BWAPI::Position& from);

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

// True if every 8x8 walk mini-tile inside build tile (tx, ty) is walkable and inside a 1-tile
// map border (rejects cliff edges, ramps/chokes with partial unwalkable corners, and doodads).
bool isTileFullyWalkable(int tx, int ty, int mw, int mh)
{
  if (tx < 1 || ty < 1 || tx >= mw - 1 || ty >= mh - 1) return false;
  const int wx0 = tx * 4;
  const int wy0 = ty * 4;
  for (int dy = 0; dy < 4; ++dy)
  {
    for (int dx = 0; dx < 4; ++dx)
    {
      if (!BWAPI::Broodwar->isWalkable(wx0 + dx, wy0 + dy)) return false;
    }
  }
  return true;
}

// Point-to-segment distance check in tile coordinates for mining lanes (base -> resource).
bool pointNearSegment(double px, double py, double ax, double ay, double bx, double by, double maxDist)
{
  const double sx = bx - ax, sy = by - ay;
  const double len2 = sx * sx + sy * sy;
  if (len2 < 1e-6) return false;
  const double t = ((px - ax) * sx + (py - ay) * sy) / len2;
  if (t < -0.10 || t > 1.15) return false;
  const double clamped = (t < 0.0) ? 0.0 : ((t > 1.0) ? 1.0 : t);
  const double qx = px - (ax + clamped * sx);
  const double qy = py - (ay + clamped * sy);
  return (qx * qx + qy * qy) < (maxDist * maxDist);
}

// Picks a clean, anti-wall-in Terran-style SimCity build tile near the main base:
//   - Same-type clustering (neat grids, capped cluster size so it never forms an accidental wall):
//       * Supply buildings (Supply Depot / Pylon): snap flush on an exact grid (up to 4 per
//         block, e.g. 2x2), with a 2-tile avenue around the outside of each block.
//       * Non-addon production (Barracks / Gateway): snap flush in neat rows/columns (up to 3
//         per cluster), with a 2-tile road around the cluster.
//       * Addon-capable production (Factory / Starport): align in clean vertical columns with a
//         1-tile gap between units and a 2-tile right addon slot so Tanks never jam.
//   - Different building categories, Command Center, cliffs/unwalkable edges, and all mineral /
//     geyser mining lanes always keep generous clearance (2 tiles preferred, 1 tile minimum).
//   - Verifies ground pathability (hasPath) from the main base before accepting.
BWAPI::TilePosition findNearBaseTile(const Runtime& rt, const BWAPI::TilePosition& base, const BWAPI::UnitType& type)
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
                            type == BWAPI::UnitTypes::Terran_Starport ||
                            type == BWAPI::UnitTypes::Protoss_Gateway ||
                            type == BWAPI::UnitTypes::Protoss_Robotics_Facility ||
                            type == BWAPI::UnitTypes::Protoss_Stargate));
  const bool allowFlushCluster = isSupplyType || (isProdType && !type.canBuildAddon());
  const bool allowVerticalColumn = isProdType && type.canBuildAddon();
  const int maxClusterCount = isSupplyType ? 4 : (isProdType ? 3 : 1);
  const int maxClusterW = isSupplyType ? (w * 3) : (w * 3);
  const int maxClusterH = isSupplyType ? (h * 2) : (h * 3);

  struct BldgBox
  {
    int x0, y0, x1, y1;          // raw footprint
    int x1Addon;                 // footprint + 2 tiles right if addon-capable
    BWAPI::UnitType type;
  };
  struct ResBox { int x0, y0, x1, y1; double cx, cy; };

  // 1) Collect local minerals and geysers near the base.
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

  // Unit vector pointing from mineral centroid through the base toward the open side.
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

  // 2) Collect existing buildings (plus pending builds) within search range.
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

  // Helper: true if two boxes of the same type are orthogonally flush and grid-aligned.
  auto isOrthFlushAligned = [](int ax0, int ay0, int ax1, int ay1, const BldgBox& b) -> bool
  {
    const bool hFlush = (ax0 == b.x1 || ax1 == b.x0) && (ay0 == b.y0);
    const bool vFlush = (ay0 == b.y1 || ay1 == b.y0) && (ax0 == b.x0);
    return hFlush || vFlush;
  };

  // Helper: evaluates whether placing at (x0,y0) touching same-type buildings forms a valid,
  // bounded, grid-aligned cluster (e.g. 2x2 Supply Depot block or 3-wide Barracks row).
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
      // Must be within 1 tile (touching edge or corner) to belong to this cluster.
      if (!rectsOverlap(rc.x0 - 1, rc.y0 - 1, rc.x1 + 1, rc.y1 + 1, x0, y0, x1, y1)) continue;
      // Every touched same-type building must sit on the exact same tile grid (no staggered teeth).
      if (((x0 - rc.x0) % w) != 0 || ((y0 - rc.y0) % h) != 0) return false;
      if (isOrthFlushAligned(x0, y0, x1, y1, rc)) hasOrthAnchor = true;
      visited[idx] = true;
      queue.push_back(idx);
    }
    if (!hasOrthAnchor) return false;  // reject diagonal-only corner touch

    // Flood-fill the full connected same-type cluster to enforce size & bbox caps.
    int count = 1;  // includes the candidate itself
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

  // 3) Enumerate and score buildable candidates once.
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
          score -= std::min(proj, 10.0) * 0.35;  // favor the open side away from minerals
        else
          score += (-proj) * 1.4;                // strongly avoid building behind the mineral line
      }

      // Same-type SimCity clustering bonus: pull Depots into tidy 2x2 blocks and
      // Barracks / Factories / Starports into clean aligned rows or columns.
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
          score += minSameDist * 0.25;  // keep new blocks/rows in the same district
      }

      cands.push_back(Cand{ BWAPI::TilePosition(tx, ty), score });
    }
  }
  std::sort(cands.begin(), cands.end(), [](const Cand& a, const Cand& b) { return a.score < b.score; });

  // 4) Multi-tier validation:
  //    Tier 0 (spacious): 2-tile inter-district/CC/cliff buffer, same elevation as main base.
  //    Tier 1 (compact):  1-tile inter-district/CC/cliff buffer, same elevation as main base.
  //    Tier 2 (overflow): 1-tile inter-district/CC/cliff buffer, any reachable flat ground.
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

      // Command Center breathing room (including Comsat addon space on right).
      if (rectsOverlap(base.x - tr.ccPad, base.y - tr.ccPad,
                       base.x + 4 + 2 + tr.ccPad, base.y + 3 + tr.ccPad,
                       x0, y0, x1Addon, y1))
        continue;

      // Building-to-building spacing:
      //   - Different building types always keep full `bldgPad` avenues.
      //   - Same-type Supply / Barracks may snap flush into bounded grid blocks (2x2 / 3x1).
      //   - Same-type addon-capable Production (Factory/Starport) may align vertically with 1-tile gap.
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
          // Allow only if strictly touching (<=1 tile) as part of a valid grid cluster;
          // reject awkward 1-tile non-aligned proximity in Tier 0.
          if (rectsOverlap(rc.x0 - 1, rc.y0 - 1, rc.x1 + 1, rc.y1 + 1, x0, y0, x1, y1))
          {
            touchesSameType = true;
            continue;
          }
        }
        if (rc.type == type && allowVerticalColumn)
        {
          // Clean vertical column with 1-tile gap so Siege Tanks can still roll through.
          if (x0 == rc.x0 && (y0 == rc.y1 + 1 || y1 + 1 == rc.y0))
            continue;
        }
        bad = true;
        break;
      }
      if (bad) continue;
      if (touchesSameType && !flushClusterAllowed(x0, y0, x1, y1)) continue;

      // Mineral / geyser clearance + base-to-resource mining corridors.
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

      // Anti-cliff dead-end: full walkable & same-elevation ring around the footprint.
      for (int py = y0 - tr.cliffPad; py < y1 + tr.cliffPad && !bad; ++py)
      {
        for (int px = x0 - tr.cliffPad; px < x1Addon + tr.cliffPad; ++px)
        {
          if (!isTileFullyWalkable(px, py, mw, mh)) { bad = true; break; }
          if ((BWAPI::Broodwar->getGroundHeight(px, py) / 2) != fpLevel) { bad = true; break; }
        }
      }
      if (bad) continue;

      // Full BWAPI buildability + unit occupancy + blacklist + pending overlap check.
      if (!placementReady(rt, t, type, false)) continue;

      // Ensure ground units can actually walk between the main base and this site.
      if (!BWAPI::Broodwar->hasPath(basePos, tileToCenter(t, w, h))) continue;

      return t;
    }
  }
  return BWAPI::TilePositions::None;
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

// Automatically sends Terran SCVs to repair damaged completed buildings (prioritizing Command
// Centers, Bunkers, Missile Turrets, and heavily damaged structures). Caps total simultaneous
// repairers so mining never collapses.
void repairDamagedBuildings(Runtime& rt, std::map<int, int>& tried)
{
  BWAPI::Player self = BWAPI::Broodwar->self();
  if (!self || !(self->getRace() == BWAPI::Races::Terran)) return;
  if (self->minerals() < 5) return;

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
    const int cur = repairersOn[b->getID()];
    if (cur >= desired) continue;

    const int id = b->getID();
    const std::map<int, int>::iterator it = tried.find(id);
    if (it != tried.end() && frame - it->second < 48) continue;  // retry at most every 2s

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
    tried[id] = frame;
    if (worker->repair(b))
    {
      ++activeRepairers;
      repairersOn[id] += 1;
      rt.recordEvent("cmd: worker#" + std::to_string(worker->getID()) + " repair " + t.getName() +
                     " (" + std::to_string(b->getHitPoints()) + "/" + std::to_string(maxHp) + ")");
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
  repairTriedFrame_.clear();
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
  //     economy reaches 10+ workers) the active ChBuild structure (e.g. 2BB / Academy / Factory)
  //     when its gas requirement is within 30 of ready so Marines/Medics/Research do not starve
  //     tech buildings like parallel Academy + Factory.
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
      // Do not lock training if this build already had enough resources and is only in retry backoff.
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
  //   - Normal: worker -> build -> research -> expand -> train (buildings/tech get first dibs).
  //   - Defend: worker -> train -> build -> research (troops come out immediately; hold expand).
  static const int kNormalOrder[ChCount] = { ChWorker, ChBuild, ChResearch, ChExpand, ChTrain };
  static const int kDefendOrder[ChCount] = { ChWorker, ChTrain, ChBuild, ChResearch, ChExpand };
  const int* order = defending ? kDefendOrder : kNormalOrder;
  for (int ci = 0; ci < ChCount; ++ci)
  {
    const int ch = order[ci];
    if (!hasDemand_[ch] || frame < nextActionFrame_[ch]) continue;
    // Urgent supply lock: hold every other mineral-spending channel until supply starts building.
    if (needUrgentSupply && ch != ChWorker)
    {
      const bool isSupplyAction = (demand_[ch].label == "ensureSupply") || (demand_[ch].unit == supplyProvider);
      if (!isSupplyAction) continue;
    }
    // Under base attack: never spend 400 minerals expanding while defending home.
    if (defending && ch == ChExpand) continue;
    // Do not let research spend minerals/gas currently saved for a tech building (e.g. Factory).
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
      // Failed attempt: back off instead of hammering the game every 2 frames
      // (expensive operations like expansion site search would otherwise stutter).
      // Addons whose parent is just busy training retry faster (6f) so they catch the
      // 12-frame worker-train gap cleanly instead of getting starved by continuous SCVs.
      const bool fastAddonRetry = (ch == ChBuild && demand_[ch].unit.isValid() &&
                                   demand_[ch].unit.isAddon() &&
                                   !rt.isBuildLabelCoolingDown(demand_[ch].label));
      nextActionFrame_[ch] = frame + (fastAddonRetry ? 6 : kFailGap);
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
  // supply / tech demands; also send SCVs to repair damaged Terran buildings promptly.
  if (frame % 12 == 0)
  {
    resumeAbandonedBuildings(rt, resumeTriedFrame_);
    repairDamagedBuildings(rt, repairTriedFrame_);
  }

  // Keep idle workers mining (every 6 frames).
  if (frame % 6 == 0) manageWorkers(rt);

  // Race-specific autonomous unit micro & ammo management (every 12 frames):
  //   - Protoss: auto-build Carrier Interceptors & Reaver Scarabs.
  //   - Terran:  auto-Stim Marines/Firebats in combat & auto Siege/Unsiege Tanks.
  if (frame % 12 == 0) manageSpecialUnits(rt);
}

void manageSpecialUnits(Runtime& rt)
{
  BWAPI::Player self = BWAPI::Broodwar->self();
  if (!self) return;
  const PlayerState& b = rt.bb();
  const bool hasStim = self->hasResearched(BWAPI::TechTypes::Stim_Packs);
  const bool hasSiege = self->hasResearched(BWAPI::TechTypes::Tank_Siege_Mode);
  const int maxInterceptors = self->getUpgradeLevel(BWAPI::UpgradeTypes::Carrier_Capacity) > 0 ? 8 : 4;
  const int maxScarabs = self->getUpgradeLevel(BWAPI::UpgradeTypes::Reaver_Capacity) > 0 ? 10 : 5;
  const bool armyMovingOrder = (b.order.kind == "attack" || b.order.kind == "assist" || b.order.kind == "follow");

  // ---- Terran Comsat Station auto Scanner Sweep against undetected cloaked / burrowed threats ----
  const int frame = BWAPI::Broodwar->getFrameCount();
  if (frame - rt.lastScanFrame_ >= 96)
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
      if (scanPos.isValid() && readyComsat->useTech(BWAPI::TechTypes::Scanner_Sweep, scanPos))
      {
        rt.lastScanFrame_ = frame;
        rt.recordEvent("cmd: Scanner_Sweep at (" + std::to_string(scanPos.x / 32) + "," +
                       std::to_string(scanPos.y / 32) + ")");
      }
    }
  }

  for (auto& u : self->getUnits())
  {
    if (!u || !u->exists() || !u->isCompleted()) continue;
    const BWAPI::UnitType t = u->getType();

    // ---- Protoss ammo production (non-blocking background sub-order) ----
    if (t == BWAPI::UnitTypes::Protoss_Carrier)
    {
      const int total = u->getInterceptorCount() + static_cast<int>(u->getTrainingQueue().size());
      if (total < maxInterceptors && self->minerals() >= BWAPI::UnitTypes::Protoss_Interceptor.mineralPrice())
        u->train(BWAPI::UnitTypes::Protoss_Interceptor);
      continue;
    }
    if (t == BWAPI::UnitTypes::Protoss_Reaver)
    {
      const int total = u->getScarabCount() + static_cast<int>(u->getTrainingQueue().size());
      if (total < maxScarabs && self->minerals() >= BWAPI::UnitTypes::Protoss_Scarab.mineralPrice())
        u->train(BWAPI::UnitTypes::Protoss_Scarab);
      continue;
    }

    // ---- Terran Stim Packs ----
    if (hasStim && (t == BWAPI::UnitTypes::Terran_Marine || t == BWAPI::UnitTypes::Terran_Firebat))
    {
      if (!u->isStimmed() && u->getHitPoints() >= 25 && (u->isAttacking() || u->isStartingAttack()))
      {
        const BWAPI::Position ep = nearestVisibleEnemyPos(b, u->getPosition());
        if (ep.isValid() && ep.getDistance(u->getPosition()) <= 8.0 * 32.0)
          u->useTech(BWAPI::TechTypes::Stim_Packs);
      }
      continue;
    }

    // ---- Terran Siege Tank auto siege / unsiege ----
    if (hasSiege && t == BWAPI::UnitTypes::Terran_Siege_Tank_Tank_Mode)
    {
      const BWAPI::Position ep = nearestVisibleEnemyPos(b, u->getPosition());
      if (ep.isValid())
      {
        const double d = ep.getDistance(u->getPosition());
        if (d >= 4.0 * 32.0 && d <= 11.5 * 32.0)
          u->siege();
      }
      continue;
    }
    if (hasSiege && t == BWAPI::UnitTypes::Terran_Siege_Tank_Siege_Mode)
    {
      const BWAPI::Position ep = nearestVisibleEnemyPos(b, u->getPosition());
      const bool enemyInRange = ep.isValid() && ep.getDistance(u->getPosition()) <= 13.0 * 32.0;
      if (!enemyInRange && armyMovingOrder)
        u->unsiege();
      continue;
    }
  }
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

  // Count how many workers are currently assigned to each mineral patch.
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
    if (isWorkerReserved(rt, u->getID())) continue;  // heading to a construction site
    if (!u->isIdle()) continue;                      // actively mining, gas-gathering, moving, etc.

    if (u->isCarryingMinerals() || u->isCarryingGas())
    {
      u->returnCargo();
      continue;
    }

    // Prefer the least-saturated reachable mineral field near our closest completed base;
    // fall back to any reachable visible mineral field anywhere on the map.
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
          // Saturation tier (0 -> 1 -> 2 workers/patch) dominates, then proximity.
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
  const bool isArchonMerge = (type == BWAPI::UnitTypes::Protoss_Archon || type == BWAPI::UnitTypes::Protoss_Dark_Archon);
  const bool isZergUnitMorph = (type == BWAPI::UnitTypes::Zerg_Lurker ||
                                type == BWAPI::UnitTypes::Zerg_Guardian ||
                                type == BWAPI::UnitTypes::Zerg_Devourer);
  // Never block early worker production when economy is still tiny (< 8 workers).
  const bool applyReserve = !(type.isWorker() && rt.bb().workers < 8);
  const int effMinerals = self->minerals() - (applyReserve ? reserveM : 0);
  const int effGas = self->gas() - (applyReserve ? reserveG : 0);
  if (!isArchonMerge && (effMinerals < type.mineralPrice() || effGas < type.gasPrice())) return false;
  if (type.isWorker() && BWAPI::Broodwar->getFrameCount() - rt.lastWorkerTrainFrame_ < 12) return false;
  if (!isArchonMerge)
  {
    const BWAPI::UnitType prodBase = type.whatBuilds().first;
    int supplyDelta = type.supplyRequired();
    if (isZergUnitMorph && prodBase.isValid())
      supplyDelta = std::max(0, type.supplyRequired() - prodBase.supplyRequired());
    if (supplyDelta > 0 && self->supplyUsed() + supplyDelta > self->supplyTotal()) return false;
  }
  if (!rt.prereqsMet(type)) return false;

  const BWAPI::UnitType producer = type.whatBuilds().first;
  if (!producer.isValid() || producer == BWAPI::UnitTypes::Unknown || producer == BWAPI::UnitTypes::None) return false;

  // Protoss Archon / Dark Archon merge (requires two idle Templars).
  if (isArchonMerge)
  {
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
      if (first->useTech(mergeTech, u))
      {
        rt.recordEvent("cmd: merge " + type.getName());
        return true;
      }
      return false;
    }
    return false;
  }

  for (auto& u : self->getUnits())
  {
    if (!u || !u->exists()) continue;
    if (u->getType() != producer) continue;
    if (!u->isCompleted()) continue;
    if (producer == BWAPI::UnitTypes::Zerg_Larva)
    {
      if (u->morph(type))
      {
        if (type.isWorker()) rt.lastWorkerTrainFrame_ = BWAPI::Broodwar->getFrameCount();
        rt.recordEvent("cmd: morph " + type.getName());
        return true;
      }
      continue;
    }
    if (isZergUnitMorph)
    {
      if (u->isMorphing()) continue;
      if (u->morph(type)) { rt.recordEvent("cmd: morph " + type.getName()); return true; }
      continue;
    }
    if (u->isConstructing()) continue;
    if (u->isTraining()) continue;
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

  // Terran addons (Machine Shop, Comsat Station, Control Tower, etc.) are built by their parent structure.
  if (type.isAddon())
  {
    const BWAPI::UnitType parent = type.whatBuilds().first;
    if (!parent.isValid()) return false;
    bool attempted = false;
    for (auto& u : self->getUnits())
    {
      if (!u || !u->exists()) continue;
      if (u->getType() != parent || !u->isCompleted()) continue;
      if (u->getAddon() != nullptr || !u->isIdle()) continue;
      attempted = true;
      if (u->buildAddon(type))
      {
        rt.recordEvent("cmd: buildAddon " + tname + " on " + parent.getName() + "#" + std::to_string(u->getID()));
        return true;
      }
      rt.recordEvent("fail: buildAddon " + tname + " err=" + BWAPI::Broodwar->getLastError().c_str());
    }
    if (attempted) rt.blockBuildAttempt(d.label, BWAPI::TilePositions::None, BWAPI::Broodwar->getFrameCount());
    return false;
  }

  // Zerg building morphs (Lair, Hive, Sunken Colony, Spore Colony, Greater Spire).
  if (type == BWAPI::UnitTypes::Zerg_Lair || type == BWAPI::UnitTypes::Zerg_Hive ||
      type == BWAPI::UnitTypes::Zerg_Sunken_Colony || type == BWAPI::UnitTypes::Zerg_Spore_Colony ||
      type == BWAPI::UnitTypes::Zerg_Greater_Spire)
  {
    const BWAPI::UnitType parent = type.whatBuilds().first;
    if (!parent.isValid()) return false;
    for (auto& u : self->getUnits())
    {
      if (!u || !u->exists() || u->getType() != parent || !u->isCompleted()) continue;
      if (u->isMorphing() || u->isResearching() || u->isUpgrading()) continue;
      if (u->morph(type))
      {
        rt.recordEvent("cmd: morphBuilding " + tname + " from " + parent.getName() + "#" + std::to_string(u->getID()));
        return true;
      }
      rt.recordEvent("fail: morphBuilding " + tname + " err=" + BWAPI::Broodwar->getLastError().c_str());
    }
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

  // StarCraft rejects worker->build() onto unexplored fog-of-war tiles with Unbuildable_Location.
  // Send a worker to reveal the expansion site first instead of failing and blacklisting it.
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

// Issues a decisive, non-jittery move or attack-move to a single combat unit.
// Never cancels an active attack frame, interrupts a unit already engaging an enemy in range,
// interrupts a Medic actively healing, or re-spams AttackMove toward the same target area.
void issueCombatMove(BWAPI::Player self, BWAPI::Unit u, const BWAPI::Position& target, bool forceMove)
{
  if (!u || !u->exists() || !target.isValid()) return;
  if (u->isSieged()) return;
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

  // If the unit is already actively attacking a living enemy unit/building nearby, let it
  // finish shooting instead of resetting its attack cooldown / target acquisition.
  if (u->isAttacking() || ord == BWAPI::Orders::AttackUnit)
  {
    BWAPI::Unit ot = u->getOrderTarget();
    if (ot && ot->exists() && ot->getPlayer() != self &&
        (u->isInWeaponRange(ot) || u->getDistance(ot) <= 10 * 32))
      return;
  }

  // Already decisively attack-moving / heal-moving toward the same region: do not re-issue.
  if (ord == BWAPI::Orders::AttackMove || ord == BWAPI::Orders::HealMove)
  {
    const BWAPI::Position otp = u->getOrderTargetPosition();
    if (otp.isValid() && otp.getDistance(target) <= 5 * 32) return;
  }

  // Already standing right at the destination: avoid dancing in place on empty ground.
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
    const int frame = BWAPI::Broodwar->getFrameCount();
    BWAPI::Position threatPos = BWAPI::Positions::None;
    int bestThreatDist = 0x7fffffff;

    // 1) Look for any visible enemy threatening our bases (main + expansions) or the defended
    //    target (e.g. allyBase), picking the closest threat to our defending army.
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
      rt.defendAnchorUntilFrame_ = frame + 120;  // 5s commit hysteresis
      target = threatPos;
    }
    else if (o.target == "selfBase" && b.lastDamagedSelfPosValid && (b.seconds - b.lastDamagedSelf) <= 6.0)
    {
      // Building was just hit by an enemy outside sight (e.g. high ground / fog): rush that spot.
      rt.defendAnchor_ = b.lastDamagedSelfPos;
      rt.defendAnchorUntilFrame_ = frame + 120;
      target = b.lastDamagedSelfPos;
    }
    else if (rt.defendAnchor_.isValid() && frame < rt.defendAnchorUntilFrame_)
    {
      // Keep defenders committed to the last contact point briefly instead of snapping back
      // to the rally point the instant an enemy flickers out of vision.
      if (armyCenter.getDistance(rt.defendAnchor_) <= 4.0 * 32.0)
      {
        // Reached the contact point and area is clear: release lock smoothly.
        rt.defendAnchorUntilFrame_ = 0;
      }
      else
      {
        target = rt.defendAnchor_;
      }
    }

    const bool activeDefense = threatPos.isValid() ||
                               (rt.defendAnchor_.isValid() && frame < rt.defendAnchorUntilFrame_);
    if (!activeDefense && o.target == "selfBase" && b.selfBase.isValid())
    {
      // Peaceful guard duty: rally units ~7 tiles toward the open front of the base
      // (away from minerals) instead of piling onto the Command Center, and leave units
      // already stationed near the rally point calm.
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
