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
{
	for (size_t cat = 0; cat < ErrorCategory::Size; ++cat) {
		this->m_streams[cat].plan = &injectorCfg.GetPlan(cat);
	}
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

#if ENABLE_FAST_READ_SKIP
uint64_t CustomInjector::InitFastReadSkipSlow() noexcept {
	SkipStream& s = this->m_streams[ErrorCategory::Read];
	if (__builtin_expect(!s.plan->canFastBatch || s.initialized, 1)) {
		return 0;
	}
	s.initialized    = true;
	s.fastSkipBudget = CustomInjector::DrawGeometricSkipPos(s.plan->negInvLogSurvival);
	#if MULTIPLE_BER_ELEMENT
		return s.fastSkipBudget;
	#else
		return this->DivByBitDepth(s.fastSkipBudget);
	#endif
}
#endif

#if MULTIPLE_BER_ELEMENT
	uint64_t CustomInjector::SampleMultiBitSlow(const BerPlan& plan) noexcept {
		uint64_t flipMask  = 0;
		uint64_t remaining = plan.activeRandomMask;

		// Phase 0: Condition on >= 2 bits flipping (exact, zero rejection)
		while (remaining != 0) {
			const unsigned bit = static_cast<unsigned>(__builtin_ctzll(remaining));
			remaining &= (remaining - 1);

			if ((remaining & (remaining - 1)) == 0) {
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

	IF_LSBDROPPED_ELSE(bool, void) CustomInjector::InjectFaultSlow(
		const size_t errorCat,
		uint8_t* const __restrict__ data,
		ApproximateBuffer* const toBackup
		IF_COMMA_LOGGING_FAULTS(uint64_t* const __restrict__ injectedByBit))
	{
		static_assert(CustomInjector::bitMask == 0b01 && BYTE_SIZE == 8, "Direct flipMask XOR assumes 1-bit mask and 8-bit bytes");

		SkipStream& s       = this->m_streams[errorCat];
		const BerPlan& plan = *s.plan;

		// Common case entering slow path: fast-batch stream uninitialized or hit 0 budget
		if (__builtin_expect(plan.canFastBatch, 1)) {
			if (__builtin_expect(!s.initialized, 0)) {
				s.initialized    = true;
				s.fastSkipBudget = CustomInjector::DrawGeometricSkipPos(plan.negInvLogSurvival);
				if (__builtin_expect(s.fastSkipBudget > 0, 1)) {
					--s.fastSkipBudget;
					#if LSB_DROPPING
						return false;
					#else
						return;
					#endif
				}
			}

			const uint64_t flipMask = CustomInjector::SampleConditionalBits(plan);
			s.fastSkipBudget        = CustomInjector::DrawGeometricSkipPos(plan.negInvLogSurvival);
			CustomInjector::ApplyFlipMask(
				data, this->m_bitDepth, flipMask, toBackup
				IF_COMMA_LOGGING_FAULTS(injectedByBit));
			#if LSB_DROPPING
				return true;
			#else
				return;
			#endif
		}

	#if LSB_DROPPING
		const bool hasLSBDropping = this->HasLSBDropping();
		bool isBackedUp           = false;

		if (hasLSBDropping) {
			if (toBackup) {
				toBackup->BackupReadData(data, true);
				isBackedUp = true;
			}
			data[0] &= this->m_lsbDropMask;
		}

		if (!plan.hasActiveBer) {
			return hasLSBDropping;
		}
		const size_t countStart = this->m_LSBDropped;
	#else
		if (__builtin_expect(!plan.hasActiveBer, 0)) {
			return;
		}
		constexpr size_t countStart = 0;
	#endif

		const size_t bitDepth = this->m_bitDepth;
		if (__builtin_expect(countStart >= bitDepth, 0)) {
			#if LSB_DROPPING
				return hasLSBDropping;
			#else
				return;
			#endif
		}

		// Rare fallback for elements wider than 64 bits (e.g. 80/128-bit types)
		if (__builtin_expect(bitDepth > 64, 0)) {
			const double* const ber = this->GetBer(errorCat);
			bool injected           = false;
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
				if (injected && hasLSBDropping && toBackup) {
					toBackup->MarkReadFaultInjected(data);
				}
				return injected || hasLSBDropping;
			#else
				return;
			#endif
		}

		uint64_t flipMask = plan.alwaysFlipMask;

		if (plan.mode == SkipMode::GeometricSkipNoAlways || plan.mode == SkipMode::GeometricSkipWithAlways) {
			if (__builtin_expect(!s.initialized, 0)) {
				s.initialized    = true;
				s.slowSkipBudget = CustomInjector::DrawGeometricSkipPos(plan.negInvLogSurvival);
			}
			if (__builtin_expect(s.slowSkipBudget > 0, 1)) {
				--s.slowSkipBudget;
			} else {
				flipMask        |= CustomInjector::SampleConditionalBits(plan);
				s.slowSkipBudget = CustomInjector::DrawGeometricSkipPos(plan.negInvLogSurvival);
			}
		} else if (plan.mode == SkipMode::DirectPerBit) {
			uint64_t remaining = plan.activeRandomMask;
			while (remaining != 0) {
				const unsigned bit = static_cast<unsigned>(__builtin_ctzll(remaining));
				remaining &= (remaining - 1);
				if (CustomInjector::fastRng.NextDouble01() < plan.berValues[bit]) {
					flipMask |= (uint64_t{1} << bit);
				}
			}
		}

		if (__builtin_expect(flipMask != 0, 1)) {
			ApproximateBuffer* const backupTarget =
				#if LSB_DROPPING
					isBackedUp ? nullptr : toBackup;
				#else
					toBackup;
				#endif
			CustomInjector::ApplyFlipMask(
				data, bitDepth, flipMask, backupTarget
				IF_COMMA_LOGGING_FAULTS(injectedByBit));
			#if LSB_DROPPING
				if (isBackedUp && toBackup) {
					toBackup->MarkReadFaultInjected(data);
				}
			#endif
		}

		#if LSB_DROPPING
			return (flipMask != 0) || hasLSBDropping;
		#endif
	}

	void CustomInjector::InjectFaultBatchSlow(
		const size_t errorCat,
		uint8_t* const __restrict__ data,
		const size_t numElements,
		const size_t dataSize,
		ApproximateBuffer* const toBackup
		IF_COMMA_LOGGING_FAULTS(uint64_t* const __restrict__ injectedByBit))
	{
		static_assert(CustomInjector::bitMask == 0b01 && BYTE_SIZE == 8, "Direct flipMask XOR assumes 1-bit mask and 8-bit bytes");

		SkipStream& s       = this->m_streams[errorCat];
		const BerPlan& plan = *s.plan;

		if (__builtin_expect(plan.canFastBatch, 1)) {
			g_injectionCalls += numElements;

			if (__builtin_expect(!s.initialized, 0)) {
				s.initialized    = true;
				s.fastSkipBudget = CustomInjector::DrawGeometricSkipPos(plan.negInvLogSurvival);
				if (__builtin_expect(s.fastSkipBudget >= numElements, 1)) {
					s.fastSkipBudget -= numElements;
					return;
				}
			}

			size_t elem = static_cast<size_t>(s.fastSkipBudget);
			while (elem < numElements) {
				const uint64_t flipMask = CustomInjector::SampleConditionalBits(plan);
				CustomInjector::ApplyFlipMask(
					data + elem * dataSize, this->m_bitDepth, flipMask, toBackup
					IF_COMMA_LOGGING_FAULTS(injectedByBit));

				const uint64_t skip    = CustomInjector::DrawGeometricSkipPos(plan.negInvLogSurvival);
				const size_t remaining = numElements - elem - 1;
				if (__builtin_expect(skip >= remaining, 1)) {
					s.fastSkipBudget = skip - remaining;
					return;
				}
				elem += 1 + static_cast<size_t>(skip);
			}
			return;
		}

		// Zero-work batch fast exit when no LSB dropping and no faults can occur
		const bool noLsbDrop =
		#if LSB_DROPPING
			!this->HasLSBDropping();
		#else
			true;
		#endif
		if (noLsbDrop &&
			(!plan.hasActiveBer ||
			this->m_bitDepth == 0 ||
			(this->m_bitDepth <= 64 && plan.mode == SkipMode::AllDeterministic && plan.alwaysFlipMask == 0))) {
			g_injectionCalls += numElements;
			return;
		}

		#if LSB_DROPPING
		// Permanent-write LSB_DROPPING batch path (no backup needed)
		if (this->HasLSBDropping() && toBackup == nullptr) {
			const size_t bitDepth  = this->m_bitDepth;
			const bool noActiveBer = !plan.hasActiveBer || bitDepth == 0 || this->m_LSBDropped >= bitDepth;
			const bool canBatch    = noActiveBer || (bitDepth <= 64 && plan.mode == SkipMode::GeometricSkipNoAlways);

			if (canBatch) {
				MaskLSBDropElements(data, numElements, dataSize, this->m_lsbDropMask);
				g_injectionCalls += numElements;
				if (noActiveBer) {
					return;
				}

				if (__builtin_expect(!s.initialized, 0)) {
					s.initialized    = true;
					s.slowSkipBudget = CustomInjector::DrawGeometricSkipPos(plan.negInvLogSurvival);
				}
				if (__builtin_expect(s.slowSkipBudget >= numElements, 1)) {
					s.slowSkipBudget -= numElements;
					return;
				}

				size_t elem = static_cast<size_t>(s.slowSkipBudget);
				while (elem < numElements) {
					const uint64_t flipMask = CustomInjector::SampleConditionalBits(plan);
					CustomInjector::ApplyFlipMask(
						data + elem * dataSize, bitDepth, flipMask, nullptr
						IF_COMMA_LOGGING_FAULTS(injectedByBit));

					const uint64_t skip    = CustomInjector::DrawGeometricSkipPos(plan.negInvLogSurvival);
					const size_t remaining = numElements - elem - 1;
					if (__builtin_expect(skip >= remaining, 1)) {
						s.slowSkipBudget = skip - remaining;
						return;
					}
					elem += 1 + static_cast<size_t>(skip);
				}
				return;
			}
		}
		#endif

		// Rare fallback (LSB_DROPPING with backup, bitDepth > 64, alwaysFlipMask != 0, DirectPerBit)
		for (size_t i = 0; i < numElements; ++i) {
			++g_injectionCalls;
			this->InjectFaultSlow(
				errorCat, data + i * dataSize, toBackup
				IF_COMMA_LOGGING_FAULTS(injectedByBit));
		}
	}

	#if LSB_DROPPING
		void CustomInjector::InjectFaultBatchAfterLSBDropSlow(
			const size_t errorCat,
			uint8_t* const __restrict__ data,
			const size_t numElements,
			const size_t dataSize,
			uint8_t* const __restrict__ recordStatusBytes,
			const uint8_t readStatusValue
			IF_COMMA_LOGGING_FAULTS(uint64_t* const __restrict__ injectedByBit))
		{
			g_injectionCalls += numElements;

			SkipStream& s       = this->m_streams[errorCat];
			const BerPlan& plan = *s.plan;
			const size_t bitDepth = this->m_bitDepth;

			if (__builtin_expect(!plan.hasActiveBer || bitDepth == 0 || this->m_LSBDropped >= bitDepth, 0)) {
				return;
			}

			if (__builtin_expect(!s.initialized, 0)) {
				s.initialized    = true;
				s.slowSkipBudget = CustomInjector::DrawGeometricSkipPos(plan.negInvLogSurvival);
				if (__builtin_expect(s.slowSkipBudget >= numElements, 1)) {
					s.slowSkipBudget -= numElements;
					return;
				}
			}

			size_t elem = static_cast<size_t>(s.slowSkipBudget);
			while (elem < numElements) {
				const uint64_t flipMask = CustomInjector::SampleConditionalBits(plan);
				CustomInjector::ApplyFlipMask(
					data + elem * dataSize, bitDepth, flipMask, nullptr
					IF_COMMA_LOGGING_FAULTS(injectedByBit));
				recordStatusBytes[elem] = readStatusValue;

				const uint64_t skip    = CustomInjector::DrawGeometricSkipPos(plan.negInvLogSurvival);
				const size_t remaining = numElements - elem - 1;
				if (__builtin_expect(skip >= remaining, 1)) {
					s.slowSkipBudget = skip - remaining;
					return;
				}
				elem += 1 + static_cast<size_t>(skip);
			}
		}
	#endif
#else
	uint64_t CustomInjector::SampleUniformHits(
		uint64_t& bitsUntilNextFault,
		const double negInvLogSurvival,
		const size_t countStart,
		const size_t bitDepth) noexcept
	{
		uint64_t flipMask = 0;
		size_t bitPos     = countStart + static_cast<size_t>(bitsUntilNextFault);

		while (true) {
			flipMask |= (uint64_t{1} << bitPos);
			const uint64_t skip          = CustomInjector::DrawGeometricSkipPos(negInvLogSurvival);
			const uint64_t remainingBits = bitDepth - bitPos - 1;
			if (skip >= remainingBits) {
				bitsUntilNextFault = skip - remainingBits;
				return flipMask;
			}
			bitPos += 1 + static_cast<size_t>(skip);
		}
	}

	IF_LSBDROPPED_ELSE(bool, void) CustomInjector::InjectFaultSlow(
		const size_t errorCat,
		uint8_t* const __restrict__ data,
		ApproximateBuffer* const toBackup
		IF_COMMA_LOGGING_FAULTS(uint64_t* const __restrict__ injectedByBit))
	{
		static_assert(CustomInjector::bitMask == 0b01 && BYTE_SIZE == 8, "Direct flipMask XOR assumes 1-bit mask and 8-bit bytes");

		SkipStream& s           = this->m_streams[errorCat];
		const UniformPlan& plan = *s.plan;
		const size_t bitDepth   = this->m_bitDepth;

		// Common case entering slow path: fast-batch stream uninitialized or hit fault within this element
		if (__builtin_expect(plan.canFastBatch, 1)) {
			if (__builtin_expect(!s.initialized, 0)) {
				s.initialized    = true;
				s.fastSkipBudget = CustomInjector::DrawGeometricSkipPos(plan.negInvLogSurvival);
				if (__builtin_expect(s.fastSkipBudget >= bitDepth, 1)) {
					s.fastSkipBudget -= bitDepth;
					#if LSB_DROPPING
						return false;
					#else
						return;
					#endif
				}
			}

			const uint64_t flipMask = CustomInjector::SampleUniformHits(
				s.fastSkipBudget, plan.negInvLogSurvival, 0, bitDepth);
			CustomInjector::ApplyFlipMask(
				data, bitDepth, flipMask, toBackup
				IF_COMMA_LOGGING_FAULTS(injectedByBit));
			#if LSB_DROPPING
				return true;
			#else
				return;
			#endif
		}

	#if LSB_DROPPING
		const bool hasLSBDropping = this->HasLSBDropping();
		bool isBackedUp           = false;

		if (hasLSBDropping) {
			if (toBackup) {
				toBackup->BackupReadData(data, true);
				isBackedUp = true;
			}
			data[0] &= this->m_lsbDropMask;
		}

		if (!plan.hasActiveBer) {
			return hasLSBDropping;
		}
		const size_t countStart = this->m_LSBDropped;
	#else
		if (__builtin_expect(!plan.hasActiveBer, 0)) {
			return;
		}
		constexpr size_t countStart = 0;
	#endif

		if (__builtin_expect(countStart >= bitDepth, 0)) {
			#if LSB_DROPPING
				return hasLSBDropping;
			#else
				return;
			#endif
		}

		const double ber = plan.ber;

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
			} else if (__builtin_expect(plan.useGeometric, 1)) {
				if (__builtin_expect(!s.initialized, 0)) {
					s.initialized    = true;
					s.slowSkipBudget = CustomInjector::DrawGeometricSkipPos(plan.negInvLogSurvival);
				}
				const size_t numBits = bitDepth - countStart;
				if (__builtin_expect(s.slowSkipBudget >= numBits, 1)) {
					s.slowSkipBudget -= numBits;
				} else {
					size_t bitPos = countStart + static_cast<size_t>(s.slowSkipBudget);
					while (true) {
						flipBit(bitPos);
						const uint64_t skip          = CustomInjector::DrawGeometricSkipPos(plan.negInvLogSurvival);
						const uint64_t remainingBits = bitDepth - bitPos - 1;
						if (skip >= remainingBits) {
							s.slowSkipBudget = skip - remainingBits;
							break;
						}
						bitPos += 1 + static_cast<size_t>(skip);
					}
				}
			} else {
				FastRng64 rng = CustomInjector::fastRng;
				for (size_t bit = countStart; bit < bitDepth; ++bit) {
					if (rng.Next() < plan.berThreshold) {
						flipBit(bit);
					}
				}
				CustomInjector::fastRng = rng;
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
		} else if (__builtin_expect(plan.useGeometric, 1)) {
			if (__builtin_expect(!s.initialized, 0)) {
				s.initialized    = true;
				s.slowSkipBudget = CustomInjector::DrawGeometricSkipPos(plan.negInvLogSurvival);
			}
			const size_t numBits = bitDepth - countStart;
			if (__builtin_expect(s.slowSkipBudget >= numBits, 1)) {
				s.slowSkipBudget -= numBits;
				#if LSB_DROPPING
					return hasLSBDropping;
				#else
					return;
				#endif
			}
			flipMask = CustomInjector::SampleUniformHits(
				s.slowSkipBudget, plan.negInvLogSurvival, countStart, bitDepth);
		} else {
			FastRng64 rng = CustomInjector::fastRng;
			for (size_t bitCount = countStart; bitCount < bitDepth; ++bitCount) {
				if (rng.Next() < plan.berThreshold) {
					flipMask |= (uint64_t{1} << bitCount);
				}
			}
			CustomInjector::fastRng = rng;
		}

		if (__builtin_expect(flipMask != 0, 1)) {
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
			return (flipMask != 0) || hasLSBDropping;
		#endif
	}

	void CustomInjector::InjectFaultBatchSlow(
		const size_t errorCat,
		uint8_t* const __restrict__ data,
		const size_t numElements,
		const size_t dataSize,
		ApproximateBuffer* const toBackup
		IF_COMMA_LOGGING_FAULTS(uint64_t* const __restrict__ injectedByBit))
	{
		static_assert(CustomInjector::bitMask == 0b01 && BYTE_SIZE == 8, "Direct flipMask XOR assumes 1-bit mask and 8-bit bytes");

		SkipStream& s           = this->m_streams[errorCat];
		const UniformPlan& plan = *s.plan;
		const size_t bitDepth   = this->m_bitDepth;

		if (__builtin_expect(plan.canFastBatch, 1)) {
			g_injectionCalls += numElements;

			const uint64_t totalBits = static_cast<uint64_t>(numElements) * bitDepth;
			if (__builtin_expect(!s.initialized, 0)) {
				s.initialized    = true;
				s.fastSkipBudget = CustomInjector::DrawGeometricSkipPos(plan.negInvLogSurvival);
				if (__builtin_expect(s.fastSkipBudget >= totalBits, 1)) {
					s.fastSkipBudget -= totalBits;
					return;
				}
			}

			size_t elem      = static_cast<size_t>(this->DivByBitDepth(s.fastSkipBudget));
			s.fastSkipBudget = (this->m_bitDepthShift != 0xFFu)
				? (s.fastSkipBudget & (bitDepth - 1))
				: (s.fastSkipBudget % bitDepth);

			while (true) {
				const uint64_t flipMask = CustomInjector::SampleUniformHits(
					s.fastSkipBudget, plan.negInvLogSurvival, 0, bitDepth);
				CustomInjector::ApplyFlipMask(
					data + elem * dataSize, bitDepth, flipMask, toBackup
					IF_COMMA_LOGGING_FAULTS(injectedByBit));

				const uint64_t remainingBits = static_cast<uint64_t>(numElements - elem - 1) * bitDepth;
				if (__builtin_expect(s.fastSkipBudget >= remainingBits, 1)) {
					s.fastSkipBudget -= remainingBits;
					return;
				}

				elem            += 1 + static_cast<size_t>(this->DivByBitDepth(s.fastSkipBudget));
				s.fastSkipBudget = (this->m_bitDepthShift != 0xFFu)
					? (s.fastSkipBudget & (bitDepth - 1))
					: (s.fastSkipBudget % bitDepth);
			}
		}

		const bool noLsbDrop =
		#if LSB_DROPPING
			!this->HasLSBDropping();
		#else
			true;
		#endif
		if (noLsbDrop && (!plan.hasActiveBer || bitDepth == 0)) {
			g_injectionCalls += numElements;
			return;
		}

		#if LSB_DROPPING
		// Permanent-write LSB_DROPPING batch path (no backup needed)
		if (this->HasLSBDropping() && toBackup == nullptr) {
			const size_t countStart = this->m_LSBDropped;
			const bool noActiveBer  = !plan.hasActiveBer || bitDepth == 0 || countStart >= bitDepth;
			const bool canBatch     = noActiveBer || (bitDepth <= 64 && plan.ber < 1.0 && plan.useGeometric);

			if (canBatch) {
				MaskLSBDropElements(data, numElements, dataSize, this->m_lsbDropMask);
				g_injectionCalls += numElements;
				if (noActiveBer) {
					return;
				}

				const size_t activeBits  = bitDepth - countStart;
				const uint64_t totalBits = static_cast<uint64_t>(numElements) * activeBits;
				if (__builtin_expect(!s.initialized, 0)) {
					s.initialized    = true;
					s.slowSkipBudget = CustomInjector::DrawGeometricSkipPos(plan.negInvLogSurvival);
				}
				if (__builtin_expect(s.slowSkipBudget >= totalBits, 1)) {
					s.slowSkipBudget -= totalBits;
					return;
				}

				size_t elem      = static_cast<size_t>(s.slowSkipBudget / activeBits);
				s.slowSkipBudget = s.slowSkipBudget % activeBits;

				while (true) {
					const uint64_t flipMask = CustomInjector::SampleUniformHits(
						s.slowSkipBudget, plan.negInvLogSurvival, countStart, bitDepth);
					CustomInjector::ApplyFlipMask(
						data + elem * dataSize, bitDepth, flipMask, nullptr
						IF_COMMA_LOGGING_FAULTS(injectedByBit));

					const uint64_t remainingBits = static_cast<uint64_t>(numElements - elem - 1) * activeBits;
					if (__builtin_expect(s.slowSkipBudget >= remainingBits, 1)) {
						s.slowSkipBudget -= remainingBits;
						return;
					}

					elem            += 1 + static_cast<size_t>(s.slowSkipBudget / activeBits);
					s.slowSkipBudget = s.slowSkipBudget % activeBits;
				}
			}
		}
		#endif

		// Rare fallback (LSB_DROPPING with backup, bitDepth > 64, ber >= 1.0, high BER direct loop)
		for (size_t i = 0; i < numElements; ++i) {
			++g_injectionCalls;
			this->InjectFaultSlow(
				errorCat, data + i * dataSize, toBackup
				IF_COMMA_LOGGING_FAULTS(injectedByBit));
		}
	}

	#if LSB_DROPPING
		void CustomInjector::InjectFaultBatchAfterLSBDropSlow(
			const size_t errorCat,
			uint8_t* const __restrict__ data,
			const size_t numElements,
			const size_t dataSize,
			uint8_t* const __restrict__ recordStatusBytes,
			const uint8_t readStatusValue
			IF_COMMA_LOGGING_FAULTS(uint64_t* const __restrict__ injectedByBit))
		{
			g_injectionCalls += numElements;

			SkipStream& s           = this->m_streams[errorCat];
			const UniformPlan& plan = *s.plan;
			const size_t bitDepth   = this->m_bitDepth;
			const size_t countStart = this->m_LSBDropped;

			if (__builtin_expect(!plan.hasActiveBer || bitDepth == 0 || countStart >= bitDepth, 0)) {
				return;
			}

			const size_t activeBits  = bitDepth - countStart;
			const uint64_t totalBits = static_cast<uint64_t>(numElements) * activeBits;

			if (__builtin_expect(!s.initialized, 0)) {
				s.initialized    = true;
				s.slowSkipBudget = CustomInjector::DrawGeometricSkipPos(plan.negInvLogSurvival);
				if (__builtin_expect(s.slowSkipBudget >= totalBits, 1)) {
					s.slowSkipBudget -= totalBits;
					return;
				}
			}

			size_t elem      = static_cast<size_t>(s.slowSkipBudget / activeBits);
			s.slowSkipBudget = s.slowSkipBudget % activeBits;

			while (true) {
				const uint64_t flipMask = CustomInjector::SampleUniformHits(
					s.slowSkipBudget, plan.negInvLogSurvival, countStart, bitDepth);
				CustomInjector::ApplyFlipMask(
					data + elem * dataSize, bitDepth, flipMask, nullptr
					IF_COMMA_LOGGING_FAULTS(injectedByBit));
				recordStatusBytes[elem] = readStatusValue;

				const uint64_t remainingBits = static_cast<uint64_t>(numElements - elem - 1) * activeBits;
				if (__builtin_expect(s.slowSkipBudget >= remainingBits, 1)) {
					s.slowSkipBudget -= remainingBits;
					return;
				}

				elem            += 1 + static_cast<size_t>(s.slowSkipBudget / activeBits);
				s.slowSkipBudget = s.slowSkipBudget % activeBits;
			}
		}
	#endif
#endif

IF_LSBDROPPED_ELSE(bool, void) CustomInjector::InjectFault(//TODO: REMOVE!
	uint8_t* const __restrict__ data,
	const ErrorType ber,
	ApproximateBuffer* const toBackup
	IF_COMMA_LOGGING_FAULTS(uint64_t* const __restrict__ injectedByBit))
{
	const size_t cat = this->ResolveCategoryFromBer(ber);
	if (__builtin_expect(cat < ErrorCategory::Size, 1)) {
		return this->InjectFault(cat, data, toBackup IF_COMMA_LOGGING_FAULTS(injectedByBit));
	}
	++g_injectionCalls;
	#if LSB_DROPPING
		if (this->HasLSBDropping()) {
			if (toBackup) {
				toBackup->BackupReadData(data, true);
			}
			data[0] &= this->m_lsbDropMask;
			return true;
		}
		return false;
	#endif
}

void CustomInjector::InjectFaultBatch( //TODO: REMOVE!
	uint8_t* const __restrict__ data,
	const size_t numElements,
	const size_t dataSize,
	const ErrorType ber,
	ApproximateBuffer* const toBackup
	IF_COMMA_LOGGING_FAULTS(uint64_t* const __restrict__ injectedByBit))
{
	if (__builtin_expect(numElements == 0, 0)) {
		return;
	}
	const size_t cat = this->ResolveCategoryFromBer(ber);
	if (__builtin_expect(cat < ErrorCategory::Size, 1)) {
		this->InjectFaultBatch(cat, data, numElements, dataSize, toBackup IF_COMMA_LOGGING_FAULTS(injectedByBit));
		return;
	}
	#if LSB_DROPPING
		if (this->HasLSBDropping()) {
			for (size_t i = 0; i < numElements; ++i) {
				++g_injectionCalls;
				uint8_t* const elem = data + i * dataSize;
				if (toBackup) {
					toBackup->BackupReadData(elem, true);
				}
				elem[0] &= this->m_lsbDropMask;
			}
			return;
		}
	#endif
	g_injectionCalls += numElements;
}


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