// Copyright 2026, Algoryx Simulation AB.

#pragma once

// AGX Dynamics for Unreal includes.
#include "Distributed/DistributedApplicationBarrier.h"

// Unreal Engine includes.
#include "Containers/Array.h"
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
#include <agx/Vec2.h>
#include <agx/Vec3.h>
#include <agxDistributed/AgxApplicationLayer.h>
#include <agxDistributed/AssetData.h>
#include <agxDistributed/AssetId.h>
#include <agxDistributed/EntityData.h>
#include <agxDistributed/EntityId.h>
#include <agxDistributed/SignalValue.h>
#include <EndAGXIncludes.h>

struct FEventQueue;

class FUnrealApplicationLayer : public agxDistributed::AgxApplicationLayer
{
public:
	FUnrealApplicationLayer(
		agxSDK::Simulation& Simulation, const agxDistributed::Node::Config& Config,
		std::shared_ptr<FEventQueue> InEvents);

	void SetStartCompletedCallback(FAGXDistributedStartCompletedCallback Callback);
	void SetSpawnEntityCallback(FAGXDistributedSpawnEntityCallback Callback);
	void SetRemoveEntityCallback(FAGXDistributedRemoveEntityCallback Callback);
	void SetSimulationControlCallback(FAGXDistributedSimulationControlCallback Callback);
	void SetApplySignalCallback(FAGXDistributedApplySignalCallback Callback);

	void StartAndLoad(const FString& NodeIdentity = FString(), int32 StartTimeout = 60);

	/** Observe asynchronous start completion and notify the application on the game thread. */
	void ProcessStartCompletion();
	bool IsReady() const;
	void Shutdown();

	TArray<uint64> GetSimulatedEntities();

	void applySignal(
		agxDistributed::EntityId EntityId, const std::string& Name, double Value) override;
	void applySignal(
		agxDistributed::EntityId EntityId, const std::string& Name, int64_t Value) override;
	void applySignal(
		agxDistributed::EntityId EntityId, const std::string& Name, bool Value) override;
	void applySignal(
		agxDistributed::EntityId EntityId, const std::string& Name,
		const agx::Vec2& Value) override;
	void applySignal(
		agxDistributed::EntityId EntityId, const std::string& Name,
		const agx::Vec3& Value) override;
	void applySignal(
		agxDistributed::EntityId EntityId, const std::string& Name,
		const agxDistributed::SignalValue& Value) override;
	void serializeEntity(
		agxDistributed::EntityId EntityId, agxDistributed::AssetDataUpdate& Data,
		agxDistributed::EntityUpdateKind Kind) override;

protected:
	void onSimulationControlMessage(bool bStart) override;
	void onShutdownControlMessage() override;
	void removeEntity(agxDistributed::EntityId EntityId) override;
	void instantiateAsset(
		agxDistributed::EntityId EntityId, agxDistributed::AssetId AssetId,
		agx::AffineMatrix4x4 AssetTransform) override;
	void processIncomingEntityUpdates(
		std::vector<agxDistributed::EntityId>&& UpdatedEntities) override;

private:
	std::future<void> StartFuture;
	bool bReady {false};
	FAGXDistributedStartCompletedCallback StartCompletedCallback;
	FAGXDistributedSpawnEntityCallback SpawnEntityCallback;
	FAGXDistributedRemoveEntityCallback RemoveEntityCallback;
	FAGXDistributedSimulationControlCallback SimulationControlCallback;
	FAGXDistributedApplySignalCallback ApplySignalCallback;
	std::shared_ptr<FEventQueue> Events;
};
