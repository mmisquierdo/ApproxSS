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
	protected:
		// Call only if a ber[] array is ever modified in-place at the same address
		void ResetSkipCache() noexcept {
			#if MULTIPLE_BER_ELEMENT
				for (BerSkipEntry& e : this->m_skipCache) {
					e.ber = nullptr;
				}
			#else
				for (UniformSkipEntry& e : this->m_uniformSkipCache) {
					e.ber = -1.0;
				}
			#endif
			this->m_nextEvictSlot = 0;
			this->m_hotSlot       = 0;
			this->m_fastReadSlot  = 0;
		}

	public:
		CustomInjector(const InjectionConfigurationReference& injectorCfg);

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
		};

		[[gnu::noinline, gnu::cold]] static uint64_t DrawGeometricSkip(double invLogSurvival) noexcept;

		static void ApplyFlipMask(
			uint8_t* const __restrict__ data,
			const size_t bitDepth,
			const uint64_t flipMask,
			ApproximateBuffer* const toBackup
			IF_COMMA_LOGGING_FAULTS(uint64_t* const __restrict__ injectedByBit));

		#if MULTIPLE_BER_ELEMENT
			enum class SkipMode : uint8_t {
				AllDeterministic        = 0, // Every bit has ber[k] <= 0.0 or ber[k] >= 1.0
				GeometricSkipNoAlways   = 1, // Low p_any AND alwaysFlipMask == 0 (fast batch skip)
				GeometricSkipWithAlways = 2, // Low p_any AND alwaysFlipMask != 0
				DirectPerBit            = 3  // High p_any (>= 0.25): fast xoshiro256++ per-bit loop
			};

			struct BerSkipEntry {
				// Hot fields kept together in the first 64-byte cache line
				const double* ber               = nullptr;
				size_t countStart               = 0;
				size_t bitDepth                 = 0;
				uint64_t elementsUntilNextFault = 0;
				uint64_t alwaysFlipMask         = 0;   // bits with ber[k] >= 1.0
				uint64_t activeRandomMask       = 0;   // bits with 0.0 < ber[k] < 1.0
				double invLogSurvival           = 0.0; // 1.0 / sum(log1p(-ber[k]))
				SkipMode mode                   = SkipMode::AllDeterministic;

				// Cold table (only touched on fault hits): P(bit k flips | >=1 flip in [k, bitDepth))
				std::array<double, 64> condProb{};
			};

			static constexpr size_t kSkipCacheSlots = 4; // Keeps Read/Write BER countdowns independent
			std::array<BerSkipEntry, kSkipCacheSlots> m_skipCache{};
			uint8_t m_nextEvictSlot = 0;
			uint8_t m_hotSlot       = 0;
			uint8_t m_fastReadSlot  = 0;

			[[gnu::always_inline]] inline BerSkipEntry& GetOrInitSkipEntry(double const* const ber, const size_t countStart, const size_t bitDepth) noexcept {
				BerSkipEntry& hot = this->m_skipCache[this->m_hotSlot];
				if (__builtin_expect(
						hot.ber == ber && hot.countStart == countStart && hot.bitDepth == bitDepth, 1)) {
					return hot;
				}
				for (size_t s = 0; s < kSkipCacheSlots; ++s) {
					BerSkipEntry& e = this->m_skipCache[s];
					if (e.ber == ber && e.countStart == countStart && e.bitDepth == bitDepth) {
						this->m_hotSlot = static_cast<uint8_t>(s);
						return e;
					}
				}
				return this->PopulateSkipEntrySlow(ber, countStart, bitDepth);
			}

			IF_LSBDROPPED_ELSE(bool, void) InjectFault(uint8_t* const __restrict__ data, double const* const __restrict__ ber, ApproximateBuffer* const toBackup IF_COMMA_LOGGING_FAULTS(uint64_t* const __restrict__ injectedByBit));

			[[gnu::noinline, gnu::cold]] BerSkipEntry& PopulateSkipEntrySlow(double const* const ber, const size_t countStart, const size_t bitDepth) noexcept;

			[[gnu::noinline, gnu::cold]] static uint64_t SampleConditionalBits(const BerSkipEntry& entry, double const* const __restrict__ ber) noexcept;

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

				BerSkipEntry& hot = this->m_skipCache[this->m_hotSlot];
				if (__builtin_expect(
						#if LSB_DROPPING
							!this->HasLSBDropping() &&
							hot.countStart == 0 &&
						#endif
						hot.ber == ber &&
						hot.bitDepth == this->GetBitDepth() &&
						hot.mode == SkipMode::GeometricSkipNoAlways &&
						hot.elementsUntilNextFault >= numElements, 1)) {
					g_injectionCalls += numElements;
					hot.elementsUntilNextFault -= numElements;
					return;
				}

				this->InjectFaultBatchSlow(data, numElements, dataSize, ber, toBackup IF_COMMA_LOGGING_FAULTS(injectedByBit));
			}

		#else
			struct UniformSkipEntry {
				double ber                  = -1.0; // negative sentinel = unused slot
				uint64_t bitsUntilNextFault = 0;    // used when useGeometric == true
				double invLogSurvival       = 0.0;  // 1.0 / std::log1p(-ber)
				uint64_t berThreshold       = 0;    // exact floor(ber * 2^64) for high BER
				bool useGeometric           = true;
			};

			static constexpr size_t kSkipCacheSlots = 4; // Keeps Read/Write BER streams independent
			std::array<UniformSkipEntry, kSkipCacheSlots> m_uniformSkipCache{};
			uint8_t m_nextEvictSlot = 0;
			uint8_t m_hotSlot       = 0;
			uint8_t m_fastReadSlot  = 0;

			[[gnu::always_inline]] inline UniformSkipEntry& GetOrInitUniformSkipEntry(const double ber) noexcept {
				UniformSkipEntry& hot = this->m_uniformSkipCache[this->m_hotSlot];
				if (__builtin_expect(hot.ber == ber, 1)) {
					return hot;
				}
				for (size_t s = 0; s < kSkipCacheSlots; ++s) {
					UniformSkipEntry& e = this->m_uniformSkipCache[s];
					if (e.ber == ber) {
						this->m_hotSlot = static_cast<uint8_t>(s);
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

				const size_t bitDepth    = this->GetBitDepth();
				UniformSkipEntry& hot    = this->m_uniformSkipCache[this->m_hotSlot];
				const uint64_t totalBits = static_cast<uint64_t>(numElements) * bitDepth;
				if (__builtin_expect(
						#if LSB_DROPPING
							!this->HasLSBDropping() &&
						#endif
						bitDepth > 0 && bitDepth <= 64 &&
						hot.ber == ber &&
						hot.useGeometric &&
						hot.bitsUntilNextFault >= totalBits, 1)) {
					g_injectionCalls += numElements;
					hot.bitsUntilNextFault -= totalBits;
					return;
				}

				this->InjectFaultBatchSlow(
					data, numElements, dataSize, ber, toBackup
					IF_COMMA_LOGGING_FAULTS(injectedByBit));
			}

		#endif

		#if ENABLE_FAST_READ_SKIP
			#if MULTIPLE_BER_ELEMENT
				inline uint64_t GetFastReadSkipElements(double const* const ber) noexcept {
					#if LSB_DROPPING
						if (this->HasLSBDropping()) {
							return 0;
						}
					#endif
					const size_t bitDepth = this->GetBitDepth();
					for (size_t s = 0; s < kSkipCacheSlots; ++s) {
						const BerSkipEntry& e = this->m_skipCache[s];
						if (e.ber == ber &&
							#if LSB_DROPPING
								e.countStart == 0 &&
							#endif
							e.bitDepth == bitDepth &&
							e.mode == SkipMode::GeometricSkipNoAlways) {
							this->m_fastReadSlot = static_cast<uint8_t>(s);
							return e.elementsUntilNextFault;
						}
					}
					return 0;
				}

				inline void ConsumeFastReadSkip(const uint64_t consumedElems) noexcept {
					g_injectionCalls += consumedElems;
					this->m_skipCache[this->m_fastReadSlot].elementsUntilNextFault -= consumedElems;
				}
			#else
				inline uint64_t GetFastReadSkipElements(const double ber) noexcept {
					#if LSB_DROPPING
						if (this->HasLSBDropping()) {
							return 0;
						}
					#endif
					const size_t bitDepth = this->GetBitDepth();
					if (bitDepth == 0 || bitDepth > 64) {
						return 0;
					}
					for (size_t s = 0; s < kSkipCacheSlots; ++s) {
						const UniformSkipEntry& e = this->m_uniformSkipCache[s];
						if (e.ber == ber && e.useGeometric) {
							this->m_fastReadSlot = static_cast<uint8_t>(s);
							return e.bitsUntilNextFault / bitDepth;
						}
					}
					return 0;
				}

				inline void ConsumeFastReadSkip(const uint64_t consumedElems) noexcept {
					g_injectionCalls += consumedElems;
					this->m_uniformSkipCache[this->m_fastReadSlot].bitsUntilNextFault -= consumedElems * this->GetBitDepth();
				}
			#endif
		#endif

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