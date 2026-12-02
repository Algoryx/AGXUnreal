// Copyright 2026, Algoryx Simulation AB.

#include "Distributed/UnrealApplicationLayer.h"

// AGX Dynamics for Unreal includes.
#include "BarrierOnly/AGXRefs.h"
#include "BarrierOnly/AGXTypeConversions.h"

// Unreal Engine includes.
#include "Misc/ScopeExit.h"

// Standard library includes.
#include <cstddef>
#include <utility>

// AGX Dynamics includes.
#include <BeginAGXIncludes.h>
#include <agxSDK/Collection.h>
#include <agxUtil/agxUtil.h>
#include <EndAGXIncludes.h>

FUnrealApplicationLayer::FUnrealApplicationLayer(
	agxSDK::Simulation& Simulation, const agxDistributed::Node::Config& Config,
	std::shared_ptr<FEventQueue> InEvents)
	: agxDistributed::AgxApplicationLayer(Simulation, Config, /*autoSynchronize*/ false)
	, Events(std::move(InEvents))
{
}

void FUnrealApplicationLayer::SetSpawnEntityCallback(FAGXDistributedSpawnEntityCallback Callback)
{
	check(IsInGameThread());
	SpawnEntityCallback = MoveTemp(Callback);
}

std::future<void> FUnrealApplicationLayer::StartAndLoad(
	const FString& NodeIdentity, int32 StartTimeout)
{
	std::string NativeIdentity =
		agxUtil::copyContainerMemory(std::string(TCHAR_TO_UTF8(*NodeIdentity)));
	ON_SCOPE_EXIT
	{
		agxUtil::freeContainerMemory(NativeIdentity);
	};
	return agxDistributed::AgxApplicationLayer::startAndLoad(
		std::move(NativeIdentity), static_cast<size_t>(StartTimeout));
}

void FUnrealApplicationLayer::applySignal(agxDistributed::EntityId, const std::string&, double)
{
	// TODO: Apply control signals to the entity.
}

void FUnrealApplicationLayer::serializeEntity(agxDistributed::EntityId, std::vector<uint8_t>&)
{
	// TODO: Serialize the entity's state.
}

void FUnrealApplicationLayer::instantiateAsset(
	agxDistributed::EntityId EntityId, agxDistributed::AssetId AssetId,
	agx::AffineMatrix4x4 AssetTransform)
{
	check(IsInGameThread());
	if (!SpawnEntityCallback.IsBound())
		return;

	FAGXDistributedEvent Event;
	Event.Type = EAGXDistributedEventType::SpawnEntity;
	Event.EntityId = EntityId.getId();
	Event.AssetId = AssetId.getId();
	std::string NativePath = getScenarioInfo().getAssetPath(AssetId);
	ON_SCOPE_EXIT
	{
		agxUtil::freeContainerMemory(NativePath);
	};
	Event.AssetPath = Convert(NativePath);
	Event.Transform = Convert(AssetTransform);

	// Actor creation completes before the parent queues the entity's initial state update.
	const FAGXDistributedSpawnEntityResult Result = SpawnEntityCallback.Execute(Event);
	if (!Result.bSucceeded)
		return;

	// These bodies already belong to the simulation. A Collection retains them without
	// changing their frame hierarchy or adding them to the simulation again.
	agxSDK::CollectionRef Collection = new agxSDK::Collection();
	for (const FRigidBodyBarrier& Body : Result.Bodies)
	{
		check(Body.HasNative());
		Collection->add(Body.GetNative()->Native.get());
	}

	// TODO distributed refactor: let the user configure this.
	constexpr double SensorMargin = 2.0; // [m], matching the native distributed examples.
	registerEntityAssembly(EntityId, AssetId, Collection.get(), SensorMargin);
}

void FUnrealApplicationLayer::processIncomingEntityUpdates(std::vector<agxDistributed::EntityId>&&)
{
	// TODO: Apply incoming entity state updates.
}
