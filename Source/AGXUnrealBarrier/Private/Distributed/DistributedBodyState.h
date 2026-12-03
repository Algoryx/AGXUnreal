// Copyright 2026, Algoryx Simulation AB.

#pragma once

// Standard library includes.
#include <cstdint>
#include <vector>

// AGX Dynamics includes.
#include <BeginAGXIncludes.h>
#include <agx/AffineMatrix4x4.h>
#include <agx/RigidBody.h>
#include <agx/Vec3.h>
#include <EndAGXIncludes.h>

namespace agxDistributed
{
	class EntityData;
}

namespace AGX_DistributedBodyState
{
	/** Block ID used by examples/agxDistributed/SerializationUtility.h. */
	constexpr uint64_t RigidBodyBlockId = 0;

	/** Decoded state in native AGX units and coordinates. */
	struct FBodyState
	{
		agx::AffineMatrix4x4 Transform;
		agx::Vec3 Velocity;
		agx::Vec3 AngularVelocity;
	};

	/** Decode the body format used by the native distributed examples. */
	bool Decode(const std::vector<uint8_t>& Data, std::vector<FBodyState>& OutStates);

	/** Encode native body state in the supplied order, matching the distributed examples. */
	bool Encode(const agx::RigidBodyRefVector& Bodies, std::vector<uint8_t>& OutData);

	/** Apply a pending rigid-body block. Other block types are not handled here. */
	bool Apply(const agx::RigidBodyRefVector& Bodies, const agxDistributed::EntityData& Data);
}
