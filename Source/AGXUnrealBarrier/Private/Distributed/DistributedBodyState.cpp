// Copyright 2026, Algoryx Simulation AB.

#include "Distributed/DistributedBodyState.h"

// AGX Dynamics for Unreal includes.
#if WITH_DEV_AUTOMATION_TESTS
#include "Utilities/TestUtilities.h"
#endif

// Unreal Engine includes.
#include "Misc/ScopeExit.h"

// Standard library includes.
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <limits>
#include <utility>

// AGX Dynamics includes.
#include <BeginAGXIncludes.h>
#include <agx/Quat.h>
#include <agxDistributed/AgxApplicationLayer.h>
#include <agxDistributed/AssetData.h>
#include <agxDistributed/EntityData.h>
#include <EndAGXIncludes.h>

namespace
{
	constexpr size_t BodyStateHeaderSize = 8 + 3 * 8;
	constexpr size_t BodySize = 3 * 2 + 4 * 2 + 6 * 4;
	constexpr double PositionScale = 1000.0;
	constexpr double RotationScale = 32767.0;
	constexpr double MaxPositionDelta = 32.767;
	constexpr uint16_t PositionEscape = 0x8000;
}

bool AGX_DistributedBodyState::Decode(
	const std::vector<uint8_t>& Data, std::vector<FBodyState>& OutStates)
{
	OutStates.clear();
	if (Data.size() < BodyStateHeaderSize)
		return false;

	size_t Offset = 0;
	auto ReadUint64 = [&Data, &Offset]()
	{
		uint64_t Value = 0;
		for (int Byte = 0; Byte < 8; ++Byte)
			Value = (Value << 8) | Data[Offset++];
		return Value;
	};
	auto ReadDouble = [&ReadUint64]()
	{
		const uint64_t Bits = ReadUint64();
		double Value;
		static_assert(sizeof(Value) == sizeof(Bits), "Expected 64-bit doubles");
		std::memcpy(&Value, &Bits, sizeof(Value));
		return Value;
	};
	auto ReadUint16 = [&Data, &Offset]()
	{
		const uint16_t Value = static_cast<uint16_t>(Data[Offset]) << 8 | Data[Offset + 1];
		Offset += 2;
		return Value;
	};
	auto SignedDelta = [](uint16_t Value)
	{
		return Value <= std::numeric_limits<int16_t>::max() ? static_cast<int32_t>(Value)
															: static_cast<int32_t>(Value) - 65536;
	};
	auto ReadVelocity = [&Data, &Offset]()
	{
		agx::Vec3 Value;
		for (int Axis = 0; Axis < 3; ++Axis)
		{
			uint32_t Bits = 0;
			for (int Byte = 0; Byte < 4; ++Byte)
				Bits = (Bits << 8) | Data[Offset++];
			float Component;
			static_assert(sizeof(Component) == sizeof(Bits), "Expected 32-bit floats");
			std::memcpy(&Component, &Bits, sizeof(Component));
			Value[Axis] = Component;
		}
		return Value;
	};

	const uint64_t Count = ReadUint64();
	// Bound allocation by the minimum record size without overflowing Count * BodySize.
	if (Count > std::numeric_limits<int32_t>::max() ||
		Count > (Data.size() - BodyStateHeaderSize) / BodySize)
		return false;

	agx::Vec3 ReferencePosition;
	for (int Axis = 0; Axis < 3; ++Axis)
		ReferencePosition[Axis] = ReadDouble();
	if (!ReferencePosition.isFinite())
		return false;

	std::vector<FBodyState> States;
	States.reserve(static_cast<size_t>(Count));
	for (uint64_t Body = 0; Body < Count; ++Body)
	{
		if (Data.size() - Offset < BodySize)
			return false;
		uint16_t Delta[3];
		for (int Axis = 0; Axis < 3; ++Axis)
			Delta[Axis] = ReadUint16();
		agx::Vec3 Position;
		if (Delta[0] == PositionEscape && Delta[1] == PositionEscape && Delta[2] == PositionEscape)
		{
			if (Data.size() - Offset < BodySize - 3 * 2 + 3 * 8)
				return false;
			for (int Axis = 0; Axis < 3; ++Axis)
				Position[Axis] = ReadDouble();
		}
		else
		{
			for (int Axis = 0; Axis < 3; ++Axis)
			{
				if (Delta[Axis] == PositionEscape)
					return false;
				Position[Axis] = ReferencePosition[Axis] + SignedDelta(Delta[Axis]) / PositionScale;
			}
		}
		if (!Position.isFinite())
			return false;
		agx::Quat Rotation;
		for (int Component = 0; Component < 4; ++Component)
			Rotation[Component] = SignedDelta(ReadUint16()) / RotationScale;
		const double RotationLength = Rotation.normalize();
		if (!std::isfinite(RotationLength) ||
			RotationLength <= std::numeric_limits<double>::epsilon())
			return false;
		const agx::Vec3 Velocity = ReadVelocity();
		const agx::Vec3 AngularVelocity = ReadVelocity();
		if (!Velocity.isFinite() || !AngularVelocity.isFinite())
			return false;
		States.push_back({agx::AffineMatrix4x4(Rotation, Position), Velocity, AngularVelocity});
	}
	if (Offset != Data.size())
		return false;
	OutStates = std::move(States);
	return true;
}

bool AGX_DistributedBodyState::Encode(
	const agx::RigidBodyRefVector& Bodies, std::vector<uint8_t>& OutData)
{
	for (const auto& Body : Bodies)
	{
		if (Body == nullptr)
			return false;
	}
	OutData.clear();
	OutData.reserve(BodyStateHeaderSize + Bodies.size() * BodySize);
	auto WriteUint16 = [&OutData](uint16_t Value)
	{
		OutData.push_back(static_cast<uint8_t>(Value >> 8));
		OutData.push_back(static_cast<uint8_t>(Value & 0xff));
	};
	auto WriteUint64 = [&OutData](uint64_t Value)
	{
		for (int32_t Shift = 56; Shift >= 0; Shift -= 8)
			OutData.push_back(static_cast<uint8_t>((Value >> Shift) & 0xff));
	};
	auto WritePosition = [&WriteUint64](const agx::Vec3& Position)
	{
		for (int32_t Axis = 0; Axis < 3; ++Axis)
		{
			const double Value = Position[Axis];
			uint64_t Bits;
			static_assert(sizeof(Value) == sizeof(Bits), "Expected 64-bit doubles");
			std::memcpy(&Bits, &Value, sizeof(Bits));
			WriteUint64(Bits);
		}
	};
	WriteUint64(static_cast<uint64_t>(Bodies.size()));
	const agx::Vec3 ReferencePosition =
		Bodies.empty() ? agx::Vec3() : Bodies.front()->getPosition();
	if (!ReferencePosition.isFinite())
		return false;
	WritePosition(ReferencePosition);
	for (const auto& Body : Bodies)
	{
		const agx::Vec3 Position = Body->getPosition();
		if (!Position.isFinite())
			return false;
		const agx::Vec3 Delta = Position - ReferencePosition;
		bool bFitsInInt16 = true;
		for (int32_t Axis = 0; Axis < 3; ++Axis)
			bFitsInInt16 &= std::isfinite(Delta[Axis]) && Delta[Axis] >= -MaxPositionDelta &&
							Delta[Axis] <= MaxPositionDelta;
		if (bFitsInInt16)
		{
			for (int32_t Axis = 0; Axis < 3; ++Axis)
			{
				const int16_t Millimetres =
					static_cast<int16_t>(std::lround(Delta[Axis] * PositionScale));
				WriteUint16(static_cast<uint16_t>(Millimetres));
			}
		}
		else
		{
			for (int32_t Axis = 0; Axis < 3; ++Axis)
				WriteUint16(PositionEscape);
			WritePosition(Position);
		}
		const agx::Quat Rotation = Body->getRotation();
		for (int32_t Component = 0; Component < 4; ++Component)
		{
			if (!std::isfinite(Rotation[Component]))
				return false;
			const double Value = std::clamp(static_cast<double>(Rotation[Component]), -1.0, 1.0);
			const int16_t Quantized = static_cast<int16_t>(std::lround(Value * RotationScale));
			WriteUint16(static_cast<uint16_t>(Quantized));
		}
		auto WriteVelocity = [&OutData](const agx::Vec3& Value)
		{
			for (int32_t Axis = 0; Axis < 3; ++Axis)
			{
				const float Component = static_cast<float>(Value[Axis]);
				if (!std::isfinite(Component))
					return false;
				uint32_t Bits;
				std::memcpy(&Bits, &Component, sizeof(Bits));
				for (int32_t Shift = 24; Shift >= 0; Shift -= 8)
					OutData.push_back(static_cast<uint8_t>(Bits >> Shift));
			}
			return true;
		};
		if (!WriteVelocity(Body->getVelocity()) || !WriteVelocity(Body->getAngularVelocity()))
			return false;
	}
	return true;
}

#if WITH_DEV_AUTOMATION_TESTS
bool FTestUtilities::TestDistributedIncomingBodyState(FString& OutError)
{
	// Explicit wire values, independent of the outgoing serializer.
	std::vector<uint8_t> Bytes(BodyStateHeaderSize + 2 * BodySize, 0);
	Bytes[7] = 2;
	auto SetWord = [&Bytes](size_t Offset, uint64_t Value, size_t Size)
	{
		for (size_t Byte = 0; Byte < Size; ++Byte)
			Bytes[Offset + Byte] = static_cast<uint8_t>(Value >> (8 * (Size - Byte - 1)));
	};
	SetWord(8, 0x3ff0000000000000ULL, 8); // Reference position (1, 2, 3) metres.
	SetWord(16, 0x4000000000000000ULL, 8);
	SetWord(24, 0x4008000000000000ULL, 8);
	SetWord(44, 0x7fff, 2); // First body: identity rotation, no position delta.
	SetWord(46, 0x40800000, 4); // Linear velocity (4, 5, 6).
	SetWord(50, 0x40a00000, 4);
	SetWord(54, 0x40c00000, 4);
	SetWord(58, 0x40e00000, 4); // Angular velocity (7, 8, 9).
	SetWord(62, 0x41000000, 4);
	SetWord(66, 0x41100000, 4);
	SetWord(70, 1000, 2); // Second body: delta (1, 2, 3) metres, identity rotation.
	SetWord(72, 2000, 2);
	SetWord(74, 3000, 2);
	SetWord(82, 0x7fff, 2);

	agx::RigidBodyRefVector Bodies {new agx::RigidBody(), new agx::RigidBody()};
	auto ApplyBytes = [&Bodies](std::vector<uint8_t> DataBytes, bool bAssigned)
	{
		agxDistributed::EntityData Data;
		Data.getFlags() = bAssigned ? agxDistributed::EntityData::ASSIGNED_ENTITY : 0;
		Data.getAssetData().setBlockData(std::move(DataBytes));
		return AGX_DistributedBodyState::Apply(Bodies, Data);
	};
	if (!ApplyBytes(Bytes, true) || Bodies[0]->getPosition().distance(agx::Vec3(1, 2, 3)) > 1e-12 ||
		Bodies[1]->getPosition().distance(agx::Vec3(2, 4, 6)) > 1e-12 ||
		Bodies[0]->getVelocity().distance(agx::Vec3(4, 5, 6)) > 1e-12 ||
		Bodies[0]->getAngularVelocity().distance(agx::Vec3(7, 8, 9)) > 1e-12)
	{
		OutError = TEXT("Assigned incoming state did not apply native positions and velocities.");
		return false;
	}
	std::vector<uint8_t> Encoded;
	if (!AGX_DistributedBodyState::Encode(Bodies, Encoded) || Encoded != Bytes)
	{
		OutError = TEXT("Outgoing body state differs from the explicit wire fixture.");
		return false;
	}

	auto Escaped = Bytes;
	Escaped.insert(Escaped.begin() + 76, 24, 0);
	for (size_t Axis = 0; Axis < 3; ++Axis)
	{
		Escaped[70 + Axis * 2] = 0x80;
		Escaped[71 + Axis * 2] = 0;
	}
	const uint8_t AbsolutePosition[] = {
		0x40, 0x50, 0, 0, 0, 0, 0, 0, // (64, 4, 6) metres, big-endian doubles.
		0x40, 0x10, 0, 0, 0, 0, 0, 0, 0x40, 0x18, 0, 0, 0, 0, 0, 0};
	std::copy(AbsolutePosition, AbsolutePosition + 24, Escaped.begin() + 76);
	Bodies[1]->setPosition(agx::Vec3(64, 4, 6));
	if (!AGX_DistributedBodyState::Encode(Bodies, Encoded) || Encoded != Escaped)
	{
		OutError = TEXT("Outgoing escaped position differs from the explicit wire fixture.");
		return false;
	}
	if (!ApplyBytes(Bytes, false) || Bodies[0]->getVelocity().length2() != 0 ||
		Bodies[0]->getAngularVelocity().length2() != 0)
	{
		OutError = TEXT("Unassigned incoming state did not stop prediction.");
		return false;
	}

	const agx::Vec3 Sentinel(10, 20, 30);
	Bodies[0]->setPosition(Sentinel);
	auto Invalid = Bytes;
	Invalid[82] = Invalid[83] = 0; // Invalid second body must not change the first body either.
	if (ApplyBytes(Invalid, true) || Bodies[0]->getPosition().distance(Sentinel) > 1e-12)
	{
		OutError = TEXT("Invalid late body data partially modified the entity.");
		return false;
	}
	Invalid = Bytes;
	Invalid.pop_back();
	if (ApplyBytes(Invalid, true) || Bodies[0]->getPosition().distance(Sentinel) > 1e-12)
	{
		OutError = TEXT("Truncated state was applied.");
		return false;
	}
	Invalid = Bytes;
	Invalid.push_back(0);
	if (ApplyBytes(Invalid, true) || Bodies[0]->getPosition().distance(Sentinel) > 1e-12)
	{
		OutError = TEXT("State with trailing bytes was applied.");
		return false;
	}
	Bodies.push_back(new agx::RigidBody());
	if (ApplyBytes(Bytes, true) || Bodies[0]->getPosition().distance(Sentinel) > 1e-12)
	{
		OutError = TEXT("Mismatched body counts were applied.");
		return false;
	}

	agxDistributed::EntityData OtherBlock;
	OtherBlock.getAssetData().setBlockData(std::vector<uint8_t> {1}, 42);
	if (!AGX_DistributedBodyState::Apply(Bodies, OtherBlock) ||
		Bodies[0]->getPosition().distance(Sentinel) > 1e-12)
	{
		OutError = TEXT("A patch without body state changed the bodies.");
		return false;
	}
	return true;
}
#endif

bool AGX_DistributedBodyState::Apply(
	const agx::RigidBodyRefVector& Bodies, const agxDistributed::EntityData& Data)
{
	auto Updates = Data.getAssetData().getUpdates();
	ON_SCOPE_EXIT
	{
		agxDistributed::AgxApplicationLayer::freeContainerMemory(Updates);
	};
	const auto Block = std::find_if(
		Updates.begin(), Updates.end(),
		[](const auto& Entry) { return Entry.first == RigidBodyBlockId; });
	if (Block == Updates.end() || Block->second.empty())
		return true;

	std::vector<FBodyState> States;
	if (!Decode(Block->second, States) || States.size() != Bodies.size())
		return false;
	for (const auto& Body : Bodies)
		if (Body == nullptr)
			return false;

	const bool bAssigned = (Data.getFlags() & agxDistributed::EntityData::ASSIGNED_ENTITY) != 0;
	for (size_t Index = 0; Index < Bodies.size(); ++Index)
	{
		Bodies[Index]->setTransform(States[Index].Transform);
		Bodies[Index]->setVelocity(bAssigned ? States[Index].Velocity : agx::Vec3());
		Bodies[Index]->setAngularVelocity(bAssigned ? States[Index].AngularVelocity : agx::Vec3());
	}
	return true;
}
