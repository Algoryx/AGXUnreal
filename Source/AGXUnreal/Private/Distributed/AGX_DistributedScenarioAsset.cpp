// Copyright 2026, Algoryx Simulation AB.

#include "Distributed/AGX_DistributedScenarioAsset.h"

// AGX Dynamics for Unreal includes.
#include "Distributed/AGX_DistributedDefaultStaticMeshReplacer.h"

FAGX_DistributedStaticMeshSwap::FAGX_DistributedStaticMeshSwap()
	: ActorClass(AAGX_DistributedDefaultStaticMeshReplacer::StaticClass())
{
}

bool UAGX_DistributedScenarioAsset::UsesExternalRepresentation(const FString& AssetPath) const
{
	return DynamicMeshSwaps.ContainsByPredicate(
		[&AssetPath](const FAGX_DistributedDynamicMeshSwap& Swap)
		{
			return Swap.StaticMesh.ToSoftObjectPath().ToString().Equals(
				AssetPath, ESearchCase::CaseSensitive);
		});
}
