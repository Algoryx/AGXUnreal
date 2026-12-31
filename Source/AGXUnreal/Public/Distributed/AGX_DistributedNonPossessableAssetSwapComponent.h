// Copyright 2026, Algoryx Simulation AB.

#pragma once

#include "Components/ActorComponent.h"
#include "CoreMinimal.h"
#include "Distributed/AGX_DistributedDynamicMeshReplacer.h"
#include "Distributed/AGX_DistributedStaticMeshReplacer.h"
#include "Templates/SharedPointer.h"
#include "UObject/SoftObjectPtr.h"

#include "AGX_DistributedNonPossessableAssetSwapComponent.generated.h"

class FAGX_DynamicMeshAuthority;
class UAGX_DistributedWorldSubsystem;
enum class EAGXDistributedAuthorityChange : uint8;
class UBoxComponent;
class USphereComponent;
class UStaticMesh;
class UStaticMeshComponent;

UCLASS(ClassGroup = (AGX), meta = (BlueprintSpawnableComponent))
class AGXUNREAL_API UAGX_DistributedNonPossessableAssetSwapComponent : public UActorComponent
{
	GENERATED_BODY()

public:
	UAGX_DistributedNonPossessableAssetSwapComponent();

	/** Padding added on each side of the activation box [cm]. */
	UPROPERTY(EditAnywhere, Category = "Activation", meta = (ClampMin = "0"))
	double ActivationBoxMargin {100.0};

	void UpdateDynamicMeshSensor(
		UStaticMeshComponent& Mesh, int32 InstanceIndex, const FTransform& Transform);

	/** Draw the activation box and mesh overlap spheres in game. */
	UPROPERTY(EditAnywhere, Category = "Debug")
	bool bDebugDrawOverlaps {false};

protected:
	virtual void BeginPlay() override;
	virtual void EndPlay(const EEndPlayReason::Type EndPlayReason) override;
	virtual void TickComponent(
		float DeltaTime, ELevelTick TickType,
		FActorComponentTickFunction* ThisTickFunction) override;

private:
	friend class FAGX_DynamicMeshAuthority;

	enum class EMeshSwapType
	{
		Static,
		Dynamic
	};

	struct FPendingDynamicMeshActivation
	{
		FGuid AssetRegistrationRequestId;
		FGuid EntityInterestRequestId;
	};

	UFUNCTION()
	void OnActivationBeginOverlap(
		UPrimitiveComponent* OverlappedComponent, AActor* OtherActor,
		UPrimitiveComponent* OtherComponent, int32 OtherBodyIndex, bool bFromSweep,
		const FHitResult& SweepResult);

	UFUNCTION()
	void OnActivationEndOverlap(
		UPrimitiveComponent* OverlappedComponent, AActor* OtherActor,
		UPrimitiveComponent* OtherComponent, int32 OtherBodyIndex);

	bool CanActivate(const AActor* Actor) const;
	bool HasLocallySimulatedOverlap(const USphereComponent& Sensor) const;
	void OnSimulationAuthorityChanged(
		int64 EntityId, EAGXDistributedAuthorityChange Change, AActor* Actor);
	void RefreshDynamicMeshActivation(
		USphereComponent& Sensor, FAGX_DistributedDynamicMeshSwapData& SwapData);
	void ForgetDynamicMeshAuthority(int64 EntityId, const FAGX_DynamicMeshAuthority& Authority);
	void CreateMeshSensors(
		const TArray<TWeakObjectPtr<UStaticMeshComponent>>& MeshComponents, EMeshSwapType SwapType);
	void CreateMeshSensor(
		UStaticMeshComponent& MeshComponent, int32 InstanceIndex, const FTransform& MeshTransform,
		EMeshSwapType SwapType);
	void RemoveMeshSensors();

	UFUNCTION()
	void OnStaticMeshSensorBeginOverlap(
		UPrimitiveComponent* OverlappedComponent, AActor* OtherActor,
		UPrimitiveComponent* OtherComponent, int32 OtherBodyIndex, bool bFromSweep,
		const FHitResult& SweepResult);

	UFUNCTION()
	void OnStaticMeshSensorEndOverlap(
		UPrimitiveComponent* OverlappedComponent, AActor* OtherActor,
		UPrimitiveComponent* OtherComponent, int32 OtherBodyIndex);

	UFUNCTION()
	void OnDynamicMeshSensorBeginOverlap(
		UPrimitiveComponent* OverlappedComponent, AActor* OtherActor,
		UPrimitiveComponent* OtherComponent, int32 OtherBodyIndex, bool bFromSweep,
		const FHitResult& SweepResult);

	UFUNCTION()
	void OnDynamicMeshSensorEndOverlap(
		UPrimitiveComponent* OverlappedComponent, AActor* OtherActor,
		UPrimitiveComponent* OtherComponent, int32 OtherBodyIndex);

	void ActivateStaticMeshPlacement(
		USphereComponent& Sensor, FAGX_DistributedStaticMeshSwapData& SwapData);
	void DeactivateStaticMeshPlacement(FAGX_DistributedStaticMeshSwapData& SwapData);

	void QueueDynamicMeshAssetRegistration(
		USphereComponent& Sensor, const FAGX_DistributedDynamicMeshSwapData& SwapData);
	FGuid RequestDynamicMeshEntityInterest(const FAGX_DistributedDynamicMeshSwapData& SwapData);
	void CancelPendingDynamicMeshActivation(const FPendingDynamicMeshActivation& Activation);
	bool ActivateDynamicMeshPlacement(
		USphereComponent& Sensor, const FAGX_DistributedDynamicMeshSwapData& SwapData);
	void DeactivateDynamicMeshPlacement(FAGX_DistributedDynamicMeshSwapData& SwapData);
	AActor* SpawnDynamicMeshReplacer(
		const FAGX_DistributedDynamicMeshSwapData& SwapData, bool bPersistent);
	void RegisterDynamicMeshReceiver(UStaticMeshComponent& Mesh);
	void UnregisterDynamicMeshReceivers();
	void ReceiveDynamicMeshState(
		UStaticMeshComponent& Mesh, int32 InstanceIndex,
		const FAGXDistributedKeyedBodyState& State);

	TMap<TWeakObjectPtr<UStaticMesh>, TSoftClassPtr<AActor>> StaticSwapActorClasses;
	TMap<TWeakObjectPtr<UStaticMesh>, TSoftClassPtr<AActor>> DynamicSwapActorClasses;

	TArray<TWeakObjectPtr<UStaticMeshComponent>> StaticSwapMeshComponents;
	TArray<TWeakObjectPtr<UStaticMeshComponent>> DynamicSwapMeshComponents;
	TMap<TWeakObjectPtr<USphereComponent>, FAGX_DistributedStaticMeshSwapData> StaticMeshSensors;
	TMap<TWeakObjectPtr<USphereComponent>, FAGX_DistributedDynamicMeshSwapData> DynamicMeshSensors;
	TMap<TWeakObjectPtr<USphereComponent>, FPendingDynamicMeshActivation>
		PendingDynamicMeshActivations;
	TMap<int64, TSharedPtr<FAGX_DynamicMeshAuthority>> DynamicMeshAuthorities;
	TMap<TWeakObjectPtr<UStaticMeshComponent>, FDelegateHandle> DynamicMeshReceivers;
	TMap<int64, TWeakObjectPtr<AActor>> RemoteMeshReplacers;
	TMap<TWeakObjectPtr<UStaticMeshComponent>, TMap<int32, TWeakObjectPtr<USphereComponent>>>
		DynamicSensorsByInstance;
	TWeakObjectPtr<UAGX_DistributedWorldSubsystem> DistributedSubsystem;
	int64 ActiveOverlapCount {0};

	UPROPERTY(Transient)
	TObjectPtr<UBoxComponent> ActivationBox;
};
