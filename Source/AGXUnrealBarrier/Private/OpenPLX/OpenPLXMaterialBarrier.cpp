// Copyright 2026, Algoryx Simulation AB.

#include "OpenPLX/OpenPLXMaterialBarrier.h"

// AGX Dynamics for Unreal includes.
#include "AGX_LogCategory.h"
#include "BarrierOnly/AGXTypeConversions.h"
#include "BarrierOnly/OpenPLX/OpenPLXRefs.h"

// AGX Dynamics includes.
#include "BeginAGXIncludes.h"
#include <agxOpenPLX/AllocationUtils.h>
#include <agxUtil/agxUtil.h>
#include "EndAGXIncludes.h"

// OpenPLX includes.
#include "openplx/Any.h"
#include "openplx/BlobStore.h"
#include "openplx/OpenPlxContext.h"
#include "openplx/Visuals/Properties/Color.h"
#include "openplx/Visuals/Textures/Texture.h"
#include "openplx/Visuals/Textures/TextureData.h"

// Unreal Engine includes.
#include "Misc/Base64.h"
#include "Misc/ScopeExit.h"

// Standard library includes.
#include <cstddef>
#include <string>
#include <utility>
#include <vector>

namespace
{
	TOptional<float> GetScalar(
		const FOpenPLXMaterialBarrier& MaterialBarrier, const TCHAR* Trait, const char* Field)
	{
		if (!MaterialBarrier.HasTrait(Trait))
			return {};

		return static_cast<float>(MaterialBarrier.GetNative()->Native->getDynamic(Field).asReal());
	}

	bool ReadTexturePixels(
		const openplx::Visuals::Textures::TextureData& TextureData,
		const openplx::Core::Api::OpenPlxContext* Context, int32 ExpectedNumBytes,
		TArray<uint8>& Pixels)
	{
		std::vector<std::pair<std::string, openplx::Core::Any>> Entries;

		// Release the entries on the SDK heap, including any string stored inside an Any.
		ON_SCOPE_EXIT
		{
			agxopenplx::freeContainerMemory(Entries);
		};
		TextureData.extractEntriesTo(Entries);

		for (const auto& [Name, Payload] : Entries)
		{
			if (Name != "data")
				continue;

			if (Payload.isString())
			{
				std::string Base64DataAGX = Payload.asString();
				const FString Base64Data = UTF8_TO_TCHAR(Base64DataAGX.c_str());
				agxUtil::freeContainerMemory(Base64DataAGX);
				return FBase64::Decode(Base64Data, Pixels) && Pixels.Num() == ExpectedNumBytes;
			}

			if (Payload.isBlobHandle() && Context != nullptr)
			{
				const auto Bytes = Context->getBlobStore().get(Payload.asBlobHandle());
				if (Bytes.size() != static_cast<std::size_t>(ExpectedNumBytes))
					return false;

				Pixels.Append(reinterpret_cast<const uint8*>(Bytes.data()), ExpectedNumBytes);
				return true;
			}

			return false;
		}

		return false;
	}

	TOptional<FOpenPLXTextureData> GetTextureData(
		const FOpenPLXMaterialBarrier& MaterialBarrier, const TCHAR* Trait, const char* Field,
		const TCHAR* LogName)
	{
		if (!MaterialBarrier.HasTrait(Trait))
			return {};

		const FOpenPLXMaterialRef& MaterialRef = *MaterialBarrier.GetNative();
		const auto Context = MaterialRef.Context.lock();
		auto Texture = std::dynamic_pointer_cast<openplx::Visuals::Textures::Texture>(
			MaterialRef.Native->getDynamic(Field).asObject());
		if (Texture == nullptr)
			return {};

		auto TextureData = Texture->data();
		if (TextureData == nullptr)
			return {};

		const int64 Width = TextureData->width();
		const int64 Height = TextureData->height();
		const int64 Format = TextureData->format();

		FOpenPLXTextureData Result;
		Result.Name = Convert(Texture->getName());
		Result.Guid = FGuid(Convert(Texture->getUuid()));
		Result.TextureDataName = Convert(TextureData->getName());
		Result.TextureDataGuid = FGuid(Convert(TextureData->getUuid()));
		if (Width <= 0 || Width > MAX_int32 || Height <= 0 || Height > MAX_int32 ||
			Format < 0 || Format > 3 || Width * Height > MAX_int32 / (Format + 1))
		{
			UE_LOG(
				LogAGX, Warning,
				TEXT("OpenPLX material '%s' has invalid %s texture metadata: texture='%s', "
					 "size=%lldx%lld, format=%lld."),
				*MaterialBarrier.GetName(), LogName, *Result.Name, Width, Height, Format);
			return {};
		}
		Result.Width = static_cast<int32>(Width);
		Result.Height = static_cast<int32>(Height);
		Result.NumChannels = static_cast<int32>(Format) + 1;

		const agx::String SwizzleTrait = "Visuals.Textures.Swizzle";
		agx::String SwizzleTraitAgxAllocated = agxUtil::copyContainerMemory(SwizzleTrait);
		if (Texture->hasTrait(std::move(SwizzleTraitAgxAllocated)))
		{
			std::string SwizzleAGX = Texture->getString("swizzle");
			Result.Swizzle = UTF8_TO_TCHAR(SwizzleAGX.c_str());
			agxUtil::freeContainerMemory(SwizzleAGX);
		}

		const int32 ExpectedNumBytes = Result.Width * Result.Height * Result.NumChannels;
		if (!ReadTexturePixels(*TextureData, Context.get(), ExpectedNumBytes, Result.Pixels))
		{
			UE_LOG(
				LogAGX, Warning,
				TEXT("OpenPLX material '%s' could not read %d bytes for %s texture '%s'."),
				*MaterialBarrier.GetName(), ExpectedNumBytes, LogName, *Result.Name);
			return {};
		}

		return Result;
	}
}

FOpenPLXMaterialBarrier::FOpenPLXMaterialBarrier()
	: NativeRef {new FOpenPLXMaterialRef}
{
}

FOpenPLXMaterialBarrier::FOpenPLXMaterialBarrier(std::shared_ptr<FOpenPLXMaterialRef> Native)
	: NativeRef(std::move(Native))
{
	check(NativeRef);
}

bool FOpenPLXMaterialBarrier::HasNative() const
{
	return NativeRef != nullptr && NativeRef->Native != nullptr;
}

FOpenPLXMaterialRef* FOpenPLXMaterialBarrier::GetNative()
{
	check(NativeRef);
	return NativeRef.get();
}

const FOpenPLXMaterialRef* FOpenPLXMaterialBarrier::GetNative() const
{
	check(NativeRef);
	return NativeRef.get();
}

FString FOpenPLXMaterialBarrier::GetName() const
{
	check(HasNative());
	return Convert(NativeRef->Native->getName());
}

FGuid FOpenPLXMaterialBarrier::GetGuid() const
{
	check(HasNative());
	return FGuid(Convert(NativeRef->Native->getUuid()));
}

bool FOpenPLXMaterialBarrier::HasTrait(const FString& Trait) const
{
	check(HasNative());
	const agx::String TraitString = Convert(Trait);

	// Because hasTrait moves from the passed parameter, we need to ensure the string we pass in is
	// allocated on the AGX side to not crash when it is destroyed.
	agx::String TraitAgxAllocated = agxUtil::copyContainerMemory(TraitString);
	return NativeRef->Native->hasTrait(std::move(TraitAgxAllocated));
}

TOptional<FLinearColor> FOpenPLXMaterialBarrier::GetBaseColor() const
{
	check(HasNative());
	if (!HasTrait(TEXT("Visuals.Materials.SurfaceFeatures.BaseColor")))
		return {};

	auto Color = std::dynamic_pointer_cast<openplx::Visuals::Properties::Color>(
		NativeRef->Native->getDynamic("base_color_tint").asObject());
	if (Color == nullptr)
		return {};

	return FLinearColor(
		static_cast<float>(Color->r()), static_cast<float>(Color->g()),
		static_cast<float>(Color->b()), static_cast<float>(Color->a()));
}

TOptional<FOpenPLXTextureData> FOpenPLXMaterialBarrier::GetBaseColorTextureData() const
{
	check(HasNative());
	return GetTextureData(
		*this, TEXT("Visuals.Materials.SurfaceFeatures.BaseColor"), "base_color_map",
		TEXT("base color"));
}

TOptional<float> FOpenPLXMaterialBarrier::GetMetallic() const
{
	check(HasNative());
	return GetScalar(*this, TEXT("Visuals.Materials.SurfaceFeatures.Metallic"), "metallic");
}

TOptional<FOpenPLXTextureData> FOpenPLXMaterialBarrier::GetMetallicTextureData() const
{
	check(HasNative());
	return GetTextureData(
		*this, TEXT("Visuals.Materials.SurfaceFeatures.Metallic"), "metallic_map",
		TEXT("metallic"));
}

TOptional<float> FOpenPLXMaterialBarrier::GetRoughness() const
{
	check(HasNative());
	return GetScalar(*this, TEXT("Visuals.Materials.SurfaceFeatures.Roughness"), "roughness");
}

TOptional<FOpenPLXTextureData> FOpenPLXMaterialBarrier::GetRoughnessTextureData() const
{
	check(HasNative());
	return GetTextureData(
		*this, TEXT("Visuals.Materials.SurfaceFeatures.Roughness"), "roughness_map",
		TEXT("roughness"));
}

TOptional<float> FOpenPLXMaterialBarrier::GetAlpha() const
{
	check(HasNative());
	return GetScalar(*this, TEXT("Visuals.Materials.SurfaceFeatures.Transparency"), "alpha");
}

TOptional<FOpenPLXTextureData> FOpenPLXMaterialBarrier::GetAlphaTextureData() const
{
	check(HasNative());
	return GetTextureData(
		*this, TEXT("Visuals.Materials.SurfaceFeatures.Transparency"), "alpha_map",
		TEXT("alpha"));
}

TOptional<float> FOpenPLXMaterialBarrier::GetNormalScale() const
{
	check(HasNative());
	return GetScalar(*this, TEXT("Visuals.Materials.SurfaceFeatures.Normal"), "normal_scale");
}

TOptional<FOpenPLXTextureData> FOpenPLXMaterialBarrier::GetNormalTextureData() const
{
	check(HasNative());
	return GetTextureData(
		*this, TEXT("Visuals.Materials.SurfaceFeatures.Normal"), "normal_map",
		TEXT("normal"));
}

TOptional<FOpenPLXTextureData> FOpenPLXMaterialBarrier::GetAmbientOcclusionTextureData() const
{
	check(HasNative());
	return GetTextureData(
		*this, TEXT("Visuals.Materials.SurfaceFeatures.AmbientOcclusion"), "ambient_occlusion_map",
		TEXT("ambient occlusion"));
}

FOpenPLXMaterialOverrides::FOpenPLXMaterialOverrides(
	std::shared_ptr<const FOpenPLXMaterialOverridesRef> InNativeRef)
	: NativeRef(std::move(InNativeRef))
{
}

const TMap<FGuid, FOpenPLXMaterialBarrier>& FOpenPLXMaterialOverrides::GetMaterials() const
{
	static const TMap<FGuid, FOpenPLXMaterialBarrier> Empty;
	return NativeRef != nullptr ? NativeRef->Materials : Empty;
}
