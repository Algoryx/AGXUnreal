// Copyright 2026, Algoryx Simulation AB.

#include "AGX_DynamicMeshAuthority.h"

#include "Distributed/AGX_DistributedNonPossessableAssetSwapComponent.h"
#include "AGX_DynamicMeshPlacement.h"
#include "Distributed/AGX_DistributedWorldSubsystem.h"

#include "Components/SphereComponent.h"
#include "GameFramework/Actor.h"

FAGX_DynamicMeshAuthority::FAGX_DynamicMeshAuthority(
	UAGX_DistributedNonPossessableAssetSwapComponent& InOwner,
	UAGX_DistributedWorldSubsystem& InDistributed, USphereComponent& InSensor,
	const FAGX_DistributedDynamicMeshSwapData& InPlacement)
	: Owner(&InOwner)
	, Distributed(&InDistributed)
	, Sensor(&InSensor)
	, Placement(InPlacement)
{
}

bool FAGX_DynamicMeshAuthority::Start()
{
	UAGX_DistributedWorldSubsystem* Subsystem = Distributed.Get();
	AActor* Replacer = Placement.ActiveReplacer.Get();
	const UStaticMeshComponent* MeshComponent = Placement.MeshComponent.Get();
	if (Subsystem == nullptr || Replacer == nullptr || MeshComponent == nullptr)
		return false;

	const FString ObjectKey =
		AGX_DynamicMeshPlacement::GetObjectKey(*MeshComponent, Placement.InstanceIndex);
	BodyProviderHandle = Subsystem->RegisterEntityBodyProvider(
		Placement.EntityId, ObjectKey,
		FAGX_DistributedEntityBodyProvider::CreateSP(
			AsShared(), &FAGX_DynamicMeshAuthority::CollectBodies));
	if (!BodyProviderHandle.IsValid())
		return false;

	const auto Data = Placement;
	IAGX_DistributedDynamicMeshReplacer::Execute_OnActivate(Replacer, Data);
	RefreshRemoteState();

	Request = ERequest::None;
	if (bRetiring)
		Finish();
	else
		RequestAuthority();
	return true;
}

void FAGX_DynamicMeshAuthority::CollectBodies(TArray<FRigidBodyBarrier>& Bodies) const
{
	if (bSimulating || bPublishingFinal)
		if (AActor* Replacer = Placement.ActiveReplacer.Get())
			IAGX_DistributedDynamicMeshReplacer::Execute_GetSimulationBodies(Replacer, Bodies);
}

void FAGX_DynamicMeshAuthority::ApplyState(const FAGXDistributedKeyedBodyState& State)
{
	if (!bSimulating && Request != ERequest::Finished)
		if (AActor* Replacer = Placement.ActiveReplacer.Get())
			IAGX_DistributedDynamicMeshReplacer::Execute_ApplySimulationState(
				Replacer, Placement, State.Bodies);
}

void FAGX_DynamicMeshAuthority::RefreshRemoteState()
{
	FAGXDistributedKeyedBodyState State;
	const auto* Subsystem = Distributed.Get();
	if (Subsystem != nullptr && Subsystem->TryGetKeyedBodyState(Placement.EntityId, State))
		ApplyState(State);
}

void FAGX_DynamicMeshAuthority::StartSimulating()
{
	AActor* Replacer = Placement.ActiveReplacer.Get();
	if (bSimulating || Replacer == nullptr)
		return;

	RefreshRemoteState();
	if (bRetiring || Request == ERequest::Finished || !IsValid(Replacer))
		return;

	bSimulating = true;
	IAGX_DistributedDynamicMeshReplacer::Execute_OnSimulationAuthorityChanged(
		Replacer, Placement, true);
}

void FAGX_DynamicMeshAuthority::StopSimulating()
{
	if (!bSimulating)
		return;

	bSimulating = false;
	if (AActor* Replacer = Placement.ActiveReplacer.Get())
		IAGX_DistributedDynamicMeshReplacer::Execute_OnSimulationAuthorityChanged(
			Replacer, Placement, false);
}

bool FAGX_DynamicMeshAuthority::Resume(
	USphereComponent& NewSensor, const FAGX_DistributedDynamicMeshSwapData& NewPlacement)
{
	if (!bRetiring || Request == ERequest::Finished || !Placement.ActiveReplacer.IsValid())
		return false;

	const FGuid PreviousInterest = Placement.EntityInterestRequestId;
	Placement.MeshComponent = NewPlacement.MeshComponent;
	Placement.EntityInterestRequestId = NewPlacement.EntityInterestRequestId;
	Sensor = &NewSensor;
	bRetiring = false;
	StopListening();
	if (auto* Subsystem = Distributed.Get())
		Subsystem->ReleaseEntityInterest(PreviousInterest);

	RequestAuthority();
	return true;
}

void FAGX_DynamicMeshAuthority::RequestAuthority()
{
	UAGX_DistributedWorldSubsystem* Subsystem = Distributed.Get();
	const auto* Component = Owner.Get();
	const auto* Sphere = Sensor.Get();
	AActor* Replacer = Placement.ActiveReplacer.Get();
	if (Request != ERequest::None || bRetiring || Subsystem == nullptr || Component == nullptr ||
		Sphere == nullptr || Replacer == nullptr || !Component->HasLocallySimulatedOverlap(*Sphere))
		return;

	if (Subsystem->HasSimulationAuthority(Placement.EntityId))
	{
		StartSimulating();
		return;
	}

	// The entity needs a state source even if the overlap ends as authority is
	// granted.
	TArray<FRigidBodyBarrier> Bodies;
	IAGX_DistributedDynamicMeshReplacer::Execute_GetSimulationBodies(Replacer, Bodies);
	if (Request != ERequest::None || bRetiring || Bodies.IsEmpty() ||
		Bodies.ContainsByPredicate([](const FRigidBodyBarrier& Body)
								   { return !Body.HasNative() || Body.GetName().IsEmpty(); }))
		return;

	Request = ERequest::Acquiring;
	bRetryOnDenial = false;
	bLostBeforeReply = false;
	const FGuid Id = Subsystem->RequestEntitySimulationAuthority(
		Placement.EntityId, true,
		FAGX_DistributedEntityAuthorityCallback::CreateLambda(
			[Self = AsShared()](bool bAccepted, const FString&)
			{ Self->CompleteAcquire(bAccepted); }));
	if (!Id.IsValid())
		CompleteAcquire(false);
}

void FAGX_DynamicMeshAuthority::CompleteAcquire(bool bAccepted)
{
	if (Request != ERequest::Acquiring)
		return;

	const UAGX_DistributedWorldSubsystem* Subsystem = Distributed.Get();
	const bool bHasAuthority =
		Subsystem != nullptr && Subsystem->HasSimulationAuthority(Placement.EntityId);
	if (bHasAuthority)
	{
		Request = ERequest::None;
		if (bRetiring)
			ReleaseAuthority();
		else
			StartSimulating();
		return;
	}

	if (bAccepted && !bLostBeforeReply)
	{
		Request = ERequest::AwaitingGrant;
		return;
	}

	Request = ERequest::None;
	if (bRetiring)
		Finish();
	else if (bRetryOnDenial)
		RequestAuthority();
}

void FAGX_DynamicMeshAuthority::AuthorityChanged(EAGXDistributedAuthorityChange Change)
{
	using EChange = EAGXDistributedAuthorityChange;
	const bool bUnassigned =
		Change == EChange::RemoteBecameUnassigned || Change == EChange::LostToUnassigned;
	const bool bLostLocally = Change == EChange::LostToOther || Change == EChange::LostToUnassigned;
	if (bLostLocally)
		StopSimulating();
	if (Request == ERequest::AwaitingRelease && bLostLocally)
		Request = ERequest::None;
	if (Request == ERequest::Acquiring)
	{
		bRetryOnDenial |= bUnassigned;
		bLostBeforeReply |= bLostLocally;
		return;
	}
	if (Request == ERequest::AwaitingGrant && (Change == EChange::Gained || bLostLocally))
	{
		const UAGX_DistributedWorldSubsystem* Subsystem = Distributed.Get();
		const bool bHasAuthority =
			Subsystem != nullptr && Subsystem->HasSimulationAuthority(Placement.EntityId);
		if (!bHasAuthority && !bLostLocally)
			return;
		Request = ERequest::None;
		if (bRetiring)
		{
			if (bHasAuthority)
				ReleaseAuthority();
			else
				Finish();
			return;
		}
		if (bHasAuthority)
			StartSimulating();
	}

	if (bUnassigned)
		RequestAuthority();
}

AActor* FAGX_DynamicMeshAuthority::GetReplacer() const
{
	return Placement.ActiveReplacer.Get();
}

bool FAGX_DynamicMeshAuthority::Retire(FGuid InterestRequestId)
{
	if (Placement.EntityInterestRequestId != InterestRequestId || Request == ERequest::Finished)
		return false;
	if (bRetiring)
		return true;
	bRetiring = true;
	if (Request == ERequest::Preparing || Request == ERequest::Releasing)
		return true;
	if (Request == ERequest::AwaitingRelease)
	{
		Finish();
		return true;
	}

	UAGX_DistributedWorldSubsystem* Subsystem = Distributed.Get();
	if (Subsystem == nullptr || !Subsystem->IsConnected())
	{
		Finish();
		return true;
	}

	if (Request == ERequest::Acquiring || Request == ERequest::AwaitingGrant)
	{
		DetachedAuthorityHandle = Subsystem->OnSimulationAuthorityChanged.AddLambda(
			[Self = AsShared()](int64 EntityId, EAGXDistributedAuthorityChange Change, AActor*)
			{
				if (Self->Placement.EntityId == EntityId)
					Self->AuthorityChanged(Change);
			});
		DetachedShutdownHandle =
			Subsystem->OnClientShutdown.AddLambda([Self = AsShared()] { Self->Finish(); });
		return true;
	}

	if (Subsystem->HasSimulationAuthority(Placement.EntityId))
		ReleaseAuthority();
	else
		Finish();
	return true;
}

void FAGX_DynamicMeshAuthority::ReleaseAuthority()
{
	const auto KeepAlive = AsShared();
	StopListening();
	Request = ERequest::Releasing;
	if (auto* Subsystem = Distributed.Get())
	{
		TGuardValue<bool> PublishFinal(bPublishingFinal, true);
		const FGuid Id = Subsystem->RequestEntitySimulationAuthority(
			Placement.EntityId, false,
			FAGX_DistributedEntityAuthorityCallback::CreateLambda(
				[KeepAlive](bool bAccepted, const FString&)
				{ KeepAlive->CompleteRelease(bAccepted); }));
		if (Id.IsValid())
		{
			StopSimulating();
			return;
		}
	}
	CompleteRelease(false);
}

void FAGX_DynamicMeshAuthority::CompleteRelease(bool bAccepted)
{
	if (Request != ERequest::Releasing)
		return;
	const auto* Subsystem = Distributed.Get();
	if (!bRetiring && bAccepted && Subsystem != nullptr &&
		Subsystem->HasSimulationAuthority(Placement.EntityId))
	{
		Request = ERequest::AwaitingRelease;
		return;
	}
	Request = ERequest::None;
	if (bRetiring)
		Finish();
	else
		RequestAuthority();
}

void FAGX_DynamicMeshAuthority::StopListening()
{
	if (auto* Subsystem = Distributed.Get())
	{
		if (DetachedAuthorityHandle.IsValid())
			Subsystem->OnSimulationAuthorityChanged.Remove(DetachedAuthorityHandle);
		if (DetachedShutdownHandle.IsValid())
			Subsystem->OnClientShutdown.Remove(DetachedShutdownHandle);
	}
	DetachedAuthorityHandle.Reset();
	DetachedShutdownHandle.Reset();
}

void FAGX_DynamicMeshAuthority::Finish()
{
	if (Request == ERequest::Finished)
		return;

	const auto KeepAlive = AsShared();
	Request = ERequest::Finished;
	StopListening();
	StopSimulating();
	if (auto* Subsystem = Distributed.Get())
		Subsystem->UnregisterEntityBodyProvider(Placement.EntityId, BodyProviderHandle);
	if (AActor* Replacer = Placement.ActiveReplacer.Get())
	{
		IAGX_DistributedDynamicMeshReplacer::Execute_OnDeactivate(Replacer, Placement);
		if (IsValid(Replacer))
			Replacer->Destroy();
	}

	if (auto* Subsystem = Distributed.Get())
		Subsystem->ReleaseEntityInterest(Placement.EntityInterestRequestId);
	if (auto* Component = Owner.Get())
		Component->ForgetDynamicMeshAuthority(Placement.EntityId, *this);
}
