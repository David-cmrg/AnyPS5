#include "prx/libSceAgcDriver/Graphics/include/Sampler.hpp"
#include "prx/libSceAgcDriver/Graphics/include/TextureFormat.hpp"
#include "PipelineSpecialization.hpp"
#include "IntermediateRepresentation/IrMetadata/BufferFormat.hpp"
#include "prx/libc/include/General.hpp"
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdlib>
#include <string>

namespace AgcDriver::Graphics {

    namespace {

        std::array<VkComponentSwizzle, 4> Swizzles(const VkComponentMapping& mapping) {
            std::array<VkComponentSwizzle, 4> swizzles{mapping.r, mapping.g, mapping.b, mapping.a};
            for (std::size_t component = 0; component < swizzles.size(); ++component) {
                if (swizzles[component] == VK_COMPONENT_SWIZZLE_IDENTITY) swizzles[component] = static_cast<VkComponentSwizzle>(VK_COMPONENT_SWIZZLE_R + component);
            }
            return swizzles;
        }

        bool IsIdentityMapping(const VkComponentMapping& mapping) {
            return Swizzles(mapping) == std::array{VK_COMPONENT_SWIZZLE_R, VK_COMPONENT_SWIZZLE_G, VK_COMPONENT_SWIZZLE_B, VK_COMPONENT_SWIZZLE_A};
        }

        bool SameMapping(const BorderComponentMapping& left, const BorderComponentMapping& right) {
            return Swizzles(left.components) == Swizzles(right.components) && left.srgb == right.srgb;
        }

        constexpr std::uint32_t FloatOne = std::bit_cast<std::uint32_t>(1.0f);

        bool IsIntegerBorder(VkBorderColor border) {
            return border == VK_BORDER_COLOR_INT_TRANSPARENT_BLACK || border == VK_BORDER_COLOR_INT_OPAQUE_BLACK || border == VK_BORDER_COLOR_INT_OPAQUE_WHITE;
        }

        BorderColor GuestBorder(VkBorderColor border, const BorderColor& tableColor) {
            switch (border) {
                case VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK: return {0u, 0u, 0u, FloatOne};
                case VK_BORDER_COLOR_INT_OPAQUE_BLACK: return {0u, 0u, 0u, 1u};
                case VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE: return {FloatOne, FloatOne, FloatOne, FloatOne};
                case VK_BORDER_COLOR_INT_OPAQUE_WHITE: return {1u, 1u, 1u, 1u};
                case VK_BORDER_COLOR_FLOAT_CUSTOM_EXT: return tableColor;
                default: return {};
            }
        }

        std::span<const std::uint32_t> PackedIntegerOffsets(std::uint32_t guestFormat) {
            static constexpr std::array<std::uint32_t, 3> offsets11_11_10{0u, 11u, 22u};
            static constexpr std::array<std::uint32_t, 3> offsets10_11_11{0u, 10u, 21u};
            static constexpr std::array<std::uint32_t, 4> offsets2_10_10_10{0u, 2u, 12u, 22u};
            switch (static_cast<ShaderRecompiler::IrBufferFormat>(guestFormat)) {
                case ShaderRecompiler::IrBufferFormat::Format11_11_10UInt: return offsets11_11_10;
                case ShaderRecompiler::IrBufferFormat::Format10_11_11UInt: return offsets10_11_11;
                case ShaderRecompiler::IrBufferFormat::Format2_10_10_10UInt: return offsets2_10_10_10;
                default: return {};
            }
        }

        BorderColor HostOpaqueBlack(const Context& context, std::uint32_t guestFormat) {
            const auto host = HostOrderBorder(context, VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK, {}, guestFormat);
            return host.has_value() ? host->color : GuestBorder(VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK, {});
        }

        bool HostOpaqueBlackOne(const BorderColor& host, VkComponentSwizzle swizzle) {
            if (swizzle < VK_COMPONENT_SWIZZLE_R || swizzle > VK_COMPONENT_SWIZZLE_A) return swizzle == VK_COMPONENT_SWIZZLE_ONE;
            return host[static_cast<std::size_t>(swizzle - VK_COMPONENT_SWIZZLE_R)] != 0u;
        }

        bool GuestOpaqueBlackOne(std::uint8_t dstSel, std::uint32_t guestFormat) {
            return dstSel == 1u || (dstSel == 7u && guestFormat != static_cast<std::uint32_t>(ShaderRecompiler::IrBufferFormat::Format5_6_5UNorm));
        }

        bool KeepsOpaqueBlack(const OpaqueBlackPairing& pairing) {
            for (std::size_t component = 0; component < pairing.dstSel.size(); ++component) {
                if (GuestOpaqueBlackOne(pairing.dstSel[component], pairing.guestFormat) != (component == 3u)) return false;
            }
            return true;
        }

        bool SwizzlesLikeGuest(const Context& context, const OpaqueBlackPairing& pairing) {
            const auto swizzles = Swizzles(pairing.view.components);
            const auto host = HostOpaqueBlack(context, pairing.guestFormat);
            for (std::size_t component = 0; component < swizzles.size(); ++component) {
                if (HostOpaqueBlackOne(host, swizzles[component]) != GuestOpaqueBlackOne(pairing.dstSel[component], pairing.guestFormat)) return false;
            }
            return true;
        }

        bool Compatible(const Context& context, const std::optional<BorderComponentMapping>& mapping, const OpaqueBlackPairing& pairing) {
            if (mapping.has_value()) return SameMapping(*mapping, pairing.view) && SwizzlesLikeGuest(context, pairing);
            if (KeepsOpaqueBlack(pairing)) return true;
            return IsIdentityMapping(pairing.view.components) && !HostOrderBorder(context, VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK, {}, pairing.guestFormat).has_value();
        }

    }

    bool Sampler::ShaderAppliesLodBias(const GuestSamplerResource& descriptor) {
        return descriptor.lodBias < -ShaderRecompiler::PipelineSpecialization::SamplerLodBiasShaderThreshold || descriptor.lodBias > ShaderRecompiler::PipelineSpecialization::SamplerLodBiasShaderThreshold;
    }

    namespace {

    bool ClampsToBorder(const GuestSamplerResource& descriptor) {
        return descriptor.addressModeU == VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER || descriptor.addressModeV == VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER || descriptor.addressModeW == VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
    }

    bool IsOpaqueBlack(VkBorderColor border) {
        return border == VK_BORDER_COLOR_INT_OPAQUE_BLACK || border == VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK;
    }

    bool IsValidAddressMode(VkSamplerAddressMode mode) {
        switch (mode) {
            case VK_SAMPLER_ADDRESS_MODE_REPEAT:
            case VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT:
            case VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE:
            case VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER:
            case VK_SAMPLER_ADDRESS_MODE_MIRROR_CLAMP_TO_EDGE:
                return true;
            default:
                return false;
        }
    }

    }

    void Sampler::Validate(const Context& context, const GuestSamplerResource& descriptor) {
        Require(IsValidAddressMode(descriptor.addressModeU) && IsValidAddressMode(descriptor.addressModeV) && IsValidAddressMode(descriptor.addressModeW), "guest sampler descriptor uses an invalid address mode");
        const auto mirrorsOnce = [](VkSamplerAddressMode mode) { return mode == VK_SAMPLER_ADDRESS_MODE_MIRROR_CLAMP_TO_EDGE; };
        Require(context.samplerMirrorClampToEdge || !(mirrorsOnce(descriptor.addressModeU) || mirrorsOnce(descriptor.addressModeV) || mirrorsOnce(descriptor.addressModeW)), "guest sampler descriptor uses a mirror-once clamp mode which the device does not support");
        Require(descriptor.mipmapMode == VK_SAMPLER_MIPMAP_MODE_NEAREST || descriptor.mipmapMode == VK_SAMPLER_MIPMAP_MODE_LINEAR, "guest sampler descriptor uses an invalid mipmap mode");
        Require(descriptor.magFilter == VK_FILTER_NEAREST || descriptor.magFilter == VK_FILTER_LINEAR, "guest sampler descriptor uses an invalid mag filter");
        Require(descriptor.minFilter == VK_FILTER_NEAREST || descriptor.minFilter == VK_FILTER_LINEAR, "guest sampler descriptor uses an invalid min filter");
        Require(!descriptor.anisotropyEnable || context.samplerAnisotropy, "guest sampler descriptor requests anisotropic filtering which the device does not support");
        Require(!descriptor.anisotropyEnable || descriptor.maxAnisotropy <= context.limits.maxSamplerAnisotropy, "guest sampler descriptor requests an anisotropy ratio beyond the device limit");
        Require(!descriptor.anisotropyEnable || descriptor.maxAnisotropy >= 1.0f, "guest sampler descriptor requests an anisotropy ratio below 1.0");
        Require(!std::isnan(descriptor.lodBias) && (ShaderAppliesLodBias(descriptor) || (descriptor.lodBias >= -context.limits.maxSamplerLodBias && descriptor.lodBias <= context.limits.maxSamplerLodBias)), "guest sampler descriptor requests a LOD bias beyond the device limit");
        Require(!std::isnan(descriptor.minLod) && !std::isnan(descriptor.maxLod) && descriptor.minLod >= 0.0f && descriptor.minLod <= descriptor.maxLod, "guest sampler descriptor has a minimum LOD past its maximum LOD");
        Require(!(descriptor.unnormalizedCoordinates && descriptor.compareEnable), "guest sampler descriptor with unnormalized coordinates enables depth comparison, which is not implemented");
        if (descriptor.unnormalizedCoordinates) {
            Require(!descriptor.anisotropyEnable, "guest sampler descriptor with unnormalized coordinates enables anisotropic filtering, which is not implemented");
            Require(descriptor.minFilter == descriptor.magFilter, "guest sampler descriptor with unnormalized coordinates requires matching min and mag filters");
            Require(descriptor.mipmapMode == VK_SAMPLER_MIPMAP_MODE_NEAREST, "guest sampler descriptor with unnormalized coordinates uses linear mipmap mode, which is not implemented");
            Require(descriptor.minLod == 0.0f && descriptor.maxLod == 0.0f, "guest sampler descriptor with unnormalized coordinates requires zero min and max LOD");
            Require(descriptor.addressModeU == VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE || descriptor.addressModeU == VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER, "guest sampler descriptor with unnormalized coordinates uses an unsupported address mode on U");
            Require(descriptor.addressModeV == VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE || descriptor.addressModeV == VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER, "guest sampler descriptor with unnormalized coordinates uses an unsupported address mode on V");
        }
        Require(descriptor.borderColor != VK_BORDER_COLOR_FLOAT_CUSTOM_EXT || context.customBorderColor, "guest sampler descriptor reads a border color table entry, which needs VK_EXT_custom_border_color with customBorderColorWithoutFormat");
        if (descriptor.reductionMode != VK_SAMPLER_REDUCTION_MODE_WEIGHTED_AVERAGE_EXT) {
            Require(context.samplerFilterMinmax, "guest sampler descriptor uses a min or max reduction which the device does not support");
            Require(!descriptor.compareEnable, "guest sampler descriptor combines a min or max reduction with depth comparison, which is not implemented");
            Require(descriptor.mipmapMode != VK_SAMPLER_MIPMAP_MODE_LINEAR || context.samplerFilterMinmaxAcrossMips, "guest sampler descriptor combines a min or max reduction with a linear mip filter, which lavapipe does not reduce across both levels");
        }
    }

    Sampler::Sampler(const Context& context, const GuestSamplerResource& descriptor, const std::optional<BorderComponentMapping>& borderMapping, const std::optional<HostBorder>& hostBorder) : context(context), borderColor(descriptor.borderColor), tableColor(descriptor.customBorderColor), borderMapping(borderMapping), hostBorder(hostBorder) {
        Validate(context, descriptor);
        forcesDegamma = descriptor.forceDegamma;
        disablesDegamma = descriptor.disableDegamma && !descriptor.forceDegamma;

        VkSamplerCreateInfo info{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        VkSamplerReductionModeCreateInfoEXT reduction{VK_STRUCTURE_TYPE_SAMPLER_REDUCTION_MODE_CREATE_INFO_EXT, nullptr, descriptor.reductionMode};
        if (descriptor.reductionMode != VK_SAMPLER_REDUCTION_MODE_WEIGHTED_AVERAGE_EXT) {
            info.pNext = &reduction;
            requiresFilterMinmax = descriptor.magFilter == VK_FILTER_LINEAR || descriptor.minFilter == VK_FILTER_LINEAR || descriptor.mipmapMode == VK_SAMPLER_MIPMAP_MODE_LINEAR;
        }
        VkSamplerBorderColorComponentMappingCreateInfoEXT borderComponents{VK_STRUCTURE_TYPE_SAMPLER_BORDER_COLOR_COMPONENT_MAPPING_CREATE_INFO_EXT};
        if (borderMapping.has_value()) {
            Require(context.borderColorSwizzle, "a sampler with a border color component mapping needs VK_EXT_border_color_swizzle");
            borderComponents.pNext = info.pNext;
            borderComponents.components = borderMapping->components;
            borderComponents.srgb = borderMapping->srgb ? VK_TRUE : VK_FALSE;
            info.pNext = &borderComponents;
        }
        info.magFilter = descriptor.magFilter;
        info.minFilter = descriptor.minFilter;
        info.mipmapMode = descriptor.mipmapMode;
        info.addressModeU = descriptor.addressModeU;
        info.addressModeV = descriptor.addressModeV;
        info.addressModeW = descriptor.addressModeW;
        info.mipLodBias = ShaderAppliesLodBias(descriptor) ? 0.0f : descriptor.lodBias;
        info.anisotropyEnable = descriptor.anisotropyEnable ? VK_TRUE : VK_FALSE;
        info.maxAnisotropy = descriptor.anisotropyEnable ? descriptor.maxAnisotropy : 1.0f;
        info.compareEnable = descriptor.compareEnable ? VK_TRUE : VK_FALSE;
        info.compareOp = descriptor.compareOp;
        info.minLod = descriptor.minLod;
        info.maxLod = descriptor.maxLod;
        info.borderColor = !hostBorder.has_value() ? descriptor.borderColor : IsIntegerBorder(descriptor.borderColor) ? VK_BORDER_COLOR_INT_CUSTOM_EXT : VK_BORDER_COLOR_FLOAT_CUSTOM_EXT;
        readsBorder = ClampsToBorder(descriptor);
        info.unnormalizedCoordinates = descriptor.unnormalizedCoordinates ? VK_TRUE : VK_FALSE;
        if (descriptor.nonSeamlessCube && context.nonSeamlessCubeMap) info.flags |= VK_SAMPLER_CREATE_NON_SEAMLESS_CUBE_MAP_BIT_EXT;
        VkSamplerCustomBorderColorCreateInfoEXT custom{VK_STRUCTURE_TYPE_SAMPLER_CUSTOM_BORDER_COLOR_CREATE_INFO_EXT};
        if (info.borderColor == VK_BORDER_COLOR_FLOAT_CUSTOM_EXT || info.borderColor == VK_BORDER_COLOR_INT_CUSTOM_EXT) {
            Require(context.customBorderColor && context.customBorderColorSamplers != nullptr, "custom border color samplers are not counted on this device");
            if (context.customBorderColorSamplers->fetch_add(1) >= context.maxCustomBorderColorSamplers) {
                context.customBorderColorSamplers->fetch_sub(1);
                Require(false, "custom border color samplers exceed the device's maxCustomBorderColorSamplers of " + std::to_string(context.maxCustomBorderColorSamplers));
            }
            customBorder = true;
            const auto& color = hostBorder.has_value() ? hostBorder->color : descriptor.customBorderColor;
            std::copy(color.begin(), color.end(), std::begin(custom.customBorderColor.uint32));
            custom.format = hostBorder.has_value() ? hostBorder->format : VK_FORMAT_UNDEFINED;
            custom.pNext = info.pNext;
            info.pNext = &custom;
        }
        const auto created = context.Function<PFN_vkCreateSampler>("vkCreateSampler")(context.device, &info, nullptr, &sampler);
        if (created != VK_SUCCESS && customBorder) {
            context.customBorderColorSamplers->fetch_sub(1);
            customBorder = false;
        }
        if (created != VK_SUCCESS && created != VK_ERROR_DEVICE_LOST) throw SamplerCreationError(created, "vkCreateSampler");
        Check(created, "vkCreateSampler");
    }

    Sampler::~Sampler() {
        release();
    }

    void Sampler::release() noexcept {
        if (sampler) context.Function<PFN_vkDestroySampler>("vkDestroySampler")(context.device, sampler, nullptr);
        if (customBorder) context.customBorderColorSamplers->fetch_sub(1);
    }

    VkSampler Sampler::Handle() const {
        return sampler;
    }

    bool Sampler::RequiresFilterMinmax() const {
        return requiresFilterMinmax;
    }

    bool Sampler::ReadsBorder() const {
        return readsBorder;
    }

    bool Sampler::ReadsOpaqueBlackBorder() const {
        return readsBorder && IsOpaqueBlack(borderColor);
    }

    bool Sampler::ReadsOpaqueBlackBorder(const GuestSamplerResource& descriptor) {
        return ClampsToBorder(descriptor) && IsOpaqueBlack(descriptor.borderColor);
    }

    std::optional<HostBorder> Sampler::HostBorderFor(const Context& context, std::uint32_t guestFormat) const {
        if (!readsBorder) return std::nullopt;
        return HostOrderBorder(context, borderColor, tableColor, guestFormat);
    }

    SamplerCache::SamplerCache(std::size_t capacity) : capacity(std::max<std::size_t>(capacity, 1)) {}

    std::shared_ptr<Sampler> SamplerCache::Get(const Context& context, std::span<const std::uint32_t> words, bool compareEnable, bool unnormalizedProven, bool forceDegammaPaired, bool integerBorder, const std::optional<BorderComponentMapping>& borderMapping, const BorderColor* tableColor, bool scaledUnnormalized, const std::optional<HostBorder>& hostBorder) {
        Require(words.size() == 4, "guest sampler descriptor must contain 4 dwords");
        const auto color = hostBorder.has_value() ? hostBorder->color : tableColor != nullptr ? *tableColor : BorderColor{};
        const std::array<std::uint32_t, 11> key{words[0], words[1], words[2], words[3], (compareEnable ? 1u : 0u) | (unnormalizedProven ? 2u : 0u) | (integerBorder ? 4u : 0u) | (tableColor != nullptr ? 8u : 0u) | (BorderMappingKey(borderMapping) << 4u), color[0], color[1], color[2], color[3], (scaledUnnormalized ? 1u : 0u) | (hostBorder.has_value() ? 2u : 0u), hostBorder.has_value() ? static_cast<std::uint32_t>(hostBorder->format) : 0u};
        std::lock_guard lock(mutex);
        ++clock;
        if (const auto found = entries.find(key); found != entries.end()) {
            Require(forceDegammaPaired || !found->second.sampler->ForcesDegamma(), "guest sampler descriptor forces sRGB decoding which is not implemented");
            ++hits;
            found->second.lastUse = clock;
            return found->second.sampler;
        }
        ++misses;
        auto resource = DecodeSamplerResource(words, unnormalizedProven, forceDegammaPaired, integerBorder, tableColor, scaledUnnormalized);
        resource.compareEnable = compareEnable;
        if ((resource.borderColor == VK_BORDER_COLOR_FLOAT_CUSTOM_EXT || hostBorder.has_value()) && context.customBorderColorSamplers != nullptr &&
            context.customBorderColorSamplers->load() >= context.maxCustomBorderColorSamplers) {
            auto oldest = entries.end();
            for (auto entry = entries.begin(); entry != entries.end(); ++entry) {
                const auto& cached = entry->second.sampler;
                if (cached->customBorder && cached.use_count() == 1 &&
                    (oldest == entries.end() || entry->second.lastUse < oldest->second.lastUse)) {
                    oldest = entry;
                }
            }
            if (oldest != entries.end()) entries.erase(oldest);
        }
        std::shared_ptr<Sampler> sampler;
        try {
            sampler = std::make_shared<Sampler>(context, resource, borderMapping, hostBorder);
        } catch (const SamplerCreationError&) {
            if (std::erase_if(entries, [](const auto& entry) { return entry.second.sampler.use_count() == 1; }) == 0u) throw;
        }
        if (sampler == nullptr) sampler = std::make_shared<Sampler>(context, resource, borderMapping, hostBorder);
        // The cap keeps live samplers well below the device's limit (NVIDIA: ~4000); a set in flight
        // still holds the evicted sampler through its own shared_ptr.
        while (entries.size() >= capacity) {
            const auto oldest = std::min_element(entries.begin(), entries.end(), [](const auto& left, const auto& right) { return left.second.lastUse < right.second.lastUse; });
            entries.erase(oldest);
        }
        entries.emplace(key, Entry{sampler, clock});
        return sampler;
    }

    void RequireFilterMinmax(const Context& context, VkFormat format, std::uint64_t samplerMask, std::span<const std::shared_ptr<Sampler>> samplers) {
        bool filtered = false;
        for (auto mask = samplerMask; mask != 0u; mask &= mask - 1u) {
            const auto element = static_cast<std::uint32_t>(std::countr_zero(mask));
            if (element >= samplers.size()) Require(false, "a sampled texture is paired with sampler element " + std::to_string(element) + ", which its shader does not bind");
            filtered = filtered || samplers[element]->RequiresFilterMinmax();
        }
        if (!filtered) return;
        VkFormatProperties properties{};
        context.formatProperties(context.physical, format, &properties);
        if ((properties.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_MINMAX_BIT_EXT) == 0) Require(false, "a sampled texture whose format " + std::to_string(format) + " does not support min/max filtering is sampled through a min or max reduction sampler with linear filtering");
    }

    bool Sampler::ForcesDegamma() const {
        return forcesDegamma;
    }
    bool Sampler::DisablesDegamma() const {
        return disablesDegamma;
    }

    bool ForcesDegammaOn(std::uint32_t guestFormat, std::uint64_t samplerMask, std::span<const std::shared_ptr<Sampler>> samplers) {
        if (IsSrgbTextureFormat(guestFormat) || IgnoresForcedDegamma(guestFormat)) return false;
        for (auto mask = samplerMask; mask != 0u; mask &= mask - 1u) {
            const auto element = static_cast<std::uint32_t>(std::countr_zero(mask));
            if (element < samplers.size() && samplers[element]->ForcesDegamma()) return true;
        }
        return false;
    }

    bool DisablesDegammaOn(std::uint32_t guestFormat, std::uint64_t samplerMask, std::span<const std::shared_ptr<Sampler>> samplers) {
        bool disabled = false;
        bool enabled = false;
        for (auto mask = samplerMask; mask != 0u; mask &= mask - 1u) {
            const auto element = static_cast<std::uint32_t>(std::countr_zero(mask));
            Require(element < samplers.size(), "a sampled texture is paired with an unbound sampler element " + std::to_string(element));
            const auto& sampler = samplers[element];
            disabled = disabled || sampler->DisablesDegamma();
            enabled = enabled || !sampler->DisablesDegamma();
        }
        if (!IsSrgbTextureFormat(guestFormat)) return false;
        Require(!disabled || !enabled, "an sRGB texture is paired with both ordinary and SKIP_DEGAMMA samplers, which needs distinct sampled views and is not implemented");
        return disabled;
    }

    void RequireBorderSwizzle(std::uint32_t bcSwizzle, std::uint64_t samplerMask, std::span<const std::shared_ptr<Sampler>> samplers) {
        constexpr std::uint32_t BcSwizzleXyzw = 0u;
        constexpr std::uint32_t BcSwizzleZyxw = 4u;
        if (bcSwizzle == BcSwizzleXyzw || bcSwizzle == BcSwizzleZyxw) return;
        for (auto mask = samplerMask; mask != 0u; mask &= mask - 1u) {
            const auto element = static_cast<std::uint32_t>(std::countr_zero(mask));
            if (element >= samplers.size()) Require(false, "a sampled texture is paired with sampler element " + std::to_string(element) + ", which its shader does not bind");
            if (samplers[element]->ReadsOpaqueBlackBorder()) Require(false, "a sampled texture whose BC swizzle " + std::to_string(bcSwizzle) + " moves the alpha channel is sampled through an opaque black border, which is not implemented");
        }
    }

    std::uint32_t BorderMappingKey(const std::optional<BorderComponentMapping>& mapping) {
        if (!mapping.has_value()) return 0u;
        std::uint32_t key = 1u | (mapping->srgb ? 2u : 0u);
        const auto swizzles = Swizzles(mapping->components);
        for (std::size_t component = 0; component < swizzles.size(); ++component) key |= (static_cast<std::uint32_t>(swizzles[component]) & 7u) << (2u + 3u * component);
        return key;
    }

    std::optional<HostBorder> HostOrderBorder(const Context& context, VkBorderColor border, const BorderColor& tableColor, std::uint32_t guestFormat) {
        if (!context.customBorderColor || context.customBorderColorSamplers == nullptr) return std::nullopt;
        const auto guest = GuestBorder(border, tableColor);
        auto host = guest;
        if (const auto offsets = PackedIntegerOffsets(guestFormat); IsIntegerBorder(border) && !offsets.empty()) {
            host[0] = 0u;
            for (std::size_t component = 0; component < offsets.size(); ++component) host[0] |= guest[component] << offsets[component];
        } else {
            for (std::size_t component = guest.size(); component-- > 0u;) {
                const auto channel = TextureComponentChannel(guestFormat, static_cast<VkComponentSwizzle>(VK_COMPONENT_SWIZZLE_R + component));
                host[static_cast<std::size_t>(channel - VK_COMPONENT_SWIZZLE_R)] = guest[component];
            }
        }
        if (guestFormat == static_cast<std::uint32_t>(ShaderRecompiler::IrBufferFormat::Format4_4_4_4UNorm) && (host != guest || border == VK_BORDER_COLOR_FLOAT_CUSTOM_EXT)) {
            for (auto& value : host) value = std::bit_cast<float>(value) > 0.0f ? std::bit_cast<std::uint32_t>(std::min(std::bit_cast<float>(value), 1.0f)) : 0u;
            return HostBorder{host, ResolveTextureFormat(guestFormat)};
        }
        if (host == guest) return std::nullopt;
        return HostBorder{host};
    }

    std::optional<HostBorder> CommonHostBorder(const Context& context, const Sampler& sampler, const std::optional<BorderComponentMapping>& mapping, std::span<const std::uint32_t> guestFormats) {
        if (guestFormats.empty()) return std::nullopt;
        const auto host = sampler.HostBorderFor(context, guestFormats.front());
        for (const auto guestFormat : guestFormats.subspan(1)) {
            if (sampler.HostBorderFor(context, guestFormat) != host) {
                static std::once_flag once;
                std::call_once(once, [] { APS5_LOG_CHARS_OUT("Sampler: a sampler with a border is paired with textures of different host channel orders, so it keeps the border of the common order"); });
                return std::nullopt;
            }
        }
        const bool swizzled = context.borderColorSwizzleFromImage || mapping.has_value();
        if (!swizzled && !IsIntegerBorder(sampler.GuestBorderType())) return std::nullopt;
        return host;
    }

    std::optional<BorderComponentMapping> OpaqueBlackBorderMapping(const Context& context, std::span<const OpaqueBlackPairing> pairings) {
        if (context.borderColorSwizzleFromImage || pairings.empty()) return std::nullopt;
        if (std::all_of(pairings.begin(), pairings.end(), [&](const OpaqueBlackPairing& pairing) { return Compatible(context, std::nullopt, pairing); })) return std::nullopt;
        if (!context.borderColorSwizzle) {
            static std::once_flag once;
            std::call_once(once, [] { APS5_LOG_CHARS_OUT("Sampler: the device lacks VK_EXT_border_color_swizzle, so an opaque black border that a texture's swizzle moves keeps the host's unswizzled border"); });
            return std::nullopt;
        }
        const BorderComponentMapping mapping = std::find_if(pairings.begin(), pairings.end(), [&](const OpaqueBlackPairing& pairing) { return !Compatible(context, std::nullopt, pairing); })->view;
        for (const auto& pairing : pairings) {
            if (!SameMapping(mapping, pairing.view)) {
                static std::once_flag once;
                std::call_once(once, [] { APS5_LOG_CHARS_OUT("Sampler: a sampler with an opaque black border is paired with textures of different swizzles, one of which moves the border, so it keeps the host's unswizzled border"); });
                return std::nullopt;
            }
            if (!SwizzlesLikeGuest(context, pairing) || HostOpaqueBlack(context, pairing.guestFormat) != HostOpaqueBlack(context, pairings.front().guestFormat)) {
                static std::once_flag once;
                std::call_once(once, [] { APS5_LOG_CHARS_OUT("Sampler: a texture whose host channel order changes the swizzled opaque black border of its sampler keeps the host's unswizzled border"); });
                return std::nullopt;
            }
        }
        return mapping;
    }

    bool CheckOpaqueBlackPairing(const Context& context, const OpaqueBlackPairing& pairing, std::uint64_t samplerMask, std::span<const std::shared_ptr<Sampler>> samplers) {
        for (auto mask = samplerMask; mask != 0u; mask &= mask - 1u) {
            const auto element = static_cast<std::uint32_t>(std::countr_zero(mask));
            if (element >= samplers.size()) Require(false, "a sampled texture is paired with sampler element " + std::to_string(element) + ", which its shader does not bind");
            const auto& sampler = *samplers[element];
            const bool swizzled = context.borderColorSwizzleFromImage || Compatible(context, sampler.BorderMapping(), pairing);
            const bool ordered = sampler.HostBorderFor(context, pairing.guestFormat) == sampler.AppliedHostBorder();
            if (sampler.ReadsOpaqueBlackBorder() && !(swizzled && ordered)) {
                static std::once_flag once;
                std::call_once(once, [] { APS5_LOG_CHARS_OUT("Sampler: an image table texture whose swizzle disagrees with the opaque black border mapping of its sampler gets its sampler's border"); });
                return false;
            }
        }
        return true;
    }

    void RequireDisablesDegammaOn(std::uint32_t guestFormat, std::uint64_t samplerMask, std::span<const std::shared_ptr<Sampler>> samplers) {
        if (!IsSrgbTextureFormat(guestFormat)) return;
        for (auto mask = samplerMask; mask != 0u; mask &= mask - 1u) {
            const auto element = static_cast<std::uint32_t>(std::countr_zero(mask));
            if (element < samplers.size() && samplers[element]->DisablesDegamma()) {
                Require(false, "guest sampler descriptor disables degamma with an sRGB texture, which is not implemented");
            }
        }
    }

}
