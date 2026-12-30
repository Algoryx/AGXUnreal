// Copyright 2026, Algoryx Simulation AB.

#include "Distributed/AGX_DistributedDefaultStaticMeshReplacer.h"

// AGX Dynamics for Unreal includes.
#include "AGX_LogCategory.h"
#include "AGX_Simulation.h"
#include "Shapes/BoxShapeBarrier.h"
#include "Shapes/CapsuleShapeBarrier.h"
#include "Shapes/SphereShapeBarrier.h"
#include "SimulationBarrier.h"

// Unreal Engine includes.
#include "Components/SceneComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/GameInstance.h"
#include "Engine/StaticMesh.h"
#include "Engine/World.h"
#include "PhysicsEngine/BodySetup.h"

namespace
{
	FSimulationBarrier* FindNativeSimulation(const UWorld* World)
	{
		const UGameInstance* GameInstance = World != nullptr ? World->GetGameInstance() : nullptr;
		UAGX_Simulation* Simulation = UAGX_Simulation::GetFrom(GameInstance);
		return Simulation != nullptr ? Simulation->GetNative() : nullptr;
	}

	void AddShape(
		FSimulationBarrier& Simulation, TArray<TUniquePtr<FShapeBarrier>>& Shapes,
		TUniquePtr<FShapeBarrier> Shape, const FTransform& MeshTransform, const FVector& Center,
		const FQuat& Rotation)
	{
		Shape->SetWorldPosition(MeshTransform.TransformPositionNoScale(Center));
		Shape->SetWorldRotation(MeshTransform.GetRotation() * Rotation);
		Shape->SetEnableCollisions(true);

		if (Simulation.Add(*Shape))
			Shapes.Add(MoveTemp(Shape));
		else
			UE_LOG(LogAGX, Warning, TEXT("Failed to add static mesh swap shape to AGX."));
	}
}

AAGX_DistributedDefaultStaticMeshReplacer::AAGX_DistributedDefaultStaticMeshReplacer()
{
	PrimaryActorTick.bCanEverTick = false;
	RootComponent = CreateDefaultSubobject<USceneComponent>(TEXT("Root"));
}

void AAGX_DistributedDefaultStaticMeshReplacer::OnActivate_Implementation(
	const FAGX_DistributedStaticMeshSwapData& SwapData)
{
	if (!ActiveShapes.IsEmpty())
		return;

	const UStaticMeshComponent* MeshComponent = SwapData.MeshComponent.Get();
	const UStaticMesh* Mesh = MeshComponent != nullptr ? MeshComponent->GetStaticMesh() : nullptr;
	const UBodySetup* BodySetup = Mesh != nullptr ? Mesh->GetBodySetup() : nullptr;
	if (BodySetup == nullptr)
		return;

	const FKAggregateGeom& Collision = BodySetup->AggGeom;
	const int32 NumSupportedShapes =
		Collision.SphereElems.Num() + Collision.BoxElems.Num() + Collision.SphylElems.Num();
	if (NumSupportedShapes == 0)
		return;

	FSimulationBarrier* NativeSimulation = FindNativeSimulation(GetWorld());
	if (NativeSimulation == nullptr)
		return;

	const FTransform& MeshTransform = SwapData.MeshTransform;
	const FVector Scale = MeshTransform.GetScale3D();
	ActiveShapes.Reserve(NumSupportedShapes);

	for (const FKSphereElem& Element : Collision.SphereElems)
	{
		const FKSphereElem Sphere = Element.GetFinalScaled(Scale, FTransform::Identity);
		if (Sphere.Radius <= 0.0f)
			continue;

		auto Shape = MakeUnique<FSphereShapeBarrier>();
		Shape->AllocateNative();
		Shape->SetRadius(Sphere.Radius);
		AddShape(
			*NativeSimulation, ActiveShapes, MoveTemp(Shape), MeshTransform, Sphere.Center,
			FQuat::Identity);
	}

	for (const FKBoxElem& Element : Collision.BoxElems)
	{
		const FKBoxElem Box = Element.GetFinalScaled(Scale, FTransform::Identity);
		const FVector HalfExtents = FVector(Box.X, Box.Y, Box.Z) * 0.5;
		if (HalfExtents.GetMin() <= 0.0)
			continue;

		auto Shape = MakeUnique<FBoxShapeBarrier>();
		Shape->AllocateNative();
		Shape->SetHalfExtents(HalfExtents);
		AddShape(
			*NativeSimulation, ActiveShapes, MoveTemp(Shape), MeshTransform, Box.Center,
			Box.Rotation.Quaternion());
	}

	// Unreal capsules are aligned to Z and AGX capsules are aligned to Y.
	const FQuat CapsuleAxisRotation = FRotator(0.0, 0.0, 90.0).Quaternion();
	for (const FKSphylElem& Element : Collision.SphylElems)
	{
		const FKSphylElem Capsule = Element.GetFinalScaled(Scale, FTransform::Identity);

		auto Shape = MakeUnique<FCapsuleShapeBarrier>();
		Shape->AllocateNative();
		Shape->SetRadius(Capsule.Radius);
		Shape->SetHeight(Capsule.Length);
		AddShape(
			*NativeSimulation, ActiveShapes, MoveTemp(Shape), MeshTransform, Capsule.Center,
			Capsule.Rotation.Quaternion() * CapsuleAxisRotation);
	}
}

void AAGX_DistributedDefaultStaticMeshReplacer::OnDeactivate_Implementation(
	const FAGX_DistributedStaticMeshSwapData&)
{
	RemoveShapes();
}

void AAGX_DistributedDefaultStaticMeshReplacer::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
	RemoveShapes();
	Super::EndPlay(EndPlayReason);
}

void AAGX_DistributedDefaultStaticMeshReplacer::RemoveShapes()
{
	if (ActiveShapes.IsEmpty())
		return;

	auto Shapes = MoveTemp(ActiveShapes);
	FSimulationBarrier* Simulation = FindNativeSimulation(GetWorld());
	for (const TUniquePtr<FShapeBarrier>& Shape : Shapes)
	{
		if (Simulation != nullptr && !Simulation->Remove(*Shape))
			UE_LOG(LogAGX, Warning, TEXT("Failed to remove static mesh swap shape from AGX."));

		Shape->ReleaseNative();
	}
}
