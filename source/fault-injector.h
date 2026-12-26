#ifndef FAULT_INJECTOR_H
#define FAULT_INJECTOR_H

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

		#if OVERCHARGE_FLIP_BACK
			void InjectFaultOvercharged(uint8_t* const data, double ber IF_COMMA_LOGGING_FAULTS(uint64_t* const injectedByBit));
		#endif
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

		// Backward-compatible wrapper taking negative invLogSurvival = 1.0 / log(survival)
		[[gnu::always_inline]] static inline uint64_t DrawGeometricSkip(const double invLogSurvival) noexcept {
			return DrawGeometricSkipPos(-invLogSurvival);
		}

		static void ApplyFlipMask(
			uint8_t* const __restrict__ data,
			const size_t bitDepth,
			const uint64_t flipMask,
			ApproximateBuffer* const toBackup
			IF_COMMA_LOGGING_FAULTS(uint64_t* const __restrict__ injectedByBit));

		CustomInjector(const InjectionConfigurationReference& injectorCfg);

	protected:
		// Per-instance const attributes derived once from InjectionConfiguration (no base-member shadowing)
		const size_t m_cachedBitDepth;
		#if LSB_DROPPING
			const bool    m_cachedHasLSBDropping;
			const size_t  m_cachedCountStart;
			const uint8_t m_cachedLsbDropMask;
		#else
			static constexpr bool   m_cachedHasLSBDropping = false;
			static constexpr size_t m_cachedCountStart     = 0;
		#endif
		const bool m_cachedCanFastBatch; // !m_cachedHasLSBDropping && m_cachedBitDepth in [1, 64]

		// Call only if a ber[] array is ever modified in-place at the same address
		void ResetSkipCache() noexcept {
			#if MULTIPLE_BER_ELEMENT
				for (BerSkipSlot& s : this->m_skipCache) {
					s = BerSkipSlot{};
				}
				this->m_hotEntry      = this->m_skipCache.data();
				this->m_fastReadEntry = this->m_skipCache.data();
			#else
				for (UniformSkipEntry& e : this->m_uniformSkipCache) {
					e = UniformSkipEntry{};
				}
				this->m_hotEntry      = this->m_uniformSkipCache.data();
				this->m_fastReadEntry = this->m_uniformSkipCache.data();
			#endif
			this->m_nextEvictSlot = 0;
		}

	public:
		static constexpr size_t kSkipCacheSlots =
			(static_cast<size_t>(ErrorCategory::Size) > 4) ? static_cast<size_t>(ErrorCategory::Size) : 4;
		static_assert(kSkipCacheSlots > 2, "Eviction guards both m_hotEntry and m_fastReadEntry");

		#if MULTIPLE_BER_ELEMENT
			enum class SkipMode : uint8_t {
				AllDeterministic        = 0, // Every bit has ber[k] <= 0.0 or ber[k] >= 1.0
				GeometricSkipNoAlways   = 1, // Low p_any AND alwaysFlipMask == 0 (fast batch skip)
				GeometricSkipWithAlways = 2, // Low p_any AND alwaysFlipMask != 0
				DirectPerBit            = 3  // High p_any (>= 0.25): fast xoshiro256++ per-bit loop
			};

			// Immutable sampling plan shared across injectors with identical (countStart, bitDepth, ber[])
			struct BerPlan {
				static constexpr size_t  kMaxAliasBuckets  = 128; // >= 64 bits + 1 multi-bit sentinel
				static constexpr uint8_t kMultiBitSentinel = 0xFFu;

				struct AliasBucket {
					uint64_t prob = 0;
					uint8_t  bitA = 0;
					uint8_t  bitB = 0;
				};

				// Hot fields (only touched on fault hits)
				uint64_t alwaysFlipMask    = 0;
				uint64_t activeRandomMask  = 0;
				uint64_t singleActiveMask  = 0;   // non-zero iff exactly 1 active random bit
				double   negInvLogSurvival = 0.0; // -1.0 / sum(log1p(-ber[k])) > 0
				uint32_t aliasMask         = 0;
				uint8_t  aliasShift        = 1;
				SkipMode mode              = SkipMode::AllDeterministic;

				std::array<AliasBucket, kMaxAliasBuckets> alias{};

				// Cold fields (multi-bit >=2 fallback and value-based deduplication key)
				size_t countStart = 0;
				size_t bitDepth   = 0;
				std::array<double, 64> berValues{};
				std::array<double, 64> condProb1{}; // P(bit k flips | >=1 flip in [k, bitDepth))
				std::array<double, 64> condProb2{}; // P(bit k flips | >=2 flips in [k, bitDepth))
			};

			// Compact 32-byte per-instance, per-category mutable countdown slot
			struct BerSkipSlot {
				const double*  ber                    = nullptr;
				uint64_t       elementsUntilNextFault = 0;
				const BerPlan* plan                   = nullptr;
				uint8_t        canFastBatch           = 0; // precomputed: m_cachedCanFastBatch && GeometricSkipNoAlways
				SkipMode       mode                   = SkipMode::AllDeterministic;
			};

			BerSkipSlot* m_hotEntry      = nullptr;
			BerSkipSlot* m_fastReadEntry = nullptr;
			uint8_t      m_nextEvictSlot = 0;
			std::array<BerSkipSlot, kSkipCacheSlots> m_skipCache{};

			[[gnu::always_inline]] inline BerSkipSlot& GetOrInitSkipSlot(double const* const ber) noexcept {
				BerSkipSlot* const hot = this->m_hotEntry;
				if (__builtin_expect(hot->ber == ber && hot->plan != nullptr, 1)) {
					return *hot;
				}
				for (BerSkipSlot& s : this->m_skipCache) {
					if (s.ber == ber && s.plan != nullptr) {
						this->m_hotEntry = &s;
						return s;
					}
				}
				return this->PopulateSkipSlotSlow(ber);
			}

			[[gnu::noinline, gnu::cold]] static const BerPlan* GetOrCreatePlanSlow(double const* const ber, size_t countStart, size_t bitDepth) noexcept;

			[[gnu::noinline, gnu::cold]] BerSkipSlot& PopulateSkipSlotSlow(double const* const ber) noexcept;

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

			IF_LSBDROPPED_ELSE(bool, void) InjectFault(uint8_t* const __restrict__ data, double const* const __restrict__ ber, ApproximateBuffer* const toBackup IF_COMMA_LOGGING_FAULTS(uint64_t* const __restrict__ injectedByBit));

			[[gnu::noinline, gnu::cold]] void InjectFaultBatchSlow(
				uint8_t* const __restrict__ data,
				const size_t numElements,
				const size_t dataSize,
				double const* const __restrict__ ber,
				ApproximateBuffer* const toBackup
				IF_COMMA_LOGGING_FAULTS(uint64_t* const __restrict__ injectedByBit));

			[[gnu::always_inline]] inline void InjectFaultBatch(
				uint8_t* const __restrict__ data,
				const size_t numElements,
				const size_t dataSize,
				double const* const __restrict__ ber,
				ApproximateBuffer* const toBackup
				IF_COMMA_LOGGING_FAULTS(uint64_t* const __restrict__ injectedByBit))
			{
				if (__builtin_expect(numElements == 0, 0)) {
					return;
				}

				BerSkipSlot* const hot = this->m_hotEntry;
				if (__builtin_expect(
						hot->ber == ber &&
						hot->canFastBatch &&
						hot->elementsUntilNextFault >= numElements, 1)) {
					g_injectionCalls += numElements;
					hot->elementsUntilNextFault -= numElements;
					return;
				}

				this->InjectFaultBatchSlow(data, numElements, dataSize, ber, toBackup IF_COMMA_LOGGING_FAULTS(injectedByBit));
			}

		#else
			struct UniformSkipEntry {
				double   ber                = -1.0; // negative sentinel = unused slot
				uint64_t bitsUntilNextFault = 0;    // used when useGeometric == true
				double   negInvLogSurvival  = 0.0;  // -1.0 / std::log1p(-ber) > 0
				uint64_t berThreshold       = 0;    // exact floor(ber * 2^64) for high BER
				uint8_t  canFastBatch       = 0;    // precomputed: m_cachedCanFastBatch && useGeometric
				bool     useGeometric       = false;
			};

			UniformSkipEntry* m_hotEntry      = nullptr;
			UniformSkipEntry* m_fastReadEntry = nullptr;
			uint8_t           m_nextEvictSlot = 0;
			std::array<UniformSkipEntry, kSkipCacheSlots> m_uniformSkipCache{};

			[[gnu::always_inline]] inline UniformSkipEntry& GetOrInitUniformSkipEntry(const double ber) noexcept {
				UniformSkipEntry* const hot = this->m_hotEntry;
				if (__builtin_expect(hot->ber == ber, 1)) {
					return *hot;
				}
				for (UniformSkipEntry& e : this->m_uniformSkipCache) {
					if (e.ber == ber) {
						this->m_hotEntry = &e;
						return e;
					}
				}
				return this->PopulateUniformSkipEntrySlow(ber);
			}

			IF_LSBDROPPED_ELSE(bool, void) InjectFault(uint8_t* const __restrict__ data, const double ber, ApproximateBuffer* const toBackup IF_COMMA_LOGGING_FAULTS(uint64_t* const __restrict__ injectedByBit));

			[[gnu::noinline, gnu::cold]] UniformSkipEntry& PopulateUniformSkipEntrySlow(const double ber) noexcept;

			[[gnu::noinline, gnu::cold]] static uint64_t SampleUniformHits(UniformSkipEntry& entry, const size_t countStart, const size_t bitDepth) noexcept;

			[[gnu::noinline, gnu::cold]] void InjectFaultBatchSlow(
				uint8_t* const __restrict__ data,
				const size_t numElements,
				const size_t dataSize,
				const double ber,
				ApproximateBuffer* const toBackup
				IF_COMMA_LOGGING_FAULTS(uint64_t* const __restrict__ injectedByBit));

			[[gnu::always_inline]] inline void InjectFaultBatch(
				uint8_t* const __restrict__ data,
				const size_t numElements,
				const size_t dataSize,
				const double ber,
				ApproximateBuffer* const toBackup
				IF_COMMA_LOGGING_FAULTS(uint64_t* const __restrict__ injectedByBit))
			{
				if (__builtin_expect(numElements == 0, 0)) {
					return;
				}

				UniformSkipEntry* const hot = this->m_hotEntry;
				const uint64_t totalBits    = static_cast<uint64_t>(numElements) * this->m_cachedBitDepth;
				if (__builtin_expect(
						hot->ber == ber &&
						hot->canFastBatch &&
						hot->bitsUntilNextFault >= totalBits, 1)) {
					g_injectionCalls += numElements;
					hot->bitsUntilNextFault -= totalBits;
					return;
				}

				this->InjectFaultBatchSlow(
					data, numElements, dataSize, ber, toBackup
					IF_COMMA_LOGGING_FAULTS(injectedByBit));
			}
		#endif

		#if ENABLE_FAST_READ_SKIP
			#if MULTIPLE_BER_ELEMENT
				[[gnu::always_inline]] inline uint64_t GetFastReadSkipElements(double const* const ber) noexcept {
					BerSkipSlot* const hot = this->m_hotEntry;
					if (__builtin_expect(hot->ber == ber && hot->canFastBatch, 1)) {
						this->m_fastReadEntry = hot;
						return hot->elementsUntilNextFault;
					}
					if (__builtin_expect(!this->m_cachedCanFastBatch || !CustomInjector::HasActiveBER(ber), 0)) {
						return 0;
					}
					BerSkipSlot& s = this->GetOrInitSkipSlot(ber);
					if (__builtin_expect(s.canFastBatch, 1)) {
						this->m_fastReadEntry = &s;
						return s.elementsUntilNextFault;
					}
					return 0;
				}

				[[gnu::always_inline]] inline void ConsumeFastReadSkip(const uint64_t consumedElems) noexcept {
					g_injectionCalls += consumedElems;
					this->m_fastReadEntry->elementsUntilNextFault -= consumedElems;
				}
			#else
				[[gnu::always_inline]] inline uint64_t GetFastReadSkipElements(const double ber) noexcept {
					UniformSkipEntry* const hot = this->m_hotEntry;
					if (__builtin_expect(hot->ber == ber && hot->canFastBatch, 1)) {
						this->m_fastReadEntry = hot;
						return hot->bitsUntilNextFault / this->m_cachedBitDepth;
					}
					if (__builtin_expect(!this->m_cachedCanFastBatch || !CustomInjector::HasActiveBER(ber) || ber <= 0.0 || ber >= 1.0, 0)) {
						return 0;
					}
					UniformSkipEntry& e = this->GetOrInitUniformSkipEntry(ber);
					if (__builtin_expect(e.canFastBatch, 1)) {
						this->m_fastReadEntry = &e;
						return e.bitsUntilNextFault / this->m_cachedBitDepth;
					}
					return 0;
				}

				[[gnu::always_inline]] inline void ConsumeFastReadSkip(const uint64_t consumedElems) noexcept {
					g_injectionCalls += consumedElems;
					this->m_fastReadEntry->bitsUntilNextFault -= consumedElems * this->m_cachedBitDepth;
				}
			#endif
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

		#if OVERCHARGE_FLIP_BACK
			void InjectFaultOvercharged(uint8_t* const data, double ber IF_COMMA_LOGGING_FAULTS(uint64_t* const injectedByBit));
		#endif
};

#if DISTANCE_BASED_FAULT_INJECTOR
	class DistanceBasedInjectorRecord {
		public:
			std::normal_distribution<double> m_errorDistanceDistribution;
			int64_t m_nextErrorDistance; //in bytes
			size_t m_injectionBit;

			DistanceBasedInjectorRecord(); //TODO: fix this gambiarra
			DistanceBasedInjectorRecord(const std::pair<double, double>& meanAndDev, const size_t dataSizeInBytes, const size_t bitDepth);

			bool IsEnabled() const;

			int64_t GenerateNewNextErrorDistance();
			void UpdateErrorDistanceAndInjectionBit(const size_t dataSizeInBytes, const size_t bitDepth);
	};

	class DistanceBasedFaultInjector : public FaultInjector {
		protected:
			const size_t m_dataSizeInBytes;

			#if MULTIPLE_BER_CONFIGURATION
				std::array<DistanceBasedInjectorRecord*,					ErrorCategory::Size> m_record;

				std::array<std::unique_ptr<DistanceBasedInjectorRecord[]>, 	ErrorCategory::Size> m_recordArray;
				std::array<size_t, 											ErrorCategory::Size> m_recordCount;
			#else
				std::array<DistanceBasedInjectorRecord, 					ErrorCategory::Size> m_record;
			#endif

		public:
			#if MULTIPLE_BER_CONFIGURATION
				void ReviseRecord(const size_t errorCat);

				void AdvanceBerIndex(); 
				void ResetBerIndex(const uint64_t newCreationPeriod);
				void ReviseRecords(); 

				DistanceBasedInjectorRecord* GetInjectorRecord(const size_t errorCat, const size_t index);
				void InjectFault(uint8_t* data, const size_t errorCat, const size_t recordIndex, const ssize_t accessSizeInBytes, ApproximateBuffer* const toBackup IF_COMMA_LOGGING_FAULTS(uint64_t* const injectedByBit));
			#endif
			
			DistanceBasedFaultInjector(const InjectionConfigurationReference& injectorCfg, const size_t dataSizeInBytes);

			DistanceBasedInjectorRecord* GetInjectorRecord(const size_t errorCat);

			void InjectFault(uint8_t* data, DistanceBasedInjectorRecord& injectorRecord, ssize_t accessSizeInBytes, ApproximateBuffer* const toBackup IF_COMMA_LOGGING_FAULTS(uint64_t* const injectedByBit)); 
			void InjectFault(uint8_t* data, const size_t errorCat, const ssize_t accessSizeInBytes, ApproximateBuffer* const toBackup IF_COMMA_LOGGING_FAULTS(uint64_t* const injectedByBit));
	};
#endif

#include "approximate-buffer.h" //tendo que fazer isso pra resolver um bug na compilacao

#endif /*FAULT_INJECTOR_H*/