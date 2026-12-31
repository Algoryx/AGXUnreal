// Copyright 2026, Algoryx Simulation AB.

#pragma once

#include "CoreMinimal.h"
#include "Delegates/Delegate.h"
#include "Distributed/AGX_DistributedEnums.h"
#include "Distributed/AGX_DistributedRigidBodyState.h"
#include "RigidBodyBarrier.h"

#include <memory>
#include <variant>

class FSimulationBarrier;
class FTrackBarrier;
struct FAGX_DistributedDeadReckoningParameters;
struct FOpenPLX_Input;

/** Signal storage: routing takes Unreal conventions; incoming values retain OpenPLX
 * conventions until ConvertIncomingSignal converts them using their resolved input type. */
using FAGXDistributedSignalValue = std::variant<double, int64, bool, FVector2D, FVector>;

enum class EAGXDistributedEventType : uint8
{
	ReleaseInterestResult,
	SpawnEntity,
	SpawnRequestResult,
	AssetRegistrationResult,
	PossessionResult,
	SimulationAuthorityResult
};

/** A copy of an AGX Distributed event that is safe to pass to the Unreal-facing module. */
struct AGXUNREALBARRIER_API FAGXDistributedEvent
{
	EAGXDistributedEventType Type {EAGXDistributedEventType::ReleaseInterestResult};
	uint64 EntityId {MAX_uint64};
	uint64 AssetId {MAX_uint64};
	FString AssetPath;
	FGuid RequestId;
	bool bRequestedValue {false};
	FTransform Transform;
	FString Message;
	bool bAccepted {false};
};

/** Native objects created for an entity. Extend this as more object types are supported. */
struct AGXUNREALBARRIER_API FAGXDistributedSpawnEntityResult
{
	/** Success is independent of whether the entity has any rigid bodies. */
	bool bSucceeded {false};
	/** Each body must have a native representation before the callback returns. */
	TArray<FRigidBodyBarrier> Bodies;

	/** Margin added to the entity's bounding sphere for proximity detection [cm]. */
	double SensorMargin {0.0};

	TArray<const FTrackBarrier*> Tracks;

	/** The application handles this entity's representation. */
	bool bSkipAssemblyRegistration {false};
};

/** Invoked synchronously on the game thread while processing a new native entity. */
DECLARE_DELEGATE_RetVal_OneParam(
	FAGXDistributedSpawnEntityResult, FAGXDistributedSpawnEntityCallback,
	const FAGXDistributedEvent&);

/** Invoked by Poll on the game thread with the removed entity's ID. */
DECLARE_DELEGATE_OneParam(FAGXDistributedRemoveEntityCallback, uint64);

enum class EAGXDistributedAuthorityChange : uint8
{
	Gained,
	LostToOther,
	LostToUnassigned,
	RemoteBecameUnassigned,
	RemoteAssignment
};

DECLARE_DELEGATE_TwoParams(
	FAGXDistributedAuthorityChangedCallback, uint64, EAGXDistributedAuthorityChange);

DECLARE_DELEGATE_ThreeParams(
	FAGXDistributedCollectBodiesCallback, uint64, TArray<FRigidBodyBarrier>&, FString&);
DECLARE_DELEGATE_OneParam(FAGXDistributedBodyStateCallback, const FAGXDistributedKeyedBodyState&);

enum class EAGXDistributedControlCommand : uint8
{
	Start,
	Pause,
	Stop,
	Shutdown
};

/** Invoked by Poll on the game thread, outside the simulation step. */
DECLARE_DELEGATE_OneParam(FAGXDistributedControlCommandCallback, EAGXDistributedControlCommand);

/** Invoked synchronously on the game thread. Values retain OpenPLX units and coordinates. */
DECLARE_DELEGATE_ThreeParams(
	FAGXDistributedApplySignalCallback, uint64, FName, const FAGXDistributedSignalValue&);

/** Invoked on the game thread by Poll, or before StartAndLoad returns on synchronous failure.
 * Message contains the node ID on success and the error on failure. */
DECLARE_DELEGATE_TwoParams(FAGXDistributedStartCompletedCallback, bool, const FString&);

/** Owns the native AGX Distributed application layer without exposing AGX headers to AGXUnreal. */
class AGXUNREALBARRIER_API FDistributedApplicationBarrier
{
public:
	FDistributedApplicationBarrier();
	~FDistributedApplicationBarrier();

	FDistributedApplicationBarrier(const FDistributedApplicationBarrier&) = delete;
	FDistributedApplicationBarrier& operator=(const FDistributedApplicationBarrier&) = delete;

	bool Initialize(FSimulationBarrier& Simulation, const FString& ZenohEndpoint);

	void SetDeadReckoningParameters(const FAGX_DistributedDeadReckoningParameters& Parameters);
	FAGX_DistributedDeadReckoningParameters GetDeadReckoningParameters() const;

	void SetStartCompletedCallback(FAGXDistributedStartCompletedCallback Callback);
	void SetSpawnEntityCallback(FAGXDistributedSpawnEntityCallback Callback);
	void SetRemoveEntityCallback(FAGXDistributedRemoveEntityCallback Callback);
	void SetAuthorityChangedCallback(FAGXDistributedAuthorityChangedCallback Callback);
	void SetControlCommandCallback(FAGXDistributedControlCommandCallback Callback);
	void SetApplySignalCallback(FAGXDistributedApplySignalCallback Callback);
	void SetCollectBodiesCallback(FAGXDistributedCollectBodiesCallback Callback);
	void SetBodyStateCallback(FAGXDistributedBodyStateCallback Callback);
	bool TryGetKeyedBodyState(uint64 EntityId, FAGXDistributedKeyedBodyState& State) const;
	/** Start asynchronous connection and world loading from the game thread. */
	void StartAndLoad(const FString& NodeIdentity = FString(), int32 StartTimeout = 60);
	/** Attach or detach the native simulation synchronizer on the game thread. */
	void SetEnableSimulationSyncronizer(bool bEnable);
	/** True while the native simulation synchronizer is attached to the simulation. */
	bool GetEnableSimulationSyncronizer() const;
	/** Run native pre-collision processing on the game thread, including while physics is paused.
	 */
	void TriggerAllProcessing();
	void Poll(TArray<FAGXDistributedEvent>& OutEvents);
	bool IsReady() const;
	FString GetNodeId() const;

	bool ResolveAsset(const FString& Path, uint64& OutId) const;
	/** Resolve or register an asset asynchronously. Matching in-flight requests share one query.
	 * AssetRegistrationResult is delivered by Poll, including for locally known assets. */
	bool RegisterAsset(const FGuid& RequestId, const FString& Path, EAGX_DistributedAssetType Type);
	FString GetScenarioId() const;
	bool FindWorldObject(const FString& ObjectKey, uint64& OutEntityId) const;
	bool EnsureEntity(
		const FGuid& RequestId, uint64 AssetId, const FTransform& Transform,
		const FString& ObjectKey);
	bool ReleaseInterest(const FGuid& RequestId, const FString& ObjectKey);
	bool RequestSpawn(const FString& AssetPath, const FTransform& Transform, bool bPossess);
	bool RequestPossession(uint64 EntityId, bool bPossess, const FGuid& RequestId = FGuid());
	/** True if this client currently possesses the entity. */
	bool IsPossessed(uint64 EntityId) const;
	bool HasSimulationAuthority(uint64 EntityId) const;
	bool RequestSimulationAuthority(
		uint64 EntityId, bool bSimulate, const FGuid& RequestId = FGuid());

	/** Convert an Unreal input to OpenPLX conventions before caching and routing it. */
	bool RouteSignal(
		uint64 EntityId, const FOpenPLX_Input& Input, const FAGXDistributedSignalValue& Value);

	/** Convert an incoming OpenPLX control value to Unreal conventions using its resolved input. */
	static TOptional<FAGXDistributedSignalValue> ConvertIncomingSignal(
		const FOpenPLX_Input& Input, const FAGXDistributedSignalValue& Value);

	/** Copy of the native simulation-authority set; no native lock escapes this call. */
	TArray<uint64> GetSimulatedEntities() const;

	void Shutdown();

private:
	struct FImpl;
	std::unique_ptr<FImpl> Impl;
};
