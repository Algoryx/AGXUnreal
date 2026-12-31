// Copyright 2026, Algoryx Simulation AB.

#include "Distributed/UnrealApplicationLayer.h"

// AGX Dynamics for Unreal includes.
#include "AGX_LogCategory.h"
#include "BarrierOnly/AGXRefs.h"
#include "BarrierOnly/AGXTypeConversions.h"
#include "BarrierOnly/Vehicle/TrackRef.h"
#include "Distributed/DistributedBodyState.h"
#include "Vehicle/TrackBarrier.h"

// Unreal Engine includes.
#include "Misc/ScopeExit.h"

// Standard library includes.
#include <algorithm>
#include <chrono>
#include <cstring>
#include <cstddef>
#include <exception>
#include <stdexcept>
#include <type_traits>
#include <utility>
#include <variant>

// AGX Dynamics includes.
#include <BeginAGXIncludes.h>
#include <agx/Vec2.h>
#include <agx/Vec3.h>
#include <agxDistributed/Entity.h>
#include <agxSDK/Collection.h>
#include <agxUtil/agxUtil.h>
#include <EndAGXIncludes.h>

namespace
{
	const std::vector<uint8_t>* FindBodyBlock(const agxDistributed::Entity& Entity)
	{
		const auto& Blocks = Entity.getEntityData().getAssetData().getDataBlocks();
		const auto Block = Blocks.find(AGX_DistributedBodyState::RigidBodyBlockId);
		return Block != Blocks.end() && !Block->second.empty() ? &Block->second : nullptr;
	}

	bool DecodeKeyedBodies(
		const std::vector<uint8_t>& Bytes, bool bAssigned,
		TArray<FAGX_DistributedRigidBodyState>& Bodies)
	{
		std::vector<AGX_DistributedBodyState::FBodyState> States;
		if (!AGX_DistributedBodyState::Decode(Bytes, States) || States.empty())
			return false;

		Bodies.Reserve(static_cast<int32>(States.size()));
		for (const auto& State : States)
		{
			FAGX_DistributedRigidBodyState& Body = Bodies.AddDefaulted_GetRef();
			Body.Transform = Convert(State.Transform);
			if (bAssigned)
			{
				Body.LinearVelocity = ConvertDisplacement(State.Velocity);
				Body.AngularVelocity = ConvertAngularVelocity(State.AngularVelocity);
			}
		}
		return true;
	}
}

FUnrealApplicationLayer::FUnrealApplicationLayer(
	agxSDK::Simulation& Simulation, const agxDistributed::Node::Config& Config)
	: agxDistributed::AgxApplicationLayer(Simulation, Config, /*enableSyncronizer*/ false)
{
}

void FUnrealApplicationLayer::SetStartCompletedCallback(
	FAGXDistributedStartCompletedCallback Callback)
{
	check(IsInGameThread());
	StartCompletedCallback = MoveTemp(Callback);
}

void FUnrealApplicationLayer::SetSpawnEntityCallback(FAGXDistributedSpawnEntityCallback Callback)
{
	check(IsInGameThread());
	SpawnEntityCallback = MoveTemp(Callback);
}

void FUnrealApplicationLayer::SetRemoveEntityCallback(FAGXDistributedRemoveEntityCallback Callback)
{
	check(IsInGameThread());
	RemoveEntityCallback = MoveTemp(Callback);
}

void FUnrealApplicationLayer::SetAuthorityChangedCallback(
	FAGXDistributedAuthorityChangedCallback Callback)
{
	check(IsInGameThread());
	AuthorityChangedCallback = MoveTemp(Callback);
}

void FUnrealApplicationLayer::ProcessAuthorityChanges()
{
	check(IsInGameThread());
	TPair<uint64, EAGXDistributedAuthorityChange> Change;
	while (AuthorityChanges.Dequeue(Change))
	{
		const auto Callback = AuthorityChangedCallback;
		Callback.ExecuteIfBound(Change.Key, Change.Value);
	}
}

void FUnrealApplicationLayer::onEntitySimulationAuthority(
	agxDistributed::EntityId EntityId, AuthorityChangeType Change)
{
	AgxApplicationLayer::onEntitySimulationAuthority(EntityId, Change);
	using EChange = EAGXDistributedAuthorityChange;
	const auto QueueChange = [this, EntityId](EChange Value)
	{ AuthorityChanges.Enqueue(TPair<uint64, EChange>(EntityId.getId(), Value)); };
	switch (Change)
	{
		case AuthorityChangeType::GAINED:
			QueueChange(EChange::Gained);
			break;
		case AuthorityChangeType::LOST_TO_OTHER:
			QueueChange(EChange::LostToOther);
			break;
		case AuthorityChangeType::LOST_TO_UNASSIGNED:
			QueueChange(EChange::LostToUnassigned);
			break;
		case AuthorityChangeType::REMOTE_BECAME_UNASSIGNED:
			QueueChange(EChange::RemoteBecameUnassigned);
			break;
		case AuthorityChangeType::REMOTE_ASSIGNMENT:
			QueueChange(EChange::RemoteAssignment);
			break;
	}
}

void FUnrealApplicationLayer::SetControlCommandCallback(
	FAGXDistributedControlCommandCallback Callback)
{
	check(IsInGameThread());
	ControlCommandCallback = MoveTemp(Callback);
}

void FUnrealApplicationLayer::SetApplySignalCallback(FAGXDistributedApplySignalCallback Callback)
{
	check(IsInGameThread());
	ApplySignalCallback = MoveTemp(Callback);
}

void FUnrealApplicationLayer::SetCollectBodiesCallback(
	FAGXDistributedCollectBodiesCallback Callback)
{
	check(IsInGameThread());
	CollectBodiesCallback = MoveTemp(Callback);
}

void FUnrealApplicationLayer::SetBodyStateCallback(FAGXDistributedBodyStateCallback Callback)
{
	check(IsInGameThread());
	BodyStateCallback = MoveTemp(Callback);
}

void FUnrealApplicationLayer::StartAndLoad(const FString& NodeIdentity, int32 StartTimeout)
{
	check(IsInGameThread());
	if (bReady || StartFuture.valid())
		return;

	FString ErrorMessage;
	try
	{
		std::string NativeIdentity =
			agxUtil::copyContainerMemory(std::string(TCHAR_TO_UTF8(*NodeIdentity)));
		ON_SCOPE_EXIT
		{
			agxUtil::freeContainerMemory(NativeIdentity);
		};
		StartFuture = agxDistributed::AgxApplicationLayer::startAndLoad(
			std::move(NativeIdentity), static_cast<size_t>(StartTimeout));
		return;
	}
	catch (const std::exception& Error)
	{
		ErrorMessage = UTF8_TO_TCHAR(Error.what());
	}

	// The callback may release the barrier's reference and unbind the stored delegate.
	agx::ref_ptr<FUnrealApplicationLayer> KeepAlive(this);
	const auto Callback = StartCompletedCallback;
	Callback.ExecuteIfBound(false, ErrorMessage);
}

void FUnrealApplicationLayer::ProcessStartCompletion()
{
	check(IsInGameThread());
	using namespace std::chrono_literals;
	if (!StartFuture.valid() || StartFuture.wait_for(0ms) != std::future_status::ready)
		return;

	bool bSucceeded = false;
	FString Message;
	try
	{
		StartFuture.get();
		Message = UTF8_TO_TCHAR(getNodeId().getId().c_str());
		bReady = true;
		bSucceeded = true;
	}
	catch (const std::exception& Error)
	{
		Message = UTF8_TO_TCHAR(Error.what());
	}

	// Keep the adapter alive through callback-driven shutdown, outside native error handling.
	agx::ref_ptr<FUnrealApplicationLayer> KeepAlive(this);
	const auto Callback = StartCompletedCallback;
	Callback.ExecuteIfBound(bSucceeded, Message);
}

bool FUnrealApplicationLayer::IsReady() const
{
	return bReady;
}

void FUnrealApplicationLayer::Shutdown()
{
	check(IsInGameThread());
	StartCompletedCallback.Unbind();
	bReady = false;
	shutdownApplicationLayer();

	// Release the async state, which may retain a reference to this adapter.
	StartFuture = std::future<void>();
}

TArray<uint64> FUnrealApplicationLayer::GetSimulatedEntities()
{
	check(IsInGameThread());
	TArray<uint64> Result;
	const auto Entities = getSimulatedEntities();
	for (agxDistributed::EntityId Id : Entities.m_entityIds)
		Result.Add(Id.getId());
	return Result;
}

void FUnrealApplicationLayer::applySignal(agxDistributed::EntityId, const std::string&, double)
{
	checkNoEntry();
}

void FUnrealApplicationLayer::applySignal(agxDistributed::EntityId, const std::string&, int64_t)
{
	checkNoEntry();
}

void FUnrealApplicationLayer::applySignal(agxDistributed::EntityId, const std::string&, bool)
{
	checkNoEntry();
}

void FUnrealApplicationLayer::applySignal(
	agxDistributed::EntityId, const std::string&, const agx::Vec2&)
{
	checkNoEntry();
}

void FUnrealApplicationLayer::applySignal(
	agxDistributed::EntityId, const std::string&, const agx::Vec3&)
{
	checkNoEntry();
}

void FUnrealApplicationLayer::applySignal(
	agxDistributed::EntityId EntityId, const std::string& Name,
	const agxDistributed::SignalValue& Value)
{
	check(IsInGameThread());
	if (Name.empty() || !isSimulated(EntityId))
		return;

	// Preserve OpenPLX conventions until the subsystem resolves the receiving input type.
	const FAGXDistributedSignalValue StoredValue = std::visit(
		[](const auto& Payload) -> FAGXDistributedSignalValue
		{
			using T = std::decay_t<decltype(Payload)>;
			if constexpr (std::is_same_v<T, agx::Vec2>)
				return FVector2D(Payload.x(), Payload.y());
			else if constexpr (std::is_same_v<T, agx::Vec3>)
				return FVector(Payload.x(), Payload.y(), Payload.z());
			else if constexpr (std::is_same_v<T, int64_t>)
				return static_cast<int64>(Payload);
			else
				return Payload;
		},
		Value);
	ApplySignalCallback.ExecuteIfBound(
		EntityId.getId(), FName(UTF8_TO_TCHAR(Name.c_str())), StoredValue);
}

void FUnrealApplicationLayer::serializeEntity(
	agxDistributed::EntityId EntityId, agxDistributed::AssetDataUpdate& Data,
	agxDistributed::EntityUpdateKind Kind)
{
	check(IsInGameThread());
	// State includes body state; it does not replace unrelated retained asset blocks.
	Data.setUpdateMode(agxDistributed::AssetDataUpdate::Mode::Patch);
	// No independent edits are supported yet. AGX skips an empty ChangesOnly patch.
	if (Kind != agxDistributed::EntityUpdateKind::State)
		return;

	const auto& Bodies = getEntityBodies(EntityId);
	if (!Bodies.empty() && !WriteBodyState(Bodies, Data))
		throw std::runtime_error("Invalid distributed rigid-body state");
}

bool FUnrealApplicationLayer::isAssemblyFreeEntity(agxDistributed::EntityId EntityId) const
{
	check(IsInGameThread());
	return EntitiesWithoutAssembly.Contains(EntityId.getId());
}

bool FUnrealApplicationLayer::serializeAssemblyFreeEntity(
	agxDistributed::EntityId EntityId, agxDistributed::AssetDataUpdate& Data)
{
	check(IsInGameThread());
	TArray<FRigidBodyBarrier> BodyBarriers;
	CollectBodiesCallback.ExecuteIfBound(EntityId.getId(), BodyBarriers);
	if (BodyBarriers.IsEmpty())
		return false;

	agx::RigidBodyRefVector Bodies;
	Bodies.reserve(BodyBarriers.Num());
	for (const FRigidBodyBarrier& Body : BodyBarriers)
	{
		if (!Body.HasNative() || Body.GetNative()->Native->getName().empty())
			return false;
		Bodies.push_back(Body.GetNative()->Native.get());
	}
	const auto CompareNames = [](const agx::RigidBodyRef& A, const agx::RigidBodyRef& B)
	{ return std::strcmp(A->getName().c_str(), B->getName().c_str()); };
	std::sort(
		Bodies.begin(), Bodies.end(),
		[&CompareNames](const auto& A, const auto& B) { return CompareNames(A, B) < 0; });
	if (std::adjacent_find(
			Bodies.begin(), Bodies.end(), [&CompareNames](const auto& A, const auto& B)
			{ return CompareNames(A, B) == 0; }) != Bodies.end())
		return false;

	return WriteBodyState(Bodies, Data);
}

bool FUnrealApplicationLayer::WriteBodyState(
	const agx::RigidBodyRefVector& Bodies, agxDistributed::AssetDataUpdate& Data)
{
	std::vector<uint8_t> Bytes;
	if (!AGX_DistributedBodyState::Encode(Bodies, Bytes))
		return false;

	Data.setUpdateMode(agxDistributed::AssetDataUpdate::Mode::Patch);
	setAssetDataBlock(Data, AGX_DistributedBodyState::RigidBodyBlockId, Bytes.data(), Bytes.size());
	return true;
}

void FUnrealApplicationLayer::applyControlCommand(agxDistributed::ControlCommand Command)
{
	check(IsInGameThread());

	// Shutdown unbinds the stored delegate while the callback is running.
	const auto Callback = ControlCommandCallback;
	using agxDistributed::ControlCommand;
	switch (Command)
	{
		case ControlCommand::START:
			Callback.ExecuteIfBound(EAGXDistributedControlCommand::Start);
			break;
		case ControlCommand::PAUSE:
			Callback.ExecuteIfBound(EAGXDistributedControlCommand::Pause);
			break;
		case ControlCommand::STOP:
			Callback.ExecuteIfBound(EAGXDistributedControlCommand::Stop);
			break;
		case ControlCommand::SHUTDOWN:
			Callback.ExecuteIfBound(EAGXDistributedControlCommand::Shutdown);
			break;
	}
}

void FUnrealApplicationLayer::onWorldObjectRemoved(
	const std::string& Key, const agxDistributed::Entity& Entity)
{
	if (const auto* Bytes = FindBodyBlock(Entity))
		RemovedBodyStates.Enqueue(
			FRemovedBodyState {
				Entity.getEntityId().getId(), Entity.getAssetId().getId(), Convert(Key), *Bytes});
}

void FUnrealApplicationLayer::removeEntity(agxDistributed::EntityId EntityId)
{
	check(IsInGameThread());

	EntitiesWithoutAssembly.Remove(EntityId.getId());
	UpdatedBodyStateIds.Remove(EntityId.getId());

	// Actor teardown may shut down the barrier and unbind the stored delegate.
	const auto Callback = RemoveEntityCallback;
	Callback.ExecuteIfBound(EntityId.getId());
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
	if (Result.bSkipAssemblyRegistration)
	{
		EntitiesWithoutAssembly.Add(EntityId.getId());
		return;
	}

	// The components already added these objects to the simulation.
	// The Collection keeps references without changing their transform frames.
	agxSDK::CollectionRef Collection = new agxSDK::Collection();
	for (const FRigidBodyBarrier& Body : Result.Bodies)
	{
		check(Body.HasNative());
		Collection->add(Body.GetNative()->Native.get());
	}
	for (const FTrackBarrier* Track : Result.Tracks)
	{
		check(Track != nullptr && Track->HasNative());
		Collection->add(Track->GetNative()->Native.get());
	}

	registerEntityAssembly(
		EntityId, AssetId, Collection.get(), ConvertDistanceToAGX(Result.SensorMargin));
}

void FUnrealApplicationLayer::processIncomingEntityUpdates(
	std::vector<agxDistributed::EntityId>&& UpdatedEntities)
{
	check(IsInGameThread());
	for (const agxDistributed::EntityId EntityId : UpdatedEntities)
	{
		if (isAssemblyFreeEntity(EntityId))
		{
			consumeEntityUpdates(EntityId, [](const agxDistributed::Entity&) {});
			UpdatedBodyStateIds.Add(EntityId.getId());
			continue;
		}

		try
		{
			const auto& Bodies = getEntityBodies(EntityId);
			consumeEntityUpdates(
				EntityId,
				[&Bodies, EntityId](const agxDistributed::Entity& Entity)
				{
					if (!AGX_DistributedBodyState::Apply(Bodies, Entity.getEntityData()))
						UE_LOG(
							LogAGX, Error,
							TEXT(
								"AGX Distributed cannot apply state for entity %llu: invalid "
								"rigid-body state payload or body layout."),
							static_cast<unsigned long long>(EntityId.getId()));
				});
		}
		catch (const std::exception& Error)
		{
			UE_LOG(
				LogAGX, Error, TEXT("AGX Distributed cannot apply state for entity %llu: %s"),
				static_cast<unsigned long long>(EntityId.getId()), UTF8_TO_TCHAR(Error.what()));
		}
	}
}

bool FUnrealApplicationLayer::TryGetKeyedBodyState(
	agxDistributed::EntityId EntityId, FAGXDistributedKeyedBodyState& State) const
{
	check(IsInGameThread());
	auto Key = getWorldObjectKey(EntityId);
	if (!Key)
		return false;

	FAGXDistributedKeyedBodyState Snapshot;
	Snapshot.EntityId = EntityId.getId();
	Snapshot.ObjectKey = Convert(*Key);
	agxUtil::freeContainerMemory(*Key);

	std::vector<uint8_t> Bytes;
	bool bAssigned = false;
	withEntity(
		EntityId,
		[&Snapshot, &Bytes, &bAssigned](const agxDistributed::Entity& Entity)
		{
			if (const auto* Block = FindBodyBlock(Entity))
			{
				Snapshot.AssetId = Entity.getAssetId().getId();
				Bytes = *Block;
				bAssigned = (Entity.getEntityData().getFlags() &
							 agxDistributed::EntityData::ASSIGNED_ENTITY) != 0;
			}
		});
	if (Bytes.empty() || !DecodeKeyedBodies(Bytes, bAssigned, Snapshot.Bodies))
		return false;

	State = MoveTemp(Snapshot);
	return true;
}

void FUnrealApplicationLayer::ProcessBodyStates()
{
	check(IsInGameThread());
	const auto Updated = MoveTemp(UpdatedBodyStateIds);
	for (const auto EntityId : Updated)
	{
		FAGXDistributedKeyedBodyState State;
		const auto Callback = BodyStateCallback;
		if (Callback.IsBound() && TryGetKeyedBodyState(agxDistributed::EntityId(EntityId), State))
			Callback.Execute(State);
	}

	FRemovedBodyState Removed;
	while (RemovedBodyStates.Dequeue(Removed))
	{
		FAGXDistributedKeyedBodyState State;
		State.EntityId = Removed.EntityId;
		State.AssetId = Removed.AssetId;
		State.ObjectKey = MoveTemp(Removed.ObjectKey);
		State.bEntityRemoved = true;
		const auto Callback = BodyStateCallback;
		if (Callback.IsBound() && DecodeKeyedBodies(Removed.Bytes, false, State.Bodies))
			Callback.Execute(State);
	}
}
