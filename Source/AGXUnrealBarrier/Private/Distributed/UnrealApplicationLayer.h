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
#include <agxDistributed/AssetId.h>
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

	std::future<void> StartAndLoad(
		const FString& NodeIdentity = FString(), int32 StartTimeout = 60);

	void applySignal(
		agxDistributed::EntityId EntityId, const std::string& Name, double Value) override;
	void serializeEntity(agxDistributed::EntityId EntityId, std::vector<uint8_t>& Data) override;

protected:
	void instantiateAsset(
		agxDistributed::EntityId EntityId, agxDistributed::AssetId AssetId,
		agx::AffineMatrix4x4 AssetTransform) override;
	void processIncomingEntityUpdates(
		std::vector<agxDistributed::EntityId>&& UpdatedEntities) override;

private:
	FAGXDistributedSpawnEntityCallback SpawnEntityCallback;
	std::shared_ptr<FEventQueue> Events;
};
