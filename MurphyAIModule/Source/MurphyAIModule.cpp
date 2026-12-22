#include "MurphyAIModule.h"

MurphyAIModule::MurphyAIModule()
{
}

MurphyAIModule::~MurphyAIModule()
{
}

void MurphyAIModule::onStart()
{
  runtime_.onStart();
}

void MurphyAIModule::onEnd(bool isWinner)
{
  runtime_.onEnd(isWinner);
}

void MurphyAIModule::onFrame()
{
  runtime_.onFrame();
}

void MurphyAIModule::onSendText(std::string text)
{
  runtime_.onSendText(text);
}

void MurphyAIModule::onReceiveText(BWAPI::Player player, std::string text)
{
  runtime_.onReceiveText(player, text);
}

void MurphyAIModule::onPlayerLeft(BWAPI::Player player)
{
  runtime_.onPlayerLeft(player);
}
