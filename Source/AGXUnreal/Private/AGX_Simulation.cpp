// Copyright 2026, Algoryx Simulation AB.

#include "AGX_Simulation.h"

// AGX Dynamics for Unreal includes.
#include "AGX_Environment.h"
#include "AGX_LogCategory.h"
#include "AGX_ObserverFrameComponent.h"
#include "AGX_PropertyChangedDispatcher.h"
#include "AGX_RigidBodyComponent.h"
#include "Deprecated/AGX_StaticMeshComponent.h"
#include "AGX_Stepper.h"
#include "AMOR/AGX_ConstraintMergeSplitThresholds.h"
#include "AMOR/AGX_ShapeContactMergeSplitThresholds.h"
#include "AMOR/AGX_WireMergeSplitThresholds.h"
#include "Cable/AGX_CableComponent.h"
#include "Constraints/AGX_ConstraintComponent.h"
#include "Contacts/ContactListenerBarrier.h"
#include "Materials/AGX_ContactMaterial.h"
#include "Materials/AGX_ShapeMaterial.h"
#include "Materials/AGX_TerrainMaterial.h"
#include "Shapes/AGX_ShapeComponent.h"
#include "Shapes/AnyShapeBarrier.h"
#include "Shapes/ShapeBarrier.h"
#include "Terrain/AGX_ShovelComponent.h"
#include "Terrain/AGX_ShovelProperties.h"
#include "Terrain/AGX_Terrain.h"
#include "Terrain/AGX_TerrainWheelComponent.h"
#include "Terrain/AGX_TerrainWheelSettings.h"
#include "Terrain/AGX_MovableTerrainComponent.h"
#include "Tires/AGX_TireComponent.h"
#include "Utilities/AGX_ObjectUtilities.h"
#include "Utilities/AGX_StringUtilities.h"
#include "Utilities/AGX_RenderUtilities.h"
#include "Utilities/AGX_NotificationUtilities.h"
#include "Utilities/AGX_Stats.h"
#include "Utilities/ROS2Utilities.h"
#include "Vehicle/AGX_SteeringComponent.h"
#include "Vehicle/AGX_TrackComponent.h"
#include "Vehicle/AGX_TrackInternalMergeProperties.h"
#include "Vehicle/AGX_TrackProperties.h"
#include "Wire/AGX_WireComponent.h"
#include "Wire/AGX_WireController.h"

// Unreal Engine includes.
#include "CoreMinimal.h"
#if WITH_EDITOR
#include "Editor.h"
#endif
#include "Engine/GameInstance.h"
#include "Engine/World.h"
#include "HAL/PlatformTime.h"
#include "Kismet/GameplayStatics.h"
#include "Misc/Paths.h"
#if WITH_EDITORONLY_DATA
#include "Subsystems/AssetEditorSubsystem.h"
#endif
#include "UObject/UObjectIterator.h"

#include <algorithm>

void UAGX_Simulation::SetNumThreads(int32 InNumThreads)
{
	if (NumThreads < 0)
	{
		UE_LOG(LogAGX, Warning, TEXT("The number of threads cannot be negative."));
		return;
	}

	NumThreads = InNumThreads;
	if (HasNative())
	{
		NativeBarrier.SetNumThreads(static_cast<uint32>(NumThreads));
	}
}

int32 UAGX_Simulation::GetNumThreads() const
{
	if (HasNative())
	{
		return NativeBarrier.GetNumThreads();
	}

	return NumThreads;
}

void UAGX_Simulation::SetGravityModel(EAGX_GravityModel InModel)
{
	GravityModel = InModel;
	if (HasNative())
	{
		SetGravity();
	}
}

void UAGX_Simulation::SetUniformGravity(FVector InGravity)
{
	UniformGravity = InGravity;
	GravityModel = EAGX_GravityModel::Uniform;
	if (HasNative())
	{
		SetGravity();
	}
}

void UAGX_Simulation::SetPointGravity(FVector InOrigin, float InMagnitude)
{
	PointGravityOrigin = InOrigin;
	PointGravityMagnitude = InMagnitude;
	GravityModel = EAGX_GravityModel::Point;
	if (HasNative())
	{
		SetGravity();
	}
}

FAGX_Statistics UAGX_Simulation::GetStatistics()
{
	check(HasNative());
	if (!bEnableStatistics)
	{
		UE_LOG(
			LogAGX, Warning,
			TEXT("UAGX_Simulation::GetStepForwardTime called while statistics gathering is "
				 "disabled. Enable in Project Settings > Plugins > AGX Dynamics > Statistics."));
		return FAGX_Statistics();
	}

	return NativeBarrier.GetStatistics();
}

namespace AGX_Simulation_helpers
{
	template <typename T>
	bool Add(UAGX_Simulation& Sim, T& ActorOrComponent)
	{
		if (!Sim.HasNative())
		{
			UE_LOG(
				LogAGX, Warning,
				TEXT("Tried to add '%s' in '%s' to Simulation that does not have a native."),
				*ActorOrComponent.GetName(), *GetLabelSafe(ActorOrComponent.GetOwner()));
			return false;
		}

		if (!ActorOrComponent.HasNative())
		{
			UE_LOG(
				LogAGX, Warning,
				TEXT("Tried to add '%s' in '%s' that does not have a native, to the Simulation."),
				*ActorOrComponent.GetName(), *GetLabelSafe(ActorOrComponent.GetOwner()));
			return false;
		}

		return Sim.GetNative()->Add(*ActorOrComponent.GetNative());
	}

	template <typename T>
	bool AddAssetType(UAGX_Simulation& Sim, T& Asset)
	{
		if (!Sim.HasNative())
		{
			UE_LOG(
				LogAGX, Warning,
				TEXT("Tried to add '%s' to Simulation that does not have a native."),
				*Asset.GetName());
			return false;
		}

		if (!Asset.HasNative())
		{
			UE_LOG(
				LogAGX, Warning,
				TEXT("Tried to add '%s' that does not have a native, to the Simulation."),
				*Asset.GetName());
			return false;
		}

		return Sim.GetNative()->Add(*Asset.GetNative());
	}

	template <typename T>
	bool Remove(UAGX_Simulation& Sim, T& ActorOrComponent)
	{
		if (!Sim.HasNative())
		{
			UE_LOG(
				LogAGX, Warning,
				TEXT("Tried to remove '%s' in '%s' from Simulation that does not have a native."),
				*ActorOrComponent.GetName(), *GetLabelSafe(ActorOrComponent.GetOwner()));
			return false;
		}

		if (!ActorOrComponent.HasNative())
		{
			UE_LOG(
				LogAGX, Warning,
				TEXT("Tried to remove '%s' in '%s' that does not have a native, from the "
					 "Simulation."),
				*ActorOrComponent.GetName(), *GetLabelSafe(ActorOrComponent.GetOwner()));
			return false;
		}

		return Sim.GetNative()->Remove(*ActorOrComponent.GetNative());
	}

	template <typename T>
	bool RemoveAssetType(UAGX_Simulation& Sim, T& Asset)
	{
		if (!Sim.HasNative())
		{
			UE_LOG(
				LogAGX, Warning,
				TEXT("Tried to remove '%s' from Simulation that does not have a native."),
				*Asset.GetName());
			return false;
		}

		if (!Asset.HasNative())
		{
			UE_LOG(
				LogAGX, Warning,
				TEXT("Tried to remove '%s' that does not have a native, from the Simulation."),
				*Asset.GetName());
			return false;
		}

		return Sim.GetNative()->Remove(*Asset.GetNative());
	}

	template <typename T>
	T* GetAssetFrom(const FSoftObjectPath& Path)
	{
		if (!Path.IsAsset())
		{
			return nullptr;
		}

		return LoadObject<T>(GetTransientPackage(), *Path.GetAssetPathString());
	}

#if WITH_EDITOR
	template <typename T>
	void CloseInstancedAssetEditors()
	{
		UPackage* TransientPackage = GetTransientPackage();
		for (TObjectIterator<T> ObjectIt; ObjectIt; ++ObjectIt)
		{
			UPackage* Package = Cast<UPackage>((*ObjectIt)->GetOuter());
			if (Package != TransientPackage)
			{
				continue;
			}

			if ((*ObjectIt)->IsInstance())
			{
				GEditor->GetEditorSubsystem<UAssetEditorSubsystem>()->CloseAllEditorsForAsset(
					*ObjectIt);
			}
		}
	}
#endif
}

bool UAGX_Simulation::Add(UAGX_CableComponent& Cable)
{
	EnsureStepperCreated();
	return AGX_Simulation_helpers::Add(*this, Cable);
}

bool UAGX_Simulation::Add(UAGX_ConstraintComponent& Constraint)
{
	EnsureStepperCreated();
	return AGX_Simulation_helpers::Add(*this, Constraint);
}

bool UAGX_Simulation::Add(UAGX_ObserverFrameComponent& Frame)
{
	EnsureStepperCreated();
	return AGX_Simulation_helpers::Add(*this, Frame);
}

bool UAGX_Simulation::Add(UAGX_RigidBodyComponent& Body)
{
	EnsureStepperCreated();
	return AGX_Simulation_helpers::Add(*this, Body);
}

bool UAGX_Simulation::Add(UAGX_ShapeComponent& Shape)
{
	EnsureStepperCreated();
	return AGX_Simulation_helpers::Add(*this, Shape);
}

bool UAGX_Simulation::Add(UAGX_ShapeMaterial& Material)
{
	EnsureStepperCreated();
	return AGX_Simulation_helpers::AddAssetType(*this, Material);
}

bool UAGX_Simulation::Add(UAGX_ShovelComponent& Shovel)
{
	EnsureStepperCreated();
	return AGX_Simulation_helpers::Add(*this, Shovel);
}

bool UAGX_Simulation::Add(UAGX_StaticMeshComponent& Body)
{
	EnsureStepperCreated();
	return AGX_Simulation_helpers::Add(*this, Body);
}

bool UAGX_Simulation::Add(UAGX_SteeringComponent& Steering)
{
	EnsureStepperCreated();
	return AGX_Simulation_helpers::Add(*this, Steering);
}

bool UAGX_Simulation::Add(AAGX_Terrain& Terrain)
{
	EnsureStepperCreated();

	if (!HasNative())
	{
		UE_LOG(
			LogAGX, Warning,
			TEXT("Tried to add Terrain '%s' to Simulation that does not have a native."),
			*Terrain.GetName());
		return false;
	}

	if (!Terrain.HasNative())
	{
		UE_LOG(
			LogAGX, Warning,
			TEXT("Tried to add Terrain '%s' that does not have a native to Simulation."),
			*Terrain.GetName());
		return false;
	}

	const bool Result = [this, &Terrain]()
	{
		if (Terrain.bEnableTerrainPaging)
			return GetNative()->Add(*Terrain.GetNativeTerrainPager());
		else
			return GetNative()->Add(*Terrain.GetNative());
	}();

	return Result;
}

bool UAGX_Simulation::Add(UAGX_TerrainWheelComponent& Wheel)
{
	EnsureStepperCreated();
	return AGX_Simulation_helpers::Add(*this, Wheel);
}

void UAGX_Simulation::Add(UAGX_MovableTerrainComponent& MovableTerrain)
{
	EnsureStepperCreated();

	if (!HasNative())
	{
		UE_LOG(
			LogAGX, Error,
			TEXT("Tried to add Terrain '%s' to Simulation that does not have a native."),
			*MovableTerrain.GetName());
		return;
	}
	if (!MovableTerrain.HasNative())
	{
		UE_LOG(
			LogAGX, Error,
			TEXT("Tried to add Terrain '%s' that does not have a native to Simulation."),
			*MovableTerrain.GetName());
		return;
	}

	bool result = GetNative()->Add(*MovableTerrain.GetNative());

	if (!result)
	{
		UE_LOG(
			LogAGX, Error,
			TEXT("Failed to add '%s' to Simulation. FSimulationBarrier::Add returned "
				 "false. The Log category AGXDynamicsLog may contain more information about "
				 "the failure."),
			*MovableTerrain.GetName());
	}
}

bool UAGX_Simulation::Add(UAGX_TireComponent& Tire)
{
	EnsureStepperCreated();
	return AGX_Simulation_helpers::Add(*this, Tire);
}

bool UAGX_Simulation::Add(UAGX_TrackComponent& Track)
{
	EnsureStepperCreated();
	return AGX_Simulation_helpers::Add(*this, Track);
}

bool UAGX_Simulation::Add(UAGX_WireComponent& Wire)
{
	EnsureStepperCreated();
	return AGX_Simulation_helpers::Add(*this, Wire);
}

bool UAGX_Simulation::Remove(UAGX_CableComponent& Cable)
{
	EnsureStepperCreated();
	return AGX_Simulation_helpers::Remove(*this, Cable);
}

bool UAGX_Simulation::Remove(UAGX_ConstraintComponent& Constraint)
{
	return AGX_Simulation_helpers::Remove(*this, Constraint);
}

bool UAGX_Simulation::Remove(UAGX_ObserverFrameComponent& Frame)
{
	return AGX_Simulation_helpers::Remove(*this, Frame);
}

bool UAGX_Simulation::Remove(UAGX_RigidBodyComponent& Body)
{
	return AGX_Simulation_helpers::Remove(*this, Body);
}

bool UAGX_Simulation::Remove(UAGX_ShapeComponent& Shape)
{
	return AGX_Simulation_helpers::Remove(*this, Shape);
}

bool UAGX_Simulation::Remove(UAGX_ShapeMaterial& Material)
{
	return AGX_Simulation_helpers::RemoveAssetType(*this, Material);
}

bool UAGX_Simulation::Remove(UAGX_ShovelComponent& Shovel)
{
	return AGX_Simulation_helpers::Remove(*this, Shovel);
}

bool UAGX_Simulation::Remove(UAGX_SteeringComponent& Steering)
{
	return AGX_Simulation_helpers::Remove(*this, Steering);
}

bool UAGX_Simulation::Remove(UAGX_StaticMeshComponent& Body)
{
	return AGX_Simulation_helpers::Remove(*this, Body);
}

bool UAGX_Simulation::Remove(AAGX_Terrain& Terrain)
{
	if (!HasNative())
	{
		UE_LOG(
			LogAGX, Warning,
			TEXT("Tried to remove Terrain '%s' from a Simulation that does not have a "
				 "native."),
			*Terrain.GetName());
		return false;
	}

	if (!Terrain.HasNative())
	{
		UE_LOG(
			LogAGX, Warning,
			TEXT("Tried to remove Terrain '%s' from Simulation but the Terrain does "
				 "not have a native."),
			*Terrain.GetName());
		return false;
	}

	const bool Result = [this, &Terrain]()
	{
		if (Terrain.bEnableTerrainPaging)
			return GetNative()->Remove(*Terrain.GetNativeTerrainPager());
		else
			return GetNative()->Remove(*Terrain.GetNative());
	}();

	return Result;
}

bool UAGX_Simulation::Remove(UAGX_TerrainWheelComponent& Wheel)
{
	return AGX_Simulation_helpers::Remove(*this, Wheel);
}

void UAGX_Simulation::Remove(UAGX_MovableTerrainComponent& MovableTerrain)
{
	if (!HasNative())
	{
		UE_LOG(
			LogAGX, Error,
			TEXT("Tried to remove Terrain '%s' from a Simulation that does not have a "
				 "native."),
			*MovableTerrain.GetName());
		return;
	}

	if (!MovableTerrain.HasNative())
	{
		UE_LOG(
			LogAGX, Error,
			TEXT("Tried to remove Terrain '%s' from Simulation but the Terrain does "
				 "not have a native."),
			*MovableTerrain.GetName());
		return;
	}

	const bool Result = GetNative()->Remove(*MovableTerrain.GetNative());

	if (!Result)
	{
		UE_LOG(
			LogAGX, Error,
			TEXT("Tried to remove Terrain '%s' from Simulation but "
				 "FSimulationBarrier::Remove returned false. The Log category AGXDynamicsLog may "
				 "contain more information about the failure."),
			*MovableTerrain.GetName());
	}
}

bool UAGX_Simulation::Remove(UAGX_TireComponent& Tire)
{
	return AGX_Simulation_helpers::Remove(*this, Tire);
}

bool UAGX_Simulation::Remove(UAGX_TrackComponent& Track)
{
	return AGX_Simulation_helpers::Remove(*this, Track);
}

bool UAGX_Simulation::Remove(UAGX_WireComponent& Wire)
{
	return AGX_Simulation_helpers::Remove(*this, Wire);
}

void UAGX_Simulation::Register(UAGX_ContactMaterial& Material)
{
	EnsureStepperCreated();

	if (!HasNative())
	{
		UE_LOG(
			LogAGX, Warning,
			TEXT("Tried to register Contact Material '%s' to Simulation that does not have a "
				 "native."),
			*Material.GetName());
		return;
	}

	if (!Material.HasNative())
	{
		UE_LOG(
			LogAGX, Warning,
			TEXT("Tried to register Contact Material '%s' to Simulation but the Contact Material "
				 "does not have a native."),
			*Material.GetName());
		return;
	}

	const int32 Count = ++ContactMaterials.FindOrAdd(&Material);
	check(Count > 0);

	// When the count goes from 0 to 1, we add the Contact Material to the Simulation.
	if (Count == 1)
	{
		if (!GetNative()->Add(*Material.GetNative()))
		{
			UE_LOG(
				LogAGX, Warning,
				TEXT("Tried to add Contact Material '%s' to Simulation but FSimulationBarrier::Add "
					 "returned false. The Log category AGXDynamicsLog may contain more information "
					 "about the failure."),
				*Material.GetName());
		}
	}
}

void UAGX_Simulation::Unregister(UAGX_ContactMaterial& Material)
{
	if (!HasNative())
	{
		UE_LOG(
			LogAGX, Warning,
			TEXT("Tried to unregister Contact Material '%s' from Simulation that does not have a "
				 "native."),
			*Material.GetName());
		return;
	}

	if (!Material.HasNative())
	{
		UE_LOG(
			LogAGX, Warning,
			TEXT("Tried to unregister Contact Material '%s' from Simulation but the Contact "
				 "Material does not have a native."),
			*Material.GetName());
		return;
	}

	if (!ContactMaterials.Contains(&Material) || ContactMaterials[&Material] <= 0)
	{
		UE_LOG(
			LogAGX, Warning,
			TEXT("Tried to unregister Contact Material '%s' from Simulation but the Contact "
				 "Material has not been registered."),
			*Material.GetName());
		return;
	}

	const int32 Count = --ContactMaterials[&Material];
	check(Count >= 0);

	// When the count goes down to 0, we remove the Contact Material from the Simulation.
	if (Count == 0)
	{
		if (!GetNative()->Remove(*Material.GetNative()))
		{
			UE_LOG(
				LogAGX, Warning,
				TEXT("Tried to remove Contact Material '%s' from Simulation but "
					 "FSimulationBarrier::Remove "
					 "returned false. The Log category AGXDynamicsLog may contain more information "
					 "about the failure."),
				*Material.GetName());
		}
	}
}

void UAGX_Simulation::SetEnableCollisionGroupPair(
	const FName& Group1, const FName& Group2, bool CanCollide)
{
	EnsureStepperCreated();
	NativeBarrier.SetEnableCollisionGroupPair(Group1, Group2, CanCollide);
}

void UAGX_Simulation::SetEnableCollision(
	UAGX_RigidBodyComponent& Body1, UAGX_RigidBodyComponent& Body2, bool Enable)
{
	if (!Body1.HasNative() || !Body2.HasNative())
	{
		UE_LOG(
			LogAGX, Warning,
			TEXT("UAGX_Simulation::SetEnableCollision was given at least one Rigid Body without a "
				 "Native. The "
				 "operation will not be executed. Note that this function should only be called "
				 "during Play. Passed Rigid Bodies was: '%s' and '%s'."),
			*Body1.GetName(), *Body2.GetName());
		return;
	}

	FSimulationBarrier::SetEnableCollision(*Body1.GetNative(), *Body2.GetNative(), Enable);
}

TArray<FAGX_ShapeContact> UAGX_Simulation::GetShapeContacts() const
{
	if (!HasNative())
		return TArray<FAGX_ShapeContact>();

	TArray<FShapeContactBarrier> Barriers = NativeBarrier.GetShapeContacts();
	TArray<FAGX_ShapeContact> ShapeContacts;
	ShapeContacts.Reserve(Barriers.Num());
	for (FShapeContactBarrier& Barrier : Barriers)
	{
		ShapeContacts.Emplace(std::move(Barrier));
	}
	return ShapeContacts;
}

void UAGX_Simulation::Internal_EnableThreadTimeline()
{
	if (!HasNative())
		return;

	NativeBarrier.EnableThreadTimeline();
}

bool UAGX_Simulation::Internal_DisableThreadTimeline(const FString& FileType)
{
	if (!HasNative())
		return false;

	return NativeBarrier.DisableThreadTimeline(FileType);
}

void UAGX_Simulation::SetEnableContactWarmstarting(bool bEnable)
{
	bContactWarmstarting = bEnable;
	if (HasNative())
	{
		NativeBarrier.SetEnableContactWarmstarting(bEnable);
	}
}

bool UAGX_Simulation::GetEnableContactWarmstarting() const
{
	if (HasNative())
	{
		return NativeBarrier.GetEnableContactWarmstarting();
	}
	else
	{
		return bContactWarmstarting;
	}
}

void UAGX_Simulation::SetNumPpgsIterations(int32 NumIterations)
{
	NumPpgsIterations = NumIterations;
	if (HasNative())
	{
		NativeBarrier.SetNumPpgsIterations(NumIterations);
	}
}

int32 UAGX_Simulation::GetNumPpgsIterations()
{
	if (HasNative())
	{
		check(NumPpgsIterations == NativeBarrier.GetNumPpgsIterations());
	}
	return NumPpgsIterations;
}

void UAGX_Simulation::SetEnableAMOR(bool bEnable)
{
	bEnableAMOR = bEnable;
	if (HasNative())
	{
		NativeBarrier.SetEnableAMOR(bEnable);
	}
}

bool UAGX_Simulation::GetEnableAMOR()
{
	if (HasNative())
	{
		return NativeBarrier.GetEnableAMOR();
	}

	return bEnableAMOR;
}

void UAGX_Simulation::Initialize(FSubsystemCollectionBase& Collection)
{
	Super::Initialize(Collection);

	// ROS2 Components can create publishers and subscribers without a native physics Simulation.
	// Select the backend here, before Play begins, rather than waiting for CreateNative.
	AGX_ROS2Utilities::SetBackend(ROS2Backend);
}

void UAGX_Simulation::Deinitialize()
{
	using namespace AGX_Simulation_helpers;

	// Explicitly close any asset editors that may be open.
	// This fixes a crash where if any asset instances have an editor opened for them,
	// the Unreal Editor would crash on Stop.
	//
	// WITH_EDITOR being true does not guarantee that GEditor will be available. It is not, for
	// example, when running a Play In Editor session with Standalone Game since that launches a
	// new process for the game without the editor.
#if WITH_EDITOR
	if (GEditor != nullptr)
	{
		CloseInstancedAssetEditors<UAGX_ContactMaterial>();
		CloseInstancedAssetEditors<UAGX_TerrainMaterial>();
		CloseInstancedAssetEditors<UAGX_ShapeMaterial>();

		CloseInstancedAssetEditors<UAGX_ConstraintMergeSplitThresholds>();
		CloseInstancedAssetEditors<UAGX_ShapeContactMergeSplitThresholds>();
		CloseInstancedAssetEditors<UAGX_WireMergeSplitThresholds>();

		CloseInstancedAssetEditors<UAGX_TrackInternalMergeProperties>();
		CloseInstancedAssetEditors<UAGX_TrackProperties>();

		CloseInstancedAssetEditors<UAGX_ShovelProperties>();
		CloseInstancedAssetEditors<UAGX_SteeringParameters>();
		CloseInstancedAssetEditors<UAGX_TerrainWheelSettings>();
	}
#endif

	if (DebuggerBarrier.HasNative())
		StopWebDebugging();

	Super::Deinitialize();
	if (HasNative())
		ReleaseNative();
}

#if WITH_EDITOR

void UAGX_Simulation::PostInitProperties()
{
	Super::PostInitProperties();
	InitPropertyDispatcher();
}

void UAGX_Simulation::PostEditChangeChainProperty(FPropertyChangedChainEvent& Event)
{
	FAGX_PropertyChangedDispatcher<ThisClass>::Get().Trigger(Event);
	Super::PostEditChangeChainProperty(Event);
}

void UAGX_Simulation::InitPropertyDispatcher()
{
	FAGX_PropertyChangedDispatcher<ThisClass>& PropertyDispatcher =
		FAGX_PropertyChangedDispatcher<ThisClass>::Get();
	if (PropertyDispatcher.IsInitialized())
	{
		return;
	}

	PropertyDispatcher.Add(
		GET_MEMBER_NAME_CHECKED(ThisClass, bContactWarmstarting),
		[](ThisClass* This) { This->SetEnableContactWarmstarting(This->bContactWarmstarting); });

	PropertyDispatcher.Add(
		GET_MEMBER_NAME_CHECKED(ThisClass, bOverrideDynamicWireContacts),
		[](ThisClass* This)
		{
			if (This->bOverrideDynamicWireContacts)
			{
				UAGX_WireController::Get()->SetDynamicWireContactsGloballyEnabled(
					This->bEnableDynamicWireContacts);
			}
		});

	PropertyDispatcher.Add(
		GET_MEMBER_NAME_CHECKED(ThisClass, bEnableDynamicWireContacts),
		[](ThisClass* This)
		{
			if (This->bOverrideDynamicWireContacts)
			{
				UAGX_WireController::Get()->SetDynamicWireContactsGloballyEnabled(
					This->bEnableDynamicWireContacts);
			}
		});

	PropertyDispatcher.Add(
		GET_MEMBER_NAME_CHECKED(UAGX_Simulation, bEnableAMOR),
		[](ThisClass* This) { This->SetEnableAMOR(This->bEnableAMOR); });

	PropertyDispatcher.Add(
		GET_MEMBER_NAME_CHECKED(ThisClass, NumThreads),
		[](ThisClass* This) { This->SetNumThreads(This->NumThreads); });
}
#endif

void UAGX_Simulation::CreateNative()
{
	check(!HasNative());
	EnsureValidLicense();

	NativeBarrier.AllocateNative();
	check(HasNative()); /// \todo Consider better error handling.

	NativeBarrier.SetTimeStep(TimeStep);

	NativeBarrier.SetEnableContactWarmstarting(bContactWarmstarting);

	if (bOverrideDynamicWireContacts)
	{
		UAGX_WireController::Get()->SetDynamicWireContactsGloballyEnabled(
			bEnableDynamicWireContacts);
	}

	if (bOverridePPGSIterations)
	{
		if (NumPpgsIterations < 1)
		{
			UE_LOG(
				LogAGX, Warning,
				TEXT(
					"Clamping the number of PPGS solver iterations from %d to 1. Set the number of "
					"iterations to a positive value in Project Settings > Plugins > AGX Dynamics > "
					"Solver."),
				NumPpgsIterations);
			NumPpgsIterations = 1;
		}
		NativeBarrier.SetNumPpgsIterations(NumPpgsIterations);

		// Note that AGX Dynamics' Terrain can change the number of PPGS iterations. AAGX_Terrain
		// is responsible for restoring it to the value we set here.
	}
	else
	{
		// The user has requested that we use the default number of PPGS solver iterations. Update
		// the setting to reflect the actual value set by AGX Dynamics. This will not change the
		// plugin settings since 'this' is now the in-game instance, not the CDO.
		//
		// Q: Is this really necessary? GetNumPpgsIterations will ask the Native for the AGX
		// Dynamics state so why do we need to update the property as well?
		NumPpgsIterations = NativeBarrier.GetNumPpgsIterations();
	}

	if (bOverrideNumThreads)
	{
		NativeBarrier.SetNumThreads(NumThreads);
	}

	SetGravity();
	NativeBarrier.SetStatisticsEnabled(bEnableStatistics);
	NativeBarrier.SetEnableAMOR(bEnableAMOR);

	SetGlobalNativeMergeSplitThresholds();

	if (DebuggingMode == EAGX_DebuggingMode::RemoteDebugger)
	{
		NativeBarrier.EnableRemoteDebugging(DebuggingPort);
	}
	else if (DebuggingMode == EAGX_DebuggingMode::WebDebugger)
	{
		StartWebDebugging(bOpenWebDebuggerViewInBrowserOnPlay);
	}

	if (bEnableGlobalContactEventListener)
	{
		CreateContactEventListener(
			NativeBarrier, [this](double TimeStamp, FShapeContactBarrier& Contact)
			{ return ImpactCallback(TimeStamp, Contact); },
			[this](double TimeStamp, FShapeContactBarrier& Contact)
			{ return ContactCallback(TimeStamp, Contact); },
			[this](double TimeStamp, FAnyShapeBarrier& FirstShape, FAnyShapeBarrier& SecondShape)
			{ return SeparationCallback(TimeStamp, FirstShape, SecondShape); });
	}
}

void UAGX_Simulation::OnLevelTransition()
{
	// During a level transition, Deinitialize will not be called. Instead we should release our
	// Native so that a new one can be created and setup during BeginPlay in the next level.
	if (!HasNative())
		return;

	ReleaseNative();
}

bool UAGX_Simulation::WriteAGXArchive(const FString& Filename) const
{
	if (!HasNative())
	{
		/// \todo Can we create a temporary Simulation, instantiate all the AGX
		/// Dynamics objects there, store, and then throw everything away?
		UE_LOG(
			LogAGX, Warning, TEXT("No simulation available, cannot store AGX Dynamics archive."));
		return false;
	}

	return NativeBarrier.WriteAGXArchive(Filename);
}

bool UAGX_Simulation::HasNative() const
{
	return NativeBarrier.HasNative();
}

FSimulationBarrier* UAGX_Simulation::GetNative()
{
	if (!HasNative())
	{
		return nullptr;
	}

	return &NativeBarrier;
}

const FSimulationBarrier* UAGX_Simulation::GetNative() const
{
	if (!HasNative())
	{
		return nullptr;
	}

	return &NativeBarrier;
}

namespace AGX_Simulation_helpers
{
	void WriteInitialStateArchive(const FString& ExportPath, UAGX_Simulation& Simulation)
	{
		if (ExportPath.IsEmpty())
		{
			// No path specified, default to ProjectUserDir.
			WriteInitialStateArchive(FPaths::ProjectUserDir(), Simulation);
		}
		else if (FPaths::DirectoryExists(ExportPath))
		{
			// Exporting to a directory. Name archive based on current level.
			FString LevelName = UGameplayStatics::GetCurrentLevelName(&Simulation);
			if (LevelName.IsEmpty())
			{
				LevelName = TEXT("InitialState");
			}
			FString FileName = LevelName + TEXT(".agx");
			WriteInitialStateArchive(FPaths::Combine(ExportPath, FileName), Simulation);
		}
		else
		{
			// Exporting to a file. Must be a valid AGX Dynamics archive name.
			if (!(ExportPath.EndsWith(".agx") || ExportPath.EndsWith(".aagx")))
			{
				UE_LOG(
					LogAGX, Warning,
					TEXT("Cannot export initial state to archive: Export path '%s' does not "
						 "specify a "
						 "'.agx' or '.aagx' path."),
					*ExportPath);
				return;
			}

			if (!FPaths::DirectoryExists(FPaths::GetPath(ExportPath)))
			{
				UE_LOG(
					LogAGX, Warning,
					TEXT("Cannot export initial state to archive: The directory for Export path "
						 "'%s' does not exist."),
					*ExportPath);
				return;
			}

			FString FullPath = FPaths::ConvertRelativePathToFull(ExportPath);
			Simulation.WriteAGXArchive(FullPath);
		}
	}

	void ReportStepStatistics(const FAGX_Statistics& Statistics)
	{
		// These are the same lines repeated over and over with some rather long
		// names here and there. I find such lines easier to read when colun
		// aligned even when the lines get long.
		//
		// clang-format off

		// Statistics reported by Simulation. The 'Unaccounted' one is 'StepForwardTime' minus all
		// other times reported by Simulation. So it is basically 'Simulation.self', all the little
		// things Simulation does that doesn't have a timer around it.
		SET_FLOAT_STAT(STAT_AGXD_SimStepForward_STEP,                       Statistics.Sim_StepForwardTime);
		float Unaccounted = Statistics.Sim_StepForwardTime;
		SET_FLOAT_STAT(STAT_AGXD_SimPreCollide_STEP,                        Statistics.Sim_PreCollideEventTime);
		Unaccounted -= Statistics.Sim_PreCollideEventTime;
		SET_FLOAT_STAT(STAT_AGXD_SimCollisionDetection_STEP,                Statistics.Sim_CollisionDetectionTime);
		Unaccounted -= Statistics.Sim_CollisionDetectionTime;
		SET_FLOAT_STAT(STAT_AGXD_SimContactSeparationEvents_STEP,           Statistics.Sim_TriggeringContactSeparationEventsTime);
		Unaccounted -= Statistics.Sim_TriggeringContactSeparationEventsTime;
		SET_FLOAT_STAT(STAT_AGXD_SimContactEvents_STEP,                     Statistics.Sim_TriggeringContactEventsTime);
		Unaccounted -= Statistics.Sim_TriggeringContactEventsTime;
		SET_FLOAT_STAT(STAT_AGXD_SimContactReduction_STEP,                  Statistics.Sim_ContactReductionTime);
		Unaccounted -= Statistics.Sim_ContactReductionTime;
		SET_FLOAT_STAT(STAT_AGXD_SimCullingContacts_STEP,                   Statistics.Sim_CullingContactsTime);
		Unaccounted -= Statistics.Sim_CullingContactsTime;
		SET_FLOAT_STAT(STAT_AGXD_SimCommittingRemovedContacts_STEP,         Statistics.Sim_CommittingRemovedContactsTime);
		Unaccounted -= Statistics.Sim_CommittingRemovedContactsTime;
		SET_FLOAT_STAT(STAT_AGXD_SimPreStep_STEP,                           Statistics.Sim_PreStepEventTime);
		Unaccounted -= Statistics.Sim_PreStepEventTime;
		SET_FLOAT_STAT(STAT_AGXD_SimDynamicsSystem_STEP,                    Statistics.Sim_DynamicsSystemTime);
		Unaccounted -= Statistics.Sim_DynamicsSystemTime;
		SET_FLOAT_STAT(STAT_AGXD_SimPostStep_STEP,                          Statistics.Sim_PostStepTime);
		Unaccounted -= Statistics.Sim_PostStepTime;
		SET_FLOAT_STAT(STAT_AGXD_SimLastStep_STEP,                          Statistics.Sim_LastStepTime);
		Unaccounted -= Statistics.Sim_LastStepTime;
		SET_FLOAT_STAT(STAT_AGXD_SimUnaccounted_STEP,                       Unaccounted);

		// Update Render Manager and Inter-Step are special in the sense that they are reported by
		// Simulation but they are not between the start and stop of the main step timer, so they
		// should not be included in 'Unaccounted'.
		SET_FLOAT_STAT(STAT_AGXD_SimUpdateRenderManager_STEP,               Statistics.Sim_UpdateRenderManagerTime);
		SET_FLOAT_STAT(STAT_AGXD_SimInterStep_STEP,                         Statistics.Sim_InterStepTime);

		// Statistics reported by Space.
		SET_FLOAT_STAT(STAT_AGXD_SpaceUpdate_STEP,                          Statistics.Space_UpdateTime);
		SET_FLOAT_STAT(STAT_AGXD_SpaceBroadPhase_STEP,                      Statistics.Space_BroadPhaseTime);
		SET_FLOAT_STAT(STAT_AGXD_SpaceNarrowPhase_STEP,                     Statistics.Space_NarrowPhaseTime);
		SET_FLOAT_STAT(STAT_AGXD_SpaceSyncBounds_STEP,                      Statistics.Space_SyncBoundsTime);
		SET_FLOAT_STAT(STAT_AGXD_SpaceSyncTransforms_STEP,                  Statistics.Space_SyncTransformsTime);

		// Statistics reported by Dynamics System.
		SET_FLOAT_STAT(STAT_AGXD_DynSysUpdate_STEP,                         Statistics.DynSys_UpdateTime);
		SET_FLOAT_STAT(STAT_AGXD_DynSysSolver_STEP,                         Statistics.DynSys_SolverTime);
		SET_FLOAT_STAT(STAT_AGXD_DynSysSabreFactoring_STEP,                 Statistics.DynSys_SabreFactoringTime);
		SET_FLOAT_STAT(STAT_AGXD_DynSysSabreSolve_STEP,                     Statistics.DynSys_SabreSolveTime);

		// Counters.
		SET_DWORD_STAT(STAT_AGXD_SimNumParticles,                           Statistics.Sim_NumParticles);
		SET_DWORD_STAT(STAT_AGXD_SimNumContactsRemoved,                     Statistics.Sim_NumContactsRemoved);
		SET_DWORD_STAT(STAT_AGXD_SimNumWarmStartedParticleParticleContacts, Statistics.Sim_NumWarmStartedParticleParticleContacts);
		SET_DWORD_STAT(STAT_AGXD_SimNumWarmStartedShapeParticleContacts,    Statistics.Sim_NumWarmStartedParticleShapeContacts);
		SET_DWORD_STAT(STAT_AGXD_DynSysNumEnabledRigidBodies,               Statistics.DynSys_NumEnabledRigidBodies);
		SET_DWORD_STAT(STAT_AGXD_DynSysNumBinaryConstraints,                Statistics.DynSys_NumBinaryConstraints);
		SET_DWORD_STAT(STAT_AGXD_DynSysNumMultiBodyConstraints,             Statistics.DynSys_NumMultiBodyConstraints);
		SET_DWORD_STAT(STAT_AGXD_DynSysNumContactConstraints,               Statistics.DynSys_NumContactConstraints);
		SET_DWORD_STAT(STAT_AGXD_DynSysNumSolveIslands,                     Statistics.DynSys_NumSolveIslands);
		SET_DWORD_STAT(STAT_AGXD_SpaceNumShapes,                            Statistics.Space_NumShapes);
		SET_DWORD_STAT(STAT_AGXD_SpaceNumShapeShapeContactPoints,           Statistics.Space_NumShapeShapeContactPoints);
		SET_DWORD_STAT(STAT_AGXD_SpaceNumShapeShapeContacts,                Statistics.Space_NumShapeShapeContacts);
		SET_DWORD_STAT(STAT_AGXD_SpaceNumParticleParticleContacts,          Statistics.Space_NumParticleParticleContacts);
		SET_DWORD_STAT(STAT_AGXD_SpaceNumShapeParticleContacts,             Statistics.Space_NumShapeParticleContacts);
		SET_DWORD_STAT(STAT_AGXD_SpaceNumNarrowPhaseTests,                  Statistics.Space_NumNarrowPhaseTests);

		// clang-format on
	}

	void AccumulateFrameStatistics(const FAGX_Statistics& Statistics)
	{
		// These are the same lines repeated over and over with some rather long
		// names here and there. I find such lines easier to read when colun
		// aligned even when the lines get long.
		//
		// clang-format off

		// Statistics reported by Simulation. The 'Unaccounted' one is 'StepForwardTime' minus all
		// other times reported by Simulation. So it is basically 'Simulation.self', all the little
		// things Simulation does that doesn't have a timer around it.
		INC_FLOAT_STAT_BY(STAT_AGXD_SimStepForward_FRAME,                   Statistics.Sim_StepForwardTime);
		float Unaccounted = Statistics.Sim_StepForwardTime;
		INC_FLOAT_STAT_BY(STAT_AGXD_SimPreCollide_FRAME,                    Statistics.Sim_PreCollideEventTime);
		Unaccounted -= Statistics.Sim_PreCollideEventTime;
		INC_FLOAT_STAT_BY(STAT_AGXD_SimCollisionDetection_FRAME,            Statistics.Sim_CollisionDetectionTime);
		Unaccounted -= Statistics.Sim_CollisionDetectionTime;
		INC_FLOAT_STAT_BY(STAT_AGXD_SimContactSeparationEvents_FRAME,       Statistics.Sim_TriggeringContactSeparationEventsTime);
		Unaccounted -= Statistics.Sim_TriggeringContactSeparationEventsTime;
		INC_FLOAT_STAT_BY(STAT_AGXD_SimContactEvents_FRAME,                 Statistics.Sim_TriggeringContactEventsTime);
		Unaccounted -= Statistics.Sim_TriggeringContactEventsTime;
		INC_FLOAT_STAT_BY(STAT_AGXD_SimContactReduction_FRAME,              Statistics.Sim_ContactReductionTime);
		Unaccounted -= Statistics.Sim_ContactReductionTime;
		INC_FLOAT_STAT_BY(STAT_AGXD_SimCullingContacts_FRAME,               Statistics.Sim_CullingContactsTime);
		Unaccounted -= Statistics.Sim_CullingContactsTime;
		INC_FLOAT_STAT_BY(STAT_AGXD_SimCommittingRemovedContacts_FRAME,     Statistics.Sim_CommittingRemovedContactsTime);
		Unaccounted -= Statistics.Sim_CommittingRemovedContactsTime;
		INC_FLOAT_STAT_BY(STAT_AGXD_SimPreStep_FRAME,                       Statistics.Sim_PreStepEventTime);
		Unaccounted -= Statistics.Sim_PreStepEventTime;
		INC_FLOAT_STAT_BY(STAT_AGXD_SimDynamicsSystem_FRAME,                Statistics.Sim_DynamicsSystemTime);
		Unaccounted -= Statistics.Sim_DynamicsSystemTime;
		INC_FLOAT_STAT_BY(STAT_AGXD_SimPostStep_FRAME,                      Statistics.Sim_PostStepTime);
		Unaccounted -= Statistics.Sim_PostStepTime;
		INC_FLOAT_STAT_BY(STAT_AGXD_SimLastStep_FRAME,                      Statistics.Sim_LastStepTime);
		Unaccounted -= Statistics.Sim_LastStepTime;
		INC_FLOAT_STAT_BY(STAT_AGXD_SimUnaccounted_FRAME, Unaccounted);

		// Update Render Manager and Inter-Step are special in the sense that they are reported by
		// Simulation but they are not between the start and stop of the main step timer, so they
		// should not be included in 'Unaccounted'.
		INC_FLOAT_STAT_BY(STAT_AGXD_SimUpdateRenderManager_FRAME,           Statistics.Sim_UpdateRenderManagerTime);
		INC_FLOAT_STAT_BY(STAT_AGXD_SimInterStep_FRAME,                     Statistics.Sim_InterStepTime);

		// Statistics reported by Space.
		INC_FLOAT_STAT_BY(STAT_AGXD_SpaceUpdate_FRAME,                      Statistics.Space_UpdateTime);
		INC_FLOAT_STAT_BY(STAT_AGXD_SpaceBroadPhase_FRAME,                  Statistics.Space_BroadPhaseTime);
		INC_FLOAT_STAT_BY(STAT_AGXD_SpaceNarrowPhase_FRAME,                 Statistics.Space_NarrowPhaseTime);
		INC_FLOAT_STAT_BY(STAT_AGXD_SpaceSyncBounds_FRAME,                  Statistics.Space_SyncBoundsTime);
		INC_FLOAT_STAT_BY(STAT_AGXD_SpaceSyncTransforms_FRAME,              Statistics.Space_SyncTransformsTime);

		// Statistics reported by Dynamics System.
		INC_FLOAT_STAT_BY(STAT_AGXD_DynSysUpdate_FRAME,                     Statistics.DynSys_UpdateTime);
		INC_FLOAT_STAT_BY(STAT_AGXD_DynSysSolver_FRAME,                     Statistics.DynSys_SolverTime);
		INC_FLOAT_STAT_BY(STAT_AGXD_DynSysSabreFactoring_FRAME,             Statistics.DynSys_SabreFactoringTime);
		INC_FLOAT_STAT_BY(STAT_AGXD_DynSysSabreSolve_FRAME,                 Statistics.DynSys_SabreSolveTime);

		// Counters should not be incremented every step, only once per frame.

		// clang-format on
	}
}

void UAGX_Simulation::Step(double DeltaTime)
{
	using namespace AGX_Simulation_helpers;
#if WITH_EDITORONLY_DATA
	if (bExportInitialState)
	{
		// Is there a suitable callback we can use instead of checking before every step?
		bExportInitialState = false;
		WriteInitialStateArchive(ExportPath, *this);
	}
#endif

	const uint64 StartCycle = FPlatformTime::Cycles64();
	TRACE_CPUPROFILER_EVENT_SCOPE(TEXT("AGXUnreal:UAGX_Simulation::Step"));
	int32 NumSteps = 0;
	switch (StepMode)
	{
		case SmCatchUpImmediately:
			NumSteps = StepCatchUpImmediately(DeltaTime);
			break;
		case SmCatchUpOverTime:
			NumSteps = StepCatchUpOverTime(DeltaTime);
			break;
		case SmCatchUpOverTimeCapped:
			NumSteps = StepCatchUpOverTimeCapped(DeltaTime);
			break;
		case SmDropImmediately:
			NumSteps = StepDropImmediately(DeltaTime);
			break;
		case SmNone:
			NumSteps = 0;
			break;
		default:
			UE_LOG(
				LogAGX, Error, TEXT("Unknown step mode: %d"),
				static_cast<int32>(StepMode.GetValue()));
	}

	SET_DWORD_STAT(STAT_AGXU_NumSteps, NumSteps);

	// Unreal Engine will zero the stat counters every frame. If we can run the game loop faster
	// than the step-forward time then some frames won't do any stepping. That is, the above switch
	// will be a no-op and run in basically zero time. In those cases we want to report the time it
	// took to step the most recent frame we actually did some stepping in.
	if (NumSteps > 0)
	{
		// We did take a step, the time value is useful.
		const uint64 EndCycle = FPlatformTime::Cycles64();
		const double TotalStepTime = FPlatformTime::ToMilliseconds64(EndCycle - StartCycle);
		SET_FLOAT_STAT(STAT_AGXU_StepTime, TotalStepTime);
		LastTotalStepTime = TotalStepTime;
	}
	else
	{
		// We did not take a step, the time value is nearly zero and not useful.
		SET_FLOAT_STAT(STAT_AGXU_StepTime, LastTotalStepTime);
	}

	// Statistics will always hold the data for most recent Step Forward, so we can always report
	// it. Note that we do not call the frame accumulation version. This means that the frame timers
	// will be zero when no stepping was made. This makes it possible to see that no step was made
	// in a frame.
	if (bEnableStatistics)
	{
		FAGX_Statistics AGXStatistics = GetStatistics();
		ReportStepStatistics(AGXStatistics);
	}

	if (bDrawShapeContacts)
	{
		// The LifeTime argument below is set such that the points will be drawn even during pause.
		// It is somewhat of a hack, but is the best solution known currently without making e.g.
		// a specialized Primitive Component or similar talking to the GPU more directly.
		FAGX_RenderUtilities::DrawContactPoints(
			NativeBarrier.GetShapeContacts(), ShapeContactsSize, DeltaTime * 1.5f, GetWorld());
	}
}

int32 UAGX_Simulation::StepCatchUpImmediately(double DeltaTime)
{
	DeltaTime += LeftoverTime;
	LeftoverTime = 0.0;

	int32 NumSteps = 0;
	while (DeltaTime >= TimeStep)
	{
		PreStep();
		{
			TRACE_CPUPROFILER_EVENT_SCOPE(TEXT("AGXUnreal:Native step"));
			NativeBarrier.Step();
		}
		++NumSteps;
		DeltaTime -= TimeStep;
		PostStep();
	}
	LeftoverTime = DeltaTime;
	return NumSteps;
}

int32 UAGX_Simulation::StepCatchUpOverTime(double DeltaTime)
{
	DeltaTime += LeftoverTime;
	LeftoverTime = 0.0;

	int32 NumSteps = 0;
	// Step up to two times.
	for (int i = 0; i < 2; i++)
	{
		if (DeltaTime >= TimeStep)
		{
			PreStep();
			{
				TRACE_CPUPROFILER_EVENT_SCOPE(TEXT("AGXUnreal:Native step"));
				NativeBarrier.Step();
			}
			++NumSteps;
			DeltaTime -= TimeStep;
			PostStep();
		}
	}

	LeftoverTime = DeltaTime;
	return NumSteps;
}

int32 UAGX_Simulation::StepCatchUpOverTimeCapped(double DeltaTime)
{
	DeltaTime += LeftoverTime;
	LeftoverTime = 0.0;

	int32 NumSteps = 0;
	// Step up to two times.
	for (int i = 0; i < 2; i++)
	{
		if (DeltaTime >= TimeStep)
		{
			PreStep();
			{
				TRACE_CPUPROFILER_EVENT_SCOPE(TEXT("AGXUnreal:Native step"));
				NativeBarrier.Step();
			}
			++NumSteps;
			DeltaTime -= TimeStep;
			PostStep();
		}
	}

	// Cap the LeftoverTime according to the TimeLagCap.
	LeftoverTime = std::min(DeltaTime, TimeLagCap);
	return NumSteps;
}

int32 UAGX_Simulation::StepDropImmediately(double DeltaTime)
{
	DeltaTime += LeftoverTime;
	LeftoverTime = 0.0;

	int32 NumSteps = 0;
	if (DeltaTime >= TimeStep)
	{
		PreStep();
		{
			TRACE_CPUPROFILER_EVENT_SCOPE(TEXT("AGXUnreal:Native step"));
			NativeBarrier.Step();
		}
		++NumSteps;
		DeltaTime -= TimeStep;
		PostStep();
	}

	// Keep LeftoverTime updated in case the information is needed in the future.
	LeftoverTime = DeltaTime;
	return NumSteps;
}

void UAGX_Simulation::StepOnce()
{
	using namespace AGX_Simulation_helpers;
#if WITH_EDITORONLY_DATA
	if (bExportInitialState)
	{
		// Is there a suitable callback we can use instead of checking before every step?
		bExportInitialState = false;
		WriteInitialStateArchive(ExportPath, *this);
	}
#endif

	const uint64 StartCycle = FPlatformTime::Cycles64();
	PreStep();
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(TEXT("AGXUnreal:Native step"));
		NativeBarrier.Step();
	}
	INC_DWORD_STAT(STAT_AGXU_NumSteps);
	const uint64 EndCycle = FPlatformTime::Cycles64();
	const double StepTime = FPlatformTime::ToMilliseconds64(EndCycle - StartCycle);
	INC_FLOAT_STAT_BY(STAT_AGXU_StepTime, StepTime);
	if (bEnableStatistics)
	{
		FAGX_Statistics Statistics = GetStatistics();
		AccumulateFrameStatistics(Statistics);
		// We don't know if there are going to be more steps taken this frame or not, so we report
		// step statistics every time just in case.
		ReportStepStatistics(Statistics);
	}

	const auto SimTime = NativeBarrier.GetTimeStamp();
	PostStepForwardInternal.Broadcast(SimTime);
	PostStepForward.Broadcast(SimTime);
}

double UAGX_Simulation::GetTimeStamp() const
{
	return NativeBarrier.GetTimeStamp();
}

void UAGX_Simulation::SetTimeStamp(double NewTimeStamp)
{
	NativeBarrier.SetTimeStamp(NewTimeStamp);
}

bool UAGX_Simulation::SetPreIntegratePositions(bool Enable)
{
	if (!HasNative())
		return false;

	NativeBarrier.SetPreIntegratePositions(Enable);
	return true;
}

bool UAGX_Simulation::GetPreIntegratePositions() const
{
	if (!HasNative())
	{
		UE_LOG(
			LogAGX, Warning,
			TEXT("GetPreIntegratePositions was called on Simulation that does not have a native."));
		return false;
	}

	return NativeBarrier.GetPreIntegratePositions();
}

UAGX_Simulation* UAGX_Simulation::GetFrom(const UActorComponent* Component)
{
	if (!Component)
	{
		return nullptr;
	}

	return GetFrom(Component->GetOwner());
}

UAGX_Simulation* UAGX_Simulation::GetFrom(const AActor* Actor)
{
	if (!Actor)
	{
		return nullptr;
	}

	UGameInstance* GameInstance = Actor->GetGameInstance();
	if (!GameInstance)
	{
		return nullptr;
	}

	return GetFrom(GameInstance);
}

UAGX_Simulation* UAGX_Simulation::GetFrom(const UWorld* World)
{
	if (!World)
		return nullptr;

	if (World->IsGameWorld())
	{
		return GetFrom(World->GetGameInstance());
	}
	else
	{
		return nullptr;
	}
}

UAGX_Simulation* UAGX_Simulation::GetFrom(const UGameInstance* GameInstance)
{
	if (!GameInstance)
		return nullptr;

	UAGX_Simulation* Sim = GameInstance->GetSubsystem<UAGX_Simulation>();
	if (Sim == nullptr)
		return nullptr;

	if (!Sim->HasNative())
		Sim->CreateNative();

	return Sim;
}

TArray<FShapeContactBarrier> UAGX_Simulation::GetShapeContacts(const FShapeBarrier& Shape) const
{
	if (!HasNative())
	{
		return TArray<FShapeContactBarrier>();
	}

	return NativeBarrier.GetShapeContacts(Shape);
}

#if WITH_EDITOR
bool UAGX_Simulation::CanEditChange(
#if UE_VERSION_OLDER_THAN(4, 25, 0)
	const UProperty* InProperty
#else
	const FProperty* InProperty
#endif
) const
{
	const bool SuperCanEditChange = Super::CanEditChange(InProperty);
	if (!SuperCanEditChange)
		return false;

	// Time Lag Cap should only be editable when step mode SmCatchUpOverTimeCapped is used.
	if (InProperty->GetFName() == GET_MEMBER_NAME_CHECKED(UAGX_Simulation, TimeLagCap))
	{
		return StepMode == SmCatchUpOverTimeCapped;
	}

	return SuperCanEditChange;
}
#endif

void UAGX_Simulation::EnsureStepperCreated()
{
	/// \todo Calling GetWorld() from UAX_Simulation::Initialize returns the wrong
	/// world when running an executable using this plugin. The reason is not clear.
	/// Therefore, the GetWorld()->SpawnActor call is made here, after Initialize has been run.
	if (!Stepper.IsValid())
	{
		Stepper = GetWorld()->SpawnActor<AAGX_Stepper>();
		/// \todo Instead of creating an Actor for Step triggering, one may use
		///       FTickableObjectBase or FTickFunction. It's not clear to me how to
		///       use these other classes.
	}
}

namespace
{
	void InvalidLicenseMessage(const FString& Status)
	{
		FString Message =
			"Invalid AGX Dynamics license. Status: " + Status +
			"\n\nIt will not be possible to run simulations using the AGX "
			"Dynamics for Unreal plugin.\n\nTo get your license, visit us at www.algoryx.com";

		if (!FAGX_Environment::IsSetupEnvRun())
		{
			const FString LicensePath = FAGX_Environment::GetPluginLicenseDirPath();
			Message += "\n\nThe AGX Dynamics license file should be placed in the directory: " +
					   LicensePath;
		}

		FAGX_NotificationUtilities::ShowNotification(Message, SNotificationItem::CS_Fail, 8.f);
	}
}

void UAGX_Simulation::EnsureValidLicense()
{
	FString Status;
	if (FAGX_Environment::GetInstance().EnsureAGXDynamicsLicenseValid(&Status) == false)
	{
		InvalidLicenseMessage(Status);
	}
}

void UAGX_Simulation::SetGravity()
{
	if (!HasNative())
	{
		UE_LOG(LogAGX, Warning, TEXT("SetGravity failed, native object has not been allocated."));
		return;
	}

	switch (GravityModel)
	{
		case EAGX_GravityModel::Uniform:
			NativeBarrier.SetUniformGravity(UniformGravity);
			break;
		case EAGX_GravityModel::Point:
			NativeBarrier.SetPointGravity(PointGravityOrigin, PointGravityMagnitude);
			break;
		default:
			UE_LOG(LogAGX, Error, TEXT("SetGravity failed, unknown GravityModel."));
			break;
	}
}

void UAGX_Simulation::SetGlobalNativeMergeSplitThresholds()
{
	using namespace AGX_Simulation_helpers;
	if (!HasNative())
	{
		return;
	}

	if (auto SC = GetAssetFrom<UAGX_ShapeContactMergeSplitThresholds>(
			GlobalShapeContactMergeSplitThresholds))
	{
		FShapeContactMergeSplitThresholdsBarrier Thresholds =
			NativeBarrier.GetGlobalShapeContactTresholds();
		SC->CopyTo(Thresholds);
	}

	if (auto SC =
			GetAssetFrom<UAGX_ConstraintMergeSplitThresholds>(GlobalConstraintMergeSplitThresholds))
	{
		FConstraintMergeSplitThresholdsBarrier Thresholds =
			NativeBarrier.GetGlobalConstraintTresholds();
		SC->CopyTo(Thresholds);
	}

	if (auto SC = GetAssetFrom<UAGX_WireMergeSplitThresholds>(GlobalWireMergeSplitThresholds))
	{
		FWireMergeSplitThresholdsBarrier Thresholds = NativeBarrier.GetGlobalWireTresholds();
		SC->CopyTo(Thresholds);
	}
}

void UAGX_Simulation::ReleaseNative()
{
	NativeBarrier.SetStatisticsEnabled(false);
	NativeBarrier.ReleaseNative();

	PreStepForward.Clear();
	PreStepForwardInternal.Clear();
	PostStepForward.Clear();
	PostStepForwardInternal.Clear();
}

void UAGX_Simulation::StartWebDebugging(bool OpenViewInBrowser)
{
#if PLATFORM_LINUX
	UE_LOG(LogAGX, Warning, TEXT("WebDebugger is currently not supported on Linux."));
#else
	if (!DebuggerBarrier.HasNative())
		DebuggerBarrier.AllocateNative(WebDebuggerServerPort);

	if (!DebuggerBarrier.IsRunning())
		DebuggerBarrier.Start();

	NativeBarrier.SetEnableWebDebugger(true, DebuggingPort);

	if (OpenViewInBrowser)
	{
		const FString DebuggerPageUrl =
			FString::Printf(TEXT("http://localhost:%d/"), WebDebuggerServerPort);
		FPlatformProcess::LaunchURL(*DebuggerPageUrl, NULL, NULL);
	}
#endif
}

void UAGX_Simulation::StopWebDebugging()
{
	if (!DebuggerBarrier.HasNative())
		return;

	if (DebuggerBarrier.IsRunning())
	{
		DebuggerBarrier.Stop();
		DebuggerBarrier.Join();
	}

	DebuggerBarrier.ReleaseNative();

	if (HasNative())
		NativeBarrier.SetEnableWebDebugger(false, DebuggingPort);
}

bool UAGX_Simulation::IsWebDebuggingActive() const
{
	return DebuggerBarrier.HasNative() && DebuggerBarrier.IsRunning();
}

void UAGX_Simulation::PreStep()
{
	if (!PreStepForward.IsBound() && !PreStepForwardInternal.IsBound())
		return;

	const auto SimTime = NativeBarrier.GetTimeStamp();
	PreStepForward.Broadcast(SimTime);
	PreStepForwardInternal.Broadcast(SimTime);
}

void UAGX_Simulation::PostStep()
{
	if (bEnableStatistics)
	{
		AGX_Simulation_helpers::AccumulateFrameStatistics(GetStatistics());
	}

	if (!PostStepForwardInternal.IsBound() && !PostStepForward.IsBound())
		return;

	const auto SimTime = NativeBarrier.GetTimeStamp();
	PostStepForwardInternal.Broadcast(SimTime);
	PostStepForward.Broadcast(SimTime);
}

EAGX_KeepContactPolicy UAGX_Simulation::ImpactCallback(
	double TimeStamp, FShapeContactBarrier& Contact)
{
	EAGX_KeepContactPolicy Policy {EAGX_KeepContactPolicy::KeepContact};
	FAGX_KeepContactPolicyHandle PolicyHandle {&Policy};
	OnImpact.Broadcast(TimeStamp, FAGX_ShapeContact(Contact), PolicyHandle);
	return Policy;
}

EAGX_KeepContactPolicy UAGX_Simulation::ContactCallback(
	double TimeStamp, FShapeContactBarrier& Contact)
{
	EAGX_KeepContactPolicy Policy {EAGX_KeepContactPolicy::KeepContact};
	FAGX_KeepContactPolicyHandle PolicyHandle {&Policy};
	OnContact.Broadcast(TimeStamp, FAGX_ShapeContact(Contact), PolicyHandle);
	return Policy;
}

namespace AGX_Simulation_helpers
{
	bool IsMatch(UAGX_ShapeComponent* Shape, const FGuid& Guid)
	{
		return Shape != nullptr && Shape->HasNative() &&
			   Shape->GetNative()->GetGeometryGuid() == Guid;
	}

	template <typename UComponent>
	UComponent* FindComponentByGuid(const FGuid& Guid, UWorld& World)
	{
		return FAGX_ObjectUtilities::FindComponentByPredicate<UComponent>(
			World, [&Guid](UComponent* Component) { return IsMatch(Component, Guid); });
	}
}

void UAGX_Simulation::SeparationCallback(
	double TimeStamp, FAnyShapeBarrier& FirstShapeBarrier, FAnyShapeBarrier& SecondShapeBarrier)
{
	using namespace AGX_Simulation_helpers;
	UWorld* World = GetWorld();
	if (World == nullptr)
	{
		UE_LOG(
			LogAGX, Warning,
			TEXT("Contact Event Listener AGX Simulation cannot find Shape Components because it "
				 "does "
				 "not have a world."));
		return;
	}
	UAGX_ShapeComponent* FirstShape =
		FindComponentByGuid<UAGX_ShapeComponent>(FirstShapeBarrier.GetGeometryGuid(), *World);
	UAGX_ShapeComponent* SecondShape =
		FindComponentByGuid<UAGX_ShapeComponent>(SecondShapeBarrier.GetGeometryGuid(), *World);

	// Nullptr First Shape or Second Shape means that AGX Dynamics reported a separation for a
	// Geometry that exists in the simulation but doesn't have an AGX Dynamics for Unreal
	// representation. This could be a segment of a wire or something created by custom game logic
	// implemented in C++. Since there isn't a Component for such Geometries we have no choice but
	// to pass None / nullptr to the delegate. A user who need to be able to process such
	// Geometrires will have to implement its own Contact Event Listener, either by inheriting
	// from agxSDK::ContactEventListener, or by using the callback-based Create Contact Event
	// Listener function in the Barrier module.

	OnSeparation.Broadcast(TimeStamp, FirstShape, SecondShape);
}
