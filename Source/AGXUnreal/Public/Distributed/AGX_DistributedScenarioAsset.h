// Copyright 2026, Algoryx Simulation AB.

#pragma once

// AGX Dynamics for Unreal includes.
#include "Distributed/AGX_DistributedDeadReckoningParameters.h"

// Unreal Engine includes.
#include "CoreMinimal.h"
#include "Engine/DataAsset.h"

#include "AGX_DistributedScenarioAsset.generated.h"

class AActor;
class UAGX_DistributedAsset;
class UStaticMesh;

USTRUCT(BlueprintType)
struct AGXUNREAL_API FAGX_DistributedPassiveAssetSwap
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Passive Asset Swap")
	TSoftObjectPtr<UStaticMesh> StaticMesh;

	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Passive Asset Swap")
	TSoftClassPtr<AActor> ActorClass;
};

/** Project-authored settings for joining an externally managed AGX Distributed scenario. */
UCLASS(BlueprintType)
class AGXUNREAL_API UAGX_DistributedScenarioAsset : public UDataAsset
{
	GENERATED_BODY()

public:

	/**
	 * Client-wide publication settings applied when this scenario's distributed client is created.
	 * Changes take effect the next time the client is created.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Dead Reckoning")
	FAGX_DistributedDeadReckoningParameters DeadReckoning;

	/** Limit network submissions per world tick to keep large placement sets responsive. */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Spawning", meta = (ClampMin = "1"))
	int32 MaxSpawnRequestsPerTick {32};

	/** Local mappings for all assets this client may receive. Network registration is lazy. */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Assets")
	TArray<TObjectPtr<UAGX_DistributedAsset>> Assets;

	/// Used by AGX_DistributedPassiveAssetSwapComponent in the NatEnv project.
	/// Remove this if that did not pan out.
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Static Asset Swaps")
	TArray<FAGX_DistributedPassiveAssetSwap> StaticAssetSwaps;

	/** Shared namespace for authored placement keys; must agree on all clients. */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Assets")
	FString WorldNamespace {TEXT("Default")};

	/**
	 *	Empty uses AGX Distributed's default discovery. Otherwise connect to this Zenoh endpoint.
	 *
	 *	Format: protocol/hostname:port
	 *
	 *	Example: tcp/localhost:7447
	 */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Connection")
	FString ZenohEndpoint;

	/**
	 * Map from AGX Distributed asset paths, such as MyModel.openplx, to the Blueprint that should
	 * be used when creating instances of each asset.
	 *
	 * Has lower priority than the Assets entries.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Assets")
	TMap<FString, TSoftClassPtr<AActor>> AssetBlueprints;

	/** Legacy mapping for prepopulated catalogs with fixed IDs. Prefer path-based descriptors. */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Assets")
	TMap<int64, TSoftClassPtr<AActor>> AssetBlueprintsById;

	/** Negative disables the automatic possession request after joining. */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Client", meta = (ClampMin = "-1"))
	int64 EntityIdToPossess {-1};

	/** Placeholder for a later WorldManager launcher; ignored by this implementation. */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "World Manager")
	bool bLaunchWorldManager {false};
};
