#pragma once

#include <BWAPI.h>

#include "Runtime.h"

// BWAPI AI module entry: forwards callbacks to the block runtime.
class MurphyAIModule : public BWAPI::AIModule
{
public:
  MurphyAIModule();
  virtual ~MurphyAIModule();

  virtual void onStart() override;
  virtual void onEnd(bool isWinner) override;
  virtual void onFrame() override;
  virtual void onSendText(std::string text) override;
  virtual void onReceiveText(BWAPI::Player player, std::string text) override;
  virtual void onPlayerLeft(BWAPI::Player player) override;

private:
  murphy::Runtime runtime_;
};
