// Copyright 2026, Algoryx Simulation AB.

#pragma once

// AGX Dynamics for Unreal includes.
#include "OpenPLX/OpenPLX_SignalRerouter.h"

/**
 * Routes outgoing OpenPLX signals for one distributed entity.
 * bConvertUnits must be true: network units and coordinates must follow the AGX Distributed
 * standard. Calls with bConvertUnits false log a warning and return false without routing.
 */
class AGXUNREAL_API FOpenPLX_DistributedSignalRerouter : public FOpenPLX_SignalRerouter
{
public:
	explicit FOpenPLX_DistributedSignalRerouter(int64 InEntityId);

	virtual bool SendReal(
		UWorld* World, const FOpenPLX_Input& Input, double Value,
		bool bConvertUnits = true) override;

	virtual bool SendRangeReal(
		UWorld* World, const FOpenPLX_Input& Input, FVector2D Value,
		bool bConvertUnits = true) override;
	virtual bool SendVector2(
		UWorld* World, const FOpenPLX_Input& Input, FVector2D Value,
		bool bConvertUnits = true) override;
	virtual bool SendVector(
		UWorld* World, const FOpenPLX_Input& Input, FVector Value,
		bool bConvertUnits = true) override;
	virtual bool SendInteger(
		UWorld* World, const FOpenPLX_Input& Input, int64 Value,
		bool bConvertUnits = true) override;
	virtual bool SendBoolean(
		UWorld* World, const FOpenPLX_Input& Input, bool Value, bool bConvertUnits = true) override;

private:
	const int64 EntityId;
};
