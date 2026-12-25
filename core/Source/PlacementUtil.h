#pragma once

#include <BWAPI.h>

#include <cmath>

#include "Runtime.h"

namespace murphy
{
namespace placement
{
inline double tileDist(const BWAPI::TilePosition& a, const BWAPI::TilePosition& b)
{
  const double dx = static_cast<double>(a.x - b.x);
  const double dy = static_cast<double>(a.y - b.y);
  return std::sqrt(dx * dx + dy * dy);
}

inline BWAPI::Position tileToCenter(const BWAPI::TilePosition& tp, int wTiles, int hTiles)
{
  BWAPI::Position p(tp);
  p.x += (wTiles * 32) / 2;
  p.y += (hTiles * 32) / 2;
  return p;
}

inline BWAPI::Position baseCenter(const BWAPI::TilePosition& tp)
{
  return tileToCenter(tp, 4, 3);
}

inline bool rectsOverlap(int ax0, int ay0, int ax1, int ay1, int bx0, int by0, int bx1, int by1)
{
  return ax0 < bx1 && bx0 < ax1 && ay0 < by1 && by0 < ay1;
}

inline bool overlapsPending(const Runtime& rt, const BWAPI::TilePosition& tile, const BWAPI::UnitType& type)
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
                     tile.x, tile.y, tile.x + w, tile.y + h))
      return true;
  }
  return false;
}

inline bool placementReady(const Runtime& rt, const BWAPI::TilePosition& tile, const BWAPI::UnitType& type, bool isRefinery)
{
  if (!tile.isValid()) return false;
  if (rt.isTileBlocked(tile)) return false;
  if (!rt.isFootprintFree(tile, type, isRefinery)) return false;
  return !overlapsPending(rt, tile, type);
}

inline bool isTileFullyWalkable(int tx, int ty, int mw, int mh)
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

inline bool pointNearSegment(double px, double py, double ax, double ay, double bx, double by, double maxDist)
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

inline bool isWorkerReserved(const Runtime& rt, int workerId)
{
  for (size_t i = 0; i < rt.pendingBuilds_.size(); ++i)
  {
    if (rt.pendingBuilds_[i].workerId == workerId) return true;
  }
  return false;
}

inline BWAPI::Position nearestVisibleEnemyPos(const PlayerState& st, const BWAPI::Position& from)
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
}  // namespace placement
}  // namespace murphy
