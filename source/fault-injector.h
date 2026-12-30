#ifndef FAULT_INJECTOR_H
#define FAULT_INJECTOR_H

#if defined(__AVX2__) || defined(__SSE2__)
	#include <immintrin.h>
#endif

class ApproximateBuffer;

#include <random>
#include <cstring>
#include <algorithm>
#include <iostream>

#include "compiling-options.h"
#include "injector-configuration.h"

#if LOG_FAULTS
	#define IF_COMMA_LOGGING_FAULTS(X) , X
#else
	#define IF_COMMA_LOGGING_FAULTS(X)
#endif

extern uint64_t g_injectionCalls;

class FaultInjector : public InjectionConfigurationLocal {
	protected: 
		static std::uniform_real_distribution<double> occurrenceDistribution;
		static constexpr uint8_t bitMask = 0b01;
		static constexpr uint8_t bitDroppingMask = std::numeric_limits<uint8_t>::max();
	public:
		static constexpr uint64_t genSize = MULTIGEN ? 8 : 1;

		static std::array<std::default_random_engine, genSize> generator;

		FaultInjector(const InjectionConfigurationReference& injectorCfg);

		IF_LSBDROPPED_ELSE(bool, void) InjectFault(uint8_t* const __restrict__ data,
		#if !MULTIPLE_BER_ELEMENT
			const double ber,
		#else
			double const* const __restrict__ ber,
		#endif
			ApproximateBuffer* const toBackup
			IF_COMMA_LOGGING_FAULTS(uint64_t* const __restrict__ injectedByBit));

};

class CustomInjector : public FaultInjector {
	public:
		// Exact 256-layer Ziggurat tables for Exp(1), computed once at startup
		struct ZigguratExp1 {
			static constexpr size_t kLayers = 256;
			double   r = 0.0;
			uint64_t ke[kLayers]{};
			double   we[kLayers]{};
			double   fe[kLayers]{};

			ZigguratExp1() noexcept {
				double lo = 7.0;
				double hi = 8.5;
				double x[kLayers]{};

				for (int iter = 0; iter < 64; ++iter) {
					const double mid = 0.5 * (lo + hi);
					const double f0  = std::exp(-mid);
					const double v   = (mid + 1.0) * f0;

					x[0]  = mid;
					fe[0] = f0;
					bool tooSmall = false;
					for (size_t i = 1; i < kLayers - 1; ++i) {
						const double y = fe[i - 1] + v / x[i - 1];
						if (!(y < 1.0)) {
							tooSmall = true;
							break;
						}
						fe[i] = y;
						x[i]  = -std::log(y);
					}

					if (tooSmall || x[kLayers - 2] * (1.0 - fe[kLayers - 2]) < v) {
						lo = mid;
					} else {
						hi = mid;
					}
				}

				// Use hi so fe[i] < 1.0 holds strictly for all i < kLayers - 1
				r = hi;
				const double f0 = std::exp(-r);
				const double v  = (r + 1.0) * f0;
				x[0]  = r;
				fe[0] = f0;
				for (size_t i = 1; i < kLayers - 1; ++i) {
					fe[i] = fe[i - 1] + v / x[i - 1];
					x[i]  = -std::log(fe[i]);
				}
				x[kLayers - 1]  = 0.0;
				fe[kLayers - 1] = 1.0;

				constexpr double kScale    = 0x1.0p56;
				constexpr double kInvScale = 0x1.0p-56;
				ke[0] = static_cast<uint64_t>((r / (r + 1.0)) * kScale);
				we[0] = (r + 1.0) * kInvScale;
				for (size_t i = 1; i < kLayers; ++i) {
					ke[i] = static_cast<uint64_t>((x[i] / x[i - 1]) * kScale);
					we[i] = x[i - 1] * kInvScale;
				}
			}
		};

#if ENABLE_PASSIVE_INJECTION
	protected:
		#if MULTIPLE_BER_ELEMENT
			uint64_t m_cachedPassiveElapsedTime = 0;
			InjectionSampling::BerPlan  m_cachedPassivePlan{};
		#endif

	public:
		void InjectPassiveBatch(
			uint8_t* const __restrict__ data,
			size_t numElements,
			size_t dataSize,
			uint64_t elapsedTime
			IF_COMMA_LOGGING_FAULTS(uint64_t* const __restrict__ injectedByBit));
#endif

		struct FastRng64 {
			uint64_t s[4]{
				0x9e3779b97f4a7c15ULL, 0xbf58476d1ce4e5b9ULL,
				0x94d049bb133111ebULL, 0x369dea0f31a53f85ULL
			};

			constexpr FastRng64(uint64_t seed = 0x369dea0f31a53f85ULL) noexcept {
				Seed(seed);
			}

			constexpr void Seed(uint64_t seed) noexcept {
				auto splitmix = [&seed]() noexcept {
					uint64_t z = (seed += 0x9e3779b97f4a7c15ULL);
					z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
					z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
					return z ^ (z >> 31);
				};
				s[0] = splitmix();
				s[1] = splitmix();
				s[2] = splitmix();
				s[3] = splitmix();
			}

			static void SeedFastRng(const uint64_t seed) noexcept {
				CustomInjector::fastRng.Seed(seed);
			}

			static inline uint64_t RotL(const uint64_t x, const int k) noexcept {
				return (x << k) | (x >> (64 - k));
			}

			[[gnu::always_inline]] inline uint64_t Next() noexcept {
				const uint64_t result = RotL(s[0] + s[3], 23) + s[0];
				const uint64_t t      = s[1] << 17;
				s[2] ^= s[0];
				s[3] ^= s[1];
				s[1] ^= s[2];
				s[0] ^= s[3];
				s[2] ^= t;
				s[3]  = RotL(s[3], 45);
				return result;
			}

			// Uniform in [0, 1] with 2^-64 resolution near 0 (accurate down to ~1e-19 BER)
			[[gnu::always_inline]] inline double NextDouble01() noexcept {
				return static_cast<double>(Next()) * 0x1.0p-64;
			}

			// Exact ln(U) for U ~ Uniform(0, 1): never 0.0, never -inf, accurate to 2^-65 near U=1
			inline double DrawNegExp() noexcept {
				const uint64_t r = Next();
				if (r < (uint64_t{1} << 63)) {
					const double v = (static_cast<double>(r) + 0.5) * 0x1.0p-64;
					return std::log1p(-v);
				} else {
					const double u = (static_cast<double>(~r) + 0.5) * 0x1.0p-64;
					return std::log(u);
				}
			}

			// Exact Exp(1) via 256-layer Ziggurat (~98.9% fast path, zero libm calls)
			[[gnu::always_inline]] inline double DrawExp1() noexcept {
				const ZigguratExp1& z = CustomInjector::zigguratExp1;
				const uint64_t r      = Next();
				const size_t idx      = static_cast<size_t>(r & 0xFFu);
				const uint64_t u      = r >> 8; // 56-bit non-negative integer -> single cvtsi2sd
				if (__builtin_expect(u < z.ke[idx], 1)) {
					return (static_cast<double>(static_cast<int64_t>(u)) + 0.5) * z.we[idx];
				}
				return DrawExp1Slow(idx, u);
			}

			[[gnu::noinline, gnu::cold]] double DrawExp1Slow(size_t idx, uint64_t u) noexcept;
		};

		// Fast path taking positive negInvLogSurvival = -1.0 / log(survival)
		[[gnu::always_inline]] static inline uint64_t DrawGeometricSkipPos(const double negInvLogSurvival) noexcept {
			const double d = CustomInjector::fastRng.DrawExp1() * negInvLogSurvival;
			constexpr double kMaxSafeSkip = 0x1.fffffffffffffp+63; // largest double strictly < 2^64
			if (__builtin_expect(!(d < kMaxSafeSkip), 0)) {
				return std::numeric_limits<uint64_t>::max();
			}
			return static_cast<uint64_t>(d);
		}

		[[gnu::always_inline]] static inline uint64_t DrawGeometricSkip(const double invLogSurvival) noexcept {
			return DrawGeometricSkipPos(-invLogSurvival);
		}

		static void ApplyFlipMask(
			uint8_t* const __restrict__ data,
			const size_t bitDepth,
			const uint64_t flipMask,
			ApproximateBuffer* const toBackup
			IF_COMMA_LOGGING_FAULTS(uint64_t* const __restrict__ injectedByBit));

		explicit CustomInjector(const InjectionConfigurationReference& injectorCfg);

		// O(1) fast-skip consumption for batch/scattered callers.
		// Returns true iff 0 faults occur across all numElements (and !HasLSBDropping()).
		template <size_t Cat>
		[[gnu::always_inline]] inline bool TryConsumeFastSkip(const size_t numElements) noexcept {
			static_assert(Cat < ErrorCategory::Size, "Invalid ErrorCategory");
			SkipStream& s = this->m_streams[Cat];
			#if MULTIPLE_BER_ELEMENT
				if (__builtin_expect(s.fastSkipBudget >= numElements && numElements > 0, 1)) {
					g_injectionCalls += numElements;
					s.fastSkipBudget -= numElements;
					return true;
				}
			#else
				const uint64_t totalBits = static_cast<uint64_t>(numElements) * this->m_bitDepth;
				if (__builtin_expect(s.fastSkipBudget != 0 && s.fastSkipBudget >= totalBits, 1)) {
					g_injectionCalls += numElements;
					s.fastSkipBudget -= totalBits;
					return true;
				}
			#endif
			return false;
		}

	protected:
		// Compact per-ErrorCategory mutable countdown stream (zero cache lookup / zero eviction)
		struct SkipStream {
			uint64_t fastSkipBudget = 0; // Elements (MULTIPLE_BER_ELEMENT) or Bits (Uniform); ALWAYS 0 unless initialized && plan->canFastBatch
			uint64_t slowSkipBudget = 0; // Used only on non-fast-batch geometric modes (LSB_DROPPING / GeometricSkipWithAlways / >64-bit)
			const InjectionSampling::InjectionPlan* plan = nullptr;
			bool initialized = false;
		};

		std::array<SkipStream, ErrorCategory::Size> m_streams{};

		void ResetSkipCache() noexcept {
			for (SkipStream& s : this->m_streams) {
				s.fastSkipBudget = 0;
				s.slowSkipBudget = 0;
				s.initialized    = false;
			}
		}

		// Used only by legacy ber-parameter overloads // TODO: remove!
		[[gnu::always_inline]] inline size_t ResolveCategoryFromBer(const ErrorType ber) const noexcept {
			if (__builtin_expect(this->GetBer(ErrorCategory::Read) == ber, 1)) {
				return ErrorCategory::Read;
			}
			for (size_t cat = 0; cat < ErrorCategory::Size; ++cat) {
				if (cat != ErrorCategory::Read && this->GetBer(cat) == ber) {
					return cat;
				}
			}
			return ErrorCategory::Size;
		}

		#if !MULTIPLE_BER_ELEMENT
			[[gnu::always_inline]] inline uint64_t DivByBitDepth(const uint64_t bits) const noexcept {
				if (__builtin_expect(this->m_bitDepthShift != 0xFFu, 1)) {
					return bits >> this->m_bitDepthShift;
				}
				return bits / this->m_bitDepth;
			}
		#endif

	public:
		#if MULTIPLE_BER_ELEMENT
			using SkipMode = InjectionSampling::SkipMode;
			using BerPlan  = InjectionSampling::BerPlan;

			[[gnu::noinline, gnu::cold]] static uint64_t SampleMultiBitSlow(const BerPlan& plan) noexcept;

			// Exact 1-draw alias sampler for >=1 bit flipping (>99% single-bit fast path, zero FP)
			[[gnu::always_inline]] static inline uint64_t SampleConditionalBits(const BerPlan& plan) noexcept {
				if (__builtin_expect(plan.singleActiveMask != 0, 0)) {
					return plan.singleActiveMask;
				}
				const uint64_t r              = CustomInjector::fastRng.Next();
				const BerPlan::AliasBucket& b = plan.alias[r & plan.aliasMask];
				const uint8_t bit             = ((r >> plan.aliasShift) < b.prob) ? b.bitA : b.bitB;
				if (__builtin_expect(bit != BerPlan::kMultiBitSentinel, 1)) {
					return uint64_t{1} << bit;
				}
				return CustomInjector::SampleMultiBitSlow(plan);
			}
		#else
			using UniformPlan = InjectionSampling::UniformPlan;

			[[gnu::noinline, gnu::cold]] static uint64_t SampleUniformHits(
				uint64_t& bitsUntilNextFault,
				double negInvLogSurvival,
				size_t countStart,
				size_t bitDepth) noexcept;
		#endif

		#if LSB_DROPPING
			static inline void MaskLSBDropElements(
				uint8_t* const __restrict__ data,
				const size_t numElements,
				const size_t dataSize,
				const uint8_t mask) noexcept
			{
				size_t i = 0;
				if (dataSize == 1) {
					#if defined(__AVX2__)
					const __m256i vmask = _mm256_set1_epi8(static_cast<char>(mask));
					for (; i + 32 <= numElements; i += 32) {
						const __m256i v = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(data + i));
						_mm256_storeu_si256(reinterpret_cast<__m256i*>(data + i), _mm256_and_si256(v, vmask));
					}
					#elif defined(__SSE2__)
					const __m128i vmask = _mm_set1_epi8(static_cast<char>(mask));
					for (; i + 16 <= numElements; i += 16) {
						const __m128i v = _mm_loadu_si128(reinterpret_cast<const __m128i*>(data + i));
						_mm_storeu_si128(reinterpret_cast<__m128i*>(data + i), _mm_and_si128(v, vmask));
					}
					#endif
					for (; i < numElements; ++i) {
						data[i] &= mask;
					}
				} else if (dataSize == 2) {
					#if defined(__AVX2__)
					const __m256i vmask = _mm256_set1_epi16(static_cast<short>(0xFF00u | mask));
					for (; i + 16 <= numElements; i += 16) {
						const __m256i v = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(data + i * 2));
						_mm256_storeu_si256(reinterpret_cast<__m256i*>(data + i * 2), _mm256_and_si256(v, vmask));
					}
					#elif defined(__SSE2__)
					const __m128i vmask = _mm_set1_epi16(static_cast<short>(0xFF00u | mask));
					for (; i + 8 <= numElements; i += 8) {
						const __m128i v = _mm_loadu_si128(reinterpret_cast<const __m128i*>(data + i * 2));
						_mm_storeu_si128(reinterpret_cast<__m128i*>(data + i * 2), _mm_and_si128(v, vmask));
					}
					#endif
					for (; i < numElements; ++i) {
						data[i * 2] &= mask;
					}
				} else if (dataSize == 4) {
					#if defined(__AVX2__)
					const __m256i vmask = _mm256_set1_epi32(static_cast<int>(0xFFFFFF00u | mask));
					for (; i + 8 <= numElements; i += 8) {
						const __m256i v = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(data + i * 4));
						_mm256_storeu_si256(reinterpret_cast<__m256i*>(data + i * 4), _mm256_and_si256(v, vmask));
					}
					#elif defined(__SSE2__)
					const __m128i vmask = _mm_set1_epi32(static_cast<int>(0xFFFFFF00u | mask));
					for (; i + 4 <= numElements; i += 4) {
						const __m128i v = _mm_loadu_si128(reinterpret_cast<const __m128i*>(data + i * 4));
						_mm_storeu_si128(reinterpret_cast<__m128i*>(data + i * 4), _mm_and_si128(v, vmask));
					}
					#endif
					for (; i < numElements; ++i) {
						data[i * 4] &= mask;
					}
				} else {
					for (; i < numElements; ++i) {
						data[i * dataSize] &= mask;
					}
				}
			}
		#endif

		//------------------------------------------------------------------
		// Primary zero-lookup ErrorCategory API (preferred)
		//------------------------------------------------------------------
		[[gnu::noinline, gnu::cold]] IF_LSBDROPPED_ELSE(bool, void) InjectFaultSlow(
			size_t errorCat,
			uint8_t* const __restrict__ data,
			ApproximateBuffer* const toBackup
			IF_COMMA_LOGGING_FAULTS(uint64_t* const __restrict__ injectedByBit));

		[[gnu::noinline, gnu::cold]] void InjectFaultBatchSlow(
			size_t errorCat,
			uint8_t* const __restrict__ data,
			size_t numElements,
			size_t dataSize,
			ApproximateBuffer* const toBackup
			IF_COMMA_LOGGING_FAULTS(uint64_t* const __restrict__ injectedByBit));

		template <size_t Cat>
		[[gnu::always_inline]] inline IF_LSBDROPPED_ELSE(bool, void) InjectFault(
			uint8_t* const __restrict__ data,
			ApproximateBuffer* const toBackup
			IF_COMMA_LOGGING_FAULTS(uint64_t* const __restrict__ injectedByBit))
		{
			static_assert(Cat < ErrorCategory::Size, "Invalid ErrorCategory");
			++g_injectionCalls;

			SkipStream& s = this->m_streams[Cat];
			#if MULTIPLE_BER_ELEMENT
				if (__builtin_expect(s.fastSkipBudget > 0, 1)) {
					--s.fastSkipBudget;
					#if LSB_DROPPING
						return false; // fastSkipBudget > 0 guarantees !HasLSBDropping()
					#else
						return;
					#endif
				}
			#else
				if (__builtin_expect(s.fastSkipBudget >= this->m_bitDepth, 1)) {
					s.fastSkipBudget -= this->m_bitDepth;
					#if LSB_DROPPING
						return false;
					#else
						return;
					#endif
				}
			#endif

			return this->InjectFaultSlow(Cat, data, toBackup IF_COMMA_LOGGING_FAULTS(injectedByBit));
		}

		[[gnu::always_inline]] inline IF_LSBDROPPED_ELSE(bool, void) InjectFault(
			const size_t errorCat,
			uint8_t* const __restrict__ data,
			ApproximateBuffer* const toBackup
			IF_COMMA_LOGGING_FAULTS(uint64_t* const __restrict__ injectedByBit))
		{
			++g_injectionCalls;

			SkipStream& s = this->m_streams[errorCat];
			#if MULTIPLE_BER_ELEMENT
				if (__builtin_expect(s.fastSkipBudget > 0, 1)) {
					--s.fastSkipBudget;
					#if LSB_DROPPING
						return false;
					#else
						return;
					#endif
				}
			#else
				if (__builtin_expect(s.fastSkipBudget >= this->m_bitDepth, 1)) {
					s.fastSkipBudget -= this->m_bitDepth;
					#if LSB_DROPPING
						return false;
					#else
						return;
					#endif
				}
			#endif

			return this->InjectFaultSlow(errorCat, data, toBackup IF_COMMA_LOGGING_FAULTS(injectedByBit));
		}

		template <size_t Cat>
		[[gnu::always_inline]] inline void InjectFaultBatch(
			uint8_t* const __restrict__ data,
			const size_t numElements,
			const size_t dataSize,
			ApproximateBuffer* const toBackup
			IF_COMMA_LOGGING_FAULTS(uint64_t* const __restrict__ injectedByBit))
		{
			static_assert(Cat < ErrorCategory::Size, "Invalid ErrorCategory");
			if (__builtin_expect(numElements == 0, 0)) {
				return;
			}

			SkipStream& s = this->m_streams[Cat];
			#if MULTIPLE_BER_ELEMENT
				if (__builtin_expect(s.fastSkipBudget >= numElements, 1)) {
					g_injectionCalls += numElements;
					s.fastSkipBudget -= numElements;
					return;
				}
			#else
				const uint64_t totalBits = static_cast<uint64_t>(numElements) * this->m_bitDepth;
				if (__builtin_expect(s.fastSkipBudget >= totalBits, 1)) {
					g_injectionCalls += numElements;
					s.fastSkipBudget -= totalBits;
					return;
				}
			#endif

			this->InjectFaultBatchSlow(Cat, data, numElements, dataSize, toBackup IF_COMMA_LOGGING_FAULTS(injectedByBit));
		}

		[[gnu::always_inline]] inline void InjectFaultBatch(
			const size_t errorCat,
			uint8_t* const __restrict__ data,
			const size_t numElements,
			const size_t dataSize,
			ApproximateBuffer* const toBackup
			IF_COMMA_LOGGING_FAULTS(uint64_t* const __restrict__ injectedByBit))
		{
			if (__builtin_expect(numElements == 0, 0)) {
				return;
			}

			SkipStream& s = this->m_streams[errorCat];
			#if MULTIPLE_BER_ELEMENT
				if (__builtin_expect(s.fastSkipBudget >= numElements, 1)) {
					g_injectionCalls += numElements;
					s.fastSkipBudget -= numElements;
					return;
				}
			#else
				const uint64_t totalBits = static_cast<uint64_t>(numElements) * this->m_bitDepth;
				if (__builtin_expect(s.fastSkipBudget >= totalBits, 1)) {
					g_injectionCalls += numElements;
					s.fastSkipBudget -= totalBits;
					return;
				}
			#endif

			this->InjectFaultBatchSlow(errorCat, data, numElements, dataSize, toBackup IF_COMMA_LOGGING_FAULTS(injectedByBit));
		}

		//------------------------------------------------------------------
		// Drop-in compatibility wrappers for existing ber-parameter callers
		//------------------------------------------------------------------
		IF_LSBDROPPED_ELSE(bool, void) InjectFault(//TODO: REMOVE!
			uint8_t* const __restrict__ data,
			const ErrorType ber,
			ApproximateBuffer* const toBackup
			IF_COMMA_LOGGING_FAULTS(uint64_t* const __restrict__ injectedByBit));

		void InjectFaultBatch( //TODO: REMOVE!
			uint8_t* const __restrict__ data,
			const size_t numElements,
			const size_t dataSize,
			const ErrorType ber,
			ApproximateBuffer* const toBackup
			IF_COMMA_LOGGING_FAULTS(uint64_t* const __restrict__ injectedByBit));

		#if ENABLE_FAST_READ_SKIP
			[[gnu::noinline, gnu::cold]] uint64_t InitFastReadSkipSlow() noexcept;

			// Zero-argument fast path (~115M calls): 1 load + 1 predicted branch
			[[gnu::always_inline]] inline uint64_t GetFastReadSkipElements() noexcept {
				SkipStream& s = this->m_streams[ErrorCategory::Read];
				if (__builtin_expect(s.fastSkipBudget != 0, 1)) {
					#if MULTIPLE_BER_ELEMENT
						return s.fastSkipBudget;
					#else
						return this->DivByBitDepth(s.fastSkipBudget);
					#endif
				}
				return this->InitFastReadSkipSlow();
			}

			// Drop-in compatibility overload for callers still passing ber //TODO: REMOVE!
			[[gnu::always_inline]] inline uint64_t GetFastReadSkipElements(const ErrorType /*ber*/) noexcept {
				return this->GetFastReadSkipElements();
			}

			[[gnu::always_inline]] inline void ConsumeFastReadSkip(const uint64_t consumedElems) noexcept {
				g_injectionCalls += consumedElems;
				#if MULTIPLE_BER_ELEMENT
					this->m_streams[ErrorCategory::Read].fastSkipBudget -= consumedElems;
				#else
					this->m_streams[ErrorCategory::Read].fastSkipBudget -= consumedElems * this->m_bitDepth;
				#endif
			}
		#endif

		#if LSB_DROPPING
			[[gnu::noinline, gnu::cold]] void InjectFaultBatchAfterLSBDropSlow(
				size_t errorCat,
				uint8_t* const __restrict__ data,
				size_t numElements,
				size_t dataSize,
				uint8_t* const __restrict__ recordStatusBytes,
				uint8_t readStatusValue
				IF_COMMA_LOGGING_FAULTS(uint64_t* const __restrict__ injectedByBit));

			template <size_t Cat>
			[[gnu::always_inline]] inline bool CanBatchAfterLSBDrop() const noexcept {
				static_assert(Cat < ErrorCategory::Size, "Invalid ErrorCategory");
				const auto& plan      = *this->m_streams[Cat].plan;
				const size_t bitDepth = this->m_bitDepth;
				if (!plan.hasActiveBer || bitDepth == 0 || this->m_LSBDropped >= bitDepth) {
					return true; // LSB drop only, zero BER flips
				}
				if (bitDepth > 64) {
					return false;
				}
				#if MULTIPLE_BER_ELEMENT
					return plan.mode == InjectionSampling::SkipMode::GeometricSkipNoAlways;
				#else
					return (plan.ber < 1.0) && plan.useGeometric;
				#endif
			}

			// Assumes caller has already backed up & LSB-masked all numElements and marked them ErrorStatus::LSBDrop.
			// Consumes the exact same RNG draws as calling InjectFaultSlow numElements times.
			template <size_t Cat>
			[[gnu::always_inline]] inline void InjectFaultBatchAfterLSBDrop(
				uint8_t* const __restrict__ data,
				const size_t numElements,
				const size_t dataSize,
				uint8_t* const __restrict__ recordStatusBytes,
				const uint8_t readStatusValue
				IF_COMMA_LOGGING_FAULTS(uint64_t* const __restrict__ injectedByBit))
			{
				static_assert(Cat < ErrorCategory::Size, "Invalid ErrorCategory");
				if (__builtin_expect(numElements == 0, 0)) {
					return;
				}

				SkipStream& s = this->m_streams[Cat];
				#if MULTIPLE_BER_ELEMENT
					if (__builtin_expect(s.slowSkipBudget >= numElements, 1)) {
						g_injectionCalls += numElements;
						s.slowSkipBudget -= numElements;
						return;
					}
				#else
					const size_t activeBits  = (this->m_bitDepth > this->m_LSBDropped) ? (this->m_bitDepth - this->m_LSBDropped) : 0;
					const uint64_t totalBits = static_cast<uint64_t>(numElements) * activeBits;
					if (__builtin_expect(s.slowSkipBudget >= totalBits && s.initialized, 1)) {
						g_injectionCalls += numElements;
						s.slowSkipBudget -= totalBits;
						return;
					}
				#endif

				this->InjectFaultBatchAfterLSBDropSlow(
					Cat, data, numElements, dataSize, recordStatusBytes, readStatusValue
					IF_COMMA_LOGGING_FAULTS(injectedByBit));
			}
		#endif

		static const ZigguratExp1 zigguratExp1;
		static FastRng64 fastRng;
};

class GranularFaultInjector : public FaultInjector {
	protected:
		std::uniform_int_distribution<size_t> m_instanceDistribution;
	
	public:
		GranularFaultInjector(const InjectionConfigurationReference& injectorCfg);

		void InjectFault(uint8_t* const data, const double ber, ApproximateBuffer* const toBackup IF_COMMA_LOGGING_FAULTS(uint64_t* const injectedByBit));
};

#include "approximate-buffer.h" //tendo que fazer isso pra resolver um bug na compilacao

#endif /*FAULT_INJECTOR_H*/