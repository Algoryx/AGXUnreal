// Copyright 2026, Algoryx Simulation AB.

#pragma once

#include "Components/InstancedStaticMeshComponent.h"
#include "Distributed/AGX_DistributedDynamicMeshRegistry.h"

namespace AGX_DynamicMeshPlacement
{
	inline bool GetTransform(
		const UStaticMeshComponent& MeshComponent, int32 InstanceIndex, FTransform& Transform)
	{
		if (InstanceIndex == INDEX_NONE)
		{
			Transform = MeshComponent.GetComponentTransform();
			return true;
		}

		const auto* Instances = Cast<UInstancedStaticMeshComponent>(&MeshComponent);
		return Instances != nullptr &&
			   Instances->GetInstanceTransform(InstanceIndex, Transform, true);
	}

	inline FString GetObjectKey(const UStaticMeshComponent& MeshComponent, int32 InstanceIndex)
	{
		return UAGX_DistributedDynamicMeshRegistry::GetObjectKey(MeshComponent, InstanceIndex);
	}
}
