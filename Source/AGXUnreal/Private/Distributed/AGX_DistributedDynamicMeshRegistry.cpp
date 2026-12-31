// Copyright 2026, Algoryx Simulation AB.

#include "Distributed/AGX_DistributedDynamicMeshRegistry.h"

#include "Distributed/AGX_DistributedScenarioAsset.h"
#include "Distributed/AGX_DistributedSettings.h"
#include "Distributed/AGX_DistributedWorldSubsystem.h"

#include "Components/StaticMeshComponent.h"
#include "Engine/Level.h"
#include "Engine/World.h"

bool UAGX_DistributedDynamicMeshRegistry::ShouldCreateSubsystem(UObject* Outer) const
{
	const auto* World = Cast<UWorld>(Outer);
	return Super::ShouldCreateSubsystem(Outer) && World != nullptr && World->IsGameWorld();
}

void UAGX_DistributedDynamicMeshRegistry::Initialize(FSubsystemCollectionBase& Collection)
{
	Super::Initialize(Collection);
	auto* Subsystem = Collection.InitializeDependency<UAGX_DistributedWorldSubsystem>();
	const auto* Scenario = GetDefault<UAGX_DistributedSettings>()->Scenario.Get();
	if (Subsystem == nullptr || Scenario == nullptr || Scenario->DynamicMeshSwaps.IsEmpty())
		return;

	Distributed = Subsystem;
	for (const auto& Swap : Scenario->DynamicMeshSwaps)
		if (!Swap.StaticMesh.IsNull())
			MeshAssetPaths.AddUnique(Swap.StaticMesh.ToSoftObjectPath().ToString());

	Subsystem->OnKeyedBodyState.AddUObject(this, &ThisClass::ReceiveState);
	Subsystem->OnClientShutdown.AddUObject(this, &ThisClass::ResetState);
}

void UAGX_DistributedDynamicMeshRegistry::Deinitialize()
{
	if (auto* Subsystem = Distributed.Get())
	{
		Subsystem->OnKeyedBodyState.RemoveAll(this);
		Subsystem->OnClientShutdown.RemoveAll(this);
	}
	Receivers.Reset();
	ResetState();
	Super::Deinitialize();
}

FString UAGX_DistributedDynamicMeshRegistry::GetMeshKey(const UStaticMeshComponent& Mesh)
{
	const auto* Scenario = GetDefault<UAGX_DistributedSettings>()->Scenario.Get();
	if (Scenario != nullptr && Scenario->bShareDynamicMeshPlacementsAcrossLevels)
		return Mesh.GetPathName(Mesh.GetComponentLevel());

	return UWorld::RemovePIEPrefix(Mesh.GetPathName());
}

FString UAGX_DistributedDynamicMeshRegistry::GetObjectKey(
	const UStaticMeshComponent& Mesh, int32 InstanceIndex)
{
	return FString::Printf(TEXT("%s#%d"), *GetMeshKey(Mesh), InstanceIndex);
}

void UAGX_DistributedDynamicMeshRegistry::RegisterMesh(
	const UStaticMeshComponent& Mesh, FAGX_DynamicMeshStateCallback Receiver)
{
	const FString Key = GetMeshKey(Mesh);
	Receivers.Add(Key, Receiver);
	if (const auto* States = Placements.Find(Key))
	{
		const auto Replay = *States;
		for (const auto& Entry : Replay)
			Receiver.ExecuteIfBound(Entry.Key, Entry.Value);
	}
}

void UAGX_DistributedDynamicMeshRegistry::UnregisterMesh(
	const UStaticMeshComponent& Mesh, FDelegateHandle Receiver)
{
	const FString Key = GetMeshKey(Mesh);
	const auto* Current = Receivers.Find(Key);
	if (Current != nullptr && Current->GetHandle() == Receiver)
		Receivers.Remove(Key);
}

void UAGX_DistributedDynamicMeshRegistry::RememberLocalState(
	const UStaticMeshComponent& Mesh, int32 InstanceIndex, FAGXDistributedKeyedBodyState State)
{
	State.ObjectKey = GetObjectKey(Mesh, InstanceIndex);
	if (State.AssetId != MAX_uint64)
		MeshAssetIds.Add(State.AssetId);
	auto& Last = Placements.FindOrAdd(GetMeshKey(Mesh)).FindOrAdd(InstanceIndex);
	if (Last.Bodies.IsEmpty() || Last.EntityId <= State.EntityId)
		Last = MoveTemp(State);
}

void UAGX_DistributedDynamicMeshRegistry::ReceiveState(const FAGXDistributedKeyedBodyState& State)
{
	if (!MeshAssetIds.Contains(State.AssetId))
	{
		RefreshDynamicMeshAssetIds();
		if (!MeshAssetIds.Contains(State.AssetId))
			return;
	}

	int32 Separator;
	int32 InstanceIndex;
	if (!State.ObjectKey.FindLastChar(TEXT('#'), Separator) ||
		!LexTryParseString(InstanceIndex, *State.ObjectKey.Mid(Separator + 1)) ||
		InstanceIndex < INDEX_NONE)
		return;

	const FString Key = State.ObjectKey.Left(Separator);
	auto& Last = Placements.FindOrAdd(Key).FindOrAdd(InstanceIndex);
	if (!Last.Bodies.IsEmpty() && (Last.EntityId > State.EntityId ||
								   (Last.EntityId == State.EntityId && Last.bEntityRemoved)))
		return;

	Last = State;
	if (const auto* Receiver = Receivers.Find(Key))
	{
		const auto Dispatch = *Receiver;
		Dispatch.ExecuteIfBound(InstanceIndex, State);
	}
}

void UAGX_DistributedDynamicMeshRegistry::RefreshDynamicMeshAssetIds()
{
	if (const auto* Subsystem = Distributed.Get())
	{
		for (const auto& Path : MeshAssetPaths)
		{
			uint64 Id;
			if (Subsystem->ResolveAssetId(Path, Id))
				MeshAssetIds.Add(Id);
		}
	}
}

void UAGX_DistributedDynamicMeshRegistry::ResetState()
{
	MeshAssetIds.Reset();
	Placements.Reset();
}
