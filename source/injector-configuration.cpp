#include "injector-configuration.h"

#include <cmath>
#include <cstdlib>
#include <iostream>

#if LSB_DROPPING
InjectionConfigurationBase::InjectionConfigurationBase(
	const int64_t id, const size_t bitDepth, const size_t lsbDropped)
	: m_configurationId(id),
	  m_bitDepth(bitDepth),
	  m_bitDepthShift(ComputeBitDepthShift(bitDepth)),
	  m_LSBDropped(lsbDropped),
	  m_lsbDropMask((lsbDropped < BYTE_SIZE)
	      ? static_cast<uint8_t>(std::numeric_limits<uint8_t>::max() << lsbDropped)
	      : uint8_t{0}) {
	if (m_LSBDropped >= BYTE_SIZE) {
		std::cerr << "ApproxSS Error: LSB-Dropping " << BYTE_SIZE
		          << " or more bits is unsupported.\n";
		PIN_ExitProcess(EXIT_FAILURE);
	}

	if (m_LSBDropped >= m_bitDepth) {
		std::cerr << "ApproxSS Warning: LSB-Dropping (" << m_LSBDropped
		          << " bits) is greater than or equal to BitDepth ("
		          << m_bitDepth << " bits).\n";
	}
}
#endif

/////////////////////////////////////////////////////////////////////////
//                  InjectionConfigurationReference
/////////////////////////////////////////////////////////////////////////

std::array<bool, ErrorCategory::Size> InjectionConfigurationReference::ComputeInjectability() const noexcept {
	std::array<bool, ErrorCategory::Size> injectable{};
	for (size_t i = 0; i < ErrorCategory::Size; ++i) {
		bool active = HasActiveBER(GetBer(i));
#if LSB_DROPPING
	#if ENABLE_PASSIVE_INJECTION
		if (i != ErrorCategory::Passive) {
			active = active || HasLSBDropping();
		}
	#else
		active = active || HasLSBDropping();
	#endif
#endif
		injectable[i] = active;
	}
	return injectable;
}

BufferMode InjectionConfigurationReference::ComputeBufferMode() const noexcept {
	const bool hasActive = m_isInjectable[ErrorCategory::Read]
	                    || m_isInjectable[ErrorCategory::Write];

#if ENABLE_PASSIVE_INJECTION
	const bool hasPassive = m_isInjectable[ErrorCategory::Passive];
	if (hasActive && hasPassive) {
		return BufferMode::ActiveAndPassive;
	}
	if (hasPassive) {
		return BufferMode::Passive;
	}
#endif

	return hasActive ? BufferMode::Active : BufferMode::Precise;
}

std::array<InjectionSampling::InjectionPlan, ErrorCategory::Size>
InjectionConfigurationReference::BuildPlans() const noexcept {
	std::array<InjectionSampling::InjectionPlan, ErrorCategory::Size> plans{};
	const size_t bitDepth = m_bitDepth;

	for (size_t cat = 0; cat < ErrorCategory::Size; ++cat) {
#if LSB_DROPPING
		const bool catHasLSBDropping =
	#if ENABLE_PASSIVE_INJECTION
			(cat != ErrorCategory::Passive) && HasLSBDropping();
	#else
			HasLSBDropping();
	#endif
		const size_t countStart = catHasLSBDropping ? GetLSBDropped() : 0;
#else
		constexpr bool   catHasLSBDropping = false;
		constexpr size_t countStart        = 0;
#endif

#if MULTIPLE_BER_ELEMENT
		plans[cat] = InjectionSampling::BuildBerPlan(GetBer(cat), bitDepth, countStart, catHasLSBDropping);
#else
		InjectionSampling::UniformPlan& plan = plans[cat];
		const double ber                     = GetBer(cat);
		plan.ber                             = ber;
		plan.hasActiveBer                    = HasActiveBER(ber) && (ber > 0.0);

		if (!plan.hasActiveBer || bitDepth == 0 || countStart >= bitDepth) {
			plan.useGeometric = false;
			plan.canFastBatch = false;
		} else if (ber < 0.125) {
			plan.useGeometric      = true;
			plan.negInvLogSurvival = -1.0 / std::log1p(-ber);
			plan.berThreshold      = 0;
			plan.canFastBatch      = (!catHasLSBDropping && bitDepth <= 64);
		} else if (ber < 1.0) {
			plan.useGeometric      = false;
			plan.negInvLogSurvival = 0.0;
			plan.berThreshold      = static_cast<uint64_t>(ber * 0x1.0p64);
			plan.canFastBatch      = false;
		} else {
			plan.useGeometric      = false;
			plan.negInvLogSurvival = 0.0;
			plan.berThreshold      = 0;
			plan.canFastBatch      = false;
		}
#endif
	}

	return plans;
}

#if MULTIPLE_BER_ELEMENT
	InjectionSampling::BerPlan InjectionSampling::BuildBerPlan(
		const double* const ber,
		const size_t bitDepth,
		const size_t countStart,
		const bool hasLSBDropping) noexcept
	{
		BerPlan plan{};
		plan.hasActiveBer = (ber != nullptr);

		if (!plan.hasActiveBer || bitDepth == 0 || countStart >= bitDepth || bitDepth > 64) {
			plan.mode         = SkipMode::AllDeterministic;
			plan.canFastBatch = false;
			return plan;
		}

		double s1          = 0.0;
		double s2          = 0.0;
		double logSurvival = 0.0;

		for (size_t k = bitDepth; k-- > countStart;) {
			const double p    = ber[k];
			plan.berValues[k] = p;
			if (p <= 0.0) {
				plan.condProb1[k] = 0.0;
				plan.condProb2[k] = 0.0;
			} else if (p >= 1.0) {
				plan.alwaysFlipMask |= (uint64_t{1} << k);
				plan.condProb1[k]    = 0.0;
				plan.condProb2[k]    = 0.0;
			} else {
				plan.activeRandomMask |= (uint64_t{1} << k);
				const double newS2     = p * s1 + (1.0 - p) * s2;
				const double newS1     = p + (1.0 - p) * s1;
				plan.condProb1[k]      = p / newS1;
				plan.condProb2[k]      = (newS2 > 0.0) ? ((p * s1) / newS2) : 0.0;
				s1                     = newS1;
				s2                     = newS2;
				logSurvival           += std::log1p(-p);
			}
		}

		if (plan.activeRandomMask == 0) {
			plan.mode         = SkipMode::AllDeterministic;
			plan.canFastBatch = false;
		} else if (s1 < 0.25 && logSurvival < 0.0) {
			plan.mode              = (plan.alwaysFlipMask == 0)
				? SkipMode::GeometricSkipNoAlways
				: SkipMode::GeometricSkipWithAlways;
			plan.negInvLogSurvival = -1.0 / logSurvival;
			plan.canFastBatch      = (!hasLSBDropping && plan.mode == SkipMode::GeometricSkipNoAlways);

			const unsigned numActive = static_cast<unsigned>(__builtin_popcountll(plan.activeRandomMask));
			if (numActive == 1) {
				plan.singleActiveMask = plan.activeRandomMask;
			} else {
				const bool hasMulti    = (s2 > 0.0);
				const size_t nOutcomes = static_cast<size_t>(numActive) + (hasMulti ? 1u : 0u);
				size_t K = 2;
				while (K < nOutcomes) { K <<= 1; }
				plan.aliasMask  = static_cast<uint32_t>(K - 1);
				plan.aliasShift = static_cast<uint8_t>(__builtin_ctz(static_cast<unsigned>(K)));

				double  probs[BerPlan::kMaxAliasBuckets]{};
				uint8_t bits[BerPlan::kMaxAliasBuckets]{};

				const double survival = std::exp(logSurvival);
				size_t idx = 0;
				uint64_t rem = plan.activeRandomMask;
				while (rem != 0) {
					const unsigned bit = static_cast<unsigned>(__builtin_ctzll(rem));
					rem &= (rem - 1);
					const double p = plan.berValues[bit];
					probs[idx]     = (p / (1.0 - p)) * (survival / s1);
					bits[idx]      = static_cast<uint8_t>(bit);
					++idx;
				}
				if (hasMulti) {
					probs[idx] = s2 / s1;
					bits[idx]  = BerPlan::kMultiBitSentinel;
					++idx;
				}
				for (size_t j = idx; j < K; ++j) {
					probs[j] = 0.0;
					bits[j]  = bits[0];
				}

				double sum = 0.0;
				for (size_t j = 0; j < nOutcomes; ++j) { sum += probs[j]; }
				const double scaleK = static_cast<double>(K) / sum;

				double scaled[BerPlan::kMaxAliasBuckets]{};
				size_t smallStack[BerPlan::kMaxAliasBuckets]{};
				size_t largeStack[BerPlan::kMaxAliasBuckets]{};
				size_t smallTop = 0;
				size_t largeTop = 0;

				for (size_t j = 0; j < K; ++j) {
					scaled[j] = probs[j] * scaleK;
					if (scaled[j] < 1.0) { smallStack[smallTop++] = j; }
					else                 { largeStack[largeTop++] = j; }
				}

				double  bProb[BerPlan::kMaxAliasBuckets]{};
				uint8_t bBitA[BerPlan::kMaxAliasBuckets]{};
				uint8_t bBitB[BerPlan::kMaxAliasBuckets]{};

				while (smallTop > 0 && largeTop > 0) {
					const size_t l = smallStack[--smallTop];
					const size_t g = largeStack[--largeTop];
					bProb[l]  = scaled[l];
					bBitA[l]  = bits[l];
					bBitB[l]  = bits[g];
					scaled[g] = (scaled[g] + scaled[l]) - 1.0;
					if (scaled[g] < 1.0) { smallStack[smallTop++] = g; }
					else                 { largeStack[largeTop++] = g; }
				}
				while (largeTop > 0) { const size_t g = largeStack[--largeTop]; bProb[g] = 1.0; bBitA[g] = bits[g]; bBitB[g] = bits[g]; }
				while (smallTop > 0) { const size_t l = smallStack[--smallTop]; bProb[l] = 1.0; bBitA[l] = bits[l]; bBitB[l] = bits[l]; }

				const double probScale = std::ldexp(1.0, 64 - static_cast<int>(plan.aliasShift));
				for (size_t j = 0; j < K; ++j) {
					plan.alias[j].bitA = bBitA[j];
					plan.alias[j].bitB = bBitB[j];
					if (bBitA[j] == bBitB[j] || bProb[j] >= 1.0) {
						plan.alias[j].prob = std::numeric_limits<uint64_t>::max();
					} else if (bProb[j] <= 0.0) {
						plan.alias[j].prob = 0;
					} else {
						plan.alias[j].prob = static_cast<uint64_t>(bProb[j] * probScale);
					}
				}
			}
		} else {
			plan.mode         = SkipMode::DirectPerBit;
			plan.canFastBatch = false;
		}

		return plan;
	}
#endif

std::string InjectionConfigurationReference::BerToString(const std::unique_ptr<double[]>& ber) const {
	if (!ber || m_bitDepth == 0) {
		return std::to_string(0.0) + ";";
	}

	std::string s;
	for (size_t i = 0; i < m_bitDepth; ++i) {
		if (i > 0) {
			s += ", ";
		}
		s += std::to_string(ber[i]);
	}
	return s + ";";
}

std::string InjectionConfigurationReference::BerToString(const double ber) const {
	return std::to_string(ber) + ";";
}

std::string InjectionConfigurationReference::toString(const std::string& lineStart) const {
	std::string s;
	s += lineStart + "ConfigurationId: " + std::to_string(m_configurationId) + "\n";
	s += lineStart + "BitDepth: " + std::to_string(m_bitDepth) + "\n";

#if LSB_DROPPING
	s += lineStart + "LSBDropped: " + std::to_string(m_LSBDropped) + "\n";
#endif

	for (size_t errorCat = 0; errorCat < ErrorCategory::Size; ++errorCat) {
		s += lineStart + ErrorCategoryNames[errorCat] + "Ber: "
		     + BerToString(m_bers[errorCat]) + "\n";
	}

	return s;
}

/////////////////////////////////////////////////////////////////////////
//                  InjectionConfigurationLocal
/////////////////////////////////////////////////////////////////////////

InjectionConfigurationLocal::InjectionConfigurationLocal(
	const InjectionConfigurationReference& reference)
	: InjectionConfigurationBase(reference),
	  m_reference(reference),
	  m_isInjectable(reference.GetInjectability()) {}