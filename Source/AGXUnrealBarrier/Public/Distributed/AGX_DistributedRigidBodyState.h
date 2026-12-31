// Copyright 2026, Algoryx Simulation AB.

#pragma once

#include "CoreMinimal.h"

#include "AGX_DistributedRigidBodyState.generated.h"

USTRUCT(BlueprintType)
struct AGXUNREALBARRIER_API FAGX_DistributedRigidBodyState
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "AGX Distributed")
	FTransform Transform {FTransform::Identity};

	/** Linear velocity [cm/s]. */
	UPROPERTY(BlueprintReadOnly, Category = "AGX Distributed")
	FVector LinearVelocity {FVector::ZeroVector};

	/** Angular velocity [deg/s]. */
	UPROPERTY(BlueprintReadOnly, Category = "AGX Distributed")
	FVector AngularVelocity {FVector::ZeroVector};
};

struct AGXUNREALBARRIER_API FAGXDistributedKeyedBodyState
{
	uint64 EntityId {MAX_uint64};
	uint64 AssetId {MAX_uint64};
	FString ObjectKey;
	TArray<FAGX_DistributedRigidBodyState> Bodies;
	bool bEntityRemoved {false};
};
