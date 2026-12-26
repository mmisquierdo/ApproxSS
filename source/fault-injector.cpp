#include "fault-injector.h"


std::array<std::default_random_engine, FaultInjector::genSize> FaultInjector::generator;
std::uniform_real_distribution<double> FaultInjector::occurrenceDistribution{0.0f, 1.0f};

FaultInjector::FaultInjector(const InjectionConfigurationReference& injectorCfg) : InjectionConfigurationLocal(injectorCfg) {}

#if !MULTIPLE_BER_ELEMENT
	IF_LSBDROPPED_ELSE(bool, void) FaultInjector::InjectFault(uint8_t* const __restrict__ data, const double ber, ApproximateBuffer* const toBackup IF_COMMA_LOGGING_FAULTS(uint64_t* const injectedByBit)) {
		++g_injectionCalls;
		bool isFaultInjected = false;

		#if LSB_DROPPING
			bool isRandomFaultInjected = false;

			if (this->HasLSBDropping()) {
				if (toBackup) {
					toBackup->BackupReadData(data, true);
					isFaultInjected = true;
				}

				data[0] = data[0] & (FaultInjector::bitDroppingMask << this->GetLSBDropped()); //always sets first bit to zero, cant rely on toBackup because of write-faults
			}

			if (!FaultInjector::HasActiveBER(ber)) {
				return this->HasLSBDropping();
			}

			const size_t countStart = this->GetLSBDropped();;
		#else
			constexpr size_t countStart = 0;
		#endif
		
		for (size_t bitCount = countStart; bitCount < this->GetBitDepth(); ++bitCount) {
			const double randomProbability = FaultInjector::occurrenceDistribution(FaultInjector::generator[bitCount % FaultInjector::genSize]);

			if (randomProbability < ber) {
				if (toBackup && !isFaultInjected) {
					toBackup->BackupReadData(data); //isLSBDrop = false
					isFaultInjected = true;
					#if LSB_DROPPING
						isRandomFaultInjected = true;
					#endif
				}

				const uint8_t faultMask = FaultInjector::bitMask << (bitCount % BYTE_SIZE);
				data[bitCount/BYTE_SIZE] ^= faultMask;

				#if LOG_FAULTS
					++injectedByBit[bitCount];
				#endif
			}
		}

		#if LSB_DROPPING
			return isRandomFaultInjected;
		#endif
	}
#else
	IF_LSBDROPPED_ELSE(bool, void) FaultInjector::InjectFault(uint8_t* const __restrict__ data, double const * const ber, ApproximateBuffer* const toBackup IF_COMMA_LOGGING_FAULTS(uint64_t* const injectedByBit)) {
		++g_injectionCalls;
		bool isFaultInjected = false;

		#if LSB_DROPPING
			bool isRandomFaultInjected = false;

			if (this->HasLSBDropping()) {
				if (toBackup) {
					toBackup->BackupReadData(data, true);
					isFaultInjected = true;
				}

				data[0] = data[0] & (FaultInjector::bitDroppingMask << this->GetLSBDropped()); //always sets first bit to zero
			}

			if (!FaultInjector::HasActiveBER(ber)) {
				return this->HasLSBDropping();
			}

			const size_t countStart = this->GetLSBDropped();;
		#else
			constexpr size_t countStart = 0;
		#endif
		
		for (size_t bitCount = countStart; bitCount < this->GetBitDepth(); ++bitCount) {
			const double randomProbability = FaultInjector::occurrenceDistribution(FaultInjector::generator[bitCount % FaultInjector::genSize]);

			if (randomProbability < ber[bitCount]) {
				if (toBackup && !isFaultInjected) {
					toBackup->BackupReadData(data); //isLSBDrop = false
					isFaultInjected = true;
				}
				#if LSB_DROPPING
					isRandomFaultInjected = true;
				#endif

				const uint8_t faultMask = FaultInjector::bitMask << (bitCount % BYTE_SIZE);
				data[bitCount/BYTE_SIZE] ^= faultMask;

				#if LOG_FAULTS
					++injectedByBit[bitCount];
				#endif
			}
		}

		#if LSB_DROPPING
			return isRandomFaultInjected;
		#endif
	}
#endif

#if OVERCHARGE_FLIP_BACK
	void FaultInjector::InjectFaultOvercharged(uint8_t* const __restrict__ data, double ber IF_COMMA_LOGGING_FAULTS(uint64_t* const injectedByBit)) {
		++g_injectionCalls;

		#if LOG_FAULTS
			const uint64_t times = static_cast<uint64_t>(std::floor(ber));
			for (size_t i = 0; i < this->GetBitDepth(); ++i) {
				injectedByBit[i] += times;
			}
		#endif

		ber = std::fmod(ber, 2);

		if (ber >= 1) {			
			for (ssize_t toFlip = static_cast<ssize_t>(this->GetBitDepth()); toFlip > 0; toFlip -= BYTE_SIZE) {
				const uint8_t faultMask = static_cast<uint8_t>((0x01 << (static_cast<size_t>(toFlip) % BYTE_SIZE)) - 1);
				const size_t index = (this->GetBitDepth() - static_cast<size_t>(toFlip)) / BYTE_SIZE;

				data[index] ^= faultMask;
			}			
			
			ber -= 1;

			if (ber == 0) {
				return;
			}
		}

		this->InjectFault(data, ber, nullptr IF_COMMA_LOGGING_FAULTS(injectedByBit));
	}
#endif

const CustomInjector::ZigguratExp1 CustomInjector::zigguratExp1;
CustomInjector::FastRng64 CustomInjector::fastRng;

double CustomInjector::FastRng64::DrawExp1Slow(size_t idx, uint64_t u) noexcept {
	const ZigguratExp1& z = CustomInjector::zigguratExp1;
	while (true) {
		if (idx == 0) {
			return z.r - this->DrawNegExp();
		}
		const double x   = (static_cast<double>(static_cast<int64_t>(u)) + 0.5) * z.we[idx];
		const double fLo = z.fe[idx - 1];
		const double fHi = z.fe[idx];
		if (fLo + this->NextDouble01() * (fHi - fLo) < std::exp(-x)) {
			return x;
		}
		const uint64_t r = this->Next();
		idx = static_cast<size_t>(r & 0xFFu);
		u   = r >> 8;
		if (u < z.ke[idx]) {
			return (static_cast<double>(static_cast<int64_t>(u)) + 0.5) * z.we[idx];
		}
	}
}

CustomInjector::CustomInjector(const InjectionConfigurationReference& injectorCfg)
	: FaultInjector(injectorCfg)
	, m_cachedBitDepth(this->GetBitDepth())
	#if LSB_DROPPING
	, m_cachedHasLSBDropping(this->HasLSBDropping())
	, m_cachedCountStart(m_cachedHasLSBDropping ? this->GetLSBDropped() : 0)
	, m_cachedLsbDropMask(static_cast<uint8_t>(CustomInjector::bitDroppingMask << m_cachedCountStart))
	#endif
	, m_cachedCanFastBatch(!m_cachedHasLSBDropping && m_cachedBitDepth > 0 && m_cachedBitDepth <= 64)
{
	#if MULTIPLE_BER_ELEMENT
		this->m_hotEntry      = this->m_skipCache.data();
		this->m_fastReadEntry = this->m_skipCache.data();
	#else
		this->m_hotEntry      = this->m_uniformSkipCache.data();
		this->m_fastReadEntry = this->m_uniformSkipCache.data();
	#endif
}

void CustomInjector::ApplyFlipMask(
	uint8_t* const __restrict__ data,
	const size_t bitDepth,
	const uint64_t flipMask,
	ApproximateBuffer* const toBackup
	IF_COMMA_LOGGING_FAULTS(uint64_t* const __restrict__ injectedByBit))
{
	if (toBackup) {
		toBackup->BackupReadData(data);
	}

	switch (__builtin_expect(bitDepth, 8)) {
		case 64: {
			uint64_t v;
			std::memcpy(&v, data, sizeof(v));
			v ^= flipMask;
			std::memcpy(data, &v, sizeof(v));
			break;
		}
		case 32: {
			uint32_t v;
			std::memcpy(&v, data, sizeof(v));
			v ^= static_cast<uint32_t>(flipMask);
			std::memcpy(data, &v, sizeof(v));
			break;
		}
		case 16: {
			uint16_t v;
			std::memcpy(&v, data, sizeof(v));
			v ^= static_cast<uint16_t>(flipMask);
			std::memcpy(data, &v, sizeof(v));
			break;
		}
		case 8:
			data[0] ^= static_cast<uint8_t>(flipMask);
			break;
		default: {
			uint64_t m = flipMask;
			while (m != 0) {
				const unsigned bit = static_cast<unsigned>(__builtin_ctzll(m));
				data[bit >> 3] ^= static_cast<uint8_t>(1u << (bit & 7u));
				m &= (m - 1);
			}
			break;
		}
	}

	#if LOG_FAULTS
		uint64_t m = flipMask;
		while (m != 0) {
			const unsigned bit = static_cast<unsigned>(__builtin_ctzll(m));
			++injectedByBit[bit];
			m &= (m - 1);
		}
	#endif
}

#if MULTIPLE_BER_ELEMENT
	const CustomInjector::BerPlan* CustomInjector::GetOrCreatePlanSlow(
		double const* const ber,
		const size_t countStart,
		const size_t bitDepth) noexcept
	{
		#if PIN_LOCKED
			static std::atomic_flag s_planLock = ATOMIC_FLAG_INIT;
			while (s_planLock.test_and_set(std::memory_order_acquire)) {}
			struct Guard {
				std::atomic_flag& f;
				~Guard() noexcept { f.clear(std::memory_order_release); }
			} lockGuard{s_planLock};
		#endif

		static std::vector<std::unique_ptr<BerPlan>> s_plans;

		for (const std::unique_ptr<BerPlan>& existing : s_plans) {
			if (existing->countStart != countStart || existing->bitDepth != bitDepth) {
				continue;
			}
			bool match = true;
			for (size_t k = countStart; k < bitDepth; ++k) {
				if (existing->berValues[k] != ber[k]) {
					match = false;
					break;
				}
			}
			if (match) {
				return existing.get();
			}
		}

		auto plan        = std::make_unique<BerPlan>();
		plan->countStart = countStart;
		plan->bitDepth   = bitDepth;

		double s1          = 0.0; // P(>=1 flip in [k, bitDepth))
		double s2          = 0.0; // P(>=2 flips in [k, bitDepth))
		double logSurvival = 0.0;

		for (size_t k = bitDepth; k-- > countStart;) {
			const double p     = ber[k];
			plan->berValues[k] = p;
			if (p <= 0.0) {
				plan->condProb1[k] = 0.0;
				plan->condProb2[k] = 0.0;
			} else if (p >= 1.0) {
				plan->alwaysFlipMask |= (uint64_t{1} << k);
				plan->condProb1[k]    = 0.0;
				plan->condProb2[k]    = 0.0;
			} else {
				plan->activeRandomMask |= (uint64_t{1} << k);
				const double newS2      = p * s1 + (1.0 - p) * s2;
				const double newS1      = p + (1.0 - p) * s1;
				plan->condProb1[k]      = p / newS1;
				plan->condProb2[k]      = (newS2 > 0.0) ? ((p * s1) / newS2) : 0.0;
				s1                      = newS1;
				s2                      = newS2;
				logSurvival            += std::log1p(-p);
			}
		}

		if (plan->activeRandomMask == 0) {
			plan->mode = SkipMode::AllDeterministic;
		} else if (s1 < 0.25 && logSurvival < 0.0) {
			plan->mode              = (plan->alwaysFlipMask == 0)
				? SkipMode::GeometricSkipNoAlways
				: SkipMode::GeometricSkipWithAlways;
			plan->negInvLogSurvival = -1.0 / logSurvival;

			const unsigned numActive = static_cast<unsigned>(__builtin_popcountll(plan->activeRandomMask));
			if (numActive == 1) {
				plan->singleActiveMask = plan->activeRandomMask;
			} else {
				// Build exact Walker/Vose Alias Table over single-bit flips + multi-bit sentinel
				const bool hasMulti    = (s2 > 0.0);
				const size_t nOutcomes = static_cast<size_t>(numActive) + (hasMulti ? 1u : 0u);
				size_t K = 2;
				while (K < nOutcomes) {
					K <<= 1;
				}
				plan->aliasMask  = static_cast<uint32_t>(K - 1);
				plan->aliasShift = static_cast<uint8_t>(__builtin_ctz(static_cast<unsigned>(K)));

				double  probs[BerPlan::kMaxAliasBuckets]{};
				uint8_t bits[BerPlan::kMaxAliasBuckets]{};

				const double survival = std::exp(logSurvival);
				size_t idx = 0;
				uint64_t rem = plan->activeRandomMask;
				while (rem != 0) {
					const unsigned bit = static_cast<unsigned>(__builtin_ctzll(rem));
					rem &= (rem - 1);
					const double p = plan->berValues[bit];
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
				for (size_t j = 0; j < nOutcomes; ++j) {
					sum += probs[j];
				}
				const double scaleK = static_cast<double>(K) / sum;

				double scaled[BerPlan::kMaxAliasBuckets]{};
				size_t smallStack[BerPlan::kMaxAliasBuckets]{};
				size_t largeStack[BerPlan::kMaxAliasBuckets]{};
				size_t smallTop = 0;
				size_t largeTop = 0;

				for (size_t j = 0; j < K; ++j) {
					scaled[j] = probs[j] * scaleK;
					if (scaled[j] < 1.0) {
						smallStack[smallTop++] = j;
					} else {
						largeStack[largeTop++] = j;
					}
				}

				double  bProb[BerPlan::kMaxAliasBuckets]{};
				uint8_t bBitA[BerPlan::kMaxAliasBuckets]{};
				uint8_t bBitB[BerPlan::kMaxAliasBuckets]{};

				while (smallTop > 0 && largeTop > 0) {
					const size_t l = smallStack[--smallTop];
					const size_t g = largeStack[--largeTop];
					bProb[l] = scaled[l];
					bBitA[l] = bits[l];
					bBitB[l] = bits[g];
					scaled[g] = (scaled[g] + scaled[l]) - 1.0;
					if (scaled[g] < 1.0) {
						smallStack[smallTop++] = g;
					} else {
						largeStack[largeTop++] = g;
					}
				}
				while (largeTop > 0) {
					const size_t g = largeStack[--largeTop];
					bProb[g] = 1.0;
					bBitA[g] = bits[g];
					bBitB[g] = bits[g];
				}
				while (smallTop > 0) {
					const size_t l = smallStack[--smallTop];
					bProb[l] = 1.0;
					bBitA[l] = bits[l];
					bBitB[l] = bits[l];
				}

				const double probScale = std::ldexp(1.0, 64 - static_cast<int>(plan->aliasShift));
				for (size_t j = 0; j < K; ++j) {
					plan->alias[j].bitA = bBitA[j];
					plan->alias[j].bitB = bBitB[j];
					if (bBitA[j] == bBitB[j] || bProb[j] >= 1.0) {
						plan->alias[j].prob = std::numeric_limits<uint64_t>::max();
					} else if (bProb[j] <= 0.0) {
						plan->alias[j].prob = 0;
					} else {
						plan->alias[j].prob = static_cast<uint64_t>(bProb[j] * probScale);
					}
				}
			}
		} else {
			plan->mode = SkipMode::DirectPerBit;
		}

		const BerPlan* const ptr = plan.get();
		s_plans.push_back(std::move(plan));
		return ptr;
	}

	CustomInjector::BerSkipSlot& CustomInjector::PopulateSkipSlotSlow(double const* const ber) noexcept {
		// Prefer an unused slot before evicting round-robin (avoiding active hot/fast-read slots)
		size_t slot = this->m_nextEvictSlot;
		for (size_t s = 0; s < kSkipCacheSlots; ++s) {
			if (this->m_skipCache[s].plan == nullptr) {
				slot = s;
				break;
			}
		}
		if (this->m_skipCache[slot].plan != nullptr) {
			while (&this->m_skipCache[slot] == this->m_hotEntry ||
			       &this->m_skipCache[slot] == this->m_fastReadEntry) {
				slot = (slot + 1) % kSkipCacheSlots;
			}
			this->m_nextEvictSlot = static_cast<uint8_t>((slot + 1) % kSkipCacheSlots);
		}

		const BerPlan* const plan = CustomInjector::GetOrCreatePlanSlow(ber, this->m_cachedCountStart, this->m_cachedBitDepth);

		BerSkipSlot& entry   = this->m_skipCache[slot];
		this->m_hotEntry     = &entry;
		entry.ber            = ber;
		entry.plan           = plan;
		entry.mode           = plan->mode;
		entry.canFastBatch   = (this->m_cachedCanFastBatch && plan->mode == SkipMode::GeometricSkipNoAlways) ? 1u : 0u;
		entry.elementsUntilNextFault =
			(plan->mode == SkipMode::GeometricSkipNoAlways || plan->mode == SkipMode::GeometricSkipWithAlways)
				? CustomInjector::DrawGeometricSkipPos(plan->negInvLogSurvival)
				: 0;

		return entry;
	}

	uint64_t CustomInjector::SampleMultiBitSlow(const BerPlan& plan) noexcept {
		uint64_t flipMask  = 0;
		uint64_t remaining = plan.activeRandomMask;

		// Phase 0: Condition on >= 2 bits flipping (exact, zero rejection)
		while (remaining != 0) {
			const unsigned bit = static_cast<unsigned>(__builtin_ctzll(remaining));
			remaining &= (remaining - 1);

			if ((remaining & (remaining - 1)) == 0) {
				// Only 1 bit left in remaining => both this bit and the last bit MUST flip
				flipMask |= (uint64_t{1} << bit) | remaining;
				return flipMask;
			}

			if (CustomInjector::fastRng.NextDouble01() < plan.condProb2[bit]) {
				flipMask |= (uint64_t{1} << bit);
				break;
			}
		}

		// Phase 1: 1 bit flipped => condition on >= 1 more bit flipping
		while (remaining != 0) {
			const unsigned bit = static_cast<unsigned>(__builtin_ctzll(remaining));
			remaining &= (remaining - 1);

			if (remaining == 0) {
				flipMask |= (uint64_t{1} << bit);
				return flipMask;
			}

			if (CustomInjector::fastRng.NextDouble01() < plan.condProb1[bit]) {
				flipMask |= (uint64_t{1} << bit);
				break;
			}
		}

		// Phase 2: >= 2 bits flipped => sample remaining bits independently
		while (remaining != 0) {
			const unsigned bit = static_cast<unsigned>(__builtin_ctzll(remaining));
			remaining &= (remaining - 1);

			if (CustomInjector::fastRng.NextDouble01() < plan.berValues[bit]) {
				flipMask |= (uint64_t{1} << bit);
			}
		}

		return flipMask;
	}

	IF_LSBDROPPED_ELSE(bool, void) CustomInjector::InjectFault(uint8_t* const __restrict__ data, double const* const __restrict__ ber, ApproximateBuffer* const toBackup IF_COMMA_LOGGING_FAULTS(uint64_t* const __restrict__ injectedByBit)) {
		static_assert(CustomInjector::bitMask == 0b01 && BYTE_SIZE == 8, "Direct flipMask XOR assumes 1-bit mask and 8-bit bytes");

		++g_injectionCalls;

	#if LSB_DROPPING
		bool isBackedUp = false;
		if (this->m_cachedHasLSBDropping) {
			if (toBackup) {
				toBackup->BackupReadData(data, true);
				isBackedUp = true;
			}
			data[0] &= this->m_cachedLsbDropMask;
		}

		if (!CustomInjector::HasActiveBER(ber)) {
			return this->m_cachedHasLSBDropping;
		}
	#else
		if (__builtin_expect(!CustomInjector::HasActiveBER(ber), 0)) {
			return;
		}
	#endif

		const size_t bitDepth = this->m_cachedBitDepth;
		if (__builtin_expect(this->m_cachedCountStart >= bitDepth, 0)) {
			#if LSB_DROPPING
				return this->m_cachedHasLSBDropping;
			#else
				return;
			#endif
		}

		// Rare fallback for elements wider than 64 bits (e.g. 80/128-bit types)
		if (__builtin_expect(bitDepth > 64, 0)) {
			bool injected = false;
			for (size_t bitCount = this->m_cachedCountStart; bitCount < bitDepth; ++bitCount) {
				const double p = ber[bitCount];
				if (p > 0.0 && (p >= 1.0 || CustomInjector::fastRng.NextDouble01() < p)) {
					if (toBackup
						#if LSB_DROPPING
							&& !isBackedUp
						#endif
							&& !injected) {
						toBackup->BackupReadData(data);
						#if LSB_DROPPING
							isBackedUp = true;
						#endif
					}
					injected = true;
					data[bitCount >> 3] ^= static_cast<uint8_t>(1u << (bitCount & 7u));
					#if LOG_FAULTS
						++injectedByBit[bitCount];
					#endif
				}
			}
			#if LSB_DROPPING
				return injected || this->m_cachedHasLSBDropping;
			#else
				return;
			#endif
		}

		BerSkipSlot& entry  = this->GetOrInitSkipSlot(ber);
		const BerPlan& plan = *entry.plan;
		uint64_t flipMask   = plan.alwaysFlipMask;

		if (__builtin_expect(entry.mode == SkipMode::GeometricSkipNoAlways, 1)) {
			if (__builtin_expect(entry.elementsUntilNextFault > 0, 1)) {
				--entry.elementsUntilNextFault;
				#if LSB_DROPPING
					return this->m_cachedHasLSBDropping;
				#else
					return;
				#endif
			}
			flipMask = CustomInjector::SampleConditionalBits(plan);
			entry.elementsUntilNextFault = CustomInjector::DrawGeometricSkipPos(plan.negInvLogSurvival);
		} else if (entry.mode == SkipMode::GeometricSkipWithAlways) {
			if (__builtin_expect(entry.elementsUntilNextFault > 0, 1)) {
				--entry.elementsUntilNextFault;
			} else {
				flipMask |= CustomInjector::SampleConditionalBits(plan);
				entry.elementsUntilNextFault = CustomInjector::DrawGeometricSkipPos(plan.negInvLogSurvival);
			}
		} else if (entry.mode == SkipMode::DirectPerBit) {
			uint64_t remaining = plan.activeRandomMask;
			while (remaining != 0) {
				const unsigned bit = static_cast<unsigned>(__builtin_ctzll(remaining));
				remaining &= (remaining - 1);
				if (CustomInjector::fastRng.NextDouble01() < plan.berValues[bit]) {
					flipMask |= (uint64_t{1} << bit);
				}
			}
		}

		if (__builtin_expect(flipMask != 0, 0)) {
			ApproximateBuffer* const backupTarget =
				#if LSB_DROPPING
					isBackedUp ? nullptr : toBackup;
				#else
					toBackup;
				#endif
			CustomInjector::ApplyFlipMask(
				data, bitDepth, flipMask, backupTarget
				IF_COMMA_LOGGING_FAULTS(injectedByBit));
		}

		#if LSB_DROPPING
			return (flipMask != 0) || this->m_cachedHasLSBDropping;
		#endif
	}

	void CustomInjector::InjectFaultBatchSlow(
		uint8_t* const __restrict__ data,
		const size_t numElements,
		const size_t dataSize,
		double const* const __restrict__ ber,
		ApproximateBuffer* const toBackup
		IF_COMMA_LOGGING_FAULTS(uint64_t* const __restrict__ injectedByBit))
	{
		static_assert(CustomInjector::bitMask == 0b01 && BYTE_SIZE == 8, "Direct flipMask XOR assumes 1-bit mask and 8-bit bytes");

		if (__builtin_expect(!this->m_cachedHasLSBDropping && !CustomInjector::HasActiveBER(ber), 0)) {
			g_injectionCalls += numElements;
			return;
		}

		const size_t bitDepth = this->m_cachedBitDepth;
		if (__builtin_expect(bitDepth == 0, 0)) {
			g_injectionCalls += numElements;
			return;
		}

		if (__builtin_expect(this->m_cachedCanFastBatch, 1)) {
			BerSkipSlot& entry = this->GetOrInitSkipSlot(ber);
			if (__builtin_expect(entry.mode == SkipMode::GeometricSkipNoAlways, 1)) {
				g_injectionCalls += numElements;

				if (__builtin_expect(entry.elementsUntilNextFault >= numElements, 1)) {
					entry.elementsUntilNextFault -= numElements;
					return;
				}

				const BerPlan& plan = *entry.plan;
				size_t elem = static_cast<size_t>(entry.elementsUntilNextFault);
				while (elem < numElements) {
					const uint64_t flipMask = CustomInjector::SampleConditionalBits(plan);
					CustomInjector::ApplyFlipMask(
						data + elem * dataSize, bitDepth, flipMask, toBackup
						IF_COMMA_LOGGING_FAULTS(injectedByBit));

					const uint64_t skip    = CustomInjector::DrawGeometricSkipPos(plan.negInvLogSurvival);
					const size_t remaining = numElements - elem - 1;
					if (__builtin_expect(skip >= remaining, 1)) {
						entry.elementsUntilNextFault = skip - remaining;
						return;
					}
					elem += 1 + static_cast<size_t>(skip);
				}
				return;
			}
		}

		// Rare fallback (LSB_DROPPING, bitDepth > 64, alwaysFlipMask != 0, DirectPerBit, AllDeterministic)
		for (size_t i = 0; i < numElements; ++i) {
			this->InjectFault(
				data + i * dataSize, ber, toBackup
				IF_COMMA_LOGGING_FAULTS(injectedByBit));
		}
	}
#else
	CustomInjector::UniformSkipEntry& CustomInjector::PopulateUniformSkipEntrySlow(const double ber) noexcept {
		size_t slot = this->m_nextEvictSlot;
		for (size_t s = 0; s < kSkipCacheSlots; ++s) {
			if (this->m_uniformSkipCache[s].ber < 0.0) {
				slot = s;
				break;
			}
		}
		if (this->m_uniformSkipCache[slot].ber >= 0.0) {
			while (&this->m_uniformSkipCache[slot] == this->m_hotEntry ||
			       &this->m_uniformSkipCache[slot] == this->m_fastReadEntry) {
				slot = (slot + 1) % kSkipCacheSlots;
			}
			this->m_nextEvictSlot = static_cast<uint8_t>((slot + 1) % kSkipCacheSlots);
		}

		UniformSkipEntry& entry = this->m_uniformSkipCache[slot];
		this->m_hotEntry        = &entry;
		entry.ber               = ber;

		if (ber < 0.125) {
			entry.useGeometric       = true;
			entry.canFastBatch       = this->m_cachedCanFastBatch ? 1u : 0u;
			entry.negInvLogSurvival  = -1.0 / std::log1p(-ber);
			entry.bitsUntilNextFault = CustomInjector::DrawGeometricSkipPos(entry.negInvLogSurvival);
			entry.berThreshold       = 0;
		} else {
			entry.useGeometric       = false;
			entry.canFastBatch       = 0u;
			entry.negInvLogSurvival  = 0.0;
			entry.bitsUntilNextFault = 0;
			entry.berThreshold       = static_cast<uint64_t>(ber * 0x1.0p64);
		}

		return entry;
	}

	uint64_t CustomInjector::SampleUniformHits(UniformSkipEntry& entry, const size_t countStart, const size_t bitDepth) noexcept {
		uint64_t flipMask = 0;
		size_t bitPos     = countStart + static_cast<size_t>(entry.bitsUntilNextFault);

		while (true) {
			flipMask |= (uint64_t{1} << bitPos);
			const uint64_t skip          = CustomInjector::DrawGeometricSkipPos(entry.negInvLogSurvival);
			const uint64_t remainingBits = bitDepth - bitPos - 1;
			if (skip >= remainingBits) {
				entry.bitsUntilNextFault = skip - remainingBits;
				return flipMask;
			}
			bitPos += 1 + static_cast<size_t>(skip);
		}
	}

	IF_LSBDROPPED_ELSE(bool, void) CustomInjector::InjectFault(uint8_t* const __restrict__ data, const double ber, ApproximateBuffer* const toBackup IF_COMMA_LOGGING_FAULTS(uint64_t* const __restrict__ injectedByBit)) {
		static_assert(CustomInjector::bitMask == 0b01 && BYTE_SIZE == 8, "Direct flipMask XOR assumes 1-bit mask and 8-bit bytes");
		++g_injectionCalls;

	#if LSB_DROPPING
		bool isBackedUp = false;
		if (this->m_cachedHasLSBDropping) {
			if (toBackup) {
				toBackup->BackupReadData(data, true);
				isBackedUp = true;
			}
			data[0] &= this->m_cachedLsbDropMask;
		}

		if (!CustomInjector::HasActiveBER(ber) || ber <= 0.0) {
			return this->m_cachedHasLSBDropping;
		}
	#else
		if (__builtin_expect(!CustomInjector::HasActiveBER(ber) || ber <= 0.0, 0)) {
			return;
		}
	#endif

		const size_t bitDepth   = this->m_cachedBitDepth;
		const size_t countStart = this->m_cachedCountStart;
		if (__builtin_expect(countStart >= bitDepth, 0)) {
			#if LSB_DROPPING
				return this->m_cachedHasLSBDropping;
			#else
				return;
			#endif
		}

		// Rare fallback for elements wider than 64 bits
		if (__builtin_expect(bitDepth > 64, 0)) {
			bool injected = false;
			auto flipBit = [&](const size_t bit) noexcept {
				if (toBackup
					#if LSB_DROPPING
						&& !isBackedUp
					#endif
						&& !injected) {
					toBackup->BackupReadData(data);
					#if LSB_DROPPING
						isBackedUp = true;
					#endif
				}
				injected = true;
				data[bit >> 3] ^= static_cast<uint8_t>(1u << (bit & 7u));
				#if LOG_FAULTS
					++injectedByBit[bit];
				#endif
			};

			if (__builtin_expect(ber >= 1.0, 0)) {
				for (size_t bit = countStart; bit < bitDepth; ++bit) {
					flipBit(bit);
				}
			} else {
				UniformSkipEntry& entry = this->GetOrInitUniformSkipEntry(ber);
				if (__builtin_expect(entry.useGeometric, 1)) {
					const size_t numBits = bitDepth - countStart;
					if (__builtin_expect(entry.bitsUntilNextFault >= numBits, 1)) {
						entry.bitsUntilNextFault -= numBits;
					} else {
						size_t bitPos = countStart + static_cast<size_t>(entry.bitsUntilNextFault);
						while (true) {
							flipBit(bitPos);
							const uint64_t skip          = CustomInjector::DrawGeometricSkipPos(entry.negInvLogSurvival);
							const uint64_t remainingBits = bitDepth - bitPos - 1;
							if (skip >= remainingBits) {
								entry.bitsUntilNextFault = skip - remainingBits;
								break;
							}
							bitPos += 1 + static_cast<size_t>(skip);
						}
					}
				} else {
					FastRng64 rng = CustomInjector::fastRng;
					for (size_t bit = countStart; bit < bitDepth; ++bit) {
						if (rng.Next() < entry.berThreshold) {
							flipBit(bit);
						}
					}
					CustomInjector::fastRng = rng;
				}
			}

			#if LSB_DROPPING
				return injected || this->m_cachedHasLSBDropping;
			#else
				return;
			#endif
		}

		uint64_t flipMask = 0;

		if (__builtin_expect(ber >= 1.0, 0)) {
			const size_t numBits = bitDepth - countStart;
			flipMask = (numBits == 64)
				? ~uint64_t{0}
				: (((uint64_t{1} << numBits) - 1) << countStart);
		} else {
			UniformSkipEntry& entry = this->GetOrInitUniformSkipEntry(ber);
			if (__builtin_expect(entry.useGeometric, 1)) {
				const size_t numBits = bitDepth - countStart;
				if (__builtin_expect(entry.bitsUntilNextFault >= numBits, 1)) {
					entry.bitsUntilNextFault -= numBits;
					#if LSB_DROPPING
						return this->m_cachedHasLSBDropping;
					#else
						return;
					#endif
				}
				flipMask = CustomInjector::SampleUniformHits(entry, countStart, bitDepth);
			} else {
				FastRng64 rng = CustomInjector::fastRng;
				for (size_t bitCount = countStart; bitCount < bitDepth; ++bitCount) {
					if (rng.Next() < entry.berThreshold) {
						flipMask |= (uint64_t{1} << bitCount);
					}
				}
				CustomInjector::fastRng = rng;
			}
		}

		if (__builtin_expect(flipMask != 0, 0)) {
			ApproximateBuffer* const backupTarget =
				#if LSB_DROPPING
					isBackedUp ? nullptr : toBackup;
				#else
					toBackup;
				#endif
			CustomInjector::ApplyFlipMask(
				data, bitDepth, flipMask, backupTarget
				IF_COMMA_LOGGING_FAULTS(injectedByBit));
		}

	#if LSB_DROPPING
		return (flipMask != 0) || this->m_cachedHasLSBDropping;
	#endif
	}

	void CustomInjector::InjectFaultBatchSlow(
		uint8_t* const __restrict__ data,
		const size_t numElements,
		const size_t dataSize,
		const double ber,
		ApproximateBuffer* const toBackup
		IF_COMMA_LOGGING_FAULTS(uint64_t* const __restrict__ injectedByBit))
	{
		static_assert(CustomInjector::bitMask == 0b01 && BYTE_SIZE == 8, "Direct flipMask XOR assumes 1-bit mask and 8-bit bytes");

		if (__builtin_expect(!this->m_cachedHasLSBDropping && (!CustomInjector::HasActiveBER(ber) || ber <= 0.0), 0)) {
			g_injectionCalls += numElements;
			return;
		}

		const size_t bitDepth = this->m_cachedBitDepth;
		if (__builtin_expect(bitDepth == 0, 0)) {
			g_injectionCalls += numElements;
			return;
		}

		if (__builtin_expect(this->m_cachedCanFastBatch && ber < 1.0, 1)) {
			UniformSkipEntry& entry = this->GetOrInitUniformSkipEntry(ber);
			if (__builtin_expect(entry.useGeometric, 1)) {
				g_injectionCalls += numElements;

				const uint64_t totalBits = static_cast<uint64_t>(numElements) * bitDepth;
				if (__builtin_expect(entry.bitsUntilNextFault >= totalBits, 1)) {
					entry.bitsUntilNextFault -= totalBits;
					return;
				}

				size_t elem = static_cast<size_t>(entry.bitsUntilNextFault / bitDepth);
				entry.bitsUntilNextFault %= bitDepth;

				while (true) {
					const uint64_t flipMask = CustomInjector::SampleUniformHits(entry, 0, bitDepth);
					CustomInjector::ApplyFlipMask(
						data + elem * dataSize, bitDepth, flipMask, toBackup
						IF_COMMA_LOGGING_FAULTS(injectedByBit));

					const uint64_t remainingBits = static_cast<uint64_t>(numElements - elem - 1) * bitDepth;
					if (__builtin_expect(entry.bitsUntilNextFault >= remainingBits, 1)) {
						entry.bitsUntilNextFault -= remainingBits;
						return;
					}

					elem += 1 + static_cast<size_t>(entry.bitsUntilNextFault / bitDepth);
					entry.bitsUntilNextFault %= bitDepth;
				}
			}
		}

		// Rare fallback (LSB_DROPPING, bitDepth > 64, ber >= 1.0, high BER direct loop)
		for (size_t i = 0; i < numElements; ++i) {
			this->InjectFault(
				data + i * dataSize, ber, toBackup
				IF_COMMA_LOGGING_FAULTS(injectedByBit));
		}
	}
#endif


GranularFaultInjector::GranularFaultInjector(const InjectionConfigurationReference& injectorCfg) : FaultInjector(injectorCfg) {
	this->m_instanceDistribution = std::uniform_int_distribution<size_t>(0, this->GetBitDepth() - 1);
}

void GranularFaultInjector::InjectFault(uint8_t* const data, const double ber, ApproximateBuffer* const toBackup IF_COMMA_LOGGING_FAULTS(uint64_t* const injectedByBit)) {
	++g_injectionCalls;	
	const double randomProbability = occurrenceDistribution(FaultInjector::generator[0]);

	if (randomProbability < (ber * static_cast<double>(this->GetBitDepth()))) {
		const size_t instanceIndex = this->m_instanceDistribution(FaultInjector::generator[0]);
		const uint8_t faultMask = FaultInjector::bitMask << (instanceIndex % BYTE_SIZE);

		if (toBackup) {
			toBackup->BackupReadData(data);
		}

		data[instanceIndex/BYTE_SIZE] ^= faultMask;

		#if LOG_FAULTS
			++injectedByBit[instanceIndex];
		#endif
	}
}

#if OVERCHARGE_FLIP_BACK
	void GranularFaultInjector::InjectFaultOvercharged(uint8_t* const __restrict__ data, double ber IF_COMMA_LOGGING_FAULTS(uint64_t* const injectedByBit)) {
		++g_injectionCalls;

		for (/**/; ber * static_cast<double>(this->GetBitDepth()) > 1; --ber) {
			const size_t instanceIndex = m_instanceDistribution(FaultInjector::generator[0]);
			const uint8_t faultMask = FaultInjector::bitMask << (instanceIndex % BYTE_SIZE);

			data[instanceIndex/BYTE_SIZE] ^= faultMask;

			#if LOG_FAULTS
				++injectedByBit[instanceIndex];
			#endif
		}

		this->InjectFault(data, ber, nullptr IF_COMMA_LOGGING_FAULTS(injectedByBit));
	}
#endif


#if DISTANCE_BASED_FAULT_INJECTOR
	DistanceBasedInjectorRecord::DistanceBasedInjectorRecord(){}

	DistanceBasedInjectorRecord::DistanceBasedInjectorRecord(const std::pair<double, double>& meanAndDev, const size_t dataSizeInBytes, const size_t bitDepth) : m_errorDistanceDistribution(meanAndDev.first, meanAndDev.second) {
		if (!InjectionConfigurationBase::HasActiveBER(meanAndDev)) {
			this->m_nextErrorDistance = std::numeric_limits<int64_t>::max();
		} else {
			this->m_nextErrorDistance = 0;
			this->UpdateErrorDistanceAndInjectionBit(dataSizeInBytes, bitDepth);
		}
	}

	int64_t DistanceBasedInjectorRecord::GenerateNewNextErrorDistance() {
		return static_cast<int64_t>(std::abs(this->m_errorDistanceDistribution(FaultInjector::generator[0])));
	}

	bool DistanceBasedInjectorRecord::IsEnabled() const {
		return this->m_nextErrorDistance != std::numeric_limits<int64_t>::max();
	}

	void DistanceBasedInjectorRecord::UpdateErrorDistanceAndInjectionBit(const size_t dataSizeInBytes, const size_t bitDepth) {
		const int64_t nextErrorDistanceInBits = ((this->m_nextErrorDistance/static_cast<int64_t>(dataSizeInBytes)) * static_cast<int64_t>(bitDepth)) + this->GenerateNewNextErrorDistance();
		
		this->m_nextErrorDistance = (nextErrorDistanceInBits/static_cast<int64_t>(bitDepth)) * static_cast<int64_t>(dataSizeInBytes);
		this->m_injectionBit = static_cast<size_t>(std::abs(nextErrorDistanceInBits % static_cast<int64_t>(bitDepth)));
	}

	DistanceBasedFaultInjector::DistanceBasedFaultInjector(const InjectionConfigurationReference& injectorCfg, const size_t dataSizeInBytes) : FaultInjector(injectorCfg) , m_dataSizeInBytes(dataSizeInBytes) {
		#if MULTIPLE_BER_CONFIGURATION
			for (size_t i = 0; i < ErrorCategory::Size; ++i) {
				//this->m_recordArray[i] = std::unique_ptr<DistanceBasedInjectorRecord[]>((DistanceBasedInjectorRecord*) std::malloc(sizeof(DistanceBasedInjectorRecord) * injectorCfg.GetBerCount(i))); // "not supported" by Pin 4.0
				this->m_recordArray[i] = std::unique_ptr<DistanceBasedInjectorRecord[]>(new DistanceBasedInjectorRecord[injectorCfg.GetBerCount(i)]);

				for (size_t j = 0; j < injectorCfg.GetBerCount(i); ++j) {
					this->m_recordArray[i][j] = DistanceBasedInjectorRecord(injectorCfg.GetBer(i, j), this->m_dataSizeInBytes, this->GetBitDepth());
				}
			}

			this->ReviseRecords();
		#else
			for (size_t i = 0; i < ErrorCategory::Size; ++i) {
				this->m_record[i] = DistanceBasedInjectorRecord(injectorCfg.GetBer(i), this->m_dataSizeInBytes, this->GetBitDepth());
			}
		#endif
	};

	#if MULTIPLE_BER_CONFIGURATION
		void DistanceBasedFaultInjector::AdvanceBerIndex() {
			this->ReviseRecords();
		}

		void DistanceBasedFaultInjector::ResetBerIndex(const uint64_t newCreationPeriod) {
			InjectionConfigurationLocal::ResetBerIndex(newCreationPeriod);
			this->ReviseRecords();
		}

		void DistanceBasedFaultInjector::ReviseRecord(const size_t errorCat) {
			this->m_record[errorCat] = this->GetInjectorRecord(errorCat, this->GetBerCurrentIndex(errorCat));
		}

		void DistanceBasedFaultInjector::ReviseRecords() {
			for (size_t i = 0; i < ErrorCategory::Size; ++i) {
				this->ReviseRecord(i);
			}
		}

		DistanceBasedInjectorRecord* DistanceBasedFaultInjector::GetInjectorRecord(const size_t errorCat, const size_t index) {
			return &(this->m_recordArray[errorCat][index % this->GetBerCount(errorCat)]);
		}

		void DistanceBasedFaultInjector::InjectFault(uint8_t* data, const size_t errorCat, const size_t recordIndex, const ssize_t accessSizeInBytes, ApproximateBuffer* const toBackup IF_COMMA_LOGGING_FAULTS(uint64_t* const injectedByBit)) {
			DistanceBasedInjectorRecord& record = *(this->GetInjectorRecord(errorCat, recordIndex));

			/*if (!record.IsEnabled()) {
				return;
			}*/

			this->InjectFault(data, record, accessSizeInBytes, toBackup IF_COMMA_LOGGING_FAULTS(injectedByBit));
		}
	#endif

	DistanceBasedInjectorRecord* DistanceBasedFaultInjector::GetInjectorRecord(const size_t errorCat) {
		#if MULTIPLE_BER_CONFIGURATION
			return this->m_record[errorCat];
		#else
			return &this->m_record[errorCat];
		#endif
	}

	void DistanceBasedFaultInjector::InjectFault(uint8_t* data, DistanceBasedInjectorRecord& injectorRecord, ssize_t accessSizeInBytes, ApproximateBuffer* const toBackup IF_COMMA_LOGGING_FAULTS(uint64_t* const injectedByBit)) {
		++g_injectionCalls;
		const uint8_t* lastBackedupReadData = nullptr; 

		int64_t& errorDistance = injectorRecord.m_nextErrorDistance;

		errorDistance -= accessSizeInBytes;

		while (errorDistance < 0) {
			data += (accessSizeInBytes + errorDistance);

			if (toBackup && data != lastBackedupReadData) {
				toBackup->BackupReadData(data);
				lastBackedupReadData = data;
			}

			const size_t injectionBit = injectorRecord.m_injectionBit;

			data[injectionBit/BYTE_SIZE] ^= (FaultInjector::bitMask << (injectionBit % BYTE_SIZE));

			#if LOG_FAULTS
				++injectedByBit[injectionBit];
			#endif

			accessSizeInBytes = -errorDistance;
			injectorRecord.UpdateErrorDistanceAndInjectionBit(this->m_dataSizeInBytes, this->GetBitDepth());
		}
	}

	void DistanceBasedFaultInjector::InjectFault(uint8_t* data, const size_t errorCat, const ssize_t accessSizeInBytes, ApproximateBuffer* const toBackup IF_COMMA_LOGGING_FAULTS(uint64_t* const injectedByBit)) {
		DistanceBasedInjectorRecord& record = *(this->GetInjectorRecord(errorCat));

		/*if (!record.IsEnabled()) {
			return;
		}*/

		this->InjectFault(data, record, accessSizeInBytes, toBackup IF_COMMA_LOGGING_FAULTS(injectedByBit));
	}
#endif