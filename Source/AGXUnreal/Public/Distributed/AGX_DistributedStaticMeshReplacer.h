// Copyright 2026, Algoryx Simulation AB.

#pragma once

// Unreal Engine includes.
#include "CoreMinimal.h"
#include "UObject/Interface.h"
#include "UObject/ObjectKey.h"

#include "AGX_DistributedStaticMeshReplacer.generated.h"

class AActor;
class UStaticMeshComponent;

USTRUCT(BlueprintType)
struct AGXUNREAL_API FAGX_DistributedStaticMeshSwapData
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "Static Mesh Swap")
	TWeakObjectPtr<UStaticMeshComponent> MeshComponent;

	UPROPERTY(BlueprintReadOnly, Category = "Static Mesh Swap")
	int32 InstanceIndex {INDEX_NONE};

	UPROPERTY(BlueprintReadOnly, Category = "Static Mesh Swap")
	FTransform MeshTransform;

	/** Unique, persistent key for this swap data instance. */
	FObjectKey SwapDataKey;

	int64 ActiveOverlapCount {0};
	TWeakObjectPtr<AActor> ActiveReplacer;
};

UINTERFACE(BlueprintType, Blueprintable)
class AGXUNREAL_API UAGX_DistributedStaticMeshReplacer : public UInterface
{
	GENERATED_BODY()
};

class AGXUNREAL_API IAGX_DistributedStaticMeshReplacer
{
	GENERATED_BODY()

public:
	/** SwapData is valid during this call. Its key is valid through the end of OnDeactivate. */
	UFUNCTION(BlueprintNativeEvent, Category = "Static Mesh Swap")
	void OnActivate(const FAGX_DistributedStaticMeshSwapData& SwapData);
	virtual void OnActivate_Implementation(const FAGX_DistributedStaticMeshSwapData& SwapData) = 0;

	UFUNCTION(BlueprintNativeEvent, Category = "Static Mesh Swap")
	void OnDeactivate(const FAGX_DistributedStaticMeshSwapData& SwapData);
	virtual void OnDeactivate_Implementation(
		const FAGX_DistributedStaticMeshSwapData& SwapData) = 0;
};
