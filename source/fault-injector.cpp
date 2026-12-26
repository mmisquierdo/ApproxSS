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

CustomInjector::FastRng64 CustomInjector::fastRng;

CustomInjector::CustomInjector(const InjectionConfigurationReference& injectorCfg) : FaultInjector(injectorCfg) {}

uint64_t CustomInjector::DrawGeometricSkip(const double invLogSurvival) noexcept {
	// invLogSurvival < 0 and DrawNegExp() < 0 => strictly positive real value
	const double d = CustomInjector::fastRng.DrawNegExp() * invLogSurvival;
	constexpr double kMaxSafeSkip = 0x1.fffffffffffffp+63; // largest double strictly < 2^64
	if (__builtin_expect(!(d < kMaxSafeSkip), 0)) {
		return std::numeric_limits<uint64_t>::max();
	}
	return static_cast<uint64_t>(d);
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
	CustomInjector::BerSkipEntry& CustomInjector::PopulateSkipEntrySlow(double const* const ber, const size_t countStart, const size_t bitDepth) noexcept {
		// Prefer an unused slot before evicting round-robin (avoiding the active hot slot)
		size_t slot = this->m_nextEvictSlot;
		for (size_t s = 0; s < kSkipCacheSlots; ++s) {
			if (this->m_skipCache[s].ber == nullptr) {
				slot = s;
				break;
			}
		}
		if (this->m_skipCache[slot].ber != nullptr) {
			if (slot == this->m_hotSlot) {
				slot = (slot + 1) % kSkipCacheSlots;
			}
			this->m_nextEvictSlot = static_cast<uint8_t>((slot + 1) % kSkipCacheSlots);
		}
		this->m_hotSlot = static_cast<uint8_t>(slot);

		BerSkipEntry& entry          = this->m_skipCache[slot];
		entry.ber                    = ber;
		entry.countStart             = countStart;
		entry.bitDepth               = bitDepth;
		entry.alwaysFlipMask         = 0;
		entry.activeRandomMask       = 0;
		entry.invLogSurvival         = 0.0;
		entry.elementsUntilNextFault = 0;

		double suffixAny   = 0.0;
		double logSurvival = 0.0;

		// Backward recurrence keeps suffixAny = P(>=1 flip in [k, bitDepth)) exact for tiny BERs
		for (size_t k = bitDepth; k-- > countStart;) {
			const double p = ber[k];
			if (p <= 0.0) {
				entry.condProb[k] = 0.0;
			} else if (p >= 1.0) {
				entry.alwaysFlipMask |= (uint64_t{1} << k);
				entry.condProb[k] = 0.0;
			} else {
				entry.activeRandomMask |= (uint64_t{1} << k);
				suffixAny         = p + (1.0 - p) * suffixAny;
				entry.condProb[k] = p / suffixAny;
				logSurvival      += std::log1p(-p);
			}
		}

		if (entry.activeRandomMask == 0) {
			entry.mode = SkipMode::AllDeterministic;
		} else if (suffixAny < 0.25 && logSurvival < 0.0) {
			entry.mode = (entry.alwaysFlipMask == 0) ? SkipMode::GeometricSkipNoAlways : SkipMode::GeometricSkipWithAlways;
			entry.invLogSurvival         = 1.0 / logSurvival;
			entry.elementsUntilNextFault = CustomInjector::DrawGeometricSkip(entry.invLogSurvival);
		} else {
			entry.mode = SkipMode::DirectPerBit;
		}

		return entry;
	}

	uint64_t CustomInjector::SampleConditionalBits(const BerSkipEntry& entry, double const* const __restrict__ ber) noexcept {
		uint64_t flipMask  = 0;
		uint64_t remaining = entry.activeRandomMask;

		// Phase 1: Condition on >= 1 bit flipping (exact, zero rejection)
		while (remaining != 0) {
			const unsigned bit = static_cast<unsigned>(__builtin_ctzll(remaining));
			remaining &= (remaining - 1);

			if (remaining == 0) {
				// Last active bit and nothing flipped yet -> flips with probability 1
				flipMask |= (uint64_t{1} << bit);
				return flipMask;
			}

			if (CustomInjector::fastRng.NextDouble01() < entry.condProb[bit]) {
				flipMask |= (uint64_t{1} << bit);
				break;
			}
		}

		// Phase 2: Condition satisfied -> remaining active bits flip independently with ber[bit]
		while (remaining != 0) {
			const unsigned bit = static_cast<unsigned>(__builtin_ctzll(remaining));
			remaining &= (remaining - 1);

			if (CustomInjector::fastRng.NextDouble01() < ber[bit]) {
				flipMask |= (uint64_t{1} << bit);
			}
		}

		return flipMask;
	}

	IF_LSBDROPPED_ELSE(bool, void) CustomInjector::InjectFault(uint8_t* const __restrict__ data, double const* const __restrict__ ber, ApproximateBuffer* const toBackup IF_COMMA_LOGGING_FAULTS(uint64_t* const __restrict__ injectedByBit)){
		static_assert(CustomInjector::bitMask == 0b01 && BYTE_SIZE == 8, "Direct flipMask XOR assumes 1-bit mask and 8-bit bytes");

		++g_injectionCalls;

	#if LSB_DROPPING
		const bool hasLSBDropping = this->HasLSBDropping();
		const size_t lsbDropped   = this->GetLSBDropped();
		bool isBackedUp           = false;

		if (hasLSBDropping) {
			if (toBackup) {
				toBackup->BackupReadData(data, true);
				isBackedUp = true;
			}
			data[0] &= static_cast<uint8_t>(CustomInjector::bitDroppingMask << lsbDropped);
		}

		if (!CustomInjector::HasActiveBER(ber)) {
			return hasLSBDropping;
		}

		const size_t countStart = lsbDropped;
	#else
		if (__builtin_expect(!CustomInjector::HasActiveBER(ber), 0)) {
			return;
		}
		constexpr size_t countStart = 0;
	#endif

		const size_t bitDepth = this->GetBitDepth();
		if (__builtin_expect(countStart >= bitDepth, 0)) {
			#if LSB_DROPPING
				return hasLSBDropping;
			#else
				return;
			#endif
		}

		// Rare fallback for elements wider than 64 bits (e.g. 80/128-bit types)
		if (__builtin_expect(bitDepth > 64, 0)) {
			bool injected = false;
			for (size_t bitCount = countStart; bitCount < bitDepth; ++bitCount) {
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
				return injected || hasLSBDropping;
			#else
				return;
			#endif
		}

		BerSkipEntry& entry = this->GetOrInitSkipEntry(ber, countStart, bitDepth);
		uint64_t flipMask   = entry.alwaysFlipMask;

		if (__builtin_expect(entry.mode == SkipMode::GeometricSkipNoAlways, 1)) {
			if (__builtin_expect(entry.elementsUntilNextFault > 0, 1)) {
				--entry.elementsUntilNextFault;
				#if LSB_DROPPING
					return hasLSBDropping;
				#else
					return;
				#endif
			}
			flipMask = CustomInjector::SampleConditionalBits(entry, ber);
			entry.elementsUntilNextFault = CustomInjector::DrawGeometricSkip(entry.invLogSurvival);
		} else if (entry.mode == SkipMode::GeometricSkipWithAlways) {
			if (__builtin_expect(entry.elementsUntilNextFault > 0, 1)) {
				--entry.elementsUntilNextFault;
			} else {
				flipMask |= CustomInjector::SampleConditionalBits(entry, ber);
				entry.elementsUntilNextFault = CustomInjector::DrawGeometricSkip(entry.invLogSurvival);
			}
		} else if (entry.mode == SkipMode::DirectPerBit) {
			uint64_t remaining = entry.activeRandomMask;
			while (remaining != 0) {
				const unsigned bit = static_cast<unsigned>(__builtin_ctzll(remaining));
				remaining &= (remaining - 1);
				if (CustomInjector::fastRng.NextDouble01() < ber[bit]) {
					flipMask |= (uint64_t{1} << bit);
				}
			}
		}

		if (__builtin_expect(flipMask != 0, 0)) {
			#if LSB_DROPPING
				if (toBackup && !isBackedUp) {
					toBackup->BackupReadData(data);
				}
			#else
				if (toBackup) {
					toBackup->BackupReadData(data);
				}
			#endif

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

		#if LSB_DROPPING
			return (flipMask != 0) || hasLSBDropping;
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

		if (__builtin_expect(
				#if LSB_DROPPING
					!this->HasLSBDropping() &&
				#endif
				!CustomInjector::HasActiveBER(ber), 0)) {
			g_injectionCalls += numElements;
			return;
		}

		const size_t bitDepth = this->GetBitDepth();
		if (__builtin_expect(bitDepth == 0, 0)) {
			g_injectionCalls += numElements;
			return;
		}

		if (__builtin_expect(
				#if LSB_DROPPING
					!this->HasLSBDropping() &&
				#endif
				bitDepth <= 64, 1)) {
			BerSkipEntry& entry = this->GetOrInitSkipEntry(ber, 0, bitDepth);
			if (__builtin_expect(entry.mode == SkipMode::GeometricSkipNoAlways, 1)) {
				g_injectionCalls += numElements;

				if (__builtin_expect(entry.elementsUntilNextFault >= numElements, 1)) {
					entry.elementsUntilNextFault -= numElements;
					return;
				}

				size_t elem = static_cast<size_t>(entry.elementsUntilNextFault);
				while (elem < numElements) {
					const uint64_t flipMask = CustomInjector::SampleConditionalBits(entry, ber);
					CustomInjector::ApplyFlipMask(
						data + elem * dataSize, bitDepth, flipMask, toBackup
						IF_COMMA_LOGGING_FAULTS(injectedByBit));

					const uint64_t skip    = CustomInjector::DrawGeometricSkip(entry.invLogSurvival);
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
			if (slot == this->m_hotSlot) {
				slot = (slot + 1) % kSkipCacheSlots;
			}
			this->m_nextEvictSlot = static_cast<uint8_t>((slot + 1) % kSkipCacheSlots);
		}
		this->m_hotSlot = static_cast<uint8_t>(slot);

		UniformSkipEntry& entry = this->m_uniformSkipCache[slot];
		entry.ber               = ber;

		// Below 0.125, geometric skip beats per-bit integer draws; above it, integer compare wins.
		if (ber < 0.125) {
			entry.useGeometric       = true;
			entry.invLogSurvival     = 1.0 / std::log1p(-ber);
			entry.bitsUntilNextFault = CustomInjector::DrawGeometricSkip(entry.invLogSurvival);
			entry.berThreshold       = 0;
		} else {
			entry.useGeometric       = false;
			entry.invLogSurvival     = 0.0;
			entry.bitsUntilNextFault = 0;
			// Exact for every IEEE-754 double strictly < 1.0 (max is 0xFFFFFFFFFFFFF800ULL)
			entry.berThreshold       = static_cast<uint64_t>(ber * 0x1.0p64);
		}

		return entry;
	}

	uint64_t CustomInjector::SampleUniformHits(UniformSkipEntry& entry, const size_t countStart, const size_t bitDepth) noexcept {
		uint64_t flipMask = 0;
		size_t bitPos     = countStart + static_cast<size_t>(entry.bitsUntilNextFault);

		while (true) {
			flipMask |= (uint64_t{1} << bitPos);
			const uint64_t skip          = CustomInjector::DrawGeometricSkip(entry.invLogSurvival);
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
		const bool hasLSBDropping = this->HasLSBDropping();
		const size_t lsbDropped   = this->GetLSBDropped();
		bool isBackedUp           = false;

		if (hasLSBDropping) {
			if (toBackup) {
				toBackup->BackupReadData(data, true);
				isBackedUp = true;
			}
			data[0] &= static_cast<uint8_t>(CustomInjector::bitDroppingMask << lsbDropped);
		}

		if (!CustomInjector::HasActiveBER(ber) || ber <= 0.0) {
			return hasLSBDropping;
		}

		const size_t countStart = lsbDropped;
	#else
		if (__builtin_expect(!CustomInjector::HasActiveBER(ber) || ber <= 0.0, 0)) {
			return;
		}
		constexpr size_t countStart = 0;
	#endif

		const size_t bitDepth = this->GetBitDepth();
		if (__builtin_expect(countStart >= bitDepth, 0)) {
			#if LSB_DROPPING
				return hasLSBDropping;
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
							const uint64_t skip          = CustomInjector::DrawGeometricSkip(entry.invLogSurvival);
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
				return injected || hasLSBDropping;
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
						return hasLSBDropping;
					#else
						return;
					#endif
				}
				flipMask = CustomInjector::SampleUniformHits(entry, countStart, bitDepth);
			} else {
				// Keep RNG state in registers across the loop, single integer compare per bit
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
			#if LSB_DROPPING
				if (toBackup && !isBackedUp) {
					toBackup->BackupReadData(data);
				}
			#else
				if (toBackup) {
					toBackup->BackupReadData(data);
				}
			#endif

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

	#if LSB_DROPPING
		return (flipMask != 0) || hasLSBDropping;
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

		if (__builtin_expect(
				#if LSB_DROPPING
					!this->HasLSBDropping() &&
				#endif
				(!CustomInjector::HasActiveBER(ber) || ber <= 0.0), 0)) {
			g_injectionCalls += numElements;
			return;
		}

		const size_t bitDepth = this->GetBitDepth();
		if (__builtin_expect(bitDepth == 0, 0)) {
			g_injectionCalls += numElements;
			return;
		}

		if (__builtin_expect(
				#if LSB_DROPPING
					!this->HasLSBDropping() &&
				#endif
				bitDepth <= 64 && ber < 1.0, 1)) {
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

		// Rare fallback (LSB_DROPPING, bitDepth > 64, ber >= 1.0, or high-BER direct bit path)
		for (size_t i = 0; i < numElements; ++i) {
			this->InjectFault(
				data + i * dataSize, ber, toBackup
				IF_COMMA_LOGGING_FAULTS(injectedByBit));
		}
	}
#endif // MULTIPLE_BER_ELEMENT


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