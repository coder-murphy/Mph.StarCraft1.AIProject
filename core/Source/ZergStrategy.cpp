#include "ZergStrategy.h"

#include <algorithm>
#include <cmath>
#include <vector>

#include "PlacementUtil.h"
#include "Runtime.h"

namespace scai
{
using namespace placement;

namespace
{
bool isZergUnitMorphType(BWAPI::UnitType type)
{
  return type == BWAPI::UnitTypes::Zerg_Lurker ||
         type == BWAPI::UnitTypes::Zerg_Guardian ||
         type == BWAPI::UnitTypes::Zerg_Devourer;
}
}  // namespace

ZergStrategy::ZergStrategy()
  : lastOverlordOrderFrame_(-100000)
{
}

void ZergStrategy::reset()
{
  lastOverlordOrderFrame_ = -100000;
  lastDefilerCastFrame_.clear();
}

int ZergStrategy::countEquivalentUnits(const PlayerState& st, BWAPI::UnitType type, bool includePending) const
{
  if (type == BWAPI::UnitTypes::Zerg_Hatchery)
  {
    return includePending ? (st.countAll(BWAPI::UnitTypes::Zerg_Lair) + st.countAll(BWAPI::UnitTypes::Zerg_Hive))
                          : (st.countDone(BWAPI::UnitTypes::Zerg_Lair) + st.countDone(BWAPI::UnitTypes::Zerg_Hive));
  }
  if (type == BWAPI::UnitTypes::Zerg_Lair)
  {
    return includePending ? st.countAll(BWAPI::UnitTypes::Zerg_Hive)
                          : st.countDone(BWAPI::UnitTypes::Zerg_Hive);
  }
  if (type == BWAPI::UnitTypes::Zerg_Spire)
  {
    return includePending ? st.countAll(BWAPI::UnitTypes::Zerg_Greater_Spire)
                          : st.countDone(BWAPI::UnitTypes::Zerg_Greater_Spire);
  }
  return 0;
}

int ZergStrategy::maxConcurrentSupplyProviders(const Runtime& rt) const
{
  // Overlords take ~40s to morph; allow 2 in progress once mid-game supply pressure begins.
  return (rt.bb().supplyTotal >= 36.0) ? 2 : 1;
}

bool ZergStrategy::allowWorkerTrain(const Runtime& rt) const
{
  const PlayerState& b = rt.bb();
  const bool hasCombatTech = (b.countDone(BWAPI::UnitTypes::Zerg_Spawning_Pool) > 0 ||
                              b.countDone(BWAPI::UnitTypes::Zerg_Hydralisk_Den) > 0 ||
                              b.countDone(BWAPI::UnitTypes::Zerg_Spire) > 0 ||
                              b.countDone(BWAPI::UnitTypes::Zerg_Greater_Spire) > 0);
  if (!hasCombatTech) return true;

  const int larvae = b.countAll(BWAPI::UnitTypes::Zerg_Larva);
  // Under attack: save scarce Larvae for combat units once minimal economy exists.
  if (b.mode == "defend" && b.workers >= 6 && larvae <= 2) return false;

  // Outside defend: when only 1 Larva is available and economy is past initial opening,
  // pace Drones every 2.5s (60 frames) so Zerglings/Hydras/Mutas get a share of the Larva pool.
  if (b.workers >= 9 && larvae <= 1 && (b.frame - rt.lastWorkerTrainFrame_) < 60)
    return false;

  return true;
}

bool ZergStrategy::isSpecialBuildType(BWAPI::UnitType type) const
{
  return type == BWAPI::UnitTypes::Zerg_Lair ||
         type == BWAPI::UnitTypes::Zerg_Hive ||
         type == BWAPI::UnitTypes::Zerg_Sunken_Colony ||
         type == BWAPI::UnitTypes::Zerg_Spore_Colony ||
         type == BWAPI::UnitTypes::Zerg_Greater_Spire;
}

bool ZergStrategy::canBuildSpecial(const Runtime& rt, BWAPI::UnitType type) const
{
  (void)rt;
  if (!isSpecialBuildType(type)) return false;
  BWAPI::Player self = BWAPI::Broodwar->self();
  if (!self) return false;
  const BWAPI::UnitType parent = type.whatBuilds().first;
  if (!parent.isValid()) return false;
  for (auto& u : self->getUnits())
  {
    if (u && u->exists() && u->getType() == parent && u->isCompleted() &&
        !u->isMorphing() && !u->isResearching() && !u->isUpgrading())
      return true;
  }
  return false;
}

bool ZergStrategy::tryBuildSpecial(Runtime& rt, const Demand& d)
{
  BWAPI::Player self = BWAPI::Broodwar->self();
  if (!self) return false;
  const BWAPI::UnitType type = d.unit;
  if (!isSpecialBuildType(type)) return false;
  const BWAPI::UnitType parent = type.whatBuilds().first;
  if (!parent.isValid()) return false;

  const std::string tname = type.getName();
  for (auto& u : self->getUnits())
  {
    if (!u || !u->exists() || u->getType() != parent || !u->isCompleted()) continue;
    if (u->isMorphing() || u->isResearching() || u->isUpgrading()) continue;
    if (!rt.allowAction(ApmPriority::Critical)) return false;
    if (u->morph(type))
    {
      rt.commitAction();
      rt.recordEvent("cmd: morphBuilding " + tname + " from " + parent.getName() + "#" + std::to_string(u->getID()));
      return true;
    }
    rt.recordEvent("fail: morphBuilding " + tname + " err=" + BWAPI::Broodwar->getLastError().c_str());
  }
  return false;
}

bool ZergStrategy::isSpecialTrainType(BWAPI::UnitType type) const
{
  if (!type.isValid() || type == BWAPI::UnitTypes::Unknown || type == BWAPI::UnitTypes::None) return false;
  if (isZergUnitMorphType(type)) return true;
  return type.whatBuilds().first == BWAPI::UnitTypes::Zerg_Larva;
}

bool ZergStrategy::hasIdleSpecialProducer(const Runtime& rt, BWAPI::UnitType type) const
{
  const BWAPI::UnitType producer = type.whatBuilds().first;
  if (!producer.isValid()) return false;
  if (producer == BWAPI::UnitTypes::Zerg_Larva)
    return rt.bb().countAll(BWAPI::UnitTypes::Zerg_Larva) > 0;

  if (isZergUnitMorphType(type))
  {
    BWAPI::Player self = BWAPI::Broodwar->self();
    if (!self) return false;
    for (auto& u : self->getUnits())
    {
      if (u && u->exists() && u->getType() == producer && u->isCompleted() && !u->isMorphing())
        return true;
    }
  }
  return false;
}

bool ZergStrategy::tryTrainSpecial(Runtime& rt, const Demand& d, int reserveM, int reserveG)
{
  BWAPI::Player self = BWAPI::Broodwar->self();
  if (!self) return false;
  const BWAPI::UnitType type = d.unit;
  if (!isSpecialTrainType(type)) return false;

  int pendM = 0, pendG = 0;
  if (!(type.isWorker() && rt.bb().workers < 6))
    rt.pendingBuildCost(pendM, pendG);
  const bool applyReserve = !(type.isWorker() && rt.bb().workers < 8);
  const int effM = self->minerals() - pendM - (applyReserve ? reserveM : 0);
  const int effG = self->gas() - pendG - (applyReserve ? reserveG : 0);
  if (effM < type.mineralPrice() || effG < type.gasPrice()) return false;
  if (type.isWorker() && BWAPI::Broodwar->getFrameCount() - rt.lastWorkerTrainFrame_ < 12) return false;

  const BWAPI::UnitType producer = type.whatBuilds().first;
  int supplyDelta = type.supplyRequired();
  if (isZergUnitMorphType(type) && producer.isValid())
    supplyDelta = std::max(0, type.supplyRequired() - producer.supplyRequired());
  if (supplyDelta > 0 && self->supplyUsed() + supplyDelta > self->supplyTotal()) return false;
  if (!rt.prereqsMet(type)) return false;

  for (auto& u : self->getUnits())
  {
    if (!u || !u->exists() || u->getType() != producer || !u->isCompleted()) continue;
    if (producer == BWAPI::UnitTypes::Zerg_Larva)
    {
      if (!rt.allowAction(ApmPriority::Critical)) return false;
      if (u->morph(type))
      {
        rt.commitAction();
        if (type.isWorker()) rt.lastWorkerTrainFrame_ = BWAPI::Broodwar->getFrameCount();
        rt.recordEvent("cmd: morph " + type.getName());
        return true;
      }
      continue;
    }
    if (isZergUnitMorphType(type))
    {
      if (u->isMorphing()) continue;
      if (!rt.allowAction(ApmPriority::Critical)) return false;
      if (u->morph(type))
      {
        rt.commitAction();
        rt.recordEvent("cmd: morph " + type.getName());
        return true;
      }
    }
  }
  return false;
}

// Creep-aware compact Zerg building placement:
//   - Searches around all own Hatcheries/Lairs/Hives (main preferred) so Creep buildings
//     always find valid Creep tiles even on the tight early-game single-Hatchery radius.
//   - Macro Hatcheries do not require Creep and prefer open ground near base away from minerals.
BWAPI::TilePosition ZergStrategy::findBuildTile(const Runtime& rt, const BWAPI::TilePosition& base, BWAPI::UnitType type)
{
  if (!base.isValid()) return BWAPI::TilePositions::None;
  BWAPI::Player self = BWAPI::Broodwar->self();
  if (!self) return BWAPI::TilePositions::None;

  const int w = type.tileWidth();
  const int h = type.tileHeight();
  const int mw = BWAPI::Broodwar->mapWidth();
  const int mh = BWAPI::Broodwar->mapHeight();
  const bool needsCreep = type.requiresCreep();
  const BWAPI::Position basePos = baseCenter(base);

  // Collect all own Hatcheries/Lairs/Hives as search anchors (main base first).
  std::vector<BWAPI::TilePosition> anchors;
  anchors.push_back(base);
  for (auto& u : self->getUnits())
  {
    if (!u || !u->exists() || !u->getType().isResourceDepot()) continue;
    const BWAPI::TilePosition tp = u->getTilePosition();
    if (!tp.isValid()) continue;
    bool dup = false;
    for (size_t i = 0; i < anchors.size(); ++i)
      if (tileDist(anchors[i], tp) < 3.0) { dup = true; break; }
    if (!dup) anchors.push_back(tp);
  }

  // Collect local mineral spots for mining-lane protection.
  struct ResBox { int x0, y0, x1, y1; double cx, cy; };
  std::vector<ResBox> localRes;
  const PlayerState& st = rt.bb();
  for (size_t i = 0; i < st.mineralSpots.size(); ++i)
  {
    const BWAPI::TilePosition& mt = st.mineralSpots[i].tile;
    if (!mt.isValid()) continue;
    bool nearAny = false;
    for (size_t a = 0; a < anchors.size(); ++a)
      if (tileDist(mt, anchors[a]) <= 14.0) { nearAny = true; break; }
    if (!nearAny) continue;
    ResBox rb;
    rb.x0 = mt.x; rb.y0 = mt.y; rb.x1 = mt.x + 2; rb.y1 = mt.y + 1;
    rb.cx = mt.x + 1.0; rb.cy = mt.y + 0.5;
    localRes.push_back(rb);
  }

  struct BldgBox { int x0, y0, x1, y1; };
  std::vector<BldgBox> localBuildings;
  for (auto& u : BWAPI::Broodwar->getAllUnits())
  {
    if (!u || !u->exists()) continue;
    const BWAPI::UnitType ut = u->getType();
    if (!ut.isBuilding() || ut.isResourceContainer()) continue;
    const BWAPI::TilePosition tp = u->getTilePosition();
    if (!tp.isValid()) continue;
    localBuildings.push_back(BldgBox{ tp.x, tp.y, tp.x + ut.tileWidth(), tp.y + ut.tileHeight() });
  }
  for (size_t i = 0; i < rt.pendingBuilds_.size(); ++i)
  {
    const Runtime::PendingBuild& pb = rt.pendingBuilds_[i];
    if (!pb.tile.isValid()) continue;
    localBuildings.push_back(BldgBox{ pb.tile.x, pb.tile.y, pb.tile.x + pb.type.tileWidth(), pb.tile.y + pb.type.tileHeight() });
  }

  struct Tier { int bldgPad; int ccPad; int resPad; };
  static const Tier kTiers[2] = {
    { 1, 1, 1 },  // compact Zerg creep-friendly spacing
    { 0, 1, 1 }   // tight fallback when early creep area is small
  };

  const int R = needsCreep ? 12 : 16;

  for (int ti = 0; ti < 2; ++ti)
  {
    const Tier& tr = kTiers[ti];
    for (size_t ai = 0; ai < anchors.size(); ++ai)
    {
      const BWAPI::TilePosition& anc = anchors[ai];
      const double acx = anc.x + 2.0;
      const double acy = anc.y + 1.5;

      struct Cand { BWAPI::TilePosition tp; double score; };
      std::vector<Cand> cands;
      cands.reserve(256);

      for (int dy = -R; dy <= R; ++dy)
      {
        for (int dx = -R; dx <= R; ++dx)
        {
          const int tx = anc.x + dx;
          const int ty = anc.y + dy;
          if (tx < 2 || ty < 2 || tx + w + 1 >= mw || ty + h + 1 >= mh) continue;
          if (needsCreep && !BWAPI::Broodwar->hasCreep(tx, ty)) continue;
          if (!BWAPI::Broodwar->isBuildable(tx, ty, true)) continue;
          const double cx = tx + w * 0.5;
          const double cy = ty + h * 0.5;
          const double d = std::sqrt((cx - acx) * (cx - acx) + (cy - acy) * (cy - acy));
          if (d < 3.0 || d > static_cast<double>(R)) continue;
          cands.push_back(Cand{ BWAPI::TilePosition(tx, ty), d });
        }
      }
      std::sort(cands.begin(), cands.end(), [](const Cand& a, const Cand& b) { return a.score < b.score; });

      for (size_t i = 0; i < cands.size(); ++i)
      {
        const BWAPI::TilePosition& t = cands[i].tp;
        const int x0 = t.x, y0 = t.y, x1 = x0 + w, y1 = y0 + h;

        if (rectsOverlap(anc.x - tr.ccPad, anc.y - tr.ccPad, anc.x + 4 + tr.ccPad, anc.y + 3 + tr.ccPad, x0, y0, x1, y1))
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
          if (pointNearSegment(cx, cy, acx, acy, rb.cx, rb.cy, 2.0))
          {
            bad = true;
            break;
          }
        }
        if (bad) continue;

        if (!placementReady(rt, t, type, false)) continue;
        if (!BWAPI::Broodwar->hasPath(basePos, tileToCenter(t, w, h))) continue;
        return t;
      }
    }
  }
  return BWAPI::TilePositions::None;
}

void ZergStrategy::microSpecialUnits(Runtime& rt)
{
  BWAPI::Player self = BWAPI::Broodwar->self();
  if (!self) return;
  const PlayerState& b = rt.bb();
  const int frame = BWAPI::Broodwar->getFrameCount();
  const bool armyMovingOrder = (b.order.kind == "attack" || b.order.kind == "assist" || b.order.kind == "follow");

  // 1) Lurker auto burrow / unburrow.
  for (auto& u : self->getUnits())
  {
    if (!u || !u->exists() || !u->isCompleted()) continue;
    if (u->getType() != BWAPI::UnitTypes::Zerg_Lurker) continue;
    const BWAPI::Position ep = nearestVisibleEnemyPos(b, u->getPosition());
    if (!u->isBurrowed())
    {
      if (ep.isValid() && ep.getDistance(u->getPosition()) <= 6.5 * 32.0 &&
          rt.allowAction(ApmPriority::Standard) && u->burrow())
        rt.commitAction();
    }
    else
    {
      const bool enemyNear = ep.isValid() && ep.getDistance(u->getPosition()) <= 8.0 * 32.0;
      if (!enemyNear && armyMovingOrder &&
          rt.allowAction(ApmPriority::Standard) && u->unburrow())
        rt.commitAction();
    }
  }

  // 2) Overlord survival & mobile detection (send 1 healthy Overlord with the army; pull
  //    damaged Overlords back to safety).
  if (frame - lastOverlordOrderFrame_ >= 36 && b.selfBase.isValid())
  {
    lastOverlordOrderFrame_ = frame;
    const BWAPI::Position home = baseCenter(b.selfBase);
    BWAPI::Unit escort = nullptr;
    for (auto& u : self->getUnits())
    {
      if (!u || !u->exists() || !u->isCompleted() || u->getType() != BWAPI::UnitTypes::Zerg_Overlord) continue;
      if (u->isUnderAttack() || u->getHitPoints() < 120)
      {
        if (u->getDistance(home) > 5 * 32 &&
            rt.allowAction(ApmPriority::Standard) && u->move(home))
          rt.commitAction();
        continue;
      }
      if (!escort && u->getHitPoints() >= 150) escort = u;
    }
    if (escort && b.armyCenterValid && !b.combatUnits.empty())
    {
      if (escort->getDistance(b.armyCenter) > 4 * 32 &&
          rt.allowAction(ApmPriority::Standard) && escort->move(b.armyCenter))
        rt.commitAction();
    }
  }

  // 3) Defilers: Dark Swarm / Plague / Consume and following the army.
  microDefilers(rt);
}

void ZergStrategy::microDefilers(Runtime& rt)
{
  BWAPI::Player self = BWAPI::Broodwar->self();
  if (!self) return;
  const PlayerState& b = rt.bb();
  const int frame = BWAPI::Broodwar->getFrameCount();
  if (frame % 6 != 0) return;
  const double kTile = 32.0;

  std::vector<BWAPI::Unit> defilers;
  std::vector<BWAPI::Unit> zerglings;
  for (auto& u : self->getUnits())
  {
    if (!u || !u->exists() || !u->isCompleted()) continue;
    if (u->getType() == BWAPI::UnitTypes::Zerg_Defiler) defilers.push_back(u);
    else if (u->getType() == BWAPI::UnitTypes::Zerg_Zergling) zerglings.push_back(u);
  }
  if (defilers.empty()) return;

  // Visible enemy fighting units (no buildings / workers) as Plague and Swarm inputs.
  std::vector<BWAPI::Unit> foes;
  for (auto e : BWAPI::Broodwar->enemies())
  {
    if (!e || e->isDefeated()) continue;
    for (auto& eu : e->getUnits())
    {
      if (!eu || !eu->exists() || !eu->isVisible()) continue;
      const BWAPI::UnitType et = eu->getType();
      if (et.isBuilding() || et.isWorker() || et.isSpell() || et.isInvincible()) continue;
      foes.push_back(eu);
    }
  }

  const bool hasPlague = self->hasResearched(BWAPI::TechTypes::Plague);
  const bool hasConsume = self->hasResearched(BWAPI::TechTypes::Consume);

  for (auto& d : defilers)
  {
    const int id = d->getID();
    const std::map<int, int>::const_iterator last = lastDefilerCastFrame_.find(id);
    if (last != lastDefilerCastFrame_.end() && frame - last->second < 36) continue;
    if (d->isUnderStorm() || d->isBurrowed()) continue;

    const BWAPI::Position dp = d->getPosition();
    const int energy = d->getEnergy();
    int near9 = 0;
    int near12 = 0;
    for (size_t i = 0; i < foes.size(); ++i)
    {
      const double dist = foes[i]->getDistance(dp);
      if (dist <= 9 * kTile) ++near9;
      if (dist <= 12 * kTile) ++near12;
    }

    // Plague on a dense enemy cluster (it also hurts our own units, so require few of ours inside).
    if (hasPlague && energy >= 150 && near9 >= 3)
    {
      BWAPI::Position best = BWAPI::Positions::None;
      int bestScore = 2;
      for (size_t i = 0; i < foes.size(); ++i)
      {
        if (foes[i]->getDistance(dp) > 9 * kTile) continue;
        const BWAPI::Position c = foes[i]->getPosition();
        int enemyN = 0;
        int ownN = 0;
        for (size_t k = 0; k < foes.size(); ++k)
          if (foes[k]->getDistance(c) <= 3 * kTile) ++enemyN;
        for (auto& ou : self->getUnits())
          if (ou && ou->exists() && !ou->getType().isBuilding() && ou->getDistance(c) <= 3 * kTile) ++ownN;
        const int score = enemyN - 2 * ownN;
        if (enemyN >= 3 && score > bestScore) { bestScore = score; best = c; }
      }
      if (best.isValid() && rt.allowAction(ApmPriority::Standard) &&
          d->useTech(BWAPI::TechTypes::Plague, best))
      {
        rt.commitAction();
        lastDefilerCastFrame_[id] = frame;
        continue;
      }
    }

    // Dark Swarm over our own army when it fights enemy ground units.
    if (energy >= 100 && near9 >= 3 && b.armyCenterValid)
    {
      int friends = 0;
      for (auto& cu : b.combatUnits)
        if (cu && cu->exists() && cu->getDistance(b.armyCenter) <= 6 * kTile) ++friends;
      if (friends >= 4 && b.armyCenter.getDistance(dp) <= 9 * kTile &&
          rt.allowAction(ApmPriority::Standard) &&
          d->useTech(BWAPI::TechTypes::Dark_Swarm, b.armyCenter))
      {
        rt.commitAction();
        lastDefilerCastFrame_[id] = frame;
        continue;
      }
    }

    // Consume a Zergling for energy while the field is quiet (keep at least 6 Zerglings).
    if (hasConsume && energy <= 100 && near12 == 0 && zerglings.size() >= 6)
    {
      BWAPI::Unit food = nullptr;
      double bestD = 6 * kTile;
      for (auto& z : zerglings)
      {
        const double dist = z->getDistance(dp);
        if (dist < bestD) { bestD = dist; food = z; }
      }
      if (food && rt.allowAction(ApmPriority::Standard) &&
          d->useTech(BWAPI::TechTypes::Consume, food))
      {
        rt.commitAction();
        lastDefilerCastFrame_[id] = frame;
        continue;
      }
    }

    // Follow the army from slightly behind when not fighting.
    if (near12 == 0 && b.armyCenterValid && !b.combatUnits.empty() &&
        dp.getDistance(b.armyCenter) > 6 * kTile &&
        rt.allowAction(ApmPriority::Standard) && d->move(b.armyCenter))
    {
      rt.commitAction();
      lastDefilerCastFrame_[id] = frame - 12;  // short debounce for plain moves
    }
  }
}
}  // namespace scai
