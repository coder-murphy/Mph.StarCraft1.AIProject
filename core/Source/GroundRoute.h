#pragma once

#include <BWAPI.h>
#include <algorithm>
#include <array>
#include <cstdlib>
#include <map>
#include <vector>

namespace scai
{
// Each node is the centre of a 32px footprint on a 16px grid. A bridge need
// not line up with build tiles, and a single walk cell isn't a Dragoon lane.
class GroundRoute
{
  using Position = BWAPI::Position;
  int width_ = 0, height_ = 0;
  using Grid = std::vector<unsigned char>;
  Grid terrain_, open_;
  using Box = std::array<int, 4>;
  std::vector<Box> obstacles_;
  struct Field
  {
    int goal = -1, used = -1;
    std::vector<int> distance;
  };
  Field fields_[6];  // Front, home, ally, and patrol destinations.
  int tick_ = 0;
  struct Progress { Position pos; int since = -1, seen = -1, retry = -1; };
  std::map<int, Progress> progress_;
  int nextCleanup_ = 0;

  void init()
  {
    if (!open_.empty()) return;
    width_ = BWAPI::Broodwar->mapWidth() * 2;
    height_ = BWAPI::Broodwar->mapHeight() * 2;
    open_.resize(width_ * height_);
    std::vector<unsigned char> clear(open_.size());
    for (int y = 0; y < height_; ++y)
      for (int x = 0; x < width_; ++x)
      {
        const int i = y * width_ + x;
        clear[i] = BWAPI::Broodwar->isWalkable(2*x, 2*y) &&
                   BWAPI::Broodwar->isWalkable(2*x+1, 2*y) &&
                   BWAPI::Broodwar->isWalkable(2*x, 2*y+1) &&
                   BWAPI::Broodwar->isWalkable(2*x+1, 2*y+1);
        if (x && y) open_[i] = clear[i] && clear[i-1] && clear[i-width_] && clear[i-width_-1];
      }
    terrain_ = open_;
  }

  Position point(int i) const { return Position((i % width_) * 16, (i / width_) * 16); }

  bool exact(Position p, int snapped) const
  {
    if (snapped < 0) return false;
    if (point(snapped) == p) return true;
    if (point(snapped).getDistance(p) > 12) return false;
    for (const auto& box : obstacles_)
      if (p.x >= box[0] && p.x <= box[2] && p.y >= box[1] && p.y <= box[3]) return false;
    return true;
  }

  int node(Position p, const Grid& grid, int radius = 4) const
  {
    if (!p.isValid()) return -1;
    const int x = (p.x + 8) / 16, y = (p.y + 8) / 16;
    if (x < width_ && y < height_ && grid[y*width_+x]) return y*width_+x;
    int best = -1, cost = (radius*16+1)*(radius*16+1);
    for (int j = std::max(1, y-radius); j <= std::min(height_-1, y+radius); ++j)
      for (int k = std::max(1, x-radius); k <= std::min(width_-1, x+radius); ++k)
      {
        const int i = j * width_ + k;
        if (!grid[i]) continue;
        const int dx = k*16 - p.x, dy = j*16 - p.y;
        const int d = dx*dx + dy*dy;
        if (d < cost) { best = i; cost = d; }
      }
    return best;
  }

  // Check the segment itself, including both sides of diagonal corners.
  bool straight(int a, int b, const Grid& grid) const
  {
    if (a < 0 || b < 0) return false;
    int x = a % width_, y = a / width_;
    const int bx = b % width_, by = b / width_;
    const int dx = std::abs(bx-x), dy = std::abs(by-y);
    const int sx = x < bx ? 1 : -1, sy = y < by ? 1 : -1;
    int err = dx - dy;
    while (x != bx || y != by)
    {
      const int twice = err * 2, prev = y * width_ + x;
      if (twice > -dy) { if (!grid[prev+sx]) return false; x += sx; err -= dy; }
      if (twice < dx) { if (!grid[prev+sy*width_]) return false; y += sy; err += dx; }
      if (!grid[y*width_+x]) return false;
    }
    return true;
  }

  // Reverse flood from the actual objective, shared by every squad member.
  const std::vector<int>& distances(int goal)
  {
    Field* slot = &fields_[0];
    for (auto& f : fields_)
    {
      if (f.goal == goal) { f.used = ++tick_; return f.distance; }
      if (f.used < slot->used) slot = &f;
    }
    slot->goal = goal;
    slot->used = ++tick_;
    auto& d = slot->distance;
    d.assign(open_.size(), -1);
    std::vector<int> queue;
    queue.reserve(d.size());
    queue.push_back(goal);
    d[goal] = 0;
    for (size_t head = 0; head < queue.size(); ++head)
    {
      const int i = queue[head];
      for (int n : {i-1, i+1, i-width_, i+width_})
      {
        if (n < 0 || n >= static_cast<int>(d.size()) || !open_[n] || d[n] >= 0) continue;
        d[n] = d[i] + 1;
        queue.push_back(n);
      }
    }
    return d;
  }

public:
  // Actual buildings and reservations share one collision map. Ignore
  // mobile units so a passing column never invalidates every squad's BFS.
  template<class Reservations>
  void updateObstacles(const Reservations& pending)
  {
    init();
    std::vector<Box> boxes;
    auto add = [&](Position p, BWAPI::UnitType t) {
      if (!p.isValid()) return;
      // Expand by the asymmetric bounds of a Dragoon around its centre.
      boxes.push_back({p.x-t.dimensionLeft()-16, p.y-t.dimensionUp()-16,
                       p.x+t.dimensionRight()+15, p.y+t.dimensionDown()+15});
    };
    for (auto u : BWAPI::Broodwar->getAllUnits())
    {
      if (!u || !u->exists() || u->isFlying()) continue;
      const auto t = u->getType();
      if (t.isBuilding() || t.isResourceContainer()) add(u->getPosition(), t);
    }
    for (const auto& b : pending)
      if (b.tile.isValid() && b.type.isBuilding())
        add(Position(b.tile) + Position(b.type.tileWidth()*16, b.type.tileHeight()*16), b.type);
    std::sort(boxes.begin(), boxes.end());
    if (boxes == obstacles_) return;
    obstacles_.swap(boxes);
    open_ = terrain_;
    for (const auto& b : obstacles_)
    {
      const int left = std::max(0, (b[0]+15)/16), right = std::min(width_-1, b[2]/16);
      if (left > right) continue;
      for (int y = std::max(0, (b[1]+15)/16); y <= std::min(height_-1, b[3]/16); ++y)
        std::fill(open_.begin()+y*width_+left, open_.begin()+y*width_+right+1, 0);
    }
    for (auto& field : fields_) field.goal = -1;
  }

  bool stuck(int id, int frame) const
  {
    const auto it = progress_.find(id);
    return it != progress_.end() && frame - it->second.seen <= 48 && frame - it->second.since >= 6*24;
  }

  bool stalled(BWAPI::Unit unit, int frame)
  {
    if (frame >= nextCleanup_)
    {
      for (auto it = progress_.begin(); it != progress_.end(); )
        if (frame - it->second.seen > 72) it = progress_.erase(it); else ++it;
      nextCleanup_ = frame + 240;
    }
    auto& progress = progress_[unit->getID()];
    const auto pos = unit->getPosition();
    if (progress.since < 0 || frame - progress.seen > 72 || progress.pos.getDistance(pos) >= 24)
      progress = {pos, frame, frame};
    progress.seen = frame;
    if (frame - progress.since < 48 || frame - progress.retry < 48) return false;
    progress.retry = frame;
    return true;
  }

  bool direct(Position from, Position to)
  {
    init();
    // Threat detection and ranged combat must still see across buildings.
    return straight(node(from, terrain_), node(to, terrain_), terrain_);
  }

  bool clear(Position from, Position to)
  {
    init();
    if (obstacles_.empty()) return direct(from, to);
    const int end = node(to, open_, 1);
    return exact(to, end) && straight(node(from, open_), end, open_);
  }

  // Reuse a nearby squad's turn only if this unit can reach it directly
  // and it advances along the route. Reinforcements can be on the other bank.
  Position waypoint(Position from, Position to, const std::vector<Position>& turns, Position previous, bool shortStep)
  {
    init();
    const int start = node(from, open_), goal = node(to, open_, obstacles_.empty() ? 4 : 10);
    if (goal < 0) return obstacles_.empty() ? to : BWAPI::Positions::None;
    const Position end = obstacles_.empty() || exact(to, goal) ? to : point(goal);
    // After two seconds without movement, try a different lane. The
    // normal field stays intact for units which are still making progress.
    if (shortStep && !obstacles_.empty() && start >= 0 && from.getDistance(end) > 4*32)
    {
      const auto delta = end - from;
      for (int sign : {1,-1})
      {
        const Position side(-delta.y*sign, delta.x*sign);
        const int alt = node(from + (delta + side*2)*32/int(delta.getLength()), open_, 2);
        if (alt >= 0 && straight(start, alt, open_) && point(alt).getDistance(from) > 48 &&
            point(alt).getDistance(end) < from.getDistance(end)) return point(alt);
      }
    }
    if (start < 0 || straight(start, goal, open_)) return end;
    const auto& d = distances(goal);
    if (d[start] < 0) return end;  // Leave narrower paths to the game's pathfinder.
    if (!shortStep)
    {
      auto advances = [&](Position p)
      {
        if (!p.isValid() || p.getDistance(from) > 18*32) return false;
        const int turn = node(p, open_);
        return turn >= 0 && point(turn) == p && d[turn] >= 0 && d[turn]+8 <= d[start] && straight(start, turn, open_);
      };
      if (advances(previous)) return previous;
      for (Position p : turns) if (advances(p)) return p;
    }
    int i = start;
    const int limit = shortStep ? 8 : 32;
    for (int step = 0; step < limit && i != goal; ++step)
    {
      int next = -1, score = 0;
      for (int n : {i-1, i+1, i-width_, i+width_})
      {
        if (n < 0 || n >= static_cast<int>(d.size()) || d[n] != d[i]-1) continue;
        const Position v = point(n) - point(goal);
        const int cost = v.x*v.x + v.y*v.y;
        if (next < 0 || cost < score) { next = n; score = cost; }
      }
      if (next < 0 || !straight(start, next, open_)) break;
      i = next;
    }
    return i == start ? end : point(i);
  }
};
} // namespace scai
