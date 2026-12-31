// Copyright 2026, Algoryx Simulation AB.

#pragma once

#include "CoreMinimal.h"
#include "Distributed/AGX_DistributedEnums.h"
#include "Distributed/AGX_DistributedSpawnRequest.h"
#include "Distributed/DistributedApplicationBarrier.h"
#include "Misc/Optional.h"
#include "Subsystems/WorldSubsystem.h"

// Standard library includes.
#include <memory>

#include "AGX_DistributedWorldSubsystem.generated.h"

class FOpenPLX_SignalRerouter;
struct FOpenPLX_Input;
class UAGX_DistributedScenarioAsset;
class UOpenPLX_SignalHandlerComponent;

USTRUCT()
struct FAGX_DistributedPendingSpawn
{
	GENERATED_BODY()
	UPROPERTY() FAGX_DistributedSpawnOptions Options;
	UPROPERTY() FAGX_DistributedSpawnResult Result;
	FAGX_DistributedSpawnCallback Callback;
	FString QualifiedKey;
	FString AssetPath;
	EAGX_DistributedAssetType AssetType {EAGX_DistributedAssetType::Possessable};
	uint64 AssetId {MAX_uint64};
	bool bRegistrationRequested {false};
	double Deadline {0.0};
	double NextReleaseAttempt {0.0};
	bool bSubmitted {false};
	bool bAcknowledged {false};
	bool bReleaseRequested {false};
	bool bReleaseInFlight {false};
	bool bRequiresSpawnedActor {true};
};

class UAGX_Simulation;
class AActor;
class UAGX_DistributedSpawnBubbleComponent;

DECLARE_DYNAMIC_MULTICAST_DELEGATE_FiveParams(
	FAGX_DistributedPossessionCompleted, FGuid, RequestId, int64, EntityId, bool, bPossess, bool,
	bAccepted, const FString&, ErrorMessage);
DECLARE_DELEGATE_ThreeParams(FAGX_DistributedPossessionCallback, bool, AActor*, const FString&);
DECLARE_DELEGATE_ThreeParams(
	FAGX_DistributedSimulationAuthorityCallback, bool, AActor*, const FString&);
DECLARE_DELEGATE_TwoParams(FAGX_DistributedEntityAuthorityCallback, bool, const FString&);
DECLARE_DELEGATE_OneParam(FAGX_DistributedEntityBodyProvider, TArray<FRigidBodyBarrier>&);

struct AGXUNREAL_API FAGX_DistributedAssetRegistrationResult
{
	int64 AssetId {-1};
	FString ErrorMessage;
};

/** World-facing entry point for an AGX Distributed client. */
UCLASS()
class AGXUNREAL_API UAGX_DistributedWorldSubsystem : public UTickableWorldSubsystem
{
	GENERATED_BODY()

public:
	UFUNCTION(BlueprintPure, Category = "AGX Distributed")
	AActor* FindWorldObjectActor(const FString& ObjectKey) const;
	void RegisterSpawnBubble(UAGX_DistributedSpawnBubbleComponent* Bubble);
	void UnregisterSpawnBubble(UAGX_DistributedSpawnBubbleComponent* Bubble);
	bool IsInsideSpawnBubble(const FVector& Position, bool bAlreadyActive) const;
	/** Accepts requests before connection. Completion is delivered on a subsequent game-thread
	 * tick. */
	FGuid QueueSpawn(
		const FAGX_DistributedSpawnOptions& Options,
		FAGX_DistributedSpawnCallback Callback = FAGX_DistributedSpawnCallback());
	UFUNCTION(BlueprintCallable, Category = "AGX Distributed")
	FGuid QueueEntitySpawn(const FAGX_DistributedSpawnOptions& Options);

	/** Queue asset registration. An invalid GUID means the request was rejected.
	 */
	FGuid QueueAssetRegistration(const FString& AssetPath, EAGX_DistributedAssetType AssetType);

	/** Consume a completed result. AssetId is -1 on failure. */
	bool TryTakeAssetRegistrationResult(
		FGuid RequestId, FAGX_DistributedAssetRegistrationResult& Result);

	/** Discard this caller's request. A submitted registration may still finish. */
	void CancelAssetRegistration(FGuid RequestId);

	/** Request interest in an existing world placement. */
	FGuid RequestEnsureEntity(int64 AssetId, const FTransform& Transform, const FString& ObjectKey);

	/** Read a completed request. EntityId is -1 on failure. */
	bool TryGetEnsureEntityResult(FGuid RequestId, int64& EntityId, FString& ErrorMessage) const;

	void ReleaseEntityInterest(FGuid RequestId);

	/** Cancel a pending request or release this caller's interest in a completed spawn. */
	UFUNCTION(BlueprintCallable, Category = "AGX Distributed")
	void ReleaseSpawn(FGuid RequestId);
	UFUNCTION(BlueprintPure, Category = "AGX Distributed")
	bool GetSpawnResult(FGuid RequestId, FAGX_DistributedSpawnResult& Result) const;
	UPROPERTY(BlueprintAssignable, Category = "AGX Distributed")
	FAGX_DistributedSpawnCompleted OnSpawnCompleted;
	UPROPERTY(BlueprintAssignable, Category = "AGX Distributed")
	FAGX_DistributedAuthorityCompleted OnSimulationAuthorityCompleted;

	DECLARE_MULTICAST_DELEGATE_ThreeParams(
		FOnSimulationAuthorityChanged, int64, EAGXDistributedAuthorityChange, AActor*);
	FOnSimulationAuthorityChanged OnSimulationAuthorityChanged;
	FSimpleMulticastDelegate OnClientShutdown;

	DECLARE_MULTICAST_DELEGATE_OneParam(FOnKeyedBodyState, const FAGXDistributedKeyedBodyState&);
	FOnKeyedBodyState OnKeyedBodyState;
	bool TryGetKeyedBodyState(int64 EntityId, FAGXDistributedKeyedBodyState& State) const;
	bool ResolveAssetId(const FString& AssetPath, uint64& OutId) const;
	UPROPERTY(BlueprintAssignable, Category = "AGX Distributed")
	FAGX_DistributedPossessionCompleted OnPossessionCompleted;

	virtual bool ShouldCreateSubsystem(UObject* Outer) const override;
	virtual void Initialize(FSubsystemCollectionBase& Collection) override;
	virtual void OnWorldBeginPlay(UWorld& InWorld) override;
	virtual void Deinitialize() override;
	virtual void Tick(float DeltaTime) override;
	virtual TStatId GetStatId() const override;

	/** True when this world has no distributed configuration or has received a start command. */
	bool ShouldStepSimulation() const;
	void ShutdownClient();

	UFUNCTION(
		BlueprintCallable, Category = "AGX Distributed",
		meta =
			(DeprecatedFunction,
			 DeprecationMessage =
				 "Use Spawn Distributed Entity for queued spawning and Actor-ready completion."))
	bool RequestSpawn(const FString& AssetPath, FTransform Transform, bool bPossess = true);

	/** Submit a request. OnPossessionCompleted reports acceptance; simulation authority is
	 * unchanged. */
	UFUNCTION(BlueprintCallable, Category = "AGX Distributed")
	bool RequestPossession(int64 EntityId, bool bPossess);

	/**
	 * Request Actor possession with one completion callback. Returns an invalid ID if submission
	 * fails. Completion is delivered on a subsequent world tick, or when the client shuts down.
	 */
	FGuid RequestActorPossession(
		AActor* Entity, bool bPossess, FAGX_DistributedPossessionCallback Callback);

	/** Find the entity corresponding to a registered Actor in this world. Failure returns -1. */
	bool GetEntityIdForActor(const AActor* Actor, int64& EntityId) const;

	/** True if this client currently possesses the entity. */
	bool IsPossessed(int64 EntityId) const;

	/**
	 * Query this client's input possession of a registered Actor.
	 * Returns false if the client is unavailable or the Actor is invalid or unregistered.
	 * bHasPossession is false on failure.
	 */
	UFUNCTION(BlueprintPure, Category = "AGX Distributed")
	bool TryGetActorPossession(const AActor* Actor, bool& bHasPossession) const;

	/**
	 * Query this client's simulation authority over a registered Actor.
	 * Returns false if the client is unavailable or the Actor is invalid or unregistered.
	 * bHasSimulationAuthority is false on failure.
	 */
	UFUNCTION(BlueprintPure, Category = "AGX Distributed")
	bool TryGetActorSimulationAuthority(const AActor* Actor, bool& bHasSimulationAuthority) const;

	UFUNCTION(BlueprintCallable, Category = "AGX Distributed")
	bool RequestSimulationAuthority(int64 EntityId, bool bSimulate);

	bool HasSimulationAuthority(int64 EntityId) const;
	FGuid RequestEntitySimulationAuthority(
		int64 EntityId, bool bSimulate, FAGX_DistributedEntityAuthorityCallback Callback);
	FDelegateHandle RegisterEntityBodyProvider(
		int64 EntityId, const FString& ObjectKey, FAGX_DistributedEntityBodyProvider Provider);
	void UnregisterEntityBodyProvider(int64 EntityId, FDelegateHandle Handle);

	/**
	 * Request Actor simulation authority with one completion callback, without changing possession.
	 * Returns an invalid ID if submission fails. Completion is delivered on a subsequent world
	 * tick, or when the client shuts down.
	 */
	FGuid RequestActorSimulationAuthority(
		AActor* Entity, bool bSimulate, FAGX_DistributedSimulationAuthorityCallback Callback);

	UFUNCTION(BlueprintCallable, Category = "AGX Distributed")
	bool RouteSignal(int64 EntityId, const FString& SignalName, double Value);

	/** C++ routing entry point for all OpenPLX payloads. Blueprint callers use the signal handler.
	 */
	bool RouteSignalValue(
		int64 EntityId, const FString& SignalName, const FAGXDistributedSignalValue& Value);

	/** Route a resolved input in Unreal units and coordinates; conversion is mandatory. */
	bool RouteSignalValue(
		int64 EntityId, const FOpenPLX_Input& Input, const FAGXDistributedSignalValue& Value);

	UFUNCTION(BlueprintPure, Category = "AGX Distributed")
	bool IsConnected() const;

private:
	struct FPendingPossession
	{
		TWeakObjectPtr<AActor> Entity;
		FAGX_DistributedPossessionCallback Callback;
	};
	struct FPendingAssetRegistration
	{
		FString AssetPath;
		EAGX_DistributedAssetType AssetType {EAGX_DistributedAssetType::Possessable};
		bool bSubmitted {false};
		TOptional<FAGX_DistributedAssetRegistrationResult> Result;
	};

	void CollectEntityBodies(
		uint64 EntityId, TArray<FRigidBodyBarrier>& Bodies, FString& ObjectKey);
	FString QualifyObjectKey(const FString& Key) const;
	void ProcessAssetRegistrationRequests();
	void ProcessSpawnRequests();
	void CompleteSpawn(
		FGuid RequestId, EAGX_DistributedSpawnState State, const FString& Error = FString());
	void CompletePossession(const FAGXDistributedEvent& Event);
	void CompleteSimulationAuthority(const FAGXDistributedEvent& Event);
	TMap<FGuid, FPendingAssetRegistration> AssetRegistrationRequests;
	TMap<FGuid, FPendingPossession> PossessionRequests;
	TMap<FGuid, FAGX_DistributedEntityAuthorityCallback> SimulationAuthorityRequests;
	UPROPERTY(Transient) TMap<FGuid, FAGX_DistributedPendingSpawn> SpawnRequests;
	TSet<TWeakObjectPtr<UAGX_DistributedSpawnBubbleComponent>> SpawnBubbles;
	TSet<uint64> RemovedEntityIds;
	TMap<uint64, FString> EntityErrors;
	void HandleStartCompleted(bool bSucceeded, const FString& Message);
	void HandleEvent(const FAGXDistributedEvent& Event);
	void RemoveEntity(uint64 EntityId);
	void HandleKeyedBodyState(const FAGXDistributedKeyedBodyState& State);
	void HandleSimulationAuthorityChanged(uint64 EntityId, EAGXDistributedAuthorityChange Change);
	void HandleControlCommand(EAGXDistributedControlCommand Command);
	FAGXDistributedSpawnEntityResult HandleSpawnEntityEvent(const FAGXDistributedEvent& Event);
	FAGXDistributedSpawnEntityResult CollectSpawnedEntityObjects(uint64 EntityId, AActor& Actor);
	void ApplyControlSignal(
		uint64 EntityId, FName SignalName, const FAGXDistributedSignalValue& SignalValue);
	UOpenPLX_SignalHandlerComponent* FindSignalHandler(
		uint64 EntityId, FName SignalName, const FOpenPLX_Input*& OutInput);
	AActor* FindSignalHandlerEntity(const UOpenPLX_SignalHandlerComponent& Component) const;
	void OnSignalHandlerInitializing(UOpenPLX_SignalHandlerComponent& Component);

	// Actors are owned by the world. Do not keep destroyed entities alive.
	TMap<uint64, TWeakObjectPtr<AActor>> EntityActors;
	struct FEntityBodyProvider
	{
		FAGX_DistributedEntityBodyProvider CollectBodies;
		FString QualifiedObjectKey;
	};
	TMap<uint64, FEntityBodyProvider> EntityBodyProviders;

	TMap<TWeakObjectPtr<AActor>, TArray<TWeakObjectPtr<UOpenPLX_SignalHandlerComponent>>>
		CachedSignalHandlers;
	TMap<TWeakObjectPtr<AActor>, std::shared_ptr<FOpenPLX_SignalRerouter>> ActorSignalRerouters;
	FDelegateHandle SignalHandlerInitializingHandle;

	UPROPERTY(Transient)
	TObjectPtr<UAGX_DistributedScenarioAsset> Scenario;

	FDistributedApplicationBarrier Barrier;
	bool bInitializationAttempted {false};
	bool bSimulationRunning {false};
	bool bShutdownRequested {false};
	double NextStartAttemptTime {0.0};
};
