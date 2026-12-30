// Copyright 2026, Algoryx Simulation AB.

#pragma once

// AGX Dynamics for Unreal includes.
#include "Distributed/AGX_DistributedStaticMeshReplacer.h"
#include "Shapes/ShapeBarrier.h"

// Unreal Engine includes.
#include "Containers/Array.h"
#include "GameFramework/Actor.h"
#include "Templates/UniquePtr.h"

#include "AGX_DistributedDefaultStaticMeshReplacer.generated.h"

UCLASS()
class AGXUNREAL_API AAGX_DistributedDefaultStaticMeshReplacer
	: public AActor,
	  public IAGX_DistributedStaticMeshReplacer
{
	GENERATED_BODY()

public:
	AAGX_DistributedDefaultStaticMeshReplacer();

	virtual void OnActivate_Implementation(
		const FAGX_DistributedStaticMeshSwapData& SwapData) override;
	virtual void OnDeactivate_Implementation(
		const FAGX_DistributedStaticMeshSwapData& SwapData) override;

protected:
	virtual void EndPlay(const EEndPlayReason::Type EndPlayReason) override;

private:
	void RemoveShapes();

	TArray<TUniquePtr<FShapeBarrier>> ActiveShapes;
};
