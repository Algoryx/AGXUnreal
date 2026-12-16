// Copyright 2026, Algoryx Simulation AB.

#pragma once

// Unreal Engine includes.
#include "CoreMinimal.h"

// Standard library includes.
#include <memory>

struct FLensDistortionRef;

struct AGXUNREALBARRIER_API FLensDistortionBarrier
{
	FLensDistortionBarrier();
	FLensDistortionBarrier(std::shared_ptr<FLensDistortionRef> Native);
	virtual ~FLensDistortionBarrier() = default;

	virtual void AllocateNative() PURE_VIRTUAL(FLensDistortionBarrier::AllocateNative, );

	bool HasNative() const;
	FLensDistortionRef* GetNative();
	const FLensDistortionRef* GetNative() const;
	void ReleaseNative();

	/**
	 * Calculate the distorted point in the normalized projection plane.
	 * Input and output coordinates are dimensionless.
	 * Returns NaN coordinates if the distorted ray cannot be projected onto the plane.
	 */
	FVector2D GetDistortedPoint(const FVector2D& Point) const;

protected:
	std::shared_ptr<FLensDistortionRef> NativeRef;
};
