// Copyright 2026, Algoryx Simulation AB.

#pragma once

#include "CoreMinimal.h"
#include "Distributed/AGX_DistributedRigidBodyState.h"
#include "Subsystems/WorldSubsystem.h"

#include "AGX_DistributedDynamicMeshRegistry.generated.h"

class UAGX_DistributedWorldSubsystem;
class UStaticMeshComponent;

DECLARE_DELEGATE_TwoParams(
	FAGX_DynamicMeshStateCallback, int32, const FAGXDistributedKeyedBodyState&);

/** Retains received poses for dynamic mesh placements that stream out. */
UCLASS()
class AGXUNREAL_API UAGX_DistributedDynamicMeshRegistry : public UWorldSubsystem
{
	GENERATED_BODY()

public:
	virtual bool ShouldCreateSubsystem(UObject* Outer) const override;
	virtual void Initialize(FSubsystemCollectionBase& Collection) override;
	virtual void Deinitialize() override;

	static FString GetObjectKey(const UStaticMeshComponent& Mesh, int32 InstanceIndex);
	void RegisterMesh(const UStaticMeshComponent& Mesh, FAGX_DynamicMeshStateCallback Receiver);
	void UnregisterMesh(const UStaticMeshComponent& Mesh, FDelegateHandle Receiver);
	void RememberLocalState(
		const UStaticMeshComponent& Mesh, int32 InstanceIndex, FAGXDistributedKeyedBodyState State);

private:
	void ReceiveState(const FAGXDistributedKeyedBodyState& State);
	void ResetState();
	void RefreshDynamicMeshAssetIds();
	static FString GetMeshKey(const UStaticMeshComponent& Mesh);

	TWeakObjectPtr<UAGX_DistributedWorldSubsystem> Distributed;
	TArray<FString> MeshAssetPaths;
	TSet<uint64> MeshAssetIds;
	TMap<FString, FAGX_DynamicMeshStateCallback> Receivers;
	TMap<FString, TMap<int32, FAGXDistributedKeyedBodyState>> Placements;
};
