// Copyright 2026, Algoryx Simulation AB.

#include "Distributed/OpenPLX_DistributedSignalRerouter.h"

// AGX Dynamics for Unreal includes.
#include "AGX_LogCategory.h"
#include "Distributed/AGX_DistributedWorldSubsystem.h"
#include "OpenPLX/OpenPLX_Enums.h"
#include "Utilities/OpenPLX_Utilities.h"

// Unreal Engine includes.
#include "Engine/World.h"

namespace
{
	bool RouteSignal(
		UWorld* World, int64 EntityId, const FOpenPLX_Input& Input,
		const FAGXDistributedSignalValue& Value, EOpenPLX_ValueLayout ExpectedLayout,
		bool bConvertUnits)
	{
		const EOpenPLX_ValueLayout Layout = FOpenPLX_Utilities::GetResolvedValueLayout(Input);
		if (Layout != ExpectedLayout && !(ExpectedLayout == EOpenPLX_ValueLayout::Vector3 &&
										  Layout == EOpenPLX_ValueLayout::RPY))
		{
			UE_LOG(
				LogAGX, Warning,
				TEXT(
					"AGX Distributed: signal '%s' has an incompatible value layout and will not "
					"be forwarded."),
				*Input.Name.ToString());
			return false;
		}

		if (!bConvertUnits)
		{
			UE_LOG(
				LogAGX, Warning,
				TEXT(
					"AGX Distributed: bConvertUnits=false is not allowed for signal '%s'. "
					"Network units and coordinates must follow the AGX Distributed standard. "
					"The signal will not be forwarded."),
				*Input.Name.ToString());
			return false;
		}

		UAGX_DistributedWorldSubsystem* Subsystem =
			World != nullptr ? World->GetSubsystem<UAGX_DistributedWorldSubsystem>() : nullptr;
		return Subsystem != nullptr && Subsystem->IsPossessed(EntityId) &&
			   Subsystem->RouteSignalValue(EntityId, Input, Value);
	}
}

FOpenPLX_DistributedSignalRerouter::FOpenPLX_DistributedSignalRerouter(int64 InEntityId)
	: EntityId(InEntityId)
{
}

bool FOpenPLX_DistributedSignalRerouter::SendReal(
	UWorld* World, const FOpenPLX_Input& Input, double Value, bool bConvertUnits)
{
	return RouteSignal(World, EntityId, Input, Value, EOpenPLX_ValueLayout::Real, bConvertUnits);
}

bool FOpenPLX_DistributedSignalRerouter::SendRangeReal(
	UWorld* World, const FOpenPLX_Input& Input, FVector2D Value, bool bConvertUnits)
{
	return RouteSignal(
		World, EntityId, Input, Value, EOpenPLX_ValueLayout::RangeReal, bConvertUnits);
}

bool FOpenPLX_DistributedSignalRerouter::SendVector2(
	UWorld* World, const FOpenPLX_Input& Input, FVector2D Value, bool bConvertUnits)
{
	return RouteSignal(World, EntityId, Input, Value, EOpenPLX_ValueLayout::Vector2, bConvertUnits);
}

bool FOpenPLX_DistributedSignalRerouter::SendVector(
	UWorld* World, const FOpenPLX_Input& Input, FVector Value, bool bConvertUnits)
{
	return RouteSignal(World, EntityId, Input, Value, EOpenPLX_ValueLayout::Vector3, bConvertUnits);
}

bool FOpenPLX_DistributedSignalRerouter::SendInteger(
	UWorld* World, const FOpenPLX_Input& Input, int64 Value, bool bConvertUnits)
{
	return RouteSignal(World, EntityId, Input, Value, EOpenPLX_ValueLayout::Integer, bConvertUnits);
}

bool FOpenPLX_DistributedSignalRerouter::SendBoolean(
	UWorld* World, const FOpenPLX_Input& Input, bool Value, bool bConvertUnits)
{
	return RouteSignal(World, EntityId, Input, Value, EOpenPLX_ValueLayout::Boolean, bConvertUnits);
}
