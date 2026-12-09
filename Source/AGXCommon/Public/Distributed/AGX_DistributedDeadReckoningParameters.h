// Copyright 2026, Algoryx Simulation AB.

#pragma once

// Unreal Engine includes.
#include "CoreMinimal.h"

#include "AGX_DistributedDeadReckoningParameters.generated.h"

/** Client-wide settings for dead reckoning. */
USTRUCT(BlueprintType)
struct AGXCOMMON_API FAGX_DistributedDeadReckoningParameters
{
	GENERATED_BODY()

	/**
	 * Maximum interval between state publications, in simulation time [s].
	 * Zero publishes state every simulation step.
	 */
	UPROPERTY(
		EditAnywhere, BlueprintReadOnly, Category = "AGX Distributed", meta = (ClampMin = "0.0"))
	double MaxSendInterval {2.0};

	/** Maximum position prediction error before publishing a correction [cm]. */
	UPROPERTY(
		EditAnywhere, BlueprintReadOnly, Category = "AGX Distributed", meta = (ClampMin = "0.0"))
	double PositionErrorThreshold {10.0};

	/** Maximum rotation prediction error before publishing a correction [deg]. */
	UPROPERTY(
		EditAnywhere, BlueprintReadOnly, Category = "AGX Distributed", meta = (ClampMin = "0.0"))
	double RotationErrorThreshold {FMath::RadiansToDegrees(0.02)};

	/** Maximum linear velocity change since the last state publication [cm/s]. */
	UPROPERTY(
		EditAnywhere, BlueprintReadOnly, Category = "AGX Distributed", meta = (ClampMin = "0.0"))
	double VelocityErrorThreshold {10.0};

	/** Maximum angular velocity change since the last state publication [deg/s]. */
	UPROPERTY(
		EditAnywhere, BlueprintReadOnly, Category = "AGX Distributed", meta = (ClampMin = "0.0"))
	double AngularVelocityErrorThreshold {FMath::RadiansToDegrees(0.1)};
};
