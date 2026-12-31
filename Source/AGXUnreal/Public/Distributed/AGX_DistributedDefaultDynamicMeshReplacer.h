// Copyright 2026, Algoryx Simulation AB.

#pragma once

#include "Distributed/AGX_DistributedDynamicMeshReplacer.h"
#include "GameFramework/Actor.h"

#include "AGX_DistributedDefaultDynamicMeshReplacer.generated.h"

UCLASS()
class AGXUNREAL_API AAGX_DistributedDefaultDynamicMeshReplacer
	: public AActor,
	  public IAGX_DistributedDynamicMeshReplacer
{
	GENERATED_BODY()

public:
	AAGX_DistributedDefaultDynamicMeshReplacer();
	virtual void Tick(float DeltaSeconds) override;
	virtual void EndPlay(const EEndPlayReason::Type EndPlayReason) override;

	virtual void OnActivate_Implementation(
		const FAGX_DistributedDynamicMeshSwapData& SwapData) override;
	virtual void OnDeactivate_Implementation(
		const FAGX_DistributedDynamicMeshSwapData& SwapData) override;
	virtual void ApplySimulationState_Implementation(
		const FAGX_DistributedDynamicMeshSwapData& SwapData,
		const TArray<FAGX_DistributedRigidBodyState>& Bodies) override;
	virtual void OnSimulationAuthorityChanged_Implementation(
		const FAGX_DistributedDynamicMeshSwapData& SwapData, bool bHasAuthority) override;
	virtual void GetSimulationBodies_Implementation(
		TArray<FRigidBodyBarrier>& Bodies) const override;

private:
	void UpdateMeshTransform(
		const FAGX_DistributedDynamicMeshSwapData& SwapData, const FTransform& Transform);
	void RememberFinalState();
	FTransform GetBodyTransform() const;
	void RemoveBody();

	FRigidBodyBarrier Body;
	FAGX_DistributedDynamicMeshSwapData ActiveSwap;
	FVector RemoteLinearVelocity {FVector::ZeroVector};
	FVector RemoteAngularVelocity {FVector::ZeroVector};
	bool bSimulating {false};
	bool bBodyInSimulation {false};
};
