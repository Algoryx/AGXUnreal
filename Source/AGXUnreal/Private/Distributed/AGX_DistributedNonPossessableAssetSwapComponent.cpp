// Copyright 2026, Algoryx Simulation AB.

#include "Distributed/AGX_DistributedNonPossessableAssetSwapComponent.h"

#include "AGX_Check.h"
#include "AGX_DynamicMeshAuthority.h"
#include "AGX_DynamicMeshPlacement.h"
#include "AGX_LogCategory.h"
#include "Distributed/AGX_DistributedAsset.h"
#include "Distributed/AGX_DistributedDynamicMeshRegistry.h"
#include "Distributed/AGX_DistributedDynamicMeshReplacer.h"
#include "Distributed/AGX_DistributedScenarioAsset.h"
#include "Distributed/AGX_DistributedSettings.h"
#include "Distributed/AGX_DistributedStaticMeshReplacer.h"
#include "Distributed/AGX_DistributedWorldSubsystem.h"

#include "Components/BoxComponent.h"
#include "Components/InstancedStaticMeshComponent.h"
#include "Components/SphereComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/StaticMesh.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"

namespace
{
	AActor* SpawnMeshReplacer(
		UWorld& World, UClass& ReplacerClass, const FTransform& MeshTransform, AActor* Owner,
		bool bPersistent = false)
	{
		FActorSpawnParameters SpawnParameters;
		SpawnParameters.Owner = Owner;
		if (bPersistent)
			SpawnParameters.OverrideLevel = World.PersistentLevel;
		SpawnParameters.ObjectFlags |= RF_Transient;
		SpawnParameters.SpawnCollisionHandlingOverride =
			ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
		return World.SpawnActor<AActor>(&ReplacerClass, MeshTransform, SpawnParameters);
	}
}

UAGX_DistributedNonPossessableAssetSwapComponent::UAGX_DistributedNonPossessableAssetSwapComponent()
{
	PrimaryComponentTick.bCanEverTick = true;
	PrimaryComponentTick.bStartWithTickEnabled = true;
}

void UAGX_DistributedNonPossessableAssetSwapComponent::BeginPlay()
{
	Super::BeginPlay();

	AActor* Owner = GetOwner();
	USceneComponent* Root = Owner != nullptr ? Owner->GetRootComponent() : nullptr;
	const UAGX_DistributedScenarioAsset* Scenario =
		GetDefault<UAGX_DistributedSettings>()->Scenario.Get();
	if (Root == nullptr || Scenario == nullptr)
		return;

	DistributedSubsystem = Owner->GetWorld()->GetSubsystem<UAGX_DistributedWorldSubsystem>();

	StaticSwapActorClasses.Reserve(Scenario->StaticMeshSwaps.Num());
	for (const FAGX_DistributedStaticMeshSwap& Swap : Scenario->StaticMeshSwaps)
	{
		if (UStaticMesh* Mesh = Swap.StaticMesh.Get())
			StaticSwapActorClasses.FindOrAdd(Mesh, Swap.ActorClass);
	}

	DynamicSwapActorClasses.Reserve(Scenario->DynamicMeshSwaps.Num());
	for (const FAGX_DistributedDynamicMeshSwap& Swap : Scenario->DynamicMeshSwaps)
	{
		if (UStaticMesh* Mesh = Swap.StaticMesh.Get())
			DynamicSwapActorClasses.FindOrAdd(Mesh, Swap.ActorClass);
	}

	if (StaticSwapActorClasses.IsEmpty() && DynamicSwapActorClasses.IsEmpty())
		return;

	if (!DynamicSwapActorClasses.IsEmpty())
		if (auto* Subsystem = DistributedSubsystem.Get())
			Subsystem->OnSimulationAuthorityChanged.AddUObject(
				this, &ThisClass::OnSimulationAuthorityChanged);

	FBox Bounds(ForceInit);
	const TInlineComponentArray<UStaticMeshComponent*> MeshComponents(Owner);
	for (UStaticMeshComponent* MeshComponent : MeshComponents)
	{
		UStaticMesh* Mesh = MeshComponent->GetStaticMesh();
		const bool bDynamicSwap = DynamicSwapActorClasses.Contains(Mesh);
		if (!bDynamicSwap && !StaticSwapActorClasses.Contains(Mesh))
			continue;

		const auto* InstancedMesh = Cast<UInstancedStaticMeshComponent>(MeshComponent);
		if (InstancedMesh != nullptr && InstancedMesh->GetInstanceCount() == 0)
			continue;

		if (bDynamicSwap)
		{
			DynamicSwapMeshComponents.Add(MeshComponent);
			RegisterDynamicMeshReceiver(*MeshComponent);
		}
		else
			StaticSwapMeshComponents.Add(MeshComponent);

		Bounds += MeshComponent->Bounds.GetBox();
	}
	if (!Bounds.IsValid)
		return;

	Bounds = Bounds.ExpandBy(FMath::Max(0.0, ActivationBoxMargin));

	ActivationBox = NewObject<UBoxComponent>(Owner, NAME_None, RF_Transient);
	ActivationBox->SetupAttachment(Root);
	// The bounds and padding are in world space.
	ActivationBox->SetAbsolute(false, true, true);
	ActivationBox->SetRelativeLocation(
		Root->GetComponentTransform().InverseTransformPosition(Bounds.GetCenter()));
	ActivationBox->InitBoxExtent(Bounds.GetExtent());
	ActivationBox->SetVisibility(bDebugDrawOverlaps);
	ActivationBox->SetHiddenInGame(!bDebugDrawOverlaps);
	ActivationBox->SetCollisionProfileName(TEXT("Trigger"));
	ActivationBox->SetGenerateOverlapEvents(true);
	ActivationBox->SetCanEverAffectNavigation(false);
	ActivationBox->OnComponentBeginOverlap.AddDynamic(this, &ThisClass::OnActivationBeginOverlap);
	ActivationBox->OnComponentEndOverlap.AddDynamic(this, &ThisClass::OnActivationEndOverlap);
	Owner->AddInstanceComponent(ActivationBox);
	ActivationBox->RegisterComponent();
	ActivationBox->UpdateOverlaps();
}

void UAGX_DistributedNonPossessableAssetSwapComponent::EndPlay(
	const EEndPlayReason::Type EndPlayReason)
{
	if (IsValid(ActivationBox))
	{
		ActivationBox->OnComponentBeginOverlap.RemoveAll(this);
		ActivationBox->OnComponentEndOverlap.RemoveAll(this);
		ActivationBox->DestroyComponent();
		ActivationBox = nullptr;
	}

	RemoveMeshSensors();
	if (auto* Subsystem = DistributedSubsystem.Get())
		Subsystem->OnSimulationAuthorityChanged.RemoveAll(this);
	UnregisterDynamicMeshReceivers();
	DynamicMeshAuthorities.Reset();
	StaticSwapMeshComponents.Reset();
	DynamicSwapMeshComponents.Reset();
	StaticSwapActorClasses.Reset();
	DynamicSwapActorClasses.Reset();
	DistributedSubsystem.Reset();
	ActiveOverlapCount = 0;

	Super::EndPlay(EndPlayReason);
}

void UAGX_DistributedNonPossessableAssetSwapComponent::TickComponent(
	float DeltaTime, ELevelTick TickType, FActorComponentTickFunction* ThisTickFunction)
{
	Super::TickComponent(DeltaTime, TickType, ThisTickFunction);

	if (PendingDynamicMeshActivations.IsEmpty())
		return;

	UAGX_DistributedWorldSubsystem* Subsystem = DistributedSubsystem.Get();
	if (Subsystem == nullptr)
	{
		PendingDynamicMeshActivations.Reset();
		return;
	}

	TArray<TPair<TWeakObjectPtr<USphereComponent>, FGuid>, TInlineAllocator<8>> ReadyPlacements;
	for (auto It = PendingDynamicMeshActivations.CreateIterator(); It; ++It)
	{
		USphereComponent* Sensor = It.Key().Get();
		FAGX_DistributedDynamicMeshSwapData* SwapData = DynamicMeshSensors.Find(It.Key());
		if (Sensor == nullptr || SwapData == nullptr || SwapData->ActiveOverlapCount <= 0)
		{
			CancelPendingDynamicMeshActivation(It.Value());
			It.RemoveCurrent();
			continue;
		}

		FPendingDynamicMeshActivation& Activation = It.Value();
		if (Activation.AssetRegistrationRequestId.IsValid())
		{
			FAGX_DistributedAssetRegistrationResult Result;
			if (!Subsystem->TryTakeAssetRegistrationResult(
					Activation.AssetRegistrationRequestId, Result))
				continue;

			if (Result.AssetId >= 0)
			{
				SwapData->AssetId = Result.AssetId;
				Activation.AssetRegistrationRequestId.Invalidate();
				Activation.EntityInterestRequestId = RequestDynamicMeshEntityInterest(*SwapData);
				if (Activation.EntityInterestRequestId.IsValid())
					continue;
			}
			else
				UE_LOG(
					LogAGX, Warning, TEXT("Dynamic mesh asset registration failed for '%s'. %s"),
					*Sensor->GetPathName(), *Result.ErrorMessage);
		}
		else
		{
			int64 EntityId = -1;
			FString ErrorMessage;
			const FGuid RequestId = Activation.EntityInterestRequestId;
			if (!Subsystem->TryGetEnsureEntityResult(RequestId, EntityId, ErrorMessage))
				continue;

			if (EntityId >= 0)
			{
				SwapData->EntityId = EntityId;
				SwapData->EntityInterestRequestId = RequestId;
				ReadyPlacements.Emplace(It.Key(), RequestId);
			}
			else
			{
				UE_LOG(
					LogAGX, Warning, TEXT("Dynamic mesh entity request failed for '%s'. %s"),
					*Sensor->GetPathName(), *ErrorMessage);
				Subsystem->ReleaseEntityInterest(RequestId);
			}
		}

		It.RemoveCurrent();
	}

	// Replacer callbacks can change the sensor maps.
	for (const auto& Entry : ReadyPlacements)
	{
		USphereComponent* Sensor = Entry.Key.Get();
		FAGX_DistributedDynamicMeshSwapData* SwapData = DynamicMeshSensors.Find(Entry.Key);
		if (SwapData == nullptr || SwapData->EntityInterestRequestId != Entry.Value)
			continue;

		if (Sensor != nullptr && SwapData->ActiveOverlapCount > 0 &&
			HasLocallySimulatedOverlap(*Sensor) && ActivateDynamicMeshPlacement(*Sensor, *SwapData))
			continue;

		SwapData = DynamicMeshSensors.Find(Entry.Key);
		if (SwapData != nullptr && SwapData->EntityInterestRequestId == Entry.Value)
			DeactivateDynamicMeshPlacement(*SwapData);
	}
}

void UAGX_DistributedNonPossessableAssetSwapComponent::OnActivationBeginOverlap(
	UPrimitiveComponent* OverlappedComponent, AActor* OtherActor,
	UPrimitiveComponent* OtherComponent, int32 OtherBodyIndex, bool bFromSweep,
	const FHitResult& SweepResult)
{
	if (!CanActivate(OtherActor))
		return;

	if (++ActiveOverlapCount == 1)
	{
		CreateMeshSensors(StaticSwapMeshComponents, EMeshSwapType::Static);
		CreateMeshSensors(DynamicSwapMeshComponents, EMeshSwapType::Dynamic);
	}
}

void UAGX_DistributedNonPossessableAssetSwapComponent::OnActivationEndOverlap(
	UPrimitiveComponent* OverlappedComponent, AActor* OtherActor,
	UPrimitiveComponent* OtherComponent, int32 OtherBodyIndex)
{
	AGX_CHECK(ActiveOverlapCount >= 0);

	if (ActiveOverlapCount <= 0 || !CanActivate(OtherActor))
		return;

	if (--ActiveOverlapCount == 0)
		RemoveMeshSensors();
}

bool UAGX_DistributedNonPossessableAssetSwapComponent::CanActivate(const AActor* Actor) const
{
	if (Actor == nullptr || Actor == GetOwner())
		return false;

	const UAGX_DistributedScenarioAsset* Scenario =
		GetDefault<UAGX_DistributedSettings>()->Scenario.Get();
	if (Scenario == nullptr)
		return false;

	for (const UAGX_DistributedAsset* Asset : Scenario->Assets)
	{
		if (Asset == nullptr || Asset->AssetType == EAGX_DistributedAssetType::Static)
			continue;

		const UClass* ActorClass = Asset->ActorClass.Get();
		if (ActorClass != nullptr && Actor->IsA(ActorClass))
			return true;
	}

	return false;
}

void UAGX_DistributedNonPossessableAssetSwapComponent::CreateMeshSensors(
	const TArray<TWeakObjectPtr<UStaticMeshComponent>>& MeshComponents, EMeshSwapType SwapType)
{
	for (const TWeakObjectPtr<UStaticMeshComponent>& Mesh : MeshComponents)
	{
		UStaticMeshComponent* MeshComponent = Mesh.Get();
		if (MeshComponent == nullptr || MeshComponent->GetStaticMesh() == nullptr)
			continue;

		if (const auto* InstancedMesh = Cast<UInstancedStaticMeshComponent>(MeshComponent))
		{
			const int32 InstanceCount = InstancedMesh->GetInstanceCount();
			for (int32 Index = 0; Index < InstanceCount; ++Index)
			{
				FTransform InstanceTransform;
				if (InstancedMesh->GetInstanceTransform(Index, InstanceTransform, true))
					CreateMeshSensor(*MeshComponent, Index, InstanceTransform, SwapType);
			}
		}
		else
		{
			CreateMeshSensor(
				*MeshComponent, INDEX_NONE, MeshComponent->GetComponentTransform(), SwapType);
		}
	}
}

void UAGX_DistributedNonPossessableAssetSwapComponent::CreateMeshSensor(
	UStaticMeshComponent& MeshComponent, int32 InstanceIndex, const FTransform& MeshTransform,
	EMeshSwapType SwapType)
{
	const FBoxSphereBounds MeshBounds = MeshComponent.GetStaticMesh()->GetBounds();
	const FVector Center = MeshTransform.TransformPosition(MeshBounds.Origin);
	const double Radius = MeshBounds.SphereRadius * MeshTransform.GetScale3D().GetAbsMax();

	AActor* Owner = GetOwner();
	auto* Sensor = NewObject<USphereComponent>(Owner, NAME_None, RF_Transient);
	Sensor->SetupAttachment(&MeshComponent);
	Sensor->SetAbsolute(false, false, true);
	Sensor->SetRelativeLocation(
		MeshComponent.GetComponentTransform().InverseTransformPosition(Center));
	Sensor->InitSphereRadius(static_cast<float>(FMath::Max(1.0, Radius)));
	Sensor->SetVisibility(bDebugDrawOverlaps);
	Sensor->SetHiddenInGame(!bDebugDrawOverlaps);
	Sensor->SetCollisionProfileName(TEXT("Trigger"));
	Sensor->SetGenerateOverlapEvents(true);
	Sensor->SetCanEverAffectNavigation(false);
	if (SwapType == EMeshSwapType::Dynamic)
	{
		FAGX_DistributedDynamicMeshSwapData& SwapData = DynamicMeshSensors.Add(Sensor);
		SwapData.MeshComponent = &MeshComponent;
		SwapData.InstanceIndex = InstanceIndex;
		if (InstanceIndex != INDEX_NONE)
			DynamicSensorsByInstance.FindOrAdd(&MeshComponent).Add(InstanceIndex, Sensor);
		Sensor->OnComponentBeginOverlap.AddDynamic(
			this, &ThisClass::OnDynamicMeshSensorBeginOverlap);
		Sensor->OnComponentEndOverlap.AddDynamic(this, &ThisClass::OnDynamicMeshSensorEndOverlap);
	}
	else
	{
		FAGX_DistributedStaticMeshSwapData& SwapData = StaticMeshSensors.Add(Sensor);
		SwapData.MeshComponent = &MeshComponent;
		SwapData.InstanceIndex = InstanceIndex;
		SwapData.MeshTransform = MeshTransform;
		SwapData.SwapDataKey = FObjectKey(Sensor);
		Sensor->OnComponentBeginOverlap.AddDynamic(
			this, &ThisClass::OnStaticMeshSensorBeginOverlap);
		Sensor->OnComponentEndOverlap.AddDynamic(this, &ThisClass::OnStaticMeshSensorEndOverlap);
	}

	Owner->AddInstanceComponent(Sensor);
	Sensor->RegisterComponent();
	Sensor->UpdateOverlaps();
}

void UAGX_DistributedNonPossessableAssetSwapComponent::UpdateDynamicMeshSensor(
	UStaticMeshComponent& Mesh, int32 InstanceIndex, const FTransform& Transform)
{
	const auto* Sensors = DynamicSensorsByInstance.Find(&Mesh);
	USphereComponent* Sensor = Sensors != nullptr ? Sensors->FindRef(InstanceIndex).Get() : nullptr;
	const UStaticMesh* Asset = Mesh.GetStaticMesh();
	if (Sensor != nullptr && Asset != nullptr)
		Sensor->SetWorldLocation(
			Transform.TransformPosition(Asset->GetBounds().Origin), false, nullptr,
			ETeleportType::TeleportPhysics);
}

void UAGX_DistributedNonPossessableAssetSwapComponent::RemoveMeshSensors()
{
	for (const auto& Entry : PendingDynamicMeshActivations)
		CancelPendingDynamicMeshActivation(Entry.Value);
	PendingDynamicMeshActivations.Reset();

	auto StaticSensors = MoveTemp(StaticMeshSensors);
	auto DynamicSensors = MoveTemp(DynamicMeshSensors);
	DynamicSensorsByInstance.Reset();

	for (auto& Entry : StaticSensors)
	{
		USphereComponent* Sensor = Entry.Key.Get();
		if (Sensor != nullptr)
		{
			Sensor->OnComponentBeginOverlap.RemoveAll(this);
			Sensor->OnComponentEndOverlap.RemoveAll(this);
		}

		DeactivateStaticMeshPlacement(Entry.Value);
		if (IsValid(Sensor))
			Sensor->DestroyComponent();
	}

	for (auto& Entry : DynamicSensors)
	{
		USphereComponent* Sensor = Entry.Key.Get();
		if (Sensor != nullptr)
		{
			Sensor->OnComponentBeginOverlap.RemoveAll(this);
			Sensor->OnComponentEndOverlap.RemoveAll(this);
		}

		DeactivateDynamicMeshPlacement(Entry.Value);
		if (IsValid(Sensor))
			Sensor->DestroyComponent();
	}
}

void UAGX_DistributedNonPossessableAssetSwapComponent::OnStaticMeshSensorBeginOverlap(
	UPrimitiveComponent* OverlappedComponent, AActor* OtherActor,
	UPrimitiveComponent* OtherComponent, int32 OtherBodyIndex, bool bFromSweep,
	const FHitResult& SweepResult)
{
	auto* Sensor = Cast<USphereComponent>(OverlappedComponent);
	FAGX_DistributedStaticMeshSwapData* SwapData = StaticMeshSensors.Find(Sensor);
	if (SwapData == nullptr || !CanActivate(OtherActor))
		return;

	if (++SwapData->ActiveOverlapCount == 1)
		ActivateStaticMeshPlacement(*Sensor, *SwapData);
}

void UAGX_DistributedNonPossessableAssetSwapComponent::OnStaticMeshSensorEndOverlap(
	UPrimitiveComponent* OverlappedComponent, AActor* OtherActor,
	UPrimitiveComponent* OtherComponent, int32 OtherBodyIndex)
{
	FAGX_DistributedStaticMeshSwapData* SwapData =
		StaticMeshSensors.Find(Cast<USphereComponent>(OverlappedComponent));
	if (SwapData == nullptr)
		return;

	AGX_CHECK(SwapData->ActiveOverlapCount >= 0);
	if (SwapData->ActiveOverlapCount <= 0 || !CanActivate(OtherActor))
		return;

	if (--SwapData->ActiveOverlapCount == 0)
		DeactivateStaticMeshPlacement(*SwapData);
}

void UAGX_DistributedNonPossessableAssetSwapComponent::OnDynamicMeshSensorBeginOverlap(
	UPrimitiveComponent* OverlappedComponent, AActor* OtherActor,
	UPrimitiveComponent* OtherComponent, int32 OtherBodyIndex, bool bFromSweep,
	const FHitResult& SweepResult)
{
	auto* Sensor = Cast<USphereComponent>(OverlappedComponent);
	FAGX_DistributedDynamicMeshSwapData* SwapData = DynamicMeshSensors.Find(Sensor);
	if (SwapData == nullptr || !CanActivate(OtherActor))
		return;

	++SwapData->ActiveOverlapCount;
	if (!SwapData->EntityInterestRequestId.IsValid() &&
		!PendingDynamicMeshActivations.Contains(Sensor))
		RefreshDynamicMeshActivation(*Sensor, *SwapData);
}

void UAGX_DistributedNonPossessableAssetSwapComponent::OnDynamicMeshSensorEndOverlap(
	UPrimitiveComponent* OverlappedComponent, AActor* OtherActor,
	UPrimitiveComponent* OtherComponent, int32 OtherBodyIndex)
{
	auto* Sensor = Cast<USphereComponent>(OverlappedComponent);
	FAGX_DistributedDynamicMeshSwapData* SwapData = DynamicMeshSensors.Find(Sensor);
	if (SwapData == nullptr)
		return;

	AGX_CHECK(SwapData->ActiveOverlapCount >= 0);
	if (SwapData->ActiveOverlapCount <= 0 || !CanActivate(OtherActor))
		return;

	--SwapData->ActiveOverlapCount;
	RefreshDynamicMeshActivation(*Sensor, *SwapData);
}

void UAGX_DistributedNonPossessableAssetSwapComponent::RefreshDynamicMeshActivation(
	USphereComponent& Sensor, FAGX_DistributedDynamicMeshSwapData& SwapData)
{
	if (SwapData.ActiveOverlapCount > 0 && HasLocallySimulatedOverlap(Sensor))
	{
		if (!SwapData.EntityInterestRequestId.IsValid() &&
			!PendingDynamicMeshActivations.Contains(&Sensor))
			QueueDynamicMeshAssetRegistration(Sensor, SwapData);
		return;
	}

	FPendingDynamicMeshActivation Activation;
	if (PendingDynamicMeshActivations.RemoveAndCopyValue(&Sensor, Activation))
		CancelPendingDynamicMeshActivation(Activation);
	DeactivateDynamicMeshPlacement(SwapData);
}

bool UAGX_DistributedNonPossessableAssetSwapComponent::HasLocallySimulatedOverlap(
	const USphereComponent& Sensor) const
{
	const auto* Subsystem = DistributedSubsystem.Get();
	if (Subsystem == nullptr)
		return false;

	TArray<AActor*> Actors;
	Sensor.GetOverlappingActors(Actors);
	for (const AActor* Actor : Actors)
	{
		bool bHasAuthority = false;
		if (CanActivate(Actor) && Subsystem->TryGetActorSimulationAuthority(Actor, bHasAuthority) &&
			bHasAuthority)
			return true;
	}
	return false;
}

void UAGX_DistributedNonPossessableAssetSwapComponent::OnSimulationAuthorityChanged(
	int64 EntityId, EAGXDistributedAuthorityChange Change, AActor* Actor)
{
	if (const auto* Active = DynamicMeshAuthorities.Find(EntityId))
	{
		const auto Authority = *Active;
		if (!Authority->IsRetiring())
			Authority->AuthorityChanged(Change);
	}

	if (!IsValid(Actor) || !IsValid(ActivationBox) || !ActivationBox->IsOverlappingActor(Actor) ||
		!CanActivate(Actor))
		return;

	TArray<UPrimitiveComponent*> OverlappingComponents;
	Actor->GetOverlappingComponents(OverlappingComponents);
	for (UPrimitiveComponent* Component : OverlappingComponents)
		if (auto* Sensor = Cast<USphereComponent>(Component))
			if (auto* SwapData = DynamicMeshSensors.Find(Sensor))
				RefreshDynamicMeshActivation(*Sensor, *SwapData);
}

void UAGX_DistributedNonPossessableAssetSwapComponent::ForgetDynamicMeshAuthority(
	int64 EntityId, const FAGX_DynamicMeshAuthority& Authority)
{
	if (const auto* Entry = DynamicMeshAuthorities.Find(EntityId);
		Entry != nullptr && Entry->Get() == &Authority)
		DynamicMeshAuthorities.Remove(EntityId);
}

void UAGX_DistributedNonPossessableAssetSwapComponent::ActivateStaticMeshPlacement(
	USphereComponent& Sensor, FAGX_DistributedStaticMeshSwapData& SwapData)
{
	UWorld* World = GetWorld();
	UStaticMeshComponent* MeshComponent = SwapData.MeshComponent.Get();
	if (World == nullptr || MeshComponent == nullptr)
		return;

	const TSoftClassPtr<AActor>* ActorClass =
		StaticSwapActorClasses.Find(MeshComponent->GetStaticMesh());
	if (ActorClass == nullptr) // No swap entry.
		return;

	if (ActorClass->IsNull())
	{
		UE_LOG(
			LogAGX, Warning, TEXT("No static mesh replacer class is set for '%s'."),
			*GetNameSafe(MeshComponent->GetStaticMesh()));
		return;
	}

	UClass* ReplacerClass = ActorClass->LoadSynchronous();
	if (ReplacerClass == nullptr ||
		!ReplacerClass->ImplementsInterface(UAGX_DistributedStaticMeshReplacer::StaticClass()))
	{
		UE_LOG(
			LogAGX, Warning,
			TEXT("Static mesh swap class %s must implement AGX_DistributedStaticMeshReplacer."),
			*ActorClass->ToString());
		return;
	}

	const FTransform MeshTransform = SwapData.MeshTransform;
	AActor* Replacer = SpawnMeshReplacer(*World, *ReplacerClass, MeshTransform, GetOwner());
	if (!IsValid(Replacer))
		return;

	FAGX_DistributedStaticMeshSwapData* ActiveSwapData = StaticMeshSensors.Find(&Sensor);
	if (ActiveSwapData == nullptr || ActiveSwapData->ActiveOverlapCount <= 0)
	{
		Replacer->Destroy();
		return;
	}

	ActiveSwapData->ActiveReplacer = Replacer;
	const FAGX_DistributedStaticMeshSwapData CallbackData = *ActiveSwapData;
	IAGX_DistributedStaticMeshReplacer::Execute_OnActivate(Replacer, CallbackData);
}

void UAGX_DistributedNonPossessableAssetSwapComponent::DeactivateStaticMeshPlacement(
	FAGX_DistributedStaticMeshSwapData& SwapData)
{
	AActor* Replacer = SwapData.ActiveReplacer.Get();
	SwapData.ActiveReplacer.Reset();
	if (Replacer == nullptr)
		return;

	const FAGX_DistributedStaticMeshSwapData CallbackData = SwapData;
	IAGX_DistributedStaticMeshReplacer::Execute_OnDeactivate(Replacer, CallbackData);
	if (IsValid(Replacer))
		Replacer->Destroy();
}

void UAGX_DistributedNonPossessableAssetSwapComponent::RegisterDynamicMeshReceiver(
	UStaticMeshComponent& Mesh)
{
	auto* Registry = GetWorld()->GetSubsystem<UAGX_DistributedDynamicMeshRegistry>();
	if (Registry == nullptr)
		return;

	const auto Receiver = FAGX_DynamicMeshStateCallback::CreateWeakLambda(
		this,
		[this, Component = TWeakObjectPtr<UStaticMeshComponent>(&Mesh)](
			int32 InstanceIndex, const FAGXDistributedKeyedBodyState& State)
		{
			if (auto* MeshComponent = Component.Get())
				ReceiveDynamicMeshState(*MeshComponent, InstanceIndex, State);
		});
	DynamicMeshReceivers.Add(&Mesh, Receiver.GetHandle());
	Registry->RegisterMesh(Mesh, Receiver);
}

void UAGX_DistributedNonPossessableAssetSwapComponent::UnregisterDynamicMeshReceivers()
{
	if (auto* Registry = GetWorld()->GetSubsystem<UAGX_DistributedDynamicMeshRegistry>())
		for (const auto& Entry : DynamicMeshReceivers)
			if (const auto* Mesh = Entry.Key.Get())
				Registry->UnregisterMesh(*Mesh, Entry.Value);

	DynamicMeshReceivers.Reset();
	auto Replacers = MoveTemp(RemoteMeshReplacers);
	for (const auto& Entry : Replacers)
		if (AActor* Replacer = Entry.Value.Get())
			Replacer->Destroy();
}

void UAGX_DistributedNonPossessableAssetSwapComponent::ReceiveDynamicMeshState(
	UStaticMeshComponent& Mesh, int32 InstanceIndex, const FAGXDistributedKeyedBodyState& State)
{
	const int64 EntityId = static_cast<int64>(State.EntityId);
	if (const auto* Active = DynamicMeshAuthorities.Find(EntityId))
	{
		const auto Authority = *Active;
		Authority->ApplyState(State);
		return;
	}

	FAGX_DistributedDynamicMeshSwapData SwapData;
	SwapData.MeshComponent = &Mesh;
	SwapData.InstanceIndex = InstanceIndex;
	SwapData.AssetId = static_cast<int64>(State.AssetId);
	SwapData.EntityId = EntityId;
	AActor* Replacer = RemoteMeshReplacers.FindRef(EntityId).Get();
	if (!IsValid(Replacer))
	{
		Replacer = SpawnDynamicMeshReplacer(SwapData, /*bPersistent=*/false);
		if (!IsValid(Replacer))
			return;
		RemoteMeshReplacers.Add(EntityId, Replacer);
	}

	IAGX_DistributedDynamicMeshReplacer::Execute_ApplySimulationState(
		Replacer, SwapData, State.Bodies);
	if (State.bEntityRemoved)
	{
		RemoteMeshReplacers.Remove(EntityId);
		if (IsValid(Replacer))
			Replacer->Destroy();
	}
}

void UAGX_DistributedNonPossessableAssetSwapComponent::QueueDynamicMeshAssetRegistration(
	USphereComponent& Sensor, const FAGX_DistributedDynamicMeshSwapData& SwapData)
{
	UAGX_DistributedWorldSubsystem* Subsystem = DistributedSubsystem.Get();
	const UStaticMeshComponent* MeshComponent = SwapData.MeshComponent.Get();
	if (Subsystem == nullptr || MeshComponent == nullptr)
		return;

	const UStaticMesh* Mesh = MeshComponent->GetStaticMesh();
	if (Mesh == nullptr)
		return;

	const FGuid RequestId =
		Subsystem->QueueAssetRegistration(Mesh->GetPathName(), EAGX_DistributedAssetType::Dynamic);
	if (RequestId.IsValid())
		PendingDynamicMeshActivations.Add(&Sensor).AssetRegistrationRequestId = RequestId;
}

FGuid UAGX_DistributedNonPossessableAssetSwapComponent::RequestDynamicMeshEntityInterest(
	const FAGX_DistributedDynamicMeshSwapData& SwapData)
{
	UAGX_DistributedWorldSubsystem* Subsystem = DistributedSubsystem.Get();
	const UStaticMeshComponent* MeshComponent = SwapData.MeshComponent.Get();
	if (Subsystem == nullptr || MeshComponent == nullptr)
		return FGuid();

	const TSoftClassPtr<AActor>* MappedClass =
		DynamicSwapActorClasses.Find(MeshComponent->GetStaticMesh());
	if (MappedClass == nullptr || MappedClass->IsNull())
		return FGuid();

	FTransform Transform;
	if (!AGX_DynamicMeshPlacement::GetTransform(*MeshComponent, SwapData.InstanceIndex, Transform))
		return FGuid();

	Transform.SetScale3D(FVector::OneVector);
	const FString ObjectKey =
		AGX_DynamicMeshPlacement::GetObjectKey(*MeshComponent, SwapData.InstanceIndex);
	const FGuid RequestId = Subsystem->RequestEnsureEntity(SwapData.AssetId, Transform, ObjectKey);
	if (!RequestId.IsValid())
		UE_LOG(
			LogAGX, Warning, TEXT("Could not request a dynamic mesh entity for '%s'."), *ObjectKey);
	return RequestId;
}

void UAGX_DistributedNonPossessableAssetSwapComponent::CancelPendingDynamicMeshActivation(
	const FPendingDynamicMeshActivation& Activation)
{
	if (UAGX_DistributedWorldSubsystem* Subsystem = DistributedSubsystem.Get())
	{
		if (Activation.AssetRegistrationRequestId.IsValid())
			Subsystem->CancelAssetRegistration(Activation.AssetRegistrationRequestId);
		else
			Subsystem->ReleaseEntityInterest(Activation.EntityInterestRequestId);
	}
}

bool UAGX_DistributedNonPossessableAssetSwapComponent::ActivateDynamicMeshPlacement(
	USphereComponent& Sensor, const FAGX_DistributedDynamicMeshSwapData& SwapData)
{
	const FGuid RequestId = SwapData.EntityInterestRequestId;
	if (const auto* Active = DynamicMeshAuthorities.Find(SwapData.EntityId))
	{
		const auto Authority = *Active;
		if (!Authority->Resume(Sensor, SwapData))
			return false;
		if (auto* Current = DynamicMeshSensors.Find(&Sensor);
			Current != nullptr && Current->EntityInterestRequestId == RequestId)
			Current->ActiveReplacer = Authority->GetReplacer();
		return true;
	}

	const TWeakObjectPtr<USphereComponent> SensorKey(&Sensor);
	// The active replacer must survive a streamed-out sensor until authority has been released.
	AActor* Replacer = SpawnDynamicMeshReplacer(SwapData, /*bPersistent=*/true);
	if (!IsValid(Replacer))
		return false;

	FAGX_DistributedDynamicMeshSwapData* ActiveSwapData = DynamicMeshSensors.Find(SensorKey);
	if (ActiveSwapData == nullptr || ActiveSwapData->ActiveOverlapCount <= 0 ||
		ActiveSwapData->EntityInterestRequestId != RequestId ||
		ActiveSwapData->ActiveReplacer.IsValid() ||
		DynamicMeshAuthorities.Contains(ActiveSwapData->EntityId))
	{
		Replacer->Destroy();
		return false;
	}

	UAGX_DistributedWorldSubsystem* Subsystem = DistributedSubsystem.Get();
	if (Subsystem == nullptr)
	{
		Replacer->Destroy();
		return false;
	}

	TWeakObjectPtr<AActor> RemoteReplacer;
	if (RemoteMeshReplacers.RemoveAndCopyValue(ActiveSwapData->EntityId, RemoteReplacer))
		if (AActor* Previous = RemoteReplacer.Get())
			Previous->Destroy();

	ActiveSwapData->ActiveReplacer = Replacer;
	const auto Authority =
		MakeShared<FAGX_DynamicMeshAuthority>(*this, *Subsystem, Sensor, *ActiveSwapData);
	const int64 EntityId = ActiveSwapData->EntityId;
	DynamicMeshAuthorities.Add(EntityId, Authority);
	if (!Authority->Start())
	{
		DynamicMeshAuthorities.Remove(EntityId);
		ActiveSwapData->ActiveReplacer.Reset();
		Replacer->Destroy();
		return false;
	}
	return true;
}

AActor* UAGX_DistributedNonPossessableAssetSwapComponent::SpawnDynamicMeshReplacer(
	const FAGX_DistributedDynamicMeshSwapData& SwapData, bool bPersistent)
{
	UWorld* World = GetWorld();
	const auto* Mesh = SwapData.MeshComponent.Get();
	FTransform Transform;
	if (World == nullptr || Mesh == nullptr ||
		!AGX_DynamicMeshPlacement::GetTransform(*Mesh, SwapData.InstanceIndex, Transform))
		return nullptr;

	const auto* MappedClass = DynamicSwapActorClasses.Find(Mesh->GetStaticMesh());
	if (MappedClass == nullptr || MappedClass->IsNull())
		return nullptr;

	const auto ActorClass = *MappedClass;
	UClass* ReplacerClass = ActorClass.LoadSynchronous();
	if (ReplacerClass == nullptr ||
		!ReplacerClass->ImplementsInterface(UAGX_DistributedDynamicMeshReplacer::StaticClass()))
	{
		UE_LOG(
			LogAGX, Warning,
			TEXT("Dynamic mesh swap class %s must implement AGX_DistributedDynamicMeshReplacer."),
			*ActorClass.ToString());
		return nullptr;
	}

	return SpawnMeshReplacer(*World, *ReplacerClass, Transform, GetOwner(), bPersistent);
}

void UAGX_DistributedNonPossessableAssetSwapComponent::DeactivateDynamicMeshPlacement(
	FAGX_DistributedDynamicMeshSwapData& SwapData)
{
	const int64 EntityId = SwapData.EntityId;
	const FGuid RequestId = SwapData.EntityInterestRequestId;
	SwapData.ActiveReplacer.Reset();
	SwapData.EntityInterestRequestId.Invalidate();
	SwapData.EntityId = -1;
	if (!RequestId.IsValid())
		return;

	if (const auto* Active = DynamicMeshAuthorities.Find(EntityId))
	{
		const auto Authority = *Active;
		if (Authority->Retire(RequestId))
			return;
	}

	if (auto* Subsystem = DistributedSubsystem.Get())
		Subsystem->ReleaseEntityInterest(RequestId);
}
