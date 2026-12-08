// Copyright 2026, Algoryx Simulation AB.

#include "Sensors/LensDistortionBarrier.h"

// AGX Dynamics for Unreal includes.
#include "AGX_Check.h"
#include "BarrierOnly/AGXTypeConversions.h"
#include "Sensors/SensorRef.h"

// AGX Dynamics includes.
#include "BeginAGXIncludes.h"
#include <agx/Vec2.h>
#include <agx/Vec3.h>
#include <agxSensor/LensDistortion.h>
#include "EndAGXIncludes.h"

// Standard library includes.
#include <limits>

FLensDistortionBarrier::FLensDistortionBarrier()
	: NativeRef(std::make_shared<FLensDistortionRef>())
{
}

FLensDistortionBarrier::FLensDistortionBarrier(std::shared_ptr<FLensDistortionRef> Native)
	: NativeRef(std::move(Native))
{
	check(NativeRef);
}

bool FLensDistortionBarrier::HasNative() const
{
	AGX_CHECK(NativeRef != nullptr);
	return NativeRef->Native != nullptr;
}

FLensDistortionRef* FLensDistortionBarrier::GetNative()
{
	check(HasNative());
	return NativeRef.get();
}

const FLensDistortionRef* FLensDistortionBarrier::GetNative() const
{
	check(HasNative());
	return NativeRef.get();
}

void FLensDistortionBarrier::ReleaseNative()
{
	NativeRef->Native = nullptr;
}

FVector2D FLensDistortionBarrier::GetDistortedPoint(const FVector2D& Point) const
{
	check(HasNative());

	// AGX uses +X as the optical axis and (Y / X, Z / X) as image plane coordinates.
	const agx::Vec3 Direction =
		NativeRef->Native->getDistortedDirection(agx::Vec3(1.0, Point.X, Point.Y));
	if (!FMath::IsFinite(Direction.x()) || Direction.x() <= 0.0)
	{
		const double NaN = std::numeric_limits<double>::quiet_NaN();
		return FVector2D(NaN, NaN);
	}

	return Convert(agx::Vec2(Direction.y() / Direction.x(), Direction.z() / Direction.x()));
}
