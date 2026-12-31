// Copyright 2026, Algoryx Simulation AB.

#include "Distributed/AGX_DistributedWorldSubsystem.h"

// AGX Dynamics for Unreal includes.
#include "AGX_LogCategory.h"
#include "AGX_RigidBodyComponent.h"
#include "AGX_Simulation.h"
#include "Distributed/AGX_DistributedAsset.h"
#include "Distributed/AGX_DistributedScenarioAsset.h"
#include "Distributed/AGX_DistributedSettings.h"
#include "Distributed/AGX_DistributedSpawnBubbleComponent.h"
#include "Distributed/OpenPLX_DistributedSignalRerouter.h"
#include "OpenPLX/OpenPLX_Inputs.h"
#include "OpenPLX/OpenPLX_SignalHandlerComponent.h"
#include "Utilities/OpenPLX_Utilities.h"
#include "Vehicle/AGX_TrackComponent.h"
#include "Vehicle/AGX_TrackEnums.h"
#include "Vehicle/TrackBarrier.h"

// Unreal Engine includes.
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "HAL/PlatformTime.h"
#include "Misc/EngineVersionComparison.h"

// Standard library includes.
#include <type_traits>
#include <variant>

namespace
{
	void RecordEntityError(TMap<uint64, FString>& Errors, uint64 EntityId, const FString& Error)
	{
		check(IsInGameThread());
		Errors.Add(EntityId, Error);
		UE_LOG(LogAGX, Warning, TEXT("AGX Distributed entity %llu: %s"), EntityId, *Error);
	}
}

bool UAGX_DistributedWorldSubsystem::ShouldCreateSubsystem(UObject* Outer) const
{
	const UWorld* World = Cast<UWorld>(Outer);
	return Super::ShouldCreateSubsystem(Outer) && World != nullptr && World->IsGameWorld();
}

void UAGX_DistributedWorldSubsystem::Initialize(FSubsystemCollectionBase& Collection)
{
	Super::Initialize(Collection);
	SignalHandlerInitializingHandle = UOpenPLX_SignalHandlerComponent::OnInitializing().AddUObject(
		this, &ThisClass::OnSignalHandlerInitializing);
	const UAGX_DistributedSettings* Settings = GetDefault<UAGX_DistributedSettings>();
	if (!Settings->Scenario.IsNull())
		Scenario = Settings->Scenario.LoadSynchronous();
	if (!Settings->Scenario.IsNull() && Scenario == nullptr)
		UE_LOG(
			LogAGX, Error, TEXT("AGX Distributed scenario asset could not be loaded: %s"),
			*Settings->Scenario.ToString());
}

void UAGX_DistributedWorldSubsystem::OnWorldBeginPlay(UWorld& InWorld)
{
	Super::OnWorldBeginPlay(InWorld);
	if (Scenario == nullptr || bInitializationAttempted)
		return;

	bInitializationAttempted = true;
	if (Scenario->bLaunchWorldManager)
	{
		UE_LOG(
			LogAGX, Warning,
			TEXT(
				"AGX Distributed WorldManager launch is not implemented; connecting to an external "
				"manager."));
	}

	UAGX_Simulation* Simulation = UAGX_Simulation::GetFrom(&InWorld);
	if (Simulation == nullptr || Simulation->GetNative() == nullptr)
	{
		UE_LOG(LogAGX, Error, TEXT("AGX Distributed needs an AGX simulation to start."));
		return;
	}

	if (Barrier.Initialize(*Simulation->GetNative(), Scenario->ZenohEndpoint))
	{
		Simulation->EnsureStepperCreated();
		Barrier.SetDeadReckoningParameters(Scenario->DeadReckoning);
		Barrier.SetStartCompletedCallback(
			FAGXDistributedStartCompletedCallback::CreateUObject(
				this, &ThisClass::HandleStartCompleted));
		Barrier.SetSpawnEntityCallback(
			FAGXDistributedSpawnEntityCallback::CreateUObject(
				this, &ThisClass::HandleSpawnEntityEvent));
		Barrier.SetRemoveEntityCallback(
			FAGXDistributedRemoveEntityCallback::CreateUObject(this, &ThisClass::RemoveEntity));
		Barrier.SetBodyStateCallback(
			FAGXDistributedBodyStateCallback::CreateUObject(this, &ThisClass::HandleKeyedBodyState));
		Barrier.SetAuthorityChangedCallback(
			FAGXDistributedAuthorityChangedCallback::CreateUObject(
				this, &ThisClass::HandleSimulationAuthorityChanged));
		Barrier.SetControlCommandCallback(
			FAGXDistributedControlCommandCallback::CreateUObject(
				this, &ThisClass::HandleControlCommand));
		Barrier.SetApplySignalCallback(
			FAGXDistributedApplySignalCallback::CreateUObject(
				this, &ThisClass::ApplyControlSignal));
		Barrier.SetCollectBodiesCallback(
			FAGXDistributedCollectBodiesCallback::CreateUObject(
				this, &ThisClass::CollectEntityBodies));
		UE_LOG(
			LogAGX, Log, TEXT("Starting AGX Distributed client; endpoint: %s"),
			Scenario->ZenohEndpoint.IsEmpty() ? TEXT("default discovery")
											  : *Scenario->ZenohEndpoint);
		Barrier.StartAndLoad();
	}
}

void UAGX_DistributedWorldSubsystem::Deinitialize()
{
	UOpenPLX_SignalHandlerComponent::OnInitializing().Remove(SignalHandlerInitializingHandle);
	SignalHandlerInitializingHandle.Reset();
	ShutdownClient();
	Scenario = nullptr;
	Super::Deinitialize();
}

void UAGX_DistributedWorldSubsystem::ShutdownClient()
{
	bShutdownRequested = true;
	OnClientShutdown.Broadcast();
	for (auto& Entry : AssetRegistrationRequests)
		Entry.Value.Result.Emplace(
			FAGX_DistributedAssetRegistrationResult {
				-1, TEXT("Distributed world is shutting down.")});

	TArray<FGuid> RequestIds;
	SpawnRequests.GetKeys(RequestIds);
	for (FGuid Id : RequestIds)
		CompleteSpawn(
			Id, EAGX_DistributedSpawnState::Cancelled, TEXT("Distributed world is shutting down."));
	SpawnRequests.Reset();
	// Remove pending requests before invoking callbacks, which may call back into this subsystem.
	auto PendingPossessions = MoveTemp(PossessionRequests);
	PossessionRequests.Reset();
	for (const auto& Request : PendingPossessions)
		Request.Value.Callback.ExecuteIfBound(
			false, Request.Value.Entity.Get(), TEXT("The distributed client is shutting down."));
	auto PendingAuthorities = MoveTemp(SimulationAuthorityRequests);
	SimulationAuthorityRequests.Reset();
	for (const auto& Request : PendingAuthorities)
		Request.Value.ExecuteIfBound(false, TEXT("The distributed client is shutting down."));
	EntityErrors.Reset();
	RemovedEntityIds.Reset();
	bSimulationRunning = false;
	Barrier.Shutdown();
	EntityActors.Reset();
	EntityBodyProviders.Reset();
	ActorSignalRerouters.Reset();
	CachedSignalHandlers.Reset();
}

void UAGX_DistributedWorldSubsystem::Tick(float DeltaTime)
{
	(void) DeltaTime;
	if (Scenario == nullptr || bShutdownRequested)
		return;

	// The synchronizer drives processing while stepping; Tick handles it while paused.
	if (!Barrier.GetEnableSimulationSyncronizer())
		Barrier.TriggerAllProcessing();
	if (bShutdownRequested)
		return;

	TArray<FAGXDistributedEvent> Events;
	Barrier.Poll(Events);
	if (bShutdownRequested)
		return;
	for (const FAGXDistributedEvent& Event : Events)
	{
		HandleEvent(Event);
		if (bShutdownRequested)
			return;
	}
	ProcessAssetRegistrationRequests();
	ProcessSpawnRequests();

	if (bInitializationAttempted && !Barrier.IsReady() &&
		FPlatformTime::Seconds() >= NextStartAttemptTime)
	{
		Barrier.StartAndLoad();
		NextStartAttemptTime = FPlatformTime::Seconds() + 5.0;
	}
}

TStatId UAGX_DistributedWorldSubsystem::GetStatId() const
{
	RETURN_QUICK_DECLARE_CYCLE_STAT(UAGX_DistributedWorldSubsystem, STATGROUP_Tickables);
}

bool UAGX_DistributedWorldSubsystem::ShouldStepSimulation() const
{
	return Scenario == nullptr || bSimulationRunning;
}

bool UAGX_DistributedWorldSubsystem::RequestSpawn(
	const FString& AssetPath, FTransform Transform, bool bPossess)
{
	if (Scenario == nullptr || AssetPath.IsEmpty())
	{
		return false;
	}
	return Barrier.RequestSpawn(AssetPath, Transform, bPossess);
}

bool UAGX_DistributedWorldSubsystem::RequestPossession(int64 EntityId, bool bPossess)
{
	return EntityId >= 0 && Barrier.RequestPossession(static_cast<uint64>(EntityId), bPossess);
}

FGuid UAGX_DistributedWorldSubsystem::RequestActorPossession(
	AActor* Entity, bool bPossess, FAGX_DistributedPossessionCallback Callback)
{
	check(IsInGameThread());
	int64 EntityId = -1;
	if (bShutdownRequested || !Barrier.IsReady() || !GetEntityIdForActor(Entity, EntityId))
		return FGuid();
	const FGuid RequestId = FGuid::NewGuid();
	if (!Barrier.RequestPossession(static_cast<uint64>(EntityId), bPossess, RequestId))
		return FGuid();
	PossessionRequests.Add(RequestId, {Entity, MoveTemp(Callback)});
	return RequestId;
}

void UAGX_DistributedWorldSubsystem::CompletePossession(const FAGXDistributedEvent& Event)
{
	FPendingPossession Request;
	if (!PossessionRequests.RemoveAndCopyValue(Event.RequestId, Request))
		return;
	if (!Request.Entity.IsValid())
	{
		if (Event.bAccepted && Event.bRequestedValue)
			RequestPossession(static_cast<int64>(Event.EntityId), false);
		Request.Callback.ExecuteIfBound(
			false, nullptr, TEXT("The target Actor was destroyed before possession completed."));
		return;
	}
	Request.Callback.ExecuteIfBound(
		Event.bAccepted, Request.Entity.Get(), Event.bAccepted ? FString() : Event.Message);
}

bool UAGX_DistributedWorldSubsystem::IsPossessed(int64 EntityId) const
{
	return EntityId >= 0 && Barrier.IsPossessed(static_cast<uint64>(EntityId));
}

bool UAGX_DistributedWorldSubsystem::GetEntityIdForActor(const AActor* Actor, int64& EntityId) const
{
	EntityId = -1;
	if (!IsValid(Actor) || Actor->GetWorld() != GetWorld())
		return false;
	for (const auto& Entry : EntityActors)
	{
		if (Entry.Value.Get() == Actor && Entry.Key <= static_cast<uint64>(MAX_int64) &&
			!RemovedEntityIds.Contains(Entry.Key))
		{
			EntityId = static_cast<int64>(Entry.Key);
			return true;
		}
	}
	return false;
}

bool UAGX_DistributedWorldSubsystem::RequestSimulationAuthority(int64 EntityId, bool bSimulate)
{
	return EntityId >= 0 &&
		   Barrier.RequestSimulationAuthority(static_cast<uint64>(EntityId), bSimulate);
}

bool UAGX_DistributedWorldSubsystem::HasSimulationAuthority(int64 EntityId) const
{
	return EntityId >= 0 && !bShutdownRequested &&
		   Barrier.HasSimulationAuthority(static_cast<uint64>(EntityId));
}

FDelegateHandle UAGX_DistributedWorldSubsystem::RegisterEntityBodyProvider(
	int64 EntityId, const FString& ObjectKey, FAGX_DistributedEntityBodyProvider Provider)
{
	check(IsInGameThread());
	if (EntityId < 0 || bShutdownRequested || RemovedEntityIds.Contains(EntityId) ||
		ObjectKey.IsEmpty() || !Provider.IsBound())
		return {};

	if (const auto* Existing = EntityBodyProviders.Find(EntityId);
		Existing != nullptr && Existing->CollectBodies.IsBound())
		return {};

	const FDelegateHandle Handle = Provider.GetHandle();
	EntityBodyProviders.Add(EntityId, {MoveTemp(Provider), QualifyObjectKey(ObjectKey)});
	return Handle;
}

void UAGX_DistributedWorldSubsystem::UnregisterEntityBodyProvider(
	int64 EntityId, FDelegateHandle Handle)
{
	check(IsInGameThread());
	if (const auto* Provider = EntityBodyProviders.Find(EntityId);
		Provider != nullptr && Provider->CollectBodies.GetHandle() == Handle)
		EntityBodyProviders.Remove(EntityId);
}

void UAGX_DistributedWorldSubsystem::CollectEntityBodies(
	uint64 EntityId, TArray<FRigidBodyBarrier>& Bodies, FString& ObjectKey)
{
	if (const auto* Provider = EntityBodyProviders.Find(EntityId))
	{
		ObjectKey = Provider->QualifiedObjectKey;
		const auto Callback = Provider->CollectBodies;
		Callback.ExecuteIfBound(Bodies);
	}
}

bool UAGX_DistributedWorldSubsystem::TryGetActorPossession(
	const AActor* Actor, bool& bHasPossession) const
{
	bHasPossession = false;
	int64 EntityId = -1;
	if (bShutdownRequested || !Barrier.IsReady() || !GetEntityIdForActor(Actor, EntityId))
		return false;
	bHasPossession = Barrier.IsPossessed(static_cast<uint64>(EntityId));
	return true;
}

bool UAGX_DistributedWorldSubsystem::TryGetActorSimulationAuthority(
	const AActor* Actor, bool& bHasSimulationAuthority) const
{
	bHasSimulationAuthority = false;
	int64 EntityId = -1;
	if (bShutdownRequested || !Barrier.IsReady() || !GetEntityIdForActor(Actor, EntityId))
		return false;
	bHasSimulationAuthority = HasSimulationAuthority(EntityId);
	return true;
}

FGuid UAGX_DistributedWorldSubsystem::RequestEntitySimulationAuthority(
	int64 EntityId, bool bSimulate, FAGX_DistributedEntityAuthorityCallback Callback)
{
	check(IsInGameThread());
	if (EntityId < 0 || bShutdownRequested)
		return {};

	const FGuid RequestId = FGuid::NewGuid();
	if (!Barrier.RequestSimulationAuthority(static_cast<uint64>(EntityId), bSimulate, RequestId))
		return {};

	SimulationAuthorityRequests.Add(RequestId, MoveTemp(Callback));
	return RequestId;
}

FGuid UAGX_DistributedWorldSubsystem::RequestActorSimulationAuthority(
	AActor* Entity, bool bSimulate, FAGX_DistributedSimulationAuthorityCallback Callback)
{
	check(IsInGameThread());
	int64 EntityId = -1;
	if (bShutdownRequested || !GetEntityIdForActor(Entity, EntityId))
		return {};

	return RequestEntitySimulationAuthority(
		EntityId, bSimulate,
		FAGX_DistributedEntityAuthorityCallback::CreateWeakLambda(
			this,
			[this, EntityId, bSimulate, Target = TWeakObjectPtr<AActor>(Entity),
			 Callback = MoveTemp(Callback)](bool bAccepted, const FString& Message)
			{
				AActor* Actor = Target.Get();
				if (Actor == nullptr && !bShutdownRequested)
				{
					if (bAccepted && bSimulate)
						RequestSimulationAuthority(EntityId, false);
					Callback.ExecuteIfBound(
						false, nullptr,
						TEXT(
							"The target Actor was destroyed before simulation authority "
							"completed."));
					return;
				}
				Callback.ExecuteIfBound(bAccepted, Actor, Message);
			}));
}

void UAGX_DistributedWorldSubsystem::CompleteSimulationAuthority(const FAGXDistributedEvent& Event)
{
	FAGX_DistributedEntityAuthorityCallback Callback;
	if (SimulationAuthorityRequests.RemoveAndCopyValue(Event.RequestId, Callback))
		Callback.ExecuteIfBound(Event.bAccepted, Event.bAccepted ? FString() : Event.Message);
}

bool UAGX_DistributedWorldSubsystem::RouteSignal(
	int64 EntityId, const FString& SignalName, double Value)
{
	return RouteSignalValue(EntityId, SignalName, Value);
}

bool UAGX_DistributedWorldSubsystem::RouteSignalValue(
	int64 EntityId, const FString& SignalName, const FAGXDistributedSignalValue& Value)
{
	check(IsInGameThread());
	if (EntityId < 0 || SignalName.IsEmpty())
		return false;
	const FOpenPLX_Input* Input = nullptr;
	return FindSignalHandler(static_cast<uint64>(EntityId), FName(*SignalName), Input) != nullptr &&
		   RouteSignalValue(EntityId, *Input, Value);
}

bool UAGX_DistributedWorldSubsystem::RouteSignalValue(
	int64 EntityId, const FOpenPLX_Input& Input, const FAGXDistributedSignalValue& Value)
{
	check(IsInGameThread());
	return EntityId >= 0 && Barrier.RouteSignal(static_cast<uint64>(EntityId), Input, Value);
}

bool UAGX_DistributedWorldSubsystem::IsConnected() const
{
	return Barrier.IsReady();
}

void UAGX_DistributedWorldSubsystem::HandleSimulationAuthorityChanged(
	uint64 EntityId, EAGXDistributedAuthorityChange Change)
{
	if (bShutdownRequested || EntityId > MAX_int64 || RemovedEntityIds.Contains(EntityId))
		return;

	const auto* Entity = EntityActors.Find(EntityId);
	OnSimulationAuthorityChanged.Broadcast(
		static_cast<int64>(EntityId), Change, Entity != nullptr ? Entity->Get() : nullptr);
}

void UAGX_DistributedWorldSubsystem::HandleControlCommand(EAGXDistributedControlCommand Command)
{
	check(IsInGameThread());
	if (bShutdownRequested)
		return;

	if (Command == EAGXDistributedControlCommand::Shutdown)
	{
		UE_LOG(LogAGX, Log, TEXT("AGX Distributed requested client shutdown."));
		ShutdownClient();
		return;
	}

	const bool bStart = Command == EAGXDistributedControlCommand::Start;
	bSimulationRunning = bStart;
	Barrier.SetEnableSimulationSyncronizer(bStart);
	UE_LOG(
		LogAGX, Log, TEXT("AGX Distributed simulation %s."),
		bStart ? TEXT("started") : TEXT("paused"));
}

void UAGX_DistributedWorldSubsystem::HandleStartCompleted(bool bSucceeded, const FString& Message)
{
	check(IsInGameThread());
	if (bShutdownRequested || Scenario == nullptr)
		return;

	if (bSucceeded)
	{
		UE_LOG(LogAGX, Log, TEXT("AGX Distributed joined world as node '%s'."), *Message);
		if (Scenario->EntityIdToPossess >= 0)
			RequestPossession(Scenario->EntityIdToPossess, true);
	}
	else
	{
		UE_LOG(LogAGX, Warning, TEXT("AGX Distributed join failed: %s"), *Message);
		NextStartAttemptTime = FPlatformTime::Seconds() + 5.0;
	}
}

void UAGX_DistributedWorldSubsystem::HandleEvent(const FAGXDistributedEvent& Event)
{
	switch (Event.Type)
	{
		case EAGXDistributedEventType::ReleaseInterestResult:
			if (auto* Request = SpawnRequests.Find(Event.RequestId))
			{
				Request->bReleaseInFlight = false;
				if (Event.bAccepted)
					SpawnRequests.Remove(Event.RequestId);
				else
					Request->NextReleaseAttempt = FPlatformTime::Seconds() + 2.0;
			}
			break;
		case EAGXDistributedEventType::AssetRegistrationResult:
			if (FPendingAssetRegistration* Registration =
					AssetRegistrationRequests.Find(Event.RequestId))
			{
				if (!Registration->Result.IsSet())
				{
					auto& Result = Registration->Result.Emplace();
					if (Event.bAccepted && Event.AssetId <= static_cast<uint64>(MAX_int64))
						Result.AssetId = static_cast<int64>(Event.AssetId);
					else
						Result.ErrorMessage =
							Event.Message.IsEmpty()
								? TEXT("World Manager did not return a valid asset ID.")
								: Event.Message;
				}
				break;
			}
			if (auto* Request = SpawnRequests.Find(Event.RequestId))
			{
				// ProcessSpawnRequests owns deadline completion, even if a reply arrives late.
				if (Request->bReleaseRequested || FPlatformTime::Seconds() > Request->Deadline)
					break;
				if (Event.bAccepted && Event.AssetId != MAX_uint64)
					Request->AssetId = Event.AssetId;
				else
				{
					CompleteSpawn(
						Event.RequestId, EAGX_DistributedSpawnState::Failed,
						FString::Printf(
							TEXT("Could not register asset '%s': %s"), *Event.AssetPath,
							Event.Message.IsEmpty() ? TEXT("World Manager rejected registration.")
													: *Event.Message));
					ReleaseSpawn(Event.RequestId);
				}
			}
			break;
		case EAGXDistributedEventType::SpawnRequestResult:
			if (auto* Request = SpawnRequests.Find(Event.RequestId))
			{
				Request->bAcknowledged = true;
				const bool bAccepted =
					Event.bAccepted && Event.EntityId <= static_cast<uint64>(MAX_int64);
				if (!Request->bRequiresSpawnedActor)
				{
					if (bAccepted)
					{
						Request->Result.EntityId = static_cast<int64>(Event.EntityId);
						CompleteSpawn(Event.RequestId, EAGX_DistributedSpawnState::Succeeded);
					}
					else
						CompleteSpawn(
							Event.RequestId, EAGX_DistributedSpawnState::Failed,
							Event.Message.IsEmpty()
								? TEXT("World Manager rejected entity interest.")
								: Event.Message);
					break;
				}

				if (bAccepted)
					Request->Result.EntityId = static_cast<int64>(Event.EntityId);
				else
				{
					CompleteSpawn(
						Event.RequestId, EAGX_DistributedSpawnState::Failed,
						Event.Message.IsEmpty() ? TEXT("World Manager rejected spawn.")
												: Event.Message);
					if (auto* Failed = SpawnRequests.Find(Event.RequestId))
						Failed->bReleaseRequested = true;
				}
			}
			UE_LOG(
				LogAGX, Log, TEXT("AGX Distributed spawn request for '%s': %s (entity %llu). %s"),
				*Event.AssetPath, Event.bAccepted ? TEXT("accepted") : TEXT("rejected"),
				Event.EntityId, *Event.Message);
			break;
		case EAGXDistributedEventType::PossessionResult:
		case EAGXDistributedEventType::SimulationAuthorityResult:
			if (Event.Type == EAGXDistributedEventType::PossessionResult)
			{
				CompletePossession(Event);
				OnPossessionCompleted.Broadcast(
					Event.RequestId, static_cast<int64>(Event.EntityId), Event.bRequestedValue,
					Event.bAccepted, Event.bAccepted ? FString() : Event.Message);
			}
			if (Event.Type == EAGXDistributedEventType::SimulationAuthorityResult)
			{
				CompleteSimulationAuthority(Event);
				OnSimulationAuthorityCompleted.Broadcast(
					static_cast<int64>(Event.EntityId), Event.bRequestedValue, Event.bAccepted,
					Event.bAccepted
						? FString()
						: (Event.Message.IsEmpty() ? TEXT("Simulation authority request rejected.")
												   : Event.Message));
			}
			UE_LOG(
				LogAGX, Log, TEXT("AGX Distributed %s request for entity %llu: %s. %s"),
				Event.Type == EAGXDistributedEventType::PossessionResult
					? TEXT("possession")
					: TEXT("simulation authority"),
				Event.EntityId, Event.bAccepted ? TEXT("accepted") : TEXT("rejected"),
				*Event.Message);
			break;
	}
}

void UAGX_DistributedWorldSubsystem::RemoveEntity(uint64 EntityId)
{
	check(IsInGameThread());
	if (bShutdownRequested)
		return;

	RemovedEntityIds.Add(EntityId);
	EntityBodyProviders.Remove(EntityId);
	EntityErrors.Remove(EntityId);
	TWeakObjectPtr<AActor> RemovedActor;
	if (EntityActors.RemoveAndCopyValue(EntityId, RemovedActor))
	{
		ActorSignalRerouters.Remove(RemovedActor);
		CachedSignalHandlers.Remove(RemovedActor);
	}

	for (auto& Pair : SpawnRequests)
		if (Pair.Value.Result.EntityId >= 0 &&
			static_cast<uint64>(Pair.Value.Result.EntityId) == EntityId)
			Pair.Value.Result.Entity = nullptr;

	if (AActor* Actor = RemovedActor.Get())
		if (UWorld* World = Actor->GetWorld())
			World->DestroyActor(Actor);
}

FAGXDistributedSpawnEntityResult UAGX_DistributedWorldSubsystem::HandleSpawnEntityEvent(
	const FAGXDistributedEvent& Event)
{
	check(IsInGameThread());
	if (bShutdownRequested || RemovedEntityIds.Contains(Event.EntityId))
		return {};
	if (const TWeakObjectPtr<AActor>* Existing = EntityActors.Find(Event.EntityId))
	{
		if (Existing->IsValid())
			return {};
		ActorSignalRerouters.Remove(*Existing);
		CachedSignalHandlers.Remove(*Existing);
		EntityActors.Remove(Event.EntityId);
	}
	if (Event.EntityId > static_cast<uint64>(MAX_int64))
	{
		RecordEntityError(
			EntityErrors, Event.EntityId,
			TEXT("The entity ID exceeds the supported Unreal range."));
		return {};
	}

	UWorld* World = GetWorld();
	if (Scenario == nullptr || World == nullptr)
	{
		UE_LOG(
			LogAGX, Error,
			TEXT("AGX Distributed cannot spawn entity %llu without a scenario and world."),
			Event.EntityId);
		return {};
	}

	if (Scenario->UsesExternalRepresentation(Event.AssetPath))
	{
		FAGXDistributedSpawnEntityResult Result;
		Result.bSucceeded = true;
		Result.bSkipAssemblyRegistration = true;
		return Result;
	}

	const TSoftClassPtr<AActor>* Mapped = nullptr;
	double SensorMargin = GetDefault<UAGX_DistributedAsset>()->SensorMargin;
	for (const UAGX_DistributedAsset* Asset : Scenario->Assets)
		if (Asset != nullptr &&
			Asset->AssetPath.Equals(Event.AssetPath, ESearchCase::CaseSensitive))
		{
			Mapped = &Asset->ActorClass;
			SensorMargin = Asset->SensorMargin;
			break;
		}
	// A queued descriptor can resolve a locally requested asset even before the catalog is updated.
	if (Mapped == nullptr)
		for (const auto& Pair : SpawnRequests)
			if (Pair.Value.Options.Asset != nullptr &&
				Pair.Value.AssetPath.Equals(Event.AssetPath, ESearchCase::CaseSensitive))
			{
				Mapped = &Pair.Value.Options.Asset->ActorClass;
				SensorMargin = Pair.Value.Options.Asset->SensorMargin;
				break;
			}
	if (Mapped == nullptr && Event.AssetId <= static_cast<uint64>(MAX_int64))
		Mapped = Scenario->AssetBlueprintsById.Find(static_cast<int64>(Event.AssetId));
	if (Mapped == nullptr)
		Mapped = Scenario->AssetBlueprints.Find(Event.AssetPath);
	if (Mapped == nullptr || Mapped->IsNull())
	{
		RecordEntityError(
			EntityErrors, Event.EntityId,
			FString::Printf(
				TEXT("No Unreal Actor class is mapped for asset %llu ('%s')."), Event.AssetId,
				*Event.AssetPath));
		return {};
	}

	const TSoftClassPtr<AActor> MappedClass = *Mapped;
	UClass* ActorClass = MappedClass.LoadSynchronous();
	if (ActorClass == nullptr)
	{
		RecordEntityError(
			EntityErrors, Event.EntityId,
			FString::Printf(
				TEXT("Blueprint '%s' could not be loaded for asset %llu ('%s')."),
				*MappedClass.ToString(), Event.AssetId, *Event.AssetPath));
		return {};
	}

	FActorSpawnParameters Params;
	// The distributed scenario determines placement, including overlapping actors.
	Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
	const auto Rerouter =
		std::make_shared<FOpenPLX_DistributedSignalRerouter>(static_cast<int64>(Event.EntityId));
	TWeakObjectPtr<AActor> PendingActor;
	// Register before Blueprint components initialize, so their initialization notifications can
	// obtain the same rerouter before any BeginPlay callbacks run.
#if UE_VERSION_OLDER_THAN(5, 8, 0)
	Params.CustomPreSpawnInitalization =
#else
	Params.CustomPreSpawnInitialization =
#endif
		[this, EntityId = Event.EntityId, Rerouter, &PendingActor](AActor* SpawnedActor)
	{
		PendingActor = SpawnedActor;
		EntityActors.Add(EntityId, SpawnedActor);
		ActorSignalRerouters.Add(PendingActor, Rerouter);
	};
	AActor* Actor = World->SpawnActor<AActor>(ActorClass, Event.Transform, Params);
	if (Actor == nullptr)
	{
		ActorSignalRerouters.Remove(PendingActor);
		CachedSignalHandlers.Remove(PendingActor);
		EntityActors.Remove(Event.EntityId);
		RecordEntityError(
			EntityErrors, Event.EntityId,
			FString::Printf(
				TEXT(
					"Unreal failed to create the entity Actor from Blueprint '%s' for asset %llu "
					"('%s')."),
				*MappedClass.ToString(), Event.AssetId, *Event.AssetPath));
		return {};
	}

	// Construction and initialization may have added handlers after an early lookup.
	CachedSignalHandlers.Remove(Actor);

	UE_LOG(
		LogAGX, Log,
		TEXT("AGX Distributed entity %llu spawned asset %llu ('%s') as actor '%s' at %s."),
		Event.EntityId, Event.AssetId, *Event.AssetPath, *Actor->GetName(),
		*Event.Transform.ToHumanReadableString());

	FAGXDistributedSpawnEntityResult Result = CollectSpawnedEntityObjects(Event.EntityId, *Actor);
	Result.SensorMargin = SensorMargin;
	return Result;
}

FAGXDistributedSpawnEntityResult UAGX_DistributedWorldSubsystem::CollectSpawnedEntityObjects(
	uint64 EntityId, AActor& Actor)
{
	check(IsInGameThread());
	FAGXDistributedSpawnEntityResult Result;
	TArray<UAGX_RigidBodyComponent*> Bodies;
	Actor.GetComponents<UAGX_RigidBodyComponent>(Bodies, true);
	Bodies.Sort([](const UAGX_RigidBodyComponent& A, const UAGX_RigidBodyComponent& B)
				{ return A.ImportName < B.ImportName; });
	for (UAGX_RigidBodyComponent* Body : Bodies)
	{
		FRigidBodyBarrier* NativeBody = Body->GetOrCreateNative();
		if (NativeBody == nullptr || !NativeBody->HasNative())
		{
			RecordEntityError(
				EntityErrors, EntityId,
				FString::Printf(
					TEXT("Rigid body '%s' has no AGX Dynamics representation."), *Body->GetName()));
			return {};
		}
		Result.Bodies.Add(*NativeBody);
	}

	TArray<UAGX_TrackComponent*> Tracks;
	Actor.GetComponents<UAGX_TrackComponent>(Tracks, true);
	for (UAGX_TrackComponent* Track : Tracks)
	{
		const FTrackBarrier* NativeTrack = Track->GetOrCreateNative();
		if (NativeTrack == nullptr || !NativeTrack->HasNative())
		{
			RecordEntityError(
				EntityErrors, EntityId,
				FString::Printf(
					TEXT("Track '%s' has no AGX Dynamics representation."), *Track->GetName()));
			return {};
		}
		if (NativeTrack->GetTrackImplementation() != EAGX_TrackImplementation::Default ||
			!NativeTrack->GetChassis().HasNative())
		{
			RecordEntityError(
				EntityErrors, EntityId,
				FString::Printf(
					TEXT(
						"Track '%s' needs the Default implementation and a valid chassis "
						"for AGX Distributed."),
					*Track->GetName()));
			return {};
		}
		Result.Tracks.Add(NativeTrack);
	}
	Result.bSucceeded = true;
	return Result;
}

void UAGX_DistributedWorldSubsystem::ApplyControlSignal(
	uint64 EntityId, FName SignalName, const FAGXDistributedSignalValue& SignalValue)
{
	check(IsInGameThread());
	if (bShutdownRequested || RemovedEntityIds.Contains(EntityId) || SignalName.IsNone())
		return;
	const auto* Entry = EntityActors.Find(EntityId);
	AActor* Actor = Entry != nullptr ? Entry->Get() : nullptr;
	if (!IsValid(Actor))
		return;

	const FOpenPLX_Input* Input = nullptr;
	auto* Receiver = FindSignalHandler(EntityId, SignalName, Input);
	if (Receiver == nullptr)
		return;
	const auto UnrealValue =
		FDistributedApplicationBarrier::ConvertIncomingSignal(*Input, SignalValue);
	if (!UnrealValue.IsSet())
	{
		UE_LOG(
			LogAGX, Warning,
			TEXT(
				"AGX Distributed could not convert signal '%s' for entity %llu to Unreal "
				"conventions."),
			*SignalName.ToString(), EntityId);
		return;
	}
	const bool bApplied = std::visit(
		[Receiver, Input](const auto& Value)
		{
			using T = std::decay_t<decltype(Value)>;
			if constexpr (std::is_same_v<T, double>)
				return Receiver->ApplyRealLocally(*Input, Value);
			else if constexpr (std::is_same_v<T, int64>)
				return Receiver->ApplyIntegerLocally(*Input, Value);
			else if constexpr (std::is_same_v<T, bool>)
				return Receiver->ApplyBooleanLocally(*Input, Value);
			else if constexpr (std::is_same_v<T, FVector2D>)
				return FOpenPLX_Utilities::IsRangeType(Input->Type)
						   ? Receiver->ApplyRangeRealLocally(*Input, Value)
						   : Receiver->ApplyVector2Locally(*Input, Value);
			else
				return Receiver->ApplyVectorLocally(*Input, Value);
		},
		*UnrealValue);
	if (!bApplied)
		UE_LOG(
			LogAGX, Warning, TEXT("AGX Distributed could not apply signal '%s' to entity %llu."),
			*SignalName.ToString(), EntityId);
}

UOpenPLX_SignalHandlerComponent* UAGX_DistributedWorldSubsystem::FindSignalHandler(
	uint64 EntityId, FName SignalName, const FOpenPLX_Input*& OutInput)
{
	check(IsInGameThread());
	OutInput = nullptr;
	const auto* Entry = EntityActors.Find(EntityId);
	AActor* Actor = Entry != nullptr ? Entry->Get() : nullptr;
	if (!IsValid(Actor) || Actor->IsActorBeingDestroyed())
		return nullptr;

	auto* Handlers = CachedSignalHandlers.Find(Actor);
	if (Handlers == nullptr)
	{
		TInlineComponentArray<UOpenPLX_SignalHandlerComponent*> Components;
		Actor->GetComponents(Components, true);
		auto& Cached = CachedSignalHandlers.Add(Actor);
		for (auto* Handler : Components)
			if (IsValid(Handler) && !Handler->IsBeingDestroyed() &&
				FindSignalHandlerEntity(*Handler) == Actor)
				Cached.Add(Handler);
		Handlers = &Cached;
	}

	UOpenPLX_SignalHandlerComponent* Receiver = nullptr;
	for (const auto& WeakHandler : *Handlers)
	{
		auto* Handler = WeakHandler.Get();

		// DestroyComponent marks a component as being destroyed before EndPlay or weak-pointer
		// invalidation. All lookup and delivery runs on the game thread.
		if (Handler == nullptr || Handler->IsBeingDestroyed() || !Handler->IsRegistered())
			continue;
		const AActor* Owner = Handler->GetOwner();
		if (!IsValid(Owner) || Owner->IsActorBeingDestroyed() ||
			FindSignalHandlerEntity(*Handler) != Actor)
			continue;
		const FOpenPLX_Input* Found = Handler->Inputs.Find(SignalName);
		if (Found == nullptr)
			continue;
		if (Receiver != nullptr)
		{
			UE_LOG(
				LogAGX, Warning,
				TEXT(
					"AGX Distributed cannot resolve signal '%s' for entity %llu: input name "
					"matches multiple signal handlers."),
				*SignalName.ToString(), EntityId);
			OutInput = nullptr;
			return nullptr;
		}
		Receiver = Handler;
		OutInput = Found;
	}
	if (Receiver == nullptr)
		UE_LOG(
			LogAGX, Warning,
			TEXT("AGX Distributed cannot resolve signal '%s' for entity %llu: no matching input."),
			*SignalName.ToString(), EntityId);
	return Receiver;
}

AActor* UAGX_DistributedWorldSubsystem::FindSignalHandlerEntity(
	const UOpenPLX_SignalHandlerComponent& Component) const
{
	// Child Actor handlers belong to the nearest registered distributed machine.
	for (AActor* Actor = Component.GetOwner(); Actor != nullptr; Actor = Actor->GetParentActor())
	{
		if (ActorSignalRerouters.Contains(Actor))
			return Actor;
	}
	return nullptr;
}

void UAGX_DistributedWorldSubsystem::OnSignalHandlerInitializing(
	UOpenPLX_SignalHandlerComponent& Component)
{
	if (bShutdownRequested || Component.GetWorld() != GetWorld())
		return;
	if (AActor* Actor = FindSignalHandlerEntity(Component))
	{
		CachedSignalHandlers.Remove(Actor);
		Component.SetSignalRerouter(ActorSignalRerouters.FindChecked(Actor));
	}
}

FGuid UAGX_DistributedWorldSubsystem::QueueEntitySpawn(const FAGX_DistributedSpawnOptions& Options)
{
	return QueueSpawn(Options);
}

FGuid UAGX_DistributedWorldSubsystem::QueueSpawn(
	const FAGX_DistributedSpawnOptions& Options, FAGX_DistributedSpawnCallback Callback)
{
	check(IsInGameThread());
	if (bShutdownRequested)
	{
		UE_LOG(
			LogAGX, Warning, TEXT("Cannot queue distributed spawn: shutdown has been requested."));
		return FGuid();
	}
	if (Scenario == nullptr)
	{
		UE_LOG(LogAGX, Warning, TEXT("Cannot queue distributed spawn: no scenario is configured."));
		return FGuid();
	}
	if (Options.Asset == nullptr)
	{
		UE_LOG(LogAGX, Warning, TEXT("Cannot queue distributed spawn: no asset was provided."));
		return FGuid();
	}
	if (Options.Asset->AssetPath.IsEmpty())
	{
		UE_LOG(LogAGX, Warning, TEXT("Cannot queue distributed spawn: the asset path is empty."));
		return FGuid();
	}
	if (Options.Asset->ActorClass.IsNull())
	{
		UE_LOG(
			LogAGX, Warning,
			TEXT("Cannot queue distributed spawn: the asset Actor class is not set."));
		return FGuid();
	}
	if (Options.Transform.ContainsNaN())
	{
		UE_LOG(
			LogAGX, Warning,
			TEXT("Cannot queue distributed spawn: the transform contains non-finite values."));
		return FGuid();
	}
	if (!Options.Transform.GetRotation().IsNormalized())
	{
		UE_LOG(
			LogAGX, Warning,
			TEXT("Cannot queue distributed spawn: the transform rotation is not normalized."));
		return FGuid();
	}
	if (!Options.Transform.GetScale3D().Equals(FVector::OneVector))
	{
		UE_LOG(
			LogAGX, Warning,
			TEXT("Cannot queue distributed spawn: the transform scale must be one."));
		return FGuid();
	}
	if (!FMath::IsFinite(Options.TimeoutSeconds))
	{
		UE_LOG(
			LogAGX, Warning, TEXT("Cannot queue distributed spawn: the timeout must be finite."));
		return FGuid();
	}
	if (Options.TimeoutSeconds <= 0.0)
	{
		UE_LOG(
			LogAGX, Warning,
			TEXT("Cannot queue distributed spawn: the timeout must be greater than zero."));
		return FGuid();
	}

	const FGuid Id = FGuid::NewGuid();
	FAGX_DistributedPendingSpawn Request;
	Request.Options = Options;
	Request.AssetPath = Options.Asset->AssetPath;
	Request.AssetType = Options.Asset->AssetType;
	Request.Result.RequestId = Id;
	Request.Callback = MoveTemp(Callback);
	Request.Deadline = FPlatformTime::Seconds() + Options.TimeoutSeconds;
	SpawnRequests.Add(Id, MoveTemp(Request));
	return Id;
}

bool UAGX_DistributedWorldSubsystem::GetSpawnResult(
	FGuid Id, FAGX_DistributedSpawnResult& Result) const
{
	if (const auto* Request = SpawnRequests.Find(Id))
	{
		Result = Request->Result;
		return true;
	}
	return false;
}

void UAGX_DistributedWorldSubsystem::CompleteSpawn(
	FGuid Id, EAGX_DistributedSpawnState State, const FString& Error)
{
	FAGX_DistributedPendingSpawn* Request = SpawnRequests.Find(Id);
	if (Request == nullptr || Request->Result.State == EAGX_DistributedSpawnState::Succeeded ||
		Request->Result.State == EAGX_DistributedSpawnState::Failed ||
		Request->Result.State == EAGX_DistributedSpawnState::Cancelled)
		return;
	Request->Result.State = State;
	Request->Result.ErrorMessage = Error;
	if (!Request->bRequiresSpawnedActor)
		return;

	const auto Result = Request->Result;
	const auto Callback = Request->Callback;
	Request->Callback.Unbind();
	if (State == EAGX_DistributedSpawnState::Failed)
		UE_LOG(LogAGX, Error, TEXT("Distributed spawn failed: %s"), *Error);
	Callback.ExecuteIfBound(Result);
	OnSpawnCompleted.Broadcast(Result);
}

void UAGX_DistributedWorldSubsystem::ReleaseSpawn(FGuid Id)
{
	if (auto* Request = SpawnRequests.Find(Id))
	{
		Request->bReleaseRequested = true;
		CompleteSpawn(Id, EAGX_DistributedSpawnState::Cancelled, TEXT("Spawn request cancelled."));
	}
}

FGuid UAGX_DistributedWorldSubsystem::QueueAssetRegistration(
	const FString& AssetPath, EAGX_DistributedAssetType AssetType)
{
	check(IsInGameThread());
	if (bShutdownRequested || Scenario == nullptr || AssetPath.IsEmpty())
		return FGuid();

	const FGuid RequestId = FGuid::NewGuid();
	FPendingAssetRegistration& Request = AssetRegistrationRequests.Add(RequestId);
	Request.AssetPath = AssetPath;
	Request.AssetType = AssetType;
	return RequestId;
}

bool UAGX_DistributedWorldSubsystem::TryTakeAssetRegistrationResult(
	FGuid RequestId, FAGX_DistributedAssetRegistrationResult& Result)
{
	check(IsInGameThread());
	FPendingAssetRegistration* Request = AssetRegistrationRequests.Find(RequestId);
	if (Request == nullptr || !Request->Result.IsSet())
		return false;

	Result = MoveTemp(Request->Result.GetValue());
	AssetRegistrationRequests.Remove(RequestId);
	return true;
}

void UAGX_DistributedWorldSubsystem::CancelAssetRegistration(FGuid RequestId)
{
	check(IsInGameThread());
	AssetRegistrationRequests.Remove(RequestId);
}

FGuid UAGX_DistributedWorldSubsystem::RequestEnsureEntity(
	int64 AssetId, const FTransform& Transform, const FString& ObjectKey)
{
	check(IsInGameThread());
	if (bShutdownRequested || Scenario == nullptr || AssetId < 0 || ObjectKey.IsEmpty() ||
		Transform.ContainsNaN() || !Transform.GetRotation().IsNormalized() ||
		!Transform.GetScale3D().Equals(FVector::OneVector) || !Barrier.IsReady())
		return FGuid();

	const FGuid RequestId = FGuid::NewGuid();
	FAGX_DistributedPendingSpawn Request;
	Request.QualifiedKey = QualifyObjectKey(ObjectKey);
	if (!Barrier.EnsureEntity(
			RequestId, static_cast<uint64>(AssetId), Transform, Request.QualifiedKey))
		return FGuid();

	Request.Result.RequestId = RequestId;
	Request.Result.State = EAGX_DistributedSpawnState::Submitted;
	Request.bSubmitted = true;
	Request.bRequiresSpawnedActor = false;
	SpawnRequests.Add(RequestId, MoveTemp(Request));
	return RequestId;
}

bool UAGX_DistributedWorldSubsystem::TryGetEnsureEntityResult(
	FGuid RequestId, int64& EntityId, FString& ErrorMessage) const
{
	check(IsInGameThread());
	if (bShutdownRequested)
	{
		EntityId = -1;
		ErrorMessage = TEXT("Distributed world is shutting down.");
		return true;
	}

	const FAGX_DistributedPendingSpawn* Request = SpawnRequests.Find(RequestId);
	if (Request == nullptr || Request->bRequiresSpawnedActor)
		return false;

	switch (Request->Result.State)
	{
		case EAGX_DistributedSpawnState::Succeeded:
			if (RemovedEntityIds.Contains(static_cast<uint64>(Request->Result.EntityId)))
			{
				EntityId = -1;
				ErrorMessage = TEXT("Entity was removed before activation.");
			}
			else
			{
				EntityId = Request->Result.EntityId;
				ErrorMessage.Reset();
			}
			return true;
		case EAGX_DistributedSpawnState::Failed:
		case EAGX_DistributedSpawnState::Cancelled:
			EntityId = -1;
			ErrorMessage = Request->Result.ErrorMessage;
			return true;
		default:
			return false;
	}
}

void UAGX_DistributedWorldSubsystem::ReleaseEntityInterest(FGuid RequestId)
{
	check(IsInGameThread());
	const FAGX_DistributedPendingSpawn* Request = SpawnRequests.Find(RequestId);
	if (Request != nullptr && !Request->bRequiresSpawnedActor)
		ReleaseSpawn(RequestId);
}

void UAGX_DistributedWorldSubsystem::ProcessAssetRegistrationRequests()
{
	if (AssetRegistrationRequests.IsEmpty() || !Barrier.IsReady())
		return;

	for (auto& Entry : AssetRegistrationRequests)
	{
		FPendingAssetRegistration& Request = Entry.Value;
		if (Request.bSubmitted || Request.Result.IsSet())
			continue;

		Request.bSubmitted = Barrier.RegisterAsset(Entry.Key, Request.AssetPath, Request.AssetType);
		if (!Request.bSubmitted)
			Request.Result.Emplace(
				FAGX_DistributedAssetRegistrationResult {
					-1, TEXT("Could not submit asset registration.")});
	}
}

void UAGX_DistributedWorldSubsystem::ProcessSpawnRequests()
{
	TArray<FGuid> Ids;
	SpawnRequests.GetKeys(Ids);
	int32 Submissions = 0;
	for (FGuid Id : Ids)
	{
		FAGX_DistributedPendingSpawn* Request = SpawnRequests.Find(Id);
		if (Request == nullptr)
			continue;
		const double Now = FPlatformTime::Seconds();
		if (Request->bReleaseRequested)
		{
			if (!Request->bSubmitted)
			{
				SpawnRequests.Remove(Id);
				continue;
			}
			if (Request->bAcknowledged && !Request->bReleaseInFlight &&
				Now >= Request->NextReleaseAttempt)
			{
				Request->bReleaseInFlight = Barrier.ReleaseInterest(Id, Request->QualifiedKey);
				Request->NextReleaseAttempt = Now + 2.0;
			}
			continue;
		}
		if (!Request->bRequiresSpawnedActor ||
			Request->Result.State == EAGX_DistributedSpawnState::Succeeded)
			continue;
		if (Now > Request->Deadline)
		{
			CompleteSpawn(
				Id, EAGX_DistributedSpawnState::Failed,
				TEXT(
					"Timed out waiting for connection, asset registration, spawn reply or local "
					"Actor."));
			ReleaseSpawn(Id);
			continue;
		}
		if (!Barrier.IsReady())
			continue;
		if (!Request->bSubmitted)
		{
			// Waiting registrations consume no submission budget and must not block other assets.
			if (Request->bRegistrationRequested && Request->AssetId == MAX_uint64)
				continue;
			if (Submissions >= FMath::Max(1, Scenario->MaxSpawnRequestsPerTick))
				continue;
			++Submissions;
			if (Request->AssetId == MAX_uint64)
			{
				if (!Request->bRegistrationRequested)
				{
					Request->bRegistrationRequested =
						Barrier.RegisterAsset(Id, Request->AssetPath, Request->AssetType);
					if (Request->bRegistrationRequested)
						Request->Result.State = EAGX_DistributedSpawnState::Registering;
					else
					{
						CompleteSpawn(
							Id, EAGX_DistributedSpawnState::Failed,
							TEXT("Could not submit asset registration."));
						ReleaseSpawn(Id);
					}
				}
				continue;
			}
			const FString Key =
				Request->Options.ObjectKey.IsEmpty() ? Id.ToString() : Request->Options.ObjectKey;
			Request->QualifiedKey = QualifyObjectKey(Key);
			Request->bSubmitted = Barrier.EnsureEntity(
				Id, Request->AssetId, Request->Options.Transform, Request->QualifiedKey);
			if (!Request->bSubmitted)
			{
				CompleteSpawn(
					Id, EAGX_DistributedSpawnState::Failed,
					TEXT("Could not submit spawn request."));
				ReleaseSpawn(Id);
			}
			else
				Request->Result.State = EAGX_DistributedSpawnState::Submitted;
			continue;
		}
		if (!Request->bAcknowledged || Request->Result.EntityId < 0)
			continue;
		const uint64 EntityId = static_cast<uint64>(Request->Result.EntityId);
		if (const FString* Error = EntityErrors.Find(EntityId))
		{
			const FString Message = *Error;
			CompleteSpawn(Id, EAGX_DistributedSpawnState::Failed, Message);
			ReleaseSpawn(Id);
			continue;
		}
		auto* Entry = EntityActors.Find(EntityId);
		AActor* Actor = Entry != nullptr ? Entry->Get() : nullptr;
		if (!IsValid(Actor))
			continue;
		Request->Result.Entity = Actor;
		const bool bRequestAuthority = Request->Options.bRequestSimulationAuthority;
		CompleteSpawn(Id, EAGX_DistributedSpawnState::Succeeded);
		if (bRequestAuthority && SpawnRequests.Contains(Id) &&
			!SpawnRequests[Id].bReleaseRequested &&
			!RequestSimulationAuthority(static_cast<int64>(EntityId), true))
			OnSimulationAuthorityCompleted.Broadcast(
				static_cast<int64>(EntityId), true, false,
				TEXT("Could not submit simulation authority request."));
	}
}

void UAGX_DistributedWorldSubsystem::RegisterSpawnBubble(
	UAGX_DistributedSpawnBubbleComponent* Bubble)
{
	SpawnBubbles.Add(Bubble);
}
void UAGX_DistributedWorldSubsystem::UnregisterSpawnBubble(
	UAGX_DistributedSpawnBubbleComponent* Bubble)
{
	SpawnBubbles.Remove(Bubble);
}
bool UAGX_DistributedWorldSubsystem::IsInsideSpawnBubble(
	const FVector& Position, bool bAlreadyActive) const
{
	for (const auto& Entry : SpawnBubbles)
	{
		const auto* Bubble = Entry.Get();
		if (Bubble == nullptr || !Bubble->bEnabled)
			continue;
		const double Radius = FMath::Max(
			0.0, bAlreadyActive ? FMath::Max(Bubble->SpawnRadius, Bubble->ReleaseRadius)
								: Bubble->SpawnRadius);
		if (FVector::DistSquared(Position, Bubble->GetComponentLocation()) <= FMath::Square(Radius))
			return true;
	}
	return false;
}

FString UAGX_DistributedWorldSubsystem::QualifyObjectKey(const FString& Key) const
{
	const FString ScenarioId = Barrier.GetScenarioId();
	const FString Namespace = Scenario != nullptr ? Scenario->WorldNamespace : FString();
	return FString::Printf(
		TEXT("%d:%s%d:%s%s"), ScenarioId.Len(), *ScenarioId, Namespace.Len(), *Namespace, *Key);
}
bool UAGX_DistributedWorldSubsystem::ResolveAssetId(const FString& AssetPath, uint64& OutId) const
{
	return Barrier.ResolveAsset(AssetPath, OutId);
}

bool UAGX_DistributedWorldSubsystem::TryGetKeyedBodyState(
	int64 EntityId, FAGXDistributedKeyedBodyState& State) const
{
	return EntityId >= 0 && Barrier.TryGetKeyedBodyState(EntityId, State) &&
		   State.ObjectKey.RemoveFromStart(QualifyObjectKey(FString()), ESearchCase::CaseSensitive);
}

void UAGX_DistributedWorldSubsystem::HandleKeyedBodyState(
	const FAGXDistributedKeyedBodyState& State)
{
	if (bShutdownRequested || !OnKeyedBodyState.IsBound())
		return;

	const FString Prefix = QualifyObjectKey(FString());
	if (!State.ObjectKey.StartsWith(Prefix, ESearchCase::CaseSensitive))
		return;

	FAGXDistributedKeyedBodyState LocalState = State;
	LocalState.ObjectKey.RightChopInline(Prefix.Len());
	OnKeyedBodyState.Broadcast(LocalState);
}

AActor* UAGX_DistributedWorldSubsystem::FindWorldObjectActor(const FString& ObjectKey) const
{
	uint64 Id;
	if (!Barrier.FindWorldObject(QualifyObjectKey(ObjectKey), Id))
		return nullptr;
	const auto* Entry = EntityActors.Find(Id);
	return Entry != nullptr ? Entry->Get() : nullptr;
}
