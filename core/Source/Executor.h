#pragma once

#include <map>
#include <string>

#include "Runtime.h"

namespace murphy
{
// Executes production demands (build/train/research/gas) and issues army orders.
// NOTE: the actual demand handlers are free functions in Executor.cpp (not members) on
// purpose: the VS2022 optimizer miscompiled the thiscall dispatch inside tick() after a
// switch jump table (ECX held frame+2 instead of `this`), which crashed once a handler
// touched Executor members. Keeping handlers free avoids relying on ECX entirely.
//
// Demands are executed through independent channels (see DemandChannel): every channel has
// its own in-flight demand and retry timer, so a slow channel (e.g. continuous marine
// training) never blocks another channel (e.g. constructing buildings with another SCV).
class Executor
{
public:
  Executor();

  void reset();
  void setDemands(const DemandSet& ds);
  void tick(Runtime& rt);

private:
  bool hasDemand_[ChCount];
  Demand demand_[ChCount];
  int nextActionFrame_[ChCount];
  int nextOrderFrame_;
  std::string lastOrderKey_;
  std::map<int, int> resumeTriedFrame_;  // building id -> last frame we sent a worker to resume it
  std::map<int, int> repairTriedFrame_;  // building id -> last frame we sent a worker to repair it
};
}  // namespace murphy
