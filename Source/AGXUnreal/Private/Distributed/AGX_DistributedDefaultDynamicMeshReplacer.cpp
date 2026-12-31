// Copyright 2026, Algoryx Simulation AB.

#include "Distributed/AGX_DistributedDefaultDynamicMeshReplacer.h"

#include "Distributed/AGX_DistributedNonPossessableAssetSwapComponent.h"
#include "AGX_DynamicMeshPlacement.h"
#include "AGX_LogCategory.h"
#include "AGX_Simulation.h"
#include "Distributed/AGX_DistributedDynamicMeshRegistry.h"
#include "Engine/StaticMesh.h"
#include "Shapes/TrimeshShapeBarrier.h"
#include "SimulationBarrier.h"
#include "Utilities/AGX_MeshUtilities.h"

AAGX_DistributedDefaultDynamicMeshReplacer::AAGX_DistributedDefaultDynamicMeshReplacer()
{
	PrimaryActorTick.bCanEverTick = true;
	PrimaryActorTick.bStartWithTickEnabled = false;
	PrimaryActorTick.TickGroup = TG_PostPhysics;
	RootComponent = CreateDefaultSubobject<USceneComponent>(TEXT("Root"));
}

void AAGX_DistributedDefaultDynamicMeshReplacer::OnActivate_Implementation(
	const FAGX_DistributedDynamicMeshSwapData& SwapData)
{
	const UStaticMeshComponent* MeshComponent = SwapData.MeshComponent.Get();
	if (MeshComponent == nullptr)
		return;

	ActiveSwap = SwapData;
	if (Body.HasNative())
		return;

	UStaticMesh* Mesh = MeshComponent->GetStaticMesh();
	FTransform MeshTransform;
	if (Mesh == nullptr || !AGX_DynamicMeshPlacement::GetTransform(
							   *MeshComponent, SwapData.InstanceIndex, MeshTransform))
		return;

	const FString ObjectKey =
		AGX_DynamicMeshPlacement::GetObjectKey(*MeshComponent, SwapData.InstanceIndex);
	const FTransform BodyTransform(MeshTransform.GetRotation(), MeshTransform.GetLocation());
	TArray<FVector> Vertices;
	TArray<FTriIndices> Triangles;
	if (!AGX_MeshUtilities::GetStaticMeshCollisionData(
			FAGX_MeshWithTransform(Mesh, MeshTransform), BodyTransform, Vertices, Triangles))
	{
		UE_LOG(
			LogAGX, Warning, TEXT("Cannot read render triangles for dynamic mesh '%s'."),
			*ObjectKey);
		return;
	}

	FTrimeshShapeBarrier Shape;
	Shape.AllocateNative(Vertices, Triangles, MeshTransform.GetDeterminant() < 0, ObjectKey);
	if (Shape.GetNumTriangles() <= 0)
	{
		UE_LOG(LogAGX, Warning, TEXT("Cannot create a trimesh for dynamic mesh '%s'."), *ObjectKey);
		return;
	}

	Body.AllocateNative();
	Body.SetName(ObjectKey);
	Body.SetPosition(BodyTransform.GetLocation());
	Body.SetRotation(BodyTransform.GetRotation());
	Body.AddShape(&Shape);
	Body.UpdateMassProperties();

	const float Mass = Body.GetMassProperties().GetMass();
	if (!FMath::IsFinite(Mass) || Mass <= 0.0f)
	{
		UE_LOG(LogAGX, Warning, TEXT("Invalid trimesh mass for dynamic mesh '%s'."), *ObjectKey);
		Body.ReleaseNative();
		return;
	}

	UAGX_Simulation* Simulation = UAGX_Simulation::GetFrom(this);
	FSimulationBarrier* NativeSimulation =
		Simulation != nullptr ? Simulation->GetNative() : nullptr;
	Body.SetMotionControl(EAGX_MotionControl::MC_KINEMATICS);
	if (NativeSimulation != nullptr && NativeSimulation->HasNative() && NativeSimulation->Add(Body))
	{
		bBodyInSimulation = NativeSimulation->Add(Shape);
		if (!bBodyInSimulation)
			NativeSimulation->Remove(Body);
	}
	if (!bBodyInSimulation)
	{
		UE_LOG(
			LogAGX, Warning, TEXT("Cannot add dynamic mesh '%s' to the simulation."), *ObjectKey);
		Body.ReleaseNative();
	}
}

void AAGX_DistributedDefaultDynamicMeshReplacer::GetSimulationBodies_Implementation(
	TArray<FRigidBodyBarrier>& Bodies) const
{
	if (bBodyInSimulation)
		Bodies.Add(Body);
}

void AAGX_DistributedDefaultDynamicMeshReplacer::Tick(float DeltaSeconds)
{
	Super::Tick(DeltaSeconds);
	if (bSimulating)
		UpdateMeshTransform(ActiveSwap, GetBodyTransform());
}

void AAGX_DistributedDefaultDynamicMeshReplacer::ApplySimulationState_Implementation(
	const FAGX_DistributedDynamicMeshSwapData& SwapData,
	const TArray<FAGX_DistributedRigidBodyState>& Bodies)
{
	if (bSimulating || Bodies.Num() != 1 || Bodies[0].Transform.ContainsNaN())
		return;

	const auto& State = Bodies[0];
	RemoteLinearVelocity = State.LinearVelocity;
	RemoteAngularVelocity = State.AngularVelocity;
	if (bBodyInSimulation)
	{
		Body.SetPosition(State.Transform.GetLocation());
		Body.SetRotation(State.Transform.GetRotation());
	}
	UpdateMeshTransform(SwapData, State.Transform);
}

void AAGX_DistributedDefaultDynamicMeshReplacer::OnSimulationAuthorityChanged_Implementation(
	const FAGX_DistributedDynamicMeshSwapData& SwapData, bool bHasAuthority)
{
	if (!bBodyInSimulation || bSimulating == bHasAuthority)
		return;

	ActiveSwap = SwapData;
	bSimulating = bHasAuthority;
	if (bSimulating)
	{
		Body.SetMotionControl(EAGX_MotionControl::MC_DYNAMICS);
		Body.SetVelocity(RemoteLinearVelocity);
		Body.SetAngularVelocity(RemoteAngularVelocity);
	}
	else
	{
		RememberFinalState();
		Body.SetMotionControl(EAGX_MotionControl::MC_KINEMATICS);
		Body.SetVelocity(FVector::ZeroVector);
		Body.SetAngularVelocity(FVector::ZeroVector);
	}
	SetActorTickEnabled(bSimulating);
}

FTransform AAGX_DistributedDefaultDynamicMeshReplacer::GetBodyTransform() const
{
	return FTransform(Body.GetRotation(), Body.GetPosition());
}

void AAGX_DistributedDefaultDynamicMeshReplacer::RememberFinalState()
{
	const UStaticMeshComponent* Mesh = ActiveSwap.MeshComponent.Get();
	auto* Registry = GetWorld()->GetSubsystem<UAGX_DistributedDynamicMeshRegistry>();
	if (Mesh != nullptr && Registry != nullptr)
	{
		FAGXDistributedKeyedBodyState State;
		State.AssetId = ActiveSwap.AssetId;
		State.EntityId = ActiveSwap.EntityId;
		FAGX_DistributedRigidBodyState& BodyState = State.Bodies.AddDefaulted_GetRef();
		BodyState.Transform = GetBodyTransform();
		Registry->RememberLocalState(*Mesh, ActiveSwap.InstanceIndex, MoveTemp(State));
	}
	UpdateMeshTransform(ActiveSwap, GetBodyTransform());
}

void AAGX_DistributedDefaultDynamicMeshReplacer::UpdateMeshTransform(
	const FAGX_DistributedDynamicMeshSwapData& SwapData, const FTransform& Transform)
{
	UStaticMeshComponent* MeshComponent = SwapData.MeshComponent.Get();
	FTransform MeshTransform;
	if (MeshComponent == nullptr || !AGX_DynamicMeshPlacement::GetTransform(
										*MeshComponent, SwapData.InstanceIndex, MeshTransform))
		return;

	const FTransform BodyTransform(
		Transform.GetRotation(), Transform.GetLocation(), MeshTransform.GetScale3D());
	if (BodyTransform.Equals(MeshTransform))
		return;

	if (SwapData.InstanceIndex == INDEX_NONE)
	{
		if (MeshComponent->Mobility != EComponentMobility::Movable)
			MeshComponent->SetMobility(EComponentMobility::Movable);
		MeshComponent->SetWorldTransform(
			BodyTransform, false, nullptr, ETeleportType::TeleportPhysics);
	}
	else if (auto* Instances = Cast<UInstancedStaticMeshComponent>(MeshComponent))
	{
		Instances->UpdateInstanceTransform(
			SwapData.InstanceIndex, BodyTransform, /*bWorldSpace=*/true,
			/*bMarkRenderStateDirty=*/true, /*bTeleport=*/true);
		if (auto* Swap =
				MeshComponent->GetOwner()
					->FindComponentByClass<UAGX_DistributedNonPossessableAssetSwapComponent>())
			Swap->UpdateDynamicMeshSensor(*MeshComponent, SwapData.InstanceIndex, BodyTransform);
	}
}

void AAGX_DistributedDefaultDynamicMeshReplacer::OnDeactivate_Implementation(
	const FAGX_DistributedDynamicMeshSwapData&)
{
	if (bSimulating)
		RememberFinalState();
	RemoveBody();
}

void AAGX_DistributedDefaultDynamicMeshReplacer::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
	RemoveBody();
	Super::EndPlay(EndPlayReason);
}

void AAGX_DistributedDefaultDynamicMeshReplacer::RemoveBody()
{
	SetActorTickEnabled(false);
	bSimulating = false;
	if (bBodyInSimulation)
	{
		UAGX_Simulation* Simulation = UAGX_Simulation::GetFrom(this);
		FSimulationBarrier* NativeSimulation =
			Simulation != nullptr ? Simulation->GetNative() : nullptr;
		if (NativeSimulation != nullptr && NativeSimulation->HasNative())
		{
			for (auto& Shape : Body.GetTrimeshShapes())
				NativeSimulation->Remove(Shape);
			NativeSimulation->Remove(Body);
		}
		bBodyInSimulation = false;
	}
	if (Body.HasNative())
		Body.ReleaseNative();
	ActiveSwap = {};
}
