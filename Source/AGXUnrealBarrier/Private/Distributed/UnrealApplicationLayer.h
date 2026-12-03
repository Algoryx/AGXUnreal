// Copyright 2026, Algoryx Simulation AB.

#pragma once

// AGX Dynamics for Unreal includes.
#include "Distributed/DistributedApplicationBarrier.h"

// Unreal Engine includes.
#include "Containers/UnrealString.h"
#include "CoreTypes.h"

// Standard library includes.
#include <cstdint>
#include <future>
#include <memory>
#include <string>
#include <vector>

// AGX Dynamics includes.
#include <BeginAGXIncludes.h>
#include <agx/AffineMatrix4x4.h>
#include <agxDistributed/AgxApplicationLayer.h>
#include <agxDistributed/AssetData.h>
#include <agxDistributed/AssetId.h>
#include <agxDistributed/EntityData.h>
#include <agxDistributed/EntityId.h>
#include <EndAGXIncludes.h>

struct FEventQueue;

class FUnrealApplicationLayer : public agxDistributed::AgxApplicationLayer
{
public:
	FUnrealApplicationLayer(
		agxSDK::Simulation& Simulation, const agxDistributed::Node::Config& Config,
		std::shared_ptr<FEventQueue> InEvents);

	void SetSpawnEntityCallback(FAGXDistributedSpawnEntityCallback Callback);
	void SetSimulationControlCallback(FAGXDistributedSimulationControlCallback Callback);

	std::future<void> StartAndLoad(
		const FString& NodeIdentity = FString(), int32 StartTimeout = 60);

	void applySignal(
		agxDistributed::EntityId EntityId, const std::string& Name, double Value) override;
	void serializeEntity(
		agxDistributed::EntityId EntityId, agxDistributed::AssetDataUpdate& Data,
		agxDistributed::EntityUpdateKind Kind) override;

protected:
	void onSimulationControlMessage(bool bStart) override;
	void instantiateAsset(
		agxDistributed::EntityId EntityId, agxDistributed::AssetId AssetId,
		agx::AffineMatrix4x4 AssetTransform) override;
	void processIncomingEntityUpdates(
		std::vector<agxDistributed::EntityId>&& UpdatedEntities) override;

private:
	FAGXDistributedSpawnEntityCallback SpawnEntityCallback;
	FAGXDistributedSimulationControlCallback SimulationControlCallback;
	std::shared_ptr<FEventQueue> Events;
};
