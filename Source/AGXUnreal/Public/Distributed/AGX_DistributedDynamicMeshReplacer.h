// Copyright 2026, Algoryx Simulation AB.

#pragma once

// Unreal Engine includes.
#include "CoreMinimal.h"
#include "Distributed/AGX_DistributedRigidBodyState.h"
#include "RigidBodyBarrier.h"
#include "UObject/Interface.h"

#include "AGX_DistributedDynamicMeshReplacer.generated.h"

class AActor;
class UStaticMeshComponent;

USTRUCT(BlueprintType)
struct AGXUNREAL_API FAGX_DistributedDynamicMeshSwapData
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "Dynamic Mesh Swap")
	TWeakObjectPtr<UStaticMeshComponent> MeshComponent;

	UPROPERTY(BlueprintReadOnly, Category = "Dynamic Mesh Swap")
	int32 InstanceIndex {INDEX_NONE};

	UPROPERTY(BlueprintReadOnly, Category = "Dynamic Mesh Swap")
	int64 AssetId {-1};

	UPROPERTY(BlueprintReadOnly, Category = "Dynamic Mesh Swap")
	int64 EntityId {-1};

	FGuid EntityInterestRequestId;
	int64 ActiveOverlapCount {0};
	TWeakObjectPtr<AActor> ActiveReplacer;
};

UINTERFACE(BlueprintType, Blueprintable)
class AGXUNREAL_API UAGX_DistributedDynamicMeshReplacer : public UInterface
{
	GENERATED_BODY()
};

class AGXUNREAL_API IAGX_DistributedDynamicMeshReplacer
{
	GENERATED_BODY()

public:
	UFUNCTION(BlueprintNativeEvent, Category = "Dynamic Mesh Swap")
	void OnActivate(const FAGX_DistributedDynamicMeshSwapData& SwapData);
	virtual void OnActivate_Implementation(const FAGX_DistributedDynamicMeshSwapData& SwapData) = 0;

	UFUNCTION(BlueprintNativeEvent, Category = "Dynamic Mesh Swap")
	void OnDeactivate(const FAGX_DistributedDynamicMeshSwapData& SwapData);
	virtual void OnDeactivate_Implementation(
		const FAGX_DistributedDynamicMeshSwapData& SwapData) = 0;

	UFUNCTION(BlueprintNativeEvent, Category = "Dynamic Mesh Swap")
	void ApplySimulationState(
		const FAGX_DistributedDynamicMeshSwapData& SwapData,
		const TArray<FAGX_DistributedRigidBodyState>& Bodies);
	virtual void ApplySimulationState_Implementation(
		const FAGX_DistributedDynamicMeshSwapData&, const TArray<FAGX_DistributedRigidBodyState>&)
	{
	}

	UFUNCTION(BlueprintNativeEvent, Category = "Dynamic Mesh Swap")
	void OnSimulationAuthorityChanged(
		const FAGX_DistributedDynamicMeshSwapData& SwapData, bool bHasAuthority);
	virtual void OnSimulationAuthorityChanged_Implementation(
		const FAGX_DistributedDynamicMeshSwapData&, bool)
	{
	}

	/** Return the native bodies for state publication. Body names must be stable and unique within
	 * the entity. */
	UFUNCTION(BlueprintNativeEvent, Category = "Dynamic Mesh Swap")
	void GetSimulationBodies(TArray<FRigidBodyBarrier>& Bodies) const;
	virtual void GetSimulationBodies_Implementation(TArray<FRigidBodyBarrier>& Bodies) const = 0;
};
