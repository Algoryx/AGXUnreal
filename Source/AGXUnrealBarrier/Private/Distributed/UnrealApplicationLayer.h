// Copyright 2026, Algoryx Simulation AB.

#pragma once

// AGX Dynamics for Unreal includes.
#include "Distributed/DistributedApplicationBarrier.h"

// Unreal Engine includes.
#include "Containers/Array.h"
#include "Containers/Map.h"
#include "Containers/Queue.h"
#include "Containers/Set.h"
#include "Containers/UnrealString.h"
#include "CoreTypes.h"
#include "HAL/CriticalSection.h"

// Standard library includes.
#include <cstdint>
#include <future>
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

class FUnrealApplicationLayer : public agxDistributed::AgxApplicationLayer
{
public:
	FUnrealApplicationLayer(
		agxSDK::Simulation& Simulation, const agxDistributed::Node::Config& Config);

	void SetStartCompletedCallback(FAGXDistributedStartCompletedCallback Callback);
	void SetSpawnEntityCallback(FAGXDistributedSpawnEntityCallback Callback);
	void SetRemoveEntityCallback(FAGXDistributedRemoveEntityCallback Callback);
	void SetAuthorityChangedCallback(FAGXDistributedAuthorityChangedCallback Callback);
	void ProcessAuthorityChanges();
	void SetControlCommandCallback(FAGXDistributedControlCommandCallback Callback);
	void SetApplySignalCallback(FAGXDistributedApplySignalCallback Callback);
	void SetCollectBodiesCallback(FAGXDistributedCollectBodiesCallback Callback);
	void SetBodyStateCallback(FAGXDistributedBodyStateCallback Callback);
	void ProcessBodyStates();
	bool TryGetKeyedBodyState(
		agxDistributed::EntityId EntityId, FAGXDistributedKeyedBodyState& State) const;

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
	bool isAssemblyFreeEntity(agxDistributed::EntityId EntityId) const override;
	void publishAssemblyFreeEntityState(agxDistributed::EntityId EntityId) override;
	bool requestSerializedState(agxDistributed::EntityId EntityId, bool bAssigned) override;
	void applyControlCommand(agxDistributed::ControlCommand Command) override;
	void removeEntity(agxDistributed::EntityId EntityId) override;
	void onEntityUpdate(agxDistributed::EntityId EntityId) override;
	void onEntitySimulationAuthority(
		agxDistributed::EntityId EntityId, AuthorityChangeType Change) override;
	void instantiateAsset(
		agxDistributed::EntityId EntityId, agxDistributed::AssetId AssetId,
		agx::AffineMatrix4x4 AssetTransform) override;
	void processIncomingEntityUpdates(
		std::vector<agxDistributed::EntityId>&& UpdatedEntities) override;

private:
	struct FReceivedBodyState
	{
		FAGXDistributedKeyedBodyState State;
		std::vector<uint8_t> Bytes;
		bool bAssigned {false};
	};

	static bool ReadKeyedBodyState(
		const agxDistributed::Entity& Entity, FReceivedBodyState& Received);
	bool PublishKeyedBodyState(agxDistributed::EntityId EntityId, bool bAssigned);
	bool WriteBodyState(
		const agx::RigidBodyRefVector& Bodies, agxDistributed::AssetDataUpdate& Data);

	std::future<void> StartFuture;
	bool bReady {false};
	FAGXDistributedStartCompletedCallback StartCompletedCallback;
	FAGXDistributedSpawnEntityCallback SpawnEntityCallback;
	FAGXDistributedRemoveEntityCallback RemoveEntityCallback;
	FAGXDistributedAuthorityChangedCallback AuthorityChangedCallback;
	TQueue<TPair<uint64, EAGXDistributedAuthorityChange>, EQueueMode::Mpsc> AuthorityChanges;
	FAGXDistributedControlCommandCallback ControlCommandCallback;
	FAGXDistributedApplySignalCallback ApplySignalCallback;
	FAGXDistributedCollectBodiesCallback CollectBodiesCallback;
	TSet<uint64> EntitiesWithoutAssembly;

	FAGXDistributedBodyStateCallback BodyStateCallback;
	FCriticalSection PendingBodyStatesMutex;
	TMap<uint64, FReceivedBodyState> PendingBodyStates;
	TMap<uint64, FAGXDistributedKeyedBodyState> LastReceivedBodyStates;
};
