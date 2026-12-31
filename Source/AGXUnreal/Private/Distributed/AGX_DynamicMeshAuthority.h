// Copyright 2026, Algoryx Simulation AB.

#pragma once

#include "Distributed/AGX_DistributedDynamicMeshReplacer.h"
#include "Templates/SharedPointer.h"

class UAGX_DistributedNonPossessableAssetSwapComponent;
class UAGX_DistributedWorldSubsystem;
class USphereComponent;
enum class EAGXDistributedAuthorityChange : uint8;

class FAGX_DynamicMeshAuthority : public TSharedFromThis<FAGX_DynamicMeshAuthority>
{
public:
	FAGX_DynamicMeshAuthority(
		UAGX_DistributedNonPossessableAssetSwapComponent& InOwner,
		UAGX_DistributedWorldSubsystem& InDistributed, USphereComponent& InSensor,
		const FAGX_DistributedDynamicMeshSwapData& InPlacement);

	bool Start();
	bool Resume(
		USphereComponent& NewSensor, const FAGX_DistributedDynamicMeshSwapData& NewPlacement);
	bool Retire(FGuid InterestRequestId);
	AActor* GetReplacer() const;
	void ApplyState(const FAGXDistributedKeyedBodyState& State);
	void AuthorityChanged(EAGXDistributedAuthorityChange Change);
	bool IsRetiring() const
	{
		return bRetiring;
	}

private:
	enum class ERequest
	{
		Preparing,
		None,
		Acquiring,
		AwaitingGrant,
		Releasing,
		AwaitingRelease,
		Finished
	};

	void RefreshRemoteState();
	void StartSimulating();
	void StopSimulating();
	void CollectBodies(TArray<FRigidBodyBarrier>& Bodies) const;
	void RequestAuthority();
	void CompleteAcquire(bool bAccepted);
	void ReleaseAuthority();
	void CompleteRelease(bool bAccepted);
	void StopListening();
	void Finish();

	TWeakObjectPtr<UAGX_DistributedNonPossessableAssetSwapComponent> Owner;
	TWeakObjectPtr<UAGX_DistributedWorldSubsystem> Distributed;
	TWeakObjectPtr<USphereComponent> Sensor;
	FAGX_DistributedDynamicMeshSwapData Placement;
	ERequest Request {ERequest::Preparing};
	bool bSimulating {false};
	bool bPublishingFinal {false};
	bool bRetiring {false};
	bool bRetryOnDenial {false};
	bool bLostBeforeReply {false};
	FDelegateHandle BodyProviderHandle;
	FDelegateHandle DetachedAuthorityHandle;
	FDelegateHandle DetachedShutdownHandle;
};
